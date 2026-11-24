# Convenience wrapper around CMake. Parallelism always follows nproc.
JOBS ?= $(shell nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
PSPDEV ?= $(HOME)/pspdev
TOOLCHAIN := $(PSPDEV)/psp/share/pspdev.cmake

.PHONY: all standalone psplink run clean

all: standalone psplink

standalone:
	cmake -S . -B build-standalone -DCMAKE_TOOLCHAIN_FILE=$(TOOLCHAIN)
	cmake --build build-standalone --parallel $(JOBS)

psplink:
	cmake -S . -B build-psplink -DCMAKE_TOOLCHAIN_FILE=$(TOOLCHAIN) -DBUILD_PSPLINK=ON
	cmake --build build-psplink --parallel $(JOBS)

# Build both variants, then load the PRX through PSPLink.
run:
	./tools/psplink/run.sh

clean:
	rm -rf build-standalone build-psplink dist
