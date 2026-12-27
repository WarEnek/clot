"""Check MCP authorization and stdio against a local, test-owned Tk window."""
import argparse
import json
import multiprocessing as mp
from pathlib import Path
import queue
import runpy
import sys
import tempfile
import threading
import time

from smoke import fixture

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests"))
import common


class Client(common.Client):
    """select.select only works on sockets on Windows, so read stdio on a thread."""

    def __init__(self, *args):
        super().__init__(*args)
        self.responses = queue.Queue()

        def pump():
            for line in self.p.stdout:
                self.responses.put(line)
            self.responses.put(None)

        threading.Thread(target=pump, daemon=True).start()

    def read(self, timeout=15):
        line = self.responses.get(timeout=timeout)
        assert line, "MCP disconnected"
        response = json.loads(line)
        assert response["jsonrpc"] == "2.0"
        return response

    def close(self):
        super().close()
        assert self.responses.get(timeout=2) is None, "unexpected response at shutdown"


def check(binary, folder, hwnd):
    common.BIN = binary
    options = ["--output-dir", folder]
    with Client(*options) as c:
        for line, code in [(b"{", -32700), (b"\xff", -32700), (b"1e999999", -32700),
                           (b"a" * 65537, -32700), (b'{"jsonrpc":"2.0","method":false}', -32600)]:
            c.p.stdin.write(line + b"\n")
            assert c.read()["error"]["code"] == code
        assert c.rpc("ping")["result"] == {}
        assert {tool["name"] for tool in c.rpc("tools/list")["result"]["tools"]} == {
            "list_windows", "start_recording", "stop_recording", "move_cursor", "click_cue", "record_demo"}
        assert c.call("list_windows")["windows"] == []
        c.call("record_demo", {"window_id": hwnd, "duration": .25}, fail=True)
        c.call("start_recording", {"display": True}, fail=True)
        for name in ["../escape.mp4", r"..\escape.mp4", r"C:\file.mp4", "x:stream.mp4",
                     "CON.mp4", "nUL .mp4", "COM1.mp4", "file\0name.mp4"]:
            c.call("record_demo", {"out": name, "duration": .25}, fail=True)
        assert not list(folder.iterdir())

    with Client(*options, "--allow-window", str(hwnd)) as c:
        windows = c.call("list_windows")["windows"]
        assert [w["window_id"] for w in windows] == [hwnd]
        app = windows[0]["app"]
        c.call("list_windows", {"pick": True}, fail=True)
        c.call("start_recording", {"window_id": hwnd, "fps": 1.5}, fail=True)
        start = c.call("start_recording", {"window_id": hwnd, "out": "window.mp4"})
        assert start["window_id"] == hwnd
        assert not Path(start["path"]).exists()
        c.call("move_cursor", {"x": .1, "y": .2})
        c.call("click_cue", {"x": .4, "y": .6})
        time.sleep(.35)
        take = c.call("stop_recording")
        assert take == c.call("stop_recording")
        assert take["recording_id"] == start["recording_id"]
        assert take["clicks"] == 1 and take["pointer_frames"] > 0
        assert Path(take["path"]).stat().st_size == take["bytes"] > 0

        key = c.request("tools/call", {"name": "record_demo",
                        "arguments": {"window_id": hwnd, "duration": 2, "fps": 24}})
        c.call("record_demo", {"window_id": hwnd, "duration": .25}, fail=True)
        assert c.rpc("ping")["result"] == {}
        result = c.read()
        assert result["id"] == key
        timed = c.unpack(result)
        assert timed["frames"] == 48 and timed["pointer_frames"] == 0
        assert Path(timed["path"]).parent.samefile(folder)

        key = c.request("tools/call", {"name": "record_demo",
                        "arguments": {"window_id": hwnd, "duration": 30}})
        c.rpc("ping")
        time.sleep(.3)
        c.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": key}})
        assert c.call("stop_recording")["duration_s"] < 5
        c.call("start_recording", {"window_id": hwnd, "out": "disconnect.mp4"})
        time.sleep(.3)
    assert (folder / "disconnect.mp4").stat().st_size > 0

    with Client(*options, "--allow-app", app) as c:
        windows = c.call("list_windows")["windows"]
        assert all(w["app"].lower() == app.lower() for w in windows)
        assert any(w["window_id"] == hwnd for w in windows)
        collision = folder / "claimed.mp4"
        c.call("start_recording", {"window_id": hwnd, "out": collision.name})
        collision.write_bytes(b"untouched")
        time.sleep(.3)
        take = c.call("stop_recording")
        assert take["recovered"] and collision.read_bytes() == b"untouched"
        assert Path(take["requested_path"]).samefile(collision)
        recovered = Path(take["path"])
        assert recovered.parent.samefile(folder) and recovered.stat().st_size == take["bytes"] > 0
    print("Verified MCP scopes, filename checks, cues, retry, timed take, cancellation, EOF and collision recovery.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=ROOT / "dist/clot.exe")
    parser.add_argument("--protocol", action="store_true",
                        help="Run the upstream CLI and MCP protocol suite without opening windows")
    args = parser.parse_args()
    if args.protocol:
        common.BIN = args.bin.resolve()
        common.Client = Client
        with tempfile.TemporaryDirectory(prefix="clot protocol ") as folder:
            common.BUILD = Path(folder)
            runpy.run_path(str(ROOT / "tests/protocol.py"))
        sys.exit()
    reader, writer = mp.Pipe(duplex=False)
    stop = mp.Event()
    proc = mp.Process(target=fixture, args=(writer, stop))
    proc.start()
    try:
        assert reader.poll(10), "test window did not open"
        hwnd = reader.recv()
        assert hwnd and proc.is_alive()
        with tempfile.TemporaryDirectory(prefix="clot MCP ") as folder:
            check(args.bin.resolve(), Path(folder), hwnd)
    finally:
        stop.set()
        proc.join(3)
        if proc.is_alive():
            proc.terminate()
            proc.join()
