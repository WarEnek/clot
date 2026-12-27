"""No window enumeration or screen permissions required."""
from pathlib import Path
import json
import tempfile
from common import BIN, BUILD, VERSION, Client, run

assert run(BIN, "--version").stdout == f"clot {VERSION}\n".encode()
help_text = run(BIN, "--help").stdout
assert b"clot record" in help_text and b"--blur x,y,w,h" in help_text
for args in (["bad"], ["demo", "--audio="], ["demo", "--audio=invalid"], ["mcp", "--audio"],
             ["demo", "--mic", "--audio=none"], ["doctor", "--mic"], ["windows", "--display"], ["record", "--window"], ["record", "--fps", "1.5"],
             ["demo", "--fps", "1000"], ["record", "--duration", "nan"], ["record", "--duration", "0"],
             ["record", "--window", "App", "--display"], ["record", "--out", "a.mp4", "--out", "b.mp4"],
             ["mcp", "--allow-window", "5", "--allow-app", "Example"], ["mcp", "--allow-window", "-1"]):
    r = run(BIN, *args, check=False)
    assert r.returncode == 2 and b"clot:" in r.stderr, args

with tempfile.TemporaryDirectory(dir=BUILD) as folder:
    root = Path(folder)
    keep = root / "existing.mp4"
    keep.write_bytes(b"untouched")
    # Even a regression in the validator must not open the window picker.
    for command in ("record", "demo"):
        prefix = [BIN, command, "--out", keep, "--json"]
        for bad in ([], ["0,1,1"], ["0,0,1,"], ["0,0,nan,1"], ["0,0,0,1"], ["0,0,1.1,1"],
                    ["0.9,0,0.2,1"], ["0,0.75,1,0.26"], ["0,0,1,1", "--blur", "0,0,-1,1"]):
            result = run(*prefix, "--blur", *bad, check=False)
            assert result.returncode == 2 and b"--blur" in result.stderr, (bad, result)
        for count in (8, 9):
            result = run(*prefix, *(["--blur", "0,0,.25,1"] * count), check=False)
            if count == 8:
                assert result.returncode == 1 and "already exists" in json.loads(result.stdout)["error"]
            else:
                assert result.returncode == 2 and b"8 --blur" in result.stderr
    for option, value in [("--out", keep), ("--out", root / "invalid.mov"),
                          ("--codec", "vp9"), ("--res", "8k"), ("--theme", "bubbles")]:
        result = run(BIN, "demo", option, value, "--json", check=False)
        assert result.returncode == 1 and "error" in json.loads(result.stdout)
    assert keep.read_bytes() == b"untouched"
    with Client("--output-dir", folder) as c:
        tools = c.rpc("tools/list")["result"]["tools"]
        assert {t["name"] for t in tools} == {"list_windows", "start_recording", "stop_recording",
                                             "move_cursor", "click_cue", "record_demo"}
        for t in tools:
            assert t["inputSchema"]["additionalProperties"] is False
            if t["name"] in ("start_recording", "record_demo"):
                props = t["inputSchema"]["properties"]
                blur = props["blur"]
                assert blur["type"] == "array" and blur["maxItems"] == 8
                item = blur["items"]
                assert item["additionalProperties"] is False and item["required"] == ["x", "y", "w", "h"]
                assert all(item["properties"][k]["exclusiveMinimum"] == 0 for k in ("w", "h"))
                region = dict(x=0, y=0, w=.25, h=1)
                args = dict(out=keep.name)
                if t["name"] == "start_recording":
                    args["demo"] = True
                for bad in (None, {}, [False], [region]*9, [dict(region, x=True)], [dict(region, y=-.1)],
                            [dict(region, x=.8)], [dict(region, w="0.5")], [dict(region, h=0)],
                            [dict(region, z=2)], [region, dict(x=0, y=0, w=.1)]):
                    error = c.call(t["name"], dict(args, blur=bad), fail=True)["error"]
                    assert "blur" in error.lower(), (bad, error)
                for valid in ([], [region], [region]*8):
                    assert "already exists" in c.call(t["name"], dict(args, blur=valid), fail=True)["error"]
                audio = props["audio"]
                assert audio["enum"] == ["none", "system", "mic", "both"] and audio["default"] == "none"
                for bad in (None, 1, True, "bad", [], {}):
                    args = {"audio": bad}
                    if t["name"] == "start_recording":
                        args["demo"] = True
                    assert "Audio" in c.call(t["name"], args, fail=True)["error"]
            else:
                assert "blur" not in t["inputSchema"]["properties"]
        assert c.call("list_windows")["windows"] == []
        assert c.call("stop_recording", fail=True)["error"]
        c.call("click_cue", dict(x=0.1, y=0.2), fail=True)
        for args in [{}, [], None, 25, {"window_id": False}, {"window_id": 1.5}, {"demo": "yes"},
                     {"demo": True, "window_id": 3}, {"demo": False}, {"demo": True, "duration": True},
                     {"demo": True, "duration": 900}, {"demo": True, "fps": 61}, {"demo": True, "fps": 59.9},
                     {"demo": True, "theme": None}, {"demo": True, "out": "a/../x.mp4"},
                     {"demo": True, "out": "/tmp/x.mp4"}, {"demo": True, "out": "existing.mp4"},
                     {"display": True}, {"demo": True, "script": "no"}]:
            c.call("start_recording", args, fail=True)
        c.call("record_demo", {"out": "../escape.mp4"}, fail=True)
        assert c.rpc("no/such/method")["error"]["code"] == -32601
        assert c.rpc("tools/call", {"name": "unknown"})["error"]["code"] == -32602
        assert c.rpc("tools/call", {})["error"]["code"] == -32602
        for line, code in [(b"{", -32700), (b'{"method":"ping"}', -32600), (b"{ }garbage", -32700),
                           (b'{"jsonrpc":"2.0","id":true,"method":"ping"}', -32600),
                           (b"a"*65537, -32700), (b"\xff\xff", -32700)]:
            c.p.stdin.write(line+b"\n")
            assert c.read()["error"]["code"] == code
        c.p.stdin.write(b'\n\n{"jsonrpc":"2.0","id":12,"meth')
        c.p.stdin.write(b'od":"ping"}\r\n')
        assert c.read()["id"] == 12
        assert c.rpc("ping")["result"] == {}
    assert list(root.iterdir()) == [keep] and keep.read_bytes() == b"untouched"
print("ok • CLI, all MCP tools, malformed input, scope, paths and fragmented transport")

# A client that never reads stdout cannot wedge the recorder. Use a file for
# stdin so the parent itself never blocks while feeding the test.
import subprocess as sp
import time
with tempfile.TemporaryFile() as requests:
    requests.write((json.dumps(dict(jsonrpc="2.0", method="ping", id="x"*45000)).encode()+b"\n")*12)
    requests.seek(0)
    stuck = sp.Popen([BIN, "mcp"], stdin=requests, stdout=sp.PIPE)
    try:
        assert stuck.wait(timeout=5) == 1
    finally:
        if stuck.poll() is None:
            stuck.terminate()
            stuck.wait(timeout=3)
        stuck.stdout.close()
print("ok • bounded stalled-reader cleanup")
