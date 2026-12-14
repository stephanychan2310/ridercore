# Build the four codelab programs for a QNX 8.0 x86_64 target (load the QNX SDP environment
# first). On Windows use build.cmd. Output: build/ (git-ignored).

CC     = qcc -Vgcc_ntox86_64
CFLAGS = -std=gnu11 -O2 -Wall -Wextra
PROGS  = build/step1_ipc build/step2_resmgr build/step3_watchdog build/step4_hog

all: $(PROGS)

build/%: %.c common.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -rf build

.PHONY: all clean
