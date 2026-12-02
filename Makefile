# Convenience wrapper around CMake. One build directory, one compile: both the
# EBOOT.PBP and the PSPLink PRX are linked from the same object files.
# Parallelism always follows nproc.
JOBS ?= $(shell nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
PSPDEV ?= $(HOME)/pspdev
TOOLCHAIN := $(PSPDEV)/psp/share/pspdev.cmake
BUILD := build

.PHONY: all configure standalone psplink dist run clean

all: dist

configure:
	cmake -S . -B $(BUILD) -DCMAKE_TOOLCHAIN_FILE=$(TOOLCHAIN)

# build/standalone/EBOOT.PBP
standalone: configure
	cmake --build $(BUILD) --target kdeconnect-psp --parallel $(JOBS)

# build/psplink/kdeconnect-psp.prx (reuses the objects from `standalone`)
psplink: configure
	cmake --build $(BUILD) --target kdeconnect-psp-prx --parallel $(JOBS)

# Build everything once and stage dist/psplink/ (release packaging is ./build.sh release).
dist: configure
	cmake --build $(BUILD) --parallel $(JOBS)
	./tools/stage-dist.sh $(BUILD)

# Build, stage, then load the PRX through PSPLink.
run:
	./tools/psplink/run.sh

clean:
	rm -rf $(BUILD) build-standalone build-psplink dist
