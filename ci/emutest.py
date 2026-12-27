#!/usr/bin/env python3
"""Runs the driver on win98rw in 86Box: Pentium MMX 200, Rage Pro PCI, 8 MB.

  emutest.py --box DIR --image win98rw.img --runner RUNNER.EXE --out DIR
             [--driver driver/build --bench bench]

With --driver, one machine installs it from its INF, then each test runs on
its own copy of that disk, as many at a time as there are processors. Without it only the boot to
the desktop is checked. Needs mtools. Exit code 1: a test failed; the logs and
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
from pathlib import Path

PART = "@@32256"            # the disk's only partition starts at sector 63
F1 = 59                     # scan code
DRIVER_FILES = ("atim1.drv", "atim1.vxd", "atim1dd.dll", "atim1.inf")
BENCH_FILES = ("DDTEST.EXE", "D3DTEST.EXE", "D3DOLD.EXE", "D3BENCH.EXE", "GDITEST.EXE")
# D3BENCH's pictures, the same as ATI's driver draws (docs/BENCH.md)
PICTURES = {"tri ": "14f9fb10", "tri_tex_z": "dd039fb0", "small_draws": "dd039fb0",
            "texture_switch": "d31d7ee4", "texture_upload": "adea73ef"}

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
gfxcard = mach64_ragepro_pci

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
    def __init__(self, a, name, disk):
        self.dir = (a.out / name).resolve()
        shutil.rmtree(self.dir, ignore_errors=True)
        self.dir.mkdir(parents=True)
        self.name, self.box = name, a.box.resolve()
        self.disk = self.dir / "disk.img"
        subprocess.run(["cp", "--sparse=always", disk, self.disk], check=True)
        cyl = self.disk.stat().st_size // (63 * 16 * 512)
        (self.dir / "86box.cfg").write_text(CONFIG.format(cyl=cyl, disk=self.disk))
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
        t0, key, ok = time.time(), 0.0, False
        try:
            while time.time() - t0 < timeout and self.proc.poll() is None:
                time.sleep(0.5)
                log = self.text()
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


def install(a):
    """a disk with the driver installed by win98rw's own DRVINST"""
    m = Machine(a, "install", a.image)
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
        missing = [f for f in DRIVER_FILES[:3] if f"/{f.upper()}" not in have]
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


def test(a, base, name, lines, want, timeout):
    m = Machine(a, name, base.disk)
    if (base.dir / "nvr").is_dir():
        shutil.copytree(base.dir / "nvr", m.dir / "nvr")
    if a.bench:
        for f in BENCH_FILES:
            m.put(a.bench / f, f"/{f}")
    m.put(lines, "/RUN.CMD")
    ok = m.run("RUN done", timeout)
    log = m.text()
    ran = [s for s in log.splitlines() if s.startswith("RUN exit")]
    ok = ok and ran == ["RUN exit 0"] * len(lines) and all(w in log for w in want) and "FAIL" not in log
    if name == "d3bench":
        ok = pictures(log) and ok
    return name, ok, m


def main():
    p = argparse.ArgumentParser()
    for o in ("box", "image", "runner", "out"):
        p.add_argument("--" + o, type=Path, required=True)
    for o in ("driver", "bench"):
        p.add_argument("--" + o, type=Path)
    a = p.parse_args()

    base = install(a)
    if a.driver:
        tests = [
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
            ("haltest", [r"C:\TESTS\HALTEST.EXE /T"], ["checks: PASS"], 420),
        ]
    else:
        tests = [("desktop", [], ["RUN start"], 120)]
    failed = 0
    with ThreadPoolExecutor(min(len(tests), os.cpu_count() or 1)) as pool:
        for name, ok, m in pool.map(lambda t: test(a, base, *t), tests):
            print(f"\n{'PASS' if ok else 'FAIL'} {name}, {m.seconds:.0f} s")
            log = m.text().splitlines()
            show = [s for s in log if s.startswith(("RUN", "DDTEST", "GDITEST", "HALTEST", "D3DTEST: PASS", "D3DOLD: PASS", "D3BENCH")) or "FAIL" in s or "PANIC" in s]
            print("\n".join("  " + s for s in (show[-40:] if ok or show else log[-60:])))
            failed += not ok
            m.disk.unlink()
    base.disk.unlink()
    return failed > 0


if __name__ == "__main__":
    sys.exit(main())
