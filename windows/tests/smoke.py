"""Record a throwaway checkerboard window and check the decoded MP4. Needs Tk and FFmpeg."""
import argparse
import ctypes
import json
import multiprocessing as mp
import os
from fractions import Fraction
from pathlib import Path
import statistics
import subprocess
import tempfile
import uuid


def fixture(ready, stop):
    import tkinter as tk

    root = tk.Tk()
    root.title("clot test " + uuid.uuid4().hex)
    canvas = tk.Canvas(root, width=800, height=480, highlightthickness=0, bg="white")
    canvas.pack()
    for y in range(0, 480, 16):
        for x in range(y % 32, 800, 32):
            canvas.create_rectangle(x, y, x + 16, y + 16, fill="black", outline="")

    def poll():
        if stop.is_set():
            root.destroy()
        else:
            root.after(50, poll)

    root.update()
    # GA_ROOT resolves Tk's client window to its top-level HWND.
    hwnd = ctypes.c_uint32(ctypes.windll.user32.GetAncestor(root.winfo_id(), 2)).value
    root.after(180, ready.send, hwnd)
    poll()
    root.mainloop()


def run(*args, fail=False):
    p = subprocess.run(args, capture_output=True, timeout=40)
    assert bool(p.returncode) == fail, (args, p.returncode, p.stdout[:500], p.stderr[:500])
    return p.stdout


def verify(path):
    streams = json.loads(run("ffprobe", "-v", "error", "-count_frames", "-show_streams",
                             "-of", "json", path))["streams"]
    assert len(streams) == 1, streams
    video = streams[0]
    assert video["codec_name"] == "h264" and int(video["nb_read_frames"]) == 24, video
    assert Fraction(video["avg_frame_rate"]) == 24, video
    assert (video["width"], video["height"]) == (1920, 1080), video

    # The checkerboard covers both sides. Only the left half should lose contrast.
    # Decode a central strip of every frame to catch transient leaks as well.
    strip = run("ffmpeg", "-v", "error", "-i", path, "-vf", "crop=960:64:480:508",
                "-pix_fmt", "gray", "-f", "rawvideo", "-")
    assert len(strip) == 24 * 960 * 64
    soft, sharp = [], []
    for offset in range(0, len(strip), 960 * 64):
        rows = range(offset, offset + 960 * 64, 960)
        left = b"".join(strip[r:r + 240] for r in rows)
        right = b"".join(strip[r + 720:r + 960] for r in rows)
        soft.append(statistics.pstdev(left))
        sharp.append(statistics.pstdev(right))
        assert 95 < statistics.mean(left) < 160, "blurred area is not gray"
    assert max(soft) < 25 and min(sharp) > 75, (soft, sharp)
    print(f"24 frames, 1080p24 H.264, blurred contrast <= {max(soft):.2f}, "
          f"unmasked contrast >= {min(sharp):.2f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path(__file__).resolve().parents[2] / "dist/clot.exe")
    args = parser.parse_args()
    reader, writer = mp.Pipe(duplex=False)
    stop = mp.Event()
    proc = mp.Process(target=fixture, args=(writer, stop))
    proc.start()
    try:
        assert reader.poll(10), "test window did not open"
        hwnd = reader.recv()
        assert hwnd and proc.is_alive()
        with tempfile.TemporaryDirectory(prefix="clot test ") as folder:
            path = Path(folder) / "окно 1.mp4"
            cmd = (args.bin.resolve(), "record", "--window", str(hwnd), "--duration", "1",
                   "--fps", "024", "--no-pointer", "--blur", "0, 0 , 0.5, 1 ", "--out", path, "--json")
            take = json.loads(run(*cmd))
            assert take["frames"] == 24 and take["pointer_frames"] == take["clicks"] == 0, take
            assert take["window_id"] == hwnd and os.path.samefile(take["path"], path), take
            original = path.read_bytes()
            assert len(original) == take["bytes"] > 0, take
            verify(path)
            run(*cmd, fail=True)
            assert path.read_bytes() == original, "the existing MP4 was changed"
            print("Verified selected HWND, JSON, disabled pointer and no overwrite.")
    finally:
        stop.set()
        proc.join(3)
        if proc.is_alive():
            proc.terminate()
            proc.join()


if __name__ == "__main__":
    main()
