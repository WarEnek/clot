"""Exercise no-argument picker and Stop on a unique test-owned window, without mouse input."""
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import subprocess
import tempfile
import time
import tkinter as tk
import uuid


user = ct.WinDLL("user32", use_last_error=True)
user.SendMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user.SendMessageW.restype = wt.LPARAM
user.GetDlgItem.argtypes = [wt.HWND, ct.c_int]
user.GetDlgItem.restype = wt.HWND
callback = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def find_dialog(process, root, control, previous=None, timeout=12):
    matches = []

    @callback
    def collect(hwnd, _):
        pid = wt.DWORD()
        user.GetWindowThreadProcessId(hwnd, ct.byref(pid))
        if pid.value == process.pid and hwnd != previous and user.IsWindowVisible(hwnd):
            if control:
                if user.GetDlgItem(hwnd, control):
                    matches.append(hwnd)
            else:
                title = ct.create_unicode_buffer(64)
                user.GetWindowTextW(hwnd, title, len(title))
                if title.value == "clot · MP4":
                    matches.append(hwnd)
        return True

    end = time.monotonic() + timeout
    while time.monotonic() < end and process.poll() is None:
        root.update()
        user.EnumWindows(collect, 0)
        if matches:
            return matches[0]
        time.sleep(.03)
    raise AssertionError("clot dialog not found")


def main():
    root = tk.Tk()
    title = "clot-picker-" + uuid.uuid4().hex
    root.title(title)
    root.geometry("620x340+30+40")
    tk.Label(root, text="clot   /   Windows", font=("Segoe UI", 26)).pack(expand=True)
    root.update()
    exe = Path(__file__).resolve().parents[2] / "dist/clot.exe"
    with tempfile.TemporaryDirectory(prefix="clot-picker-") as folder:
        process = subprocess.Popen([exe], cwd=folder, creationflags=subprocess.CREATE_NEW_CONSOLE)
        try:
            picker = find_dialog(process, root, 103)
            items = user.GetDlgItem(picker, 103)
            hit = None
            for i in range(user.SendMessageW(items, 0x18B, 0, 0)):  # LB_GETCOUNT
                text = ct.create_unicode_buffer(1024)
                user.SendMessageW(items, 0x189, i, ct.addressof(text))  # LB_GETTEXT
                if text.value.endswith(title):
                    assert hit is None
                    hit = i
            assert hit is not None, "Missing test window"
            hwnd = ct.c_uint32(user.GetAncestor(root.winfo_id(), 2)).value
            assert user.SendMessageW(items, 0x199, hit, 0) == hwnd  # LB_GETITEMDATA
            assert user.SendMessageW(items, 0x186, hit, 0) == hit  # LB_SETCURSEL
            user.SendMessageW(picker, 0x111, 103 | (1 << 16), items)  # LBN_SELCHANGE
            user.SendMessageW(user.GetDlgItem(picker, 1), 0xF5, 0, 0)  # BM_CLICK
            stop = find_dialog(process, root, 1, picker)
            assert stop != picker
            for _ in range(25):
                root.update()
                time.sleep(.03)
            user.SendMessageW(user.GetDlgItem(stop, 1), 0xF5, 0, 0)
            saved = find_dialog(process, root, None)
            assert saved != stop
            user.SendMessageW(saved, 0x10, 0, 0)  # WM_CLOSE
            assert process.wait(timeout=5) == 0
            path, = Path(folder).glob("clot-*.mp4")
            assert path.parent.samefile(folder) and path.stat().st_size > 0
            n = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0",
                                         "-show_entries", "stream=nb_frames", "-of", "csv=p=0", path])
            assert int(n) > 5
            print(f"Verified picker, Stop, default filename, save confirmation and {int(n)} frames.")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            root.destroy()


if __name__ == "__main__":
    main()
