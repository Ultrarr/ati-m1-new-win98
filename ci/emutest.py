#!/usr/bin/env python3
"""Runs the driver on win98rw in 86Box: Pentium MMX 200, Rage Pro PCI, 8 MB;
the video overlay on a Rage XL, which has that of the Mobility.

  emutest.py --box DIR --image win98rw.img --runner RUNNER.EXE --out DIR
             [--driver driver/build --bench bench] [--only d3dtest d3bench] [--jobs N]
  emutest.py --list

With --driver, one machine for each selected card installs it from its INF, then each test runs on
its own copy of that disk, as many at a time as there are processors. Without it only the boot to
the desktop is checked. Needs mtools and Pillow. Exit code 1: a test failed; the logs and
a picture of each failed machine's screen stay in --out.
"""
import argparse
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path, PureWindowsPath

PART = "@@32256"            # the disk's only partition starts at sector 63
F1 = 59                     # scan code
DRIVER_FILES = ("atim1.drv", "atim1.vxd", "atim1dd.dll", "atim1gl.dll", "atim1.inf")
# D3BENCH's pictures, the same as ATI's driver draws (docs/BENCH.md)
PICTURES = {"tri ": "14f9fb10", "tri_tex_z": "dd039fb0", "small_draws": "dd039fb0",
            "texture_switch": "d31d7ee4", "state_switch": "77b2213b", "mesh": "efc2cab3", "texture_upload": "adea73ef"}

PRO, XL = "mach64_ragepro_pci", "mach64_ragexl_pci"
# What OVTEST shows: colours (red 1, green 2, blue 4) in the middle of the
# quarters of the middle, then of those of the upper left and lower right part
RGBW, YBRG, KEY, GREEN, NO = (1, 2, 4, 7), (3, 4, 1, 2), (5,) * 4, (2,) * 4, (0,) * 4
SHOWN = {"key": (RGBW, NO, NO), "flip": (YBRG, NO, NO), "corner": (KEY, YBRG, NO), "moved": (KEY, NO, YBRG),
         "part": (GREEN, NO, NO), "hidden": (KEY, NO, NO), "UYVY": (RGBW, NO, NO), "YV12": (RGBW, NO, NO),
         "IYUV": (RGBW, NO, NO), "released": (KEY, NO, NO)}

ON_XL = ("overlay16", "overlay32")

CONFIG = """[General]
vid_renderer = sdl_software
confirm_exit = 0
confirm_reset = 0
confirm_save = 0

[Machine]
machine = 56a5
cpu_family = pentium_p55c
cpu_speed = 200000000
cpu_multi = 3
mem_size = 65536
cpu_use_dynarec = 1
fpu_type = internal
time_sync = local

[Video]
gfxcard = {card}

[ATI 3D Rage Pro PCI]
memory = 8

[Input devices]
keyboard_type = keyboard_ps2
mouse_type = ps2

[Sound]
sndcard = none

[Storage controllers]
hdc_01 = internal

[Hard disks]
hdd_01_parameters = 63, 16, {cyl}, 0, ide
hdd_01_fn = {disk}
hdd_01_ide_channel = 0:0

[Floppy and CD-ROM drives]
fdd_01_type = 35_2hd
fdd_02_type = none
"""

# SAY.COM: its command line and a line feed go to port E9h
SAY = bytes.fromhex("be8200 ac 3c0d 7404 e6e9 ebf7 b00a e6e9 c3")

AUTOEXEC = ["@ECHO OFF", "PATH C:\\WINDOWS;C:\\TESTS;C:\\", r"SET WINDIR=C:\WINDOWS",
            "SET W98RW_PCSPK=0", "SET W98RW_TRACE=1", "SET W98RW_DDHAL=1"]


def mtool(*args, data=None):
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    return subprocess.run(args, input=data, env=env, check=True, stdout=subprocess.PIPE).stdout


