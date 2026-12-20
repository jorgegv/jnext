# border_raster (GH #642): needs z88dk (zcc) on PATH + ZCCCFG set. `make install` copies the TAP and
# the NEX to test/00regression/{tap,nex}/ (the regression rows run those fixtures).
ZCC      ?= zcc
ZCCFLAGS  = +zxn -vn -startup=31 -clib=sdcc_ix -SO3
TAPDIR    = ../../test/00regression/tap
NEXDIR    = ../../test/00regression/nex

.PHONY: all nex tap install clean

all: nex tap

nex: border_raster.nex

tap: border_raster.tap

border_raster.nex: border_raster.c border_raster_asm.asm
	$(ZCC) $(ZCCFLAGS) -DNEXT28 -Ca-DNEXT28 border_raster.c border_raster_asm.asm -o border_raster -subtype=nex -create-app -m

border_raster.tap: border_raster.c border_raster_asm.asm
	$(ZCC) $(ZCCFLAGS) border_raster.c border_raster_asm.asm -o border_raster_tap.bin -subtype=tap -create-app -m
	mv border_raster_tap.tap border_raster.tap

install: nex tap
	cp border_raster.tap $(TAPDIR)/
	cp border_raster.nex $(NEXDIR)/

clean:
	rm -f *.nex *.tap *.bin *.lis *.c.lis *.map *.sym *.o *.reloc border_raster
