"""Local-only process helpers shared by protocol, capture and benchmark tests."""
import json
import re
import sys
from pathlib import Path
import select
import subprocess as sp
import time

ROOT = Path(__file__).resolve().parents[1]
VERSION, = re.findall(r'(?m)^\s*version:\s*"([^"]+)"', (ROOT / "src/package.blood").read_text(encoding="utf-8"))
BIN = ROOT / "dist/clot"
BUILD = ROOT / ".build"
sys.path.insert(0, str(ROOT / "scripts"))
import evidence


def run(*args, timeout=30, check=True, **kwargs):
    return sp.run([str(x) for x in args], check=check, timeout=timeout, capture_output=True, **kwargs)


def cli(*args, **kwargs):
    return json.loads(run(BIN, *args, "--json", **kwargs).stdout)


class Client:
    def __init__(self, *flags):
        self.p = sp.Popen([BIN, "mcp", *flags], stdin=sp.PIPE, stdout=sp.PIPE,
                          stderr=sp.PIPE, bufsize=0)
        self.seq = 0

    def send(self, message):
        self.p.stdin.write(json.dumps(message, ensure_ascii=False).encode() + b"\n")

    def read(self, timeout=15):
        assert select.select([self.p.stdout], [], [], timeout)[0], "MCP response timeout"
        line = self.p.stdout.readline()
        assert line, f"MCP closed the pipe ({self.p.poll()})"
        result = json.loads(line)
        assert result["jsonrpc"] == "2.0"
        return result

    def request(self, method, params=None):
        self.seq += 1
        key = f'clot-test-{self.seq}-"⚡"'
        self.send(dict(jsonrpc="2.0", id=key, method=method, params=params or {}))
        return key

    def rpc(self, method, params=None, timeout=15):
        key = self.request(method, params)
        reply = self.read(timeout)
        assert reply["id"] == key, reply
        return reply

    def init(self):
        r = self.rpc("initialize", dict(protocolVersion="2025-11-25", capabilities={},
                                         clientInfo=dict(name="clot-test", version="1")))
        assert r["result"]["protocolVersion"] == "2025-11-25"
        assert r["result"]["serverInfo"] == dict(name="clot", version=VERSION)
        self.send(dict(jsonrpc="2.0", method="notifications/initialized"))

    @staticmethod
    def unpack(reply, fail=False):
        result = reply["result"]
        assert result["isError"] == fail, result
        data = result["structuredContent"]
        assert json.loads(result["content"][0]["text"]) == data
        return data

    def call(self, name, args=None, fail=False, timeout=15):
        reply = self.rpc("tools/call", dict(name=name, arguments={} if args is None else args), timeout)
        return self.unpack(reply, fail)

    def close(self):
        self.p.stdin.close()
        try:
            code = self.p.wait(timeout=12)
        except sp.TimeoutExpired:
            self.p.terminate()
            self.p.wait(timeout=8)
            raise
        err = self.p.stderr.read().decode()
        assert code == 0, (code, err)
        assert self.p.stdout.read() == b"", "unexpected protocol output"
        self.p.stdout.close()
        self.p.stderr.close()

    def __enter__(self):
        self.init()
        return self

    def __exit__(self, *exc):
        self.close()


class Fixture:
    """A separate, non-activating AppKit window. No OS-level input or personal apps."""
    def __init__(self, *args):
        self.p = sp.Popen([BUILD / "fixture", *args], stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0)
        assert select.select([self.p.stdout], [], [], 5)[0]
        self.wid = int(self.p.stdout.readline())

    def at(self, t):
        self.p.stdin.write(f"{t:.7f}\n".encode())
        assert select.select([self.p.stdout], [], [], 3)[0]
        return json.loads(self.p.stdout.readline())

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.p.stdin.close()
        assert self.p.wait(timeout=5) == 0
        self.p.stdout.close()


def inspect(path, folder=None, frames=(), *, label_edges=False):
    args = [BUILD / "inspect", path]
    if folder is not None:
        Path(folder).mkdir(exist_ok=True, parents=True)
        args.extend([folder, ",".join(map(str, frames))])
    if label_edges:
        assert folder is not None
        args.append("--label-edges")
    data = json.loads(run(*args, timeout=120).stdout)
    assert data["reader_complete"] and data["playable"] and data["decoded"] > 0
    assert data["bad_pts"] == data["black"] == 0
    return data


def play(path):
    report = json.loads(run(BUILD / "play", path, timeout=95).stdout)
    assert report["ended"] and report["stalls"] == 0 and report["frames_observed"] > 0, report
    return report


def checked_take(data, expected=None, playback=False, folder=None, frames=(), *, label_edges=False):
    path = Path(data["path"])
    assert data["hardware"] and data["backend"] == "ScreenCaptureKit"
    assert data["frames"] == data["fresh_output_frames"] + data["reused_frames"]
    assert path.is_file() and path.stat().st_size == data["bytes"] > 0
    assert path.stat().st_mode & 0o777 == 0o600
    if expected is not None:
        assert data["frames"] == expected, data
    info = inspect(path, folder, frames, label_edges=label_edges)
    assert info["decoded"] == data["frames"] and info["fps"] == data["fps"], info
    assert (info["width"], info["height"]) == (data["width"], data["height"])
    assert info["tracks"] == 1 and info["codec"] == ("avc1" if data["codec"] == "h264" else "hvc1")
    if playback:
        info["playback"] = play(path)
    return info
