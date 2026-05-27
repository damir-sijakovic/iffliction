# iffliction - unified Amiga IFF / icon library
#
# Builds:
#   libiffliction.a         static, no SDL
#   libiffliction-sdl.a     static, with SDL2 surface helpers
#   libiffliction.so        shared, no SDL
#   libiffliction-sdl.so    shared, with SDL2 surface helpers
#   example                 small demo program (links against the SDL build)

CC      ?= cc
AR      ?= ar
CFLAGS  ?= -O2 -Wall -Wextra -fPIC
PNG_CFLAGS  := $(shell pkg-config --cflags libpng)
PNG_LIBS    := $(shell pkg-config --libs   libpng)
SDL_CFLAGS  := $(shell pkg-config --cflags sdl2)
SDL_LIBS    := $(shell pkg-config --libs   sdl2)

BASE_CFLAGS := $(CFLAGS) $(PNG_CFLAGS)
SDL_DEF     := -DIFFLICTION_WITH_SDL

OBJ_BASE := iffliction.o
OBJ_SDL  := iffliction_sdl.o

.PHONY: all clean example
all: libiffliction.a libiffliction-sdl.a libiffliction.so libiffliction-sdl.so

iffliction.o: iffliction.c iffliction.h
	$(CC) $(BASE_CFLAGS) -c iffliction.c -o $@

iffliction_sdl.o: iffliction.c iffliction.h
	$(CC) $(BASE_CFLAGS) $(SDL_CFLAGS) $(SDL_DEF) -c iffliction.c -o $@

libiffliction.a: $(OBJ_BASE)
	$(AR) rcs $@ $^

libiffliction-sdl.a: $(OBJ_SDL)
	$(AR) rcs $@ $^

libiffliction.so: $(OBJ_BASE)
	$(CC) -shared -o $@ $^ $(PNG_LIBS)

libiffliction-sdl.so: $(OBJ_SDL)
	$(CC) -shared -o $@ $^ $(PNG_LIBS) $(SDL_LIBS)

example: example.c libiffliction-sdl.a
	$(CC) $(BASE_CFLAGS) $(SDL_CFLAGS) $(SDL_DEF) example.c \
		libiffliction-sdl.a $(PNG_LIBS) $(SDL_LIBS) -o $@

clean:
	rm -f *.o *.a *.so example
