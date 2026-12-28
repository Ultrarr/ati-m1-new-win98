"""Check the local driver build without installing or downloading anything."""
import os
import shutil
import sys
from pathlib import Path


def main():
    root = Path(__file__).resolve().parents[1]
    missing = []
    tools = ("make", "gcc", "sed", "i686-w64-mingw32-gcc", "i686-w64-mingw32-dlltool",
             "wcc", "wcc386", "wasm", "wlink", "wlib", "wrc")
    for tool in tools:
        path = shutil.which(tool)
        if not path:
            missing.append(tool)
        print(f"{tool:26} {path or 'MISSING'}")
    print(f"{'Python':26} {sys.executable}")
    wc = os.environ.get("WATCOM")
    print(f"{'WATCOM':26} {wc or 'not set'}")
    if not wc or not (Path(wc) / "h/win/windows.h").is_file():
        missing.append("WATCOM/h/win/windows.h")
    v = root / "reference/vmdisp9x"
    if not all((v / name).is_file() for name in ("ddk/dibeng.lbc", "fixlink/fixlink.c")):
        missing.append("vmdisp9x or fixlink")
        print("Run: git submodule update --init --recursive reference/vmdisp9x")
    if missing:
        print("Missing: " + ", ".join(missing) + ". See docs/CI.md.")
        return 1
    print("Driver build prerequisites found.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
