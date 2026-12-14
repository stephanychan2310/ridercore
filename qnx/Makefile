# Build all RiderCore QNX programs on Linux/macOS (load the QNX SDP environment first).
# On Windows use build_qnx.cmd. Output: qnx/<program>/build/<program>.

CC      = qcc -Vgcc_ntox86_64
CFLAGS  = -std=gnu11 -O2 -Wall -Wextra -I../common -I../core -Icommon
CORE    = ../core/ring.c
HDRS    = common/ipc.h common/health.h common/rcutil.h ../common/rider_proto.h ../core/ring.h

PROGS   = udp_probe/build/udp_probe sensord/build/sensord ringdump/build/ringdump \
          crashd/build/crashd rcctl/build/rcctl recorder/build/recorder supervisor/build/supervisor \
          clusterd/build/clusterd navmedia/build/navmedia
CRYPTO  = ../core/hashchain.c ../core/hmac.c ../core/sha256.c

all: $(PROGS)

udp_probe/build/udp_probe: udp_probe/udp_probe.c $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< -lsocket -lm

sensord/build/sensord: sensord/sensord.c $(CORE) $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< $(CORE) -lsocket -lm

ringdump/build/ringdump: ringdump/ringdump.c $(CORE) $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< $(CORE) -lm

crashd/build/crashd: crashd/crashd.c ../core/detector.c ../core/ecall.c ../core/detector.h ../core/ecall.h $(CORE) $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< ../core/detector.c ../core/ecall.c $(CORE) -lm

rcctl/build/rcctl: rcctl/rcctl.c $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $<

recorder/build/recorder: recorder/recorder.c $(CRYPTO) ../core/hashchain.h ../core/hmac.h ../core/sha256.h $(CORE) $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< $(CRYPTO) $(CORE)

supervisor/build/supervisor: supervisor/supervisor.c $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $<

clusterd/build/clusterd: clusterd/clusterd.c clusterd/webcheck.c clusterd/webcheck.h $(CORE) $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< clusterd/webcheck.c $(CORE) -lsocket

navmedia/build/navmedia: navmedia/navmedia.c $(HDRS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -rf */build

.PHONY: all clean
