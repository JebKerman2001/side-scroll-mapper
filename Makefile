CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror=implicit-function-declaration -std=c11
GLIB_FLAGS := $(shell pkg-config --cflags --libs gio-2.0 glib-2.0)

.PHONY: all daemon gui clean

all: daemon gui

daemon: build/side-scroll-mapper

build/side-scroll-mapper: daemon/side-scroll-mapper.c
	mkdir -p build
	$(CC) $(CFLAGS) $< -o $@ $(GLIB_FLAGS)

gui: build/side-scroll-gui

build/side-scroll-gui: gui/CMakeLists.txt gui/main.cpp
	cmake -S gui -B build/gui -DCMAKE_BUILD_TYPE=Release
	cmake --build build/gui -j
	cp build/gui/side-scroll-gui build/side-scroll-gui

clean:
	rm -rf build
