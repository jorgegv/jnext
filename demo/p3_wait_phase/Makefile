# p3_wait_phase (GH #636): measures where the +3 CPU wait is applied. Needs z88dk on PATH
# (zcc) + ZCCCFG set. `make nex` builds the NEX and the MAP, `make install` copies them to
# test/00regression/nex/ (the regression rows run those fixtures).
ZCC      ?= zcc
ZCCFLAGS  = +zxn -vn -startup=31 -clib=sdcc_ix -SO3 -subtype=nex -create-app -m
NEXDIR    = ../../test/00regression/nex
# jnext's measured e* values and the per-row delay bases (see README.md, "Recalibrating").
# JN_VALUES is [(timing*2 + pad)*4 + row]; timing 0 = 128K, 1 = +3; row R W F I.
JN_VALUES   = 14,14,14,13,14,14,14,13,13,13,13,18,13,13,13,18
DROW_VALUES = 129,129,98,113
DEFS      = -DJN_VALUES="$(JN_VALUES)" -DDROW_VALUES="$(DROW_VALUES)"

.PHONY: all nex tap install clean calib

all: nex

nex: p3_wait_phase.nex

tap:

p3_wait_phase.nex: p3_wait_phase.c p3_wait_phase_asm.asm
	$(ZCC) $(ZCCFLAGS) $(DEFS) $(CALIBDEF) p3_wait_phase.c p3_wait_phase_asm.asm -o p3_wait_phase

# the calibration build: sweeps e = 0..255 once per row (delay = DROW + e)
calib:
	$(MAKE) -B nex CALIBDEF=-DCALIB DROW_VALUES=13,13,13,13

install: nex
	cp p3_wait_phase.nex p3_wait_phase.map $(NEXDIR)/

clean:
	rm -f *.nex *.bin *.map *.lis *.sym *.o p3_wait_phase
