; border_raster (GH #642): the schedule. See border_raster.c.
    SECTION code_user
    PUBLIC _border_loop

; one turn: 60 OUT (C),r, six colours in rotation (12 T-states each)
    MACRO SIX
    out (c),a
    out (c),b
    out (c),d
    out (c),e
    out (c),h
    out (c),l
    ENDM

_border_loop:
    ld c,0xfe
    ld a,1
    ld b,2
    ld d,3
    ld e,4
    ld h,5
    ld l,6
frame:
    halt                    ; the frame interrupt (IM2, EI; RETI)
IF NEXT28
    ld iyh,7
outer:
ENDIF
IF NEXT28
    ld ixh,90               ; 7 x 90 turns: ~96% of a frame at 28 MHz, so the loop always ends before the next interrupt
ELSE
    ld ixh,94
ENDIF
turn:
    SIX
    SIX
    SIX
    SIX
    SIX
    SIX
    SIX
    SIX
    SIX
    SIX
    dec ixh                 ; 8 T-states
    jp nz,turn              ; 10
IF NEXT28
    dec iyh
    jp nz,outer
ENDIF
    jp frame
