# Build udp_probe for QNX 8.0 x86_64 (load the QNX SDP environment first).
# -lsocket: sockets, -lm: sqrtf. Output goes to build/ (git-ignored).

CC      = qcc -Vgcc_ntox86_64
CFLAGS  = -std=gnu11 -O2 -Wall -Wextra -I../../common
LIBS    = -lsocket -lm

build/udp_probe: udp_probe.c ../../common/rider_proto.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ udp_probe.c $(LIBS)

clean:
	rm -rf build
