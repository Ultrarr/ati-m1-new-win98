# Shared entry points for local builds and CI. Component flags live in their own Makefiles.
PYTHON ?= python3
BOX    ?= out/box
IMAGE  ?= out/win98rw.img
LOGS   ?= out/logs

# MinGW make treats the second word of TESTS as a goal in recursive makes.
ifeq ($(OS),Windows_NT)
ifneq ($(word 2,$(TESTS)),)
MAKEOVERRIDES :=
endif
endif

.PHONY: help doctor check driver bench runner package list test
help:
	@echo "make doctor    Check the driver build tools and submodules"
	@echo "make check     Host checks only, no Watcom or emulator"
	@echo "make driver    Build and validate the five files in driver/build"
	@echo "make bench     Build the test programs in bench"
	@echo "make package   Build and validate the driver, then pack out/atim1.zip"
	@echo "make list      List 86Box scenarios and guest commands"
	@echo "make test      Run 86Box on Linux, e.g. make test TESTS=d3dtest JOBS=1"

doctor:
	"$(PYTHON)" ci/doctor.py

check:
	$(MAKE) -C driver check-palettes
	"$(PYTHON)" -m unittest discover -s ci -p "test_*.py"

driver:
	$(MAKE) -C driver
	"$(PYTHON)" ci/checkdrv.py driver/build

bench:
	$(MAKE) -C bench

out:
	mkdir -p out

runner: out/RUNNER.EXE
out/RUNNER.EXE: ci/runner.c bench/start.c Makefile | out
	i686-w64-mingw32-gcc -O2 -march=pentium -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter \
	  -s -mwindows -nostartfiles -Wl,--subsystem,windows:4.0 -o $@ ci/runner.c bench/start.c

package: driver bench | out
	"$(PYTHON)" ci/package.py out/atim1.zip

list:
	@"$(PYTHON)" ci/emutest.py --list

test: driver bench runner
	"$(PYTHON)" -u ci/emutest.py --box "$(BOX)" --image "$(IMAGE)" --runner out/RUNNER.EXE \
	  --out "$(LOGS)" --driver driver/build --bench bench $(if $(TESTS),--only $(TESTS)) $(if $(JOBS),--jobs $(JOBS))