class Machine:
    def __init__(self, a, name, disk, card=PRO):
        self.dir = a.out.resolve() / name
        marker = self.dir / ".atim1-emutest"
        if self.dir.exists():
            # Never follow a scenario symlink or clear an unrelated directory.
            if self.dir.is_symlink() or not marker.is_file() or self.dir in disk.resolve().parents:
                raise FileExistsError(f"Choose another --out directory: {self.dir}")
            shutil.rmtree(self.dir)
        self.dir.mkdir(parents=True)
        marker.touch()
        self.name, self.box = name, a.box.resolve()
        self.disk = self.dir / "disk.img"
        subprocess.run(["cp", "--sparse=always", disk, self.disk], check=True)
        cyl = self.disk.stat().st_size // (63 * 16 * 512)
        (self.dir / "86box.cfg").write_text(CONFIG.format(cyl=cyl, disk=self.disk, card=card))
        self.log = self.dir / "e9.log"
        self.proc = None

    def put(self, data, path):
        if isinstance(data, (list, tuple)):
            data = "".join(s + "\r\n" for s in data).encode("ascii")
        elif isinstance(data, Path):
            data = data.read_bytes()
        mtool("mcopy", "-o", "-i", f"{self.disk}{PART}", "-", f"::{path}", data=data)

    def get(self, path):
        return mtool("mtype", "-i", f"{self.disk}{PART}", f"::{path}")

    def text(self):
        return self.log.read_bytes().decode("latin-1") if self.log.exists() else ""

    def ask(self, request):
        """one request to the emulator's control socket"""
        try:
            with socket.socket(socket.AF_UNIX) as s:
                s.settimeout(10)
                s.connect(str(self.dir / "a.sock"))
                f = s.makefile("rw")
                f.write(request + "\n")
                f.flush()
                return f.readline()
        except OSError as e:
            return json.dumps({"error": str(e)})

    def run(self, end, timeout):
        """boots the machine until its log has the text END; False: it did not"""
        env = dict(os.environ, DEBUGCON=str(self.log), SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
        with open(self.dir / "86box.out", "wb") as out:
            self.proc = subprocess.Popen(
                [self.box / "86Box", "-R", self.box / "roms", "-P", self.dir, "-N",
                 "--automation", f"unix:{self.dir}/a.sock"],
                env=env, stdout=out, stderr=out, stdin=subprocess.DEVNULL, start_new_session=True)
        t0, key, ok, looks = time.time(), 0.0, False, 0
        try:
            while time.time() - t0 < timeout and self.proc.poll() is None:
                time.sleep(0.5)
                log = self.text()
                shown = [s.split()[-1] for s in log.splitlines() if s.startswith("OVTEST: look ")]
                if len(shown) > looks:      # it stays for 3 seconds
                    looks = len(shown)
                    time.sleep(1)
                    self.ask(f"screenshot {self.dir}/{shown[-1]}.png")
                if "PANIC" in log:
                    break
                if end in log:
                    ok = True
                    break
                # a new machine's BIOS stops: "press F1 to continue"
                if not log and time.time() - key > 5:
                    key = time.time()
                    self.ask(f"key down {F1}")
                    self.ask(f"key up {F1}")
            if ok:
                time.sleep(2)       # the last writes reach the disk
            else:
                print(f"{self.name}: no '{end}' after {time.time() - t0:.0f} s, "
                      f"emulator exit code {self.proc.poll()}")
                self.ask(f"screenshot {self.dir}/screen.png")
        finally:
            if self.proc.poll() is None:
                os.killpg(self.proc.pid, signal.SIGKILL)
            self.proc.wait()
        self.seconds = time.time() - t0
        return ok


def install(a, card=PRO):
    """a disk with the driver installed by win98rw's own DRVINST"""
    m = Machine(a, "install" if card == PRO else "install-xl", a.image, card)
    m.put(SAY, "/SAY.COM")
    m.put(a.runner, "/RUNNER.EXE")
    if a.driver:
        mtool("mmd", "-i", f"{m.disk}{PART}", "::/DRV")
        for f in DRIVER_FILES:
            m.put(a.driver / f, f"/DRV/{f.upper()}")
        m.put(AUTOEXEC + [r"C:\WINDOWS\W32RUN C:\WINDOWS\DRVINST.EXE /F /A C:\DRV > C:\INST.TXT",
                          r"C:\SAY INSTALL DONE"], "/AUTOEXEC.BAT")
        ok = m.run("INSTALL DONE", 120)
        text = m.get("/INST.TXT").decode("latin-1") if ok else ""
        print(text)
        have = mtool("mdir", "-b", "-i", f"{m.disk}{PART}", "::/WINDOWS/SYSTEM").decode("latin-1").upper()
        missing = [f for f in DRIVER_FILES[:4] if f"/{f.upper()}" not in have]
        if not ok or missing:
            sys.exit(f"FAIL install: not in C:\\WINDOWS\\SYSTEM: {missing}")
        print(f"PASS install, {m.seconds:.0f} s")
    m.put(AUTOEXEC + [r"C:\WINDOWS\W32RUN C:\WINDOWS\SHELL.EXE", r"C:\SAY SHELL ENDED"], "/AUTOEXEC.BAT")
    # [Startup] is the last section of SHELL.INI
    m.put(m.get("/WINDOWS/SHELL.INI") + b"\r\nRunner=C:\\RUNNER.EXE\r\n", "/WINDOWS/SHELL.INI")
    return m


def pictures(log):
    """each of the 3 DirectX versions drew each scene as it should"""
    ok = True
    for dx in "678":
        for scene, crc in PICTURES.items():
            line = [s for s in log.splitlines() if s.startswith(f"D3BENCH: dx{dx} {scene}")]
            if len(line) != 1 or not line[0].endswith("crc " + crc):
                print(f"d3bench: dx{dx} {scene.strip()}: not the picture {crc}: {line}")
                ok = False
    return ok


def overlays(m):
    """the screenshots have the overlay's picture where it should be"""
    from PIL import Image
    ok = True
    for name, want in SHOWN.items():
        file = m.dir / f"{name}.png"
        if not file.exists():
            print(f"{m.name}: no screenshot of {name}")
            ok = False
            continue
        im = Image.open(file).convert("RGB")
        w, h = im.size
        got = []
        for x0, y0, size in ((w // 4, h // 4, 2), (0, 0, 4), (w * 3 // 4, h * 3 // 4, 4)):
            pixels = [im.getpixel((x0 + w * i // (size * 4), y0 + h * j // (size * 4))) for j in (1, 3) for i in (1, 3)]
            got.append(tuple((r > 127) + 2 * (g > 127) + 4 * (b > 127) for r, g, b in pixels))
        if tuple(got) != want:
            print(f"{m.name}: {name} shows {got}, should be {want}")
            ok = False
    return ok


def bench_files(lines):
    """Root commands come from bench/. HALTEST is already on the image."""
    programs = (PureWindowsPath(line.split()[0]) for line in lines)
    return sorted({exe.name for exe in programs if exe.parent == PureWindowsPath("C:\\")})


def test(a, base, name, lines, want, timeout):
    card = card_for(name)
    base = base[card]
    m = Machine(a, name, base.disk, card)
    if (base.dir / "nvr").is_dir():
        shutil.copytree(base.dir / "nvr", m.dir / "nvr")
    if a.bench:
        for f in bench_files(lines):
            m.put(a.bench / f, f"/{f}")
    m.put(lines, "/RUN.CMD")
    ok = m.run("RUN done", timeout)
    log = m.text()
    ran = [s for s in log.splitlines() if s.startswith("RUN exit")]
    ok = ok and ran == ["RUN exit 0"] * len(lines) and all(w in log for w in want) and "FAIL" not in log
    if name == "d3bench":
        ok = pictures(log) and ok
    if name.startswith("overlay"):
        ok = overlays(m) and ok
    return name, ok, m


TESTS = [
    ("ddtest16", [r"C:\DDTEST.EXE /B 16 /N 8000"], ["DDTEST: PASS, 16 bpp"], 240),
    ("ddtest8", [r"C:\DDTEST.EXE /B 8 /N 3000"], ["DDTEST: PASS, 8 bpp"], 240),
    ("ddtest32", [r"C:\DDTEST.EXE /B 32 /N 3000"], ["DDTEST: PASS, 32 bpp"], 240),
    ("gditest8", [r"C:\GDITEST.EXE /B 8 /N 3000 /T 0"], ["8 bpp", "GDITEST: PASS"], 240),
    ("gditest16", [r"C:\GDITEST.EXE /B 16 /N 3000 /T 30"], ["16 bpp", "GDITEST: PASS"], 240),
    ("gdibitmap8", [r"C:\GDITEST.EXE /B 8 /M /N 3000 /T 0"], ["the bitmap was in video memory", "GDITEST: PASS"], 240),
    ("gdibitmap16", [r"C:\GDITEST.EXE /B 16 /M /N 3000 /T 0"], ["the bitmap was in video memory", "GDITEST: PASS"], 240),
    ("gditest32", [r"C:\GDITEST.EXE /B 32 /N 2000 /T 0"], ["32 bpp", "GDITEST: PASS"], 240),
    ("d3dtest", [r"C:\D3DTEST.EXE"], ["D3DTEST: PASS"], 420),
    ("d3dold", [r"C:\D3DOLD.EXE"], ["D3DOLD: PASS"], 240),
    ("d3bench", [r"C:\D3BENCH.EXE /E /F 10"], ["D3BENCH: done, 0 failed"], 420),
    ("gltest16", [r"C:\GLTEST.EXE /B 16"], ["ATIM1GL", "16 bpp", "GLTEST: PASS"], 240),
    ("gltest32", [r"C:\GLTEST.EXE /B 32"], ["ATIM1GL", "32 bpp", "GLTEST: PASS"], 240),
    ("overlay16", [r"C:\OVTEST.EXE /B 16 /S 3000"], ["OVTEST: PASS"], 240),
    ("overlay32", [r"C:\OVTEST.EXE /B 32 /S 3000"], ["OVTEST: PASS"], 240),
    ("dosvga", [r"C:\DOSVGA.COM", r"C:\DOSVGA.COM /F", r"C:\DOSVGA.COM", r"C:\DDTEST.EXE /B 16 /N 500"],
     ["DOSVGA: PASS", "DDTEST: PASS"], 180),
    ("haltest", [r"C:\TESTS\HALTEST.EXE /T"], ["checks: PASS"], 420),
]


def card_for(name):
    return XL if name in ON_XL else PRO


def main(argv=None):
    p = argparse.ArgumentParser(description="Test ATIM1 in 86Box on win98rw.")
    p.add_argument("--list", action="store_true", help="list driver scenarios and exit")
    p.add_argument("--only", nargs="+", choices=[t[0] for t in TESTS], help="run selected driver scenarios")
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="maximum concurrent test machines")
    for o in ("box", "image", "runner", "out", "driver", "bench"):
        p.add_argument("--" + o, type=Path)
    a = p.parse_args(argv)
    if a.list:
        for name, lines, _, _ in TESTS:
            print(f"{name:14} {card_for(name):20} {' / '.join(lines)}")
        return 0
    for o in ("box", "image", "runner", "out"):
        if not getattr(a, o):
            p.error(f"--{o} is required")
    if a.jobs < 1:
        p.error("--jobs must be positive")
    if a.only and not a.driver:
        p.error("--only requires --driver")

    tests = TESTS if a.driver else [("desktop", [], ["RUN start"], 120)]
    if a.only:
        tests = [t for t in tests if t[0] in a.only]
    cards = dict.fromkeys(card_for(t[0]) for t in tests)
    base = {card: install(a, card) for card in cards}
    failed = 0
    with ThreadPoolExecutor(min(len(tests), a.jobs)) as pool:
        for name, ok, m in pool.map(lambda t: test(a, base, *t), tests):
            print(f"\n{'PASS' if ok else 'FAIL'} {name}, {m.seconds:.0f} s")
            log = m.text().splitlines()
            show = [s for s in log if s.startswith(("RUN", "DOSVGA", "DDTEST", "GDITEST", "HALTEST", "D3DTEST: PASS", "D3DOLD: PASS", "D3BENCH", "OVTEST", "GLTEST")) or "FAIL" in s or "PANIC" in s]
            print("\n".join("  " + s for s in (show[-40:] if ok or show else log[-60:])))
            failed += not ok
            m.disk.unlink()
    for m in base.values():
        m.disk.unlink()
    return failed > 0


if __name__ == "__main__":
    sys.exit(main())
