"""Package the Windows build and run the protocol suite against the extracted executable."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"


def main():
    target = DIST / "clot-windows-x64.zip"
    with tempfile.TemporaryDirectory(dir=DIST) as folder:
        stage = Path(folder)
        archive = stage / target.name
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
            for path in (DIST / "clot.exe", ROOT / "LICENSE", ROOT / "windows/README.md"):
                z.write(path, path.name)
        with zipfile.ZipFile(archive) as z:
            z.extractall(stage)
        binary = stage / "clot.exe"
        version = subprocess.check_output([binary, "--version"], text=True).strip()
        print(version, flush=True)
        subprocess.run([sys.executable, "-B", ROOT / "windows/tests/mcp.py",
                        "--protocol", "--bin", binary], cwd=stage, check=True)
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        archive.replace(target)
        line = f"{digest}  {target.name}\n"
        target.with_suffix(".zip.sha256").write_bytes(line.encode("ascii"))
        print(line, end="")


if __name__ == "__main__":
    main()
