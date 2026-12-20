/*
 * border_raster (GH #642): changes the border colour every 12 T-states, all frame long, so the
 * border shows diagonal multicolour stripes that fall exactly where the ULA samples each write
 * (one colour per 8-pixel cell; per pixel on Pentagon timing). A write that was applied from the
 * start of its line instead would paint flat bands.
 *
 * Per frame: HALT for the interrupt (IM2, handler EI; RETI), then a fixed schedule of
 * OUT (C),r, six colours in rotation (A B D E H L = 1..6), 60 of them (720 T-states) per loop
 * turn. The colour period (72 T) does not divide the line (224 T on 48K), so the stripes slant.
 *
 * The picture is not steady: the frame length is not a multiple of the loop, so the stripes drift or
 * alternate from one frame to the next (the hardware shows the same blend); a screenshot is one phase.
 *
 * TAP (48K, 128K, +3, Pentagon): 94 turns a frame. NEX (-DNEXT28): the CPU at 28 MHz, 7 x 90
 * (an OUT takes 14 clocks there, so 7 x 94 turns would overrun the frame and every other frame would idle).
 *
 *   zcc +zxn -vn -startup=31 -clib=sdcc_ix -SO3 -subtype=tap|nex -create-app
 */

#pragma output REGISTER_SP  = 0xfffd
#pragma output CRT_ORG_CODE = 0x9000

#include <string.h>
#include <intrinsic.h>
#ifdef NEXT28
#include <arch/zxn.h>
#endif

extern void border_loop(void) __z88dk_fastcall;

int main(void)
{
    /* IM2 table: 257 bytes of 0x81 at 0x8000, handler (EI; RETI) at 0x8181 */
    memset((void *)0x8000, 0x81, 257);
    *(unsigned char *)0x8181 = 0xFB;
    *(unsigned char *)0x8182 = 0xED;
    *(unsigned char *)0x8183 = 0x4D;
    intrinsic_di();
    __asm
        ld a,0x80
        ld i,a
        im 2
    __endasm;
#ifdef NEXT28
    ZXN_NEXTREG(0x07, 3);   /* 28 MHz */
#endif
    intrinsic_ei();
    border_loop();
    return 0;
}
