# Build idaclinuxffb.dll with the MinGW-w64 cross compiler.
#
#   make
#
# On Fedora:
#   sudo dnf install mingw64-gcc

CC      = x86_64-w64-mingw32-gcc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
CPPFLAGS = -D_WIN32_WINNT=0x0601 -DWIN32_LEAN_AND_MEAN
LDFLAGS  = -shared -static-libgcc -Wl,--enable-stdcall-fixup
LDLIBS   = -lws2_32

SRC = src/idaclinuxffb.c src/bridge.c src/log.c
HDR = src/bridge.h src/log.h

all: idaclinuxffb.dll

idaclinuxffb.dll: $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)

clean:
	rm -f idaclinuxffb.dll

.PHONY: all clean
