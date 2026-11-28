CC = clang
CXX = clang++
OPT ?= -O1
DXVK ?= android/app/jni/dxvk
DXVK_LIB ?= desktop/build/dxvk
GAME ?= -DGAME_FC2
# This Makefile builds the *desktop* harness (Linux/WSL2), never the Android
# app. On Termux the compiler still defines __ANDROID__ (bionic libc), which
# would drag in the JNI-only paths (SDL_AndroidGetExternalStoragePath, the
# Android SDL video driver, driver_android.cpp) that a native binary has no
# business taking. Undefining it here makes Termux behave like plain Linux;
# on a normal Linux host __ANDROID__ is already absent, so this is a no-op.
NO_ANDROID = -U__ANDROID__
CFLAGS = $(GAME) -std=gnu11 $(OPT) -g0 -fno-strict-aliasing -fwrapv -Iruntime -Igen -w $(NO_ANDROID)
RTFLAGS = $(GAME) -std=gnu11 -O2 -g -fno-strict-aliasing -fwrapv -Iruntime -Igen -Wall -Wno-unused-function $(NO_ANDROID) $(shell sdl2-config --cflags)
CXXFLAGS = $(GAME) -std=c++17 -O2 -g -fno-strict-aliasing -Iruntime -Igen -I$(DXVK)/include/native/directx \
	-I$(DXVK)/include/native/windows -DDXVK_NATIVE -Wno-everything $(NO_ANDROID)
GEN_SRC = $(wildcard gen/*.c)
GEN_OBJ = $(patsubst gen/%.c,build/gen/%.o,$(GEN_SRC))
RT_SRC = $(wildcard runtime/*.c)
RT_OBJ = $(patsubst runtime/%.c,build/rt/%.o,$(RT_SRC))
CXX_SRC = $(wildcard runtime/*.cpp)
CXX_OBJ = $(patsubst runtime/%.cpp,build/rt/%.o,$(CXX_SRC))

build/lb: $(GEN_OBJ) $(RT_OBJ) $(CXX_OBJ)
	$(CXX) -rdynamic -o $@ $^ -lm -lpthread -lz $(shell sdl2-config --libs) -L$(DXVK_LIB) -ldxvk_d3d9 -Wl,-rpath,$(DXVK_LIB)

build/gen/%.o: gen/%.c
	@mkdir -p build/gen
	$(CC) $(CFLAGS) -c $< -o $@

build/rt/%.o: runtime/%.c runtime/*.h
	@mkdir -p build/rt
	$(CC) $(RTFLAGS) -c $< -o $@

build/rt/%.o: runtime/%.cpp runtime/*.h
	@mkdir -p build/rt
	$(CXX) $(CXXFLAGS) -c $< -o $@

gen: $(GEN_OBJ)
.PHONY: gen
