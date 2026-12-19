/*
 * p3_wait_phase: measures where the +3 CPU wait is applied relative to the
 * raster (GH #636), on a real Next or in jnext. See README.md.
 *
 * Method (all timed code is generated into uncontended RAM, 0xC000/0xC200):
 *  - a contended access on +3 syncs the CPU to the hc grid (the stretch
 *    pattern is (1 - y) mod 8 at phase y), so one lock puts the CPU on the grid;
 *  - after the lock a delay of d+e T-states is followed by a read of NR 0x1F
 *    (the line counter); e* is the smallest e that reads line+1;
 *  - D = e*(+3) - e*(128K) mod 8 tells where the +3 wait is sampled:
 *    7 = T1 (jnext today), 0 = T2 (VHDL, old hc), 1 = T3 (VHDL, new hc).
 *
 * Build: make -C demo/p3_wait_phase nex install
 */

#pragma output REGISTER_SP  = 0xfffd
#pragma output CRT_ORG_CODE = 0x8000

#include <arch/zxn.h>
#include <intrinsic.h>
#include <string.h>

/* ---- exported state (read by test/scripts/p3_wait_phase.jds and by the owner) ---- */
unsigned int  magic;           /* 0xD5D5 once initialised */
unsigned char run;             /* completed RUNs */
unsigned char selftest_ok;     /* 1 = classify()/find_estar() answered all 10 cases right */
unsigned char tim_ok;          /* 1 = every NR 0x03 timing change read back */
unsigned char estar[16];       /* [(timing*2 + pad)*4 + row]: timing 0 128K, 1 +3; row R W F I */
unsigned char dres[6];         /* [pad*3 + X]: D = e*(+3) - e*(128K) mod 8, X = R W F; 255 = n/a */
unsigned char verdict;         /* 0 NONE 1 T1 2 T2 3 T3 4 FUSE-INT 5 MIXED 6 BAD SWEEP 7 INVALID TIMING 8 INVALID SELFTEST */
unsigned char io_p3_same;      /* 1 = +3 I/O row equals the +3 read row on both pads */
unsigned char stable;          /* 1 = every RUN's e* modulo 8 equals RUN 1's */
unsigned char anchor;          /* (e*(128K,R,pad0) - jnext's value) mod 8 */
unsigned char result;          /* the anchor read of the last trial */
extern void run_done_hook(void);

#define NR_ESTAR_NOISY 254
#define NR_ESTAR_NOSTEP 255

#ifdef CALIB
#define NE   256
#define REPS 1
#else
#define NE   32
#define REPS 2
#endif

/* jnext's own e* values (printed for comparison only; never used to classify). */
static const unsigned char jn[16] = {
    JN_VALUES
};
/* delay base per row: delay = drow + e T-states (>= 13). Chosen from jnext's e* so that all 16
   e* lie in 10..19 (see README.md, "Recalibrating"); the I row's IN A,(n) adds 11 T of its own. */
static const unsigned char drow[4] = { DROW_VALUES };

static unsigned char sw[REPS][NE];
static unsigned char estar1[16];
static unsigned char *g;
static unsigned char cur_pad;

#define TB ((unsigned char *)0xC000u)
#define EB ((unsigned char *)0xC200u)
#define HLTGT ((unsigned char *)0x7F00u)

/* ---- code generation ---- */
static void e1(unsigned char b) { *g++ = b; }
static void e2(unsigned char a, unsigned char b) { *g++ = a; *g++ = b; }
static void e3(unsigned char a, unsigned char b, unsigned char c) { *g++ = a; *g++ = b; *g++ = c; }

static void emit_select(void)         /* select NR 0x1F, BC = 0x253B */
{
    e3(0x01, 0x3B, 0x24); e2(0x3E, 0x1F); e2(0xED, 0x79); e3(0x01, 0x3B, 0x25);
}
static void emit_poll(unsigned char line)   /* IN A,(C); CP line; JR NZ,-6 */
{
    e2(0xED, 0x78); e2(0xFE, line); e2(0x20, 0xFA);
}
static void emit_delay(unsigned int n)      /* exactly n T-states, n >= 13 */
{
    unsigned int k;
    switch (n & 3) {
    case 1: e2(0x16, 0); e1(0x13); k = (n - 13) >> 2; break;   /* LD D,0 (7) + INC DE (6) */
    case 2: e1(0x13); k = (n - 6) >> 2; break;                 /* INC DE (6) */
    case 3: e2(0x16, 0); k = (n - 7) >> 2; break;              /* LD D,0 (7) */
    default: k = n >> 2; break;
    }
    while (k--) e1(0x00);
}

static void gen_trial(unsigned char row, unsigned char e)
{
    unsigned int a = (unsigned int)&result;
    g = TB;
    emit_select();
    emit_poll(99);
    e3(0x21, 0x00, 0x7F);                  /* LD HL,0x7F00 (contended bank 5) */
    e2(0x3E, 0x40);                        /* LD A,0x40 (port 0x40FE) */
    switch (row) {
    case 0: e1(0x5E); e1(0x5E); break;                       /* LD E,(HL) x2 */
    case 1: e1(0x73); e1(0x73); break;                       /* LD (HL),E x2 */
    case 2: e3(0xCD, 0x00, 0x7F); break;                     /* CALL 0x7F00: NOP NOP RET */
    default: e1(0x5E); e1(0x5E); e2(0xDB, 0xFE); break;      /* LD E,(HL) x2; IN A,(0xFE) */
    }
    emit_delay((unsigned int)drow[row] + e);
    e2(0xED, 0x78);                        /* the anchor read */
    e3(0x32, (unsigned char)a, (unsigned char)(a >> 8));
    e1(0xC9);
}

static void gen_end(unsigned char pad)
{
    g = EB;
    emit_select();
    emit_poll(185);
    e3(0x21, 0x00, 0x7F);
    e1(0x5E); e1(0x5E);                    /* the end lock */
    if (pad) e1(0x13);                     /* INC DE: HALT entry +2 T mod 4 */
    e1(0xFB); e1(0x76);                    /* EI; HALT */
    e3(0xCD, 0x00, 0xC0);                  /* CALL trial buffer */
    e1(0xC9);
}

static void run_frame(void)
{
    HLTGT[0] = 0x00; HLTGT[1] = 0x00; HLTGT[2] = 0xC9;
    ((void (*)(void))EB)();
    intrinsic_di();
}

/* ---- pure logic (self-tested) ---- */
static unsigned char find_estar(const unsigned char *a, const unsigned char *b, unsigned char n)
{
    unsigned char e, v, s = 255;
    for (e = 0; e < n; e++) {
        if (a[e] != b[e]) return NR_ESTAR_NOISY;
        v = a[e];
        if (v != 99 && v != 100) return NR_ESTAR_NOISY;
        if (v == 100 && s == 255) s = e;
        if (v == 99 && s != 255) return NR_ESTAR_NOISY;
    }
    if (s == 0) return NR_ESTAR_NOSTEP;     /* the step is below the range */
    return s;                               /* 255 = all 99 = NOSTEP */
}

static unsigned char classify(unsigned char d)
{
    switch (d) {
    case 7: return 1;
    case 0: return 2;
    case 1: return 3;
    case 6: return 4;
    default: return 0;
    }
}

static void selftest(void)
{
    unsigned char a[32], b[32], i, ok = 1;
    for (i = 0; i < 32; i++) { a[i] = (i >= 12) ? 100 : 99; b[i] = a[i]; }
    if (find_estar(a, b, 32) != 12) ok = 0;
    for (i = 0; i < 32; i++) { a[i] = 99; b[i] = 99; }
    if (find_estar(a, b, 32) != NR_ESTAR_NOSTEP) ok = 0;
    a[5] = 100; b[5] = 100;                 /* a step that goes back: non-monotonic */
    if (find_estar(a, b, 32) != NR_ESTAR_NOISY) ok = 0;
    for (i = 0; i < 32; i++) { a[i] = (i >= 12) ? 100 : 99; b[i] = a[i]; }
    b[20] = 99;                             /* the two repetitions disagree at one e */
    if (find_estar(a, b, 32) != NR_ESTAR_NOISY) ok = 0;
    for (i = 0; i < 32; i++) { a[i] = 100; b[i] = 100; }
    if (find_estar(a, b, 32) != NR_ESTAR_NOSTEP) ok = 0;   /* the step is below the range */
    if (classify(7) != 1) ok = 0;
    if (classify(0) != 2) ok = 0;
    if (classify(1) != 3) ok = 0;
    if (classify(6) != 4) ok = 0;
    if (classify(3) != 0) ok = 0;
    selftest_ok = ok;
}

/* ---- screen ---- */
static const unsigned char font_data[][8] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x3C, 0x42, 0x42, 0x7E, 0x42, 0x42, 0x42, 0x00 },
    { 0x7C, 0x42, 0x7C, 0x42, 0x42, 0x42, 0x7C, 0x00 },
    { 0x3C, 0x42, 0x40, 0x40, 0x40, 0x42, 0x3C, 0x00 },
    { 0x7C, 0x42, 0x42, 0x42, 0x42, 0x42, 0x7C, 0x00 },
    { 0x7E, 0x40, 0x7C, 0x40, 0x40, 0x40, 0x7E, 0x00 },
    { 0x7E, 0x40, 0x7C, 0x40, 0x40, 0x40, 0x40, 0x00 },
    { 0x3C, 0x42, 0x40, 0x4E, 0x42, 0x42, 0x3C, 0x00 },
    { 0x42, 0x42, 0x7E, 0x42, 0x42, 0x42, 0x42, 0x00 },
    { 0x3E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x3E, 0x00 },
    { 0x1E, 0x04, 0x04, 0x04, 0x04, 0x44, 0x38, 0x00 },
    { 0x42, 0x44, 0x78, 0x44, 0x42, 0x42, 0x42, 0x00 },
    { 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x7E, 0x00 },
    { 0x42, 0x66, 0x5A, 0x42, 0x42, 0x42, 0x42, 0x00 },
    { 0x42, 0x62, 0x52, 0x4A, 0x46, 0x42, 0x42, 0x00 },
    { 0x3C, 0x42, 0x42, 0x42, 0x42, 0x42, 0x3C, 0x00 },
    { 0x7C, 0x42, 0x42, 0x7C, 0x40, 0x40, 0x40, 0x00 },
    { 0x3C, 0x42, 0x42, 0x42, 0x4A, 0x44, 0x3A, 0x00 },
    { 0x7C, 0x42, 0x42, 0x7C, 0x44, 0x42, 0x42, 0x00 },
    { 0x3C, 0x42, 0x40, 0x3C, 0x02, 0x42, 0x3C, 0x00 },
    { 0x7F, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00 },
    { 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x3C, 0x00 },
    { 0x42, 0x42, 0x42, 0x42, 0x42, 0x24, 0x18, 0x00 },
    { 0x42, 0x42, 0x42, 0x42, 0x5A, 0x66, 0x42, 0x00 },
    { 0x42, 0x42, 0x24, 0x18, 0x24, 0x42, 0x42, 0x00 },
    { 0x41, 0x22, 0x14, 0x08, 0x08, 0x08, 0x08, 0x00 },
    { 0x7E, 0x02, 0x04, 0x18, 0x20, 0x40, 0x7E, 0x00 },
    { 0x3C, 0x46, 0x4A, 0x52, 0x62, 0x42, 0x3C, 0x00 },
    { 0x18, 0x28, 0x08, 0x08, 0x08, 0x08, 0x3E, 0x00 },
    { 0x3C, 0x42, 0x02, 0x0C, 0x30, 0x40, 0x7E, 0x00 },
    { 0x3C, 0x42, 0x02, 0x1C, 0x02, 0x42, 0x3C, 0x00 },
    { 0x04, 0x0C, 0x14, 0x24, 0x44, 0x7E, 0x04, 0x00 },
    { 0x7E, 0x40, 0x7C, 0x02, 0x02, 0x42, 0x3C, 0x00 },
    { 0x3C, 0x40, 0x7C, 0x42, 0x42, 0x42, 0x3C, 0x00 },
    { 0x7E, 0x02, 0x04, 0x08, 0x10, 0x10, 0x10, 0x00 },
    { 0x3C, 0x42, 0x42, 0x3C, 0x42, 0x42, 0x3C, 0x00 },
    { 0x3C, 0x42, 0x42, 0x3E, 0x02, 0x42, 0x3C, 0x00 },
    { 0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00 },
    { 0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x08, 0x08, 0x3E, 0x08, 0x08, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00 },
    { 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x00, 0x00 },
    { 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00 },
    { 0x3C, 0x42, 0x02, 0x0C, 0x10, 0x00, 0x10, 0x00 },
    { 0x0C, 0x10, 0x20, 0x20, 0x20, 0x10, 0x0C, 0x00 },
    { 0x30, 0x08, 0x04, 0x04, 0x04, 0x08, 0x30, 0x00 },
    { 0x00, 0x24, 0x18, 0x7E, 0x18, 0x24, 0x00, 0x00 },
};
static const char fmap[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:=-+./|?()*";

static void pc(unsigned char row, unsigned char col, char c)
{
    unsigned char i = 0, line;
    const unsigned char *f;
    unsigned char *p;
    while (fmap[i] && fmap[i] != c) i++;
    if (!fmap[i]) i = 0;
    f = font_data[i];
    p = (unsigned char *)(0x4000u + ((unsigned int)(row & 0x18) << 8) + ((unsigned int)(row & 7) << 5) + col);
    for (line = 0; line < 8; line++) { *p = f[line]; p += 256; }
}
static void ps(unsigned char row, unsigned char col, const char *s)
{
    while (*s) pc(row, col++, *s++);
}
static unsigned char res8(unsigned char v)   /* e* modulo 8; NS/NY kept */
{
    return (v >= NR_ESTAR_NOISY) ? v : (unsigned char)(v & 7);
}
static void pn(unsigned char row, unsigned char col, unsigned char v)   /* 2 chars */
{
    if (v == NR_ESTAR_NOISY) { ps(row, col, "NY"); return; }
    if (v == NR_ESTAR_NOSTEP) { ps(row, col, "NS"); return; }
    if (v == 253) { ps(row, col, "--"); return; }
    pc(row, col, (char)('0' + v / 10));
    pc(row, col + 1, (char)('0' + v % 10));
}

static void cls(void)
{
    unsigned char *p = (unsigned char *)0x4000u;
    unsigned int i;
    for (i = 0; i < 6144; i++) p[i] = 0;
    p = (unsigned char *)0x5800u;
    for (i = 0; i < 768; i++) p[i] = 0x47;
}

static const char rowname[4] = { 'R', 'W', 'F', 'I' };

static void show(void)
{
    unsigned char pad, r, x, t, v, b = 0;
    ps(0, 0, "P3 WAIT PHASE");
    ps(1, 0, "CORE");
    pc(1, 5, (char)('0' + (ZXN_READ_REG(0x01) >> 4)));
    pc(1, 6, '.'); pc(1, 7, (char)('0' + (ZXN_READ_REG(0x01) & 15)));
    pc(1, 8, '.'); pc(1, 9, (char)('0' + (ZXN_READ_REG(0x0E) % 10)));
    ps(1, 11, "BOARD"); pc(1, 17, (char)('0' + (ZXN_READ_REG(0x0F) & 15)));
    ps(1, 20, "HZ"); pn(1, 23, (ZXN_READ_REG(0x05) & 4) ? 60 : 50);
    ps(2, 0, "RUN"); pn(2, 4, run);
    ps(2, 8, "STABLE"); ps(2, 15, stable ? "YES" : "NO ");
    ps(2, 20, "TIMING"); ps(2, 27, tim_ok ? "OK " : "BAD");
    for (pad = 0; pad < 2; pad++) {
        b = (unsigned char)(4 + pad * 6);
        ps(b, 0, "E*8 PAD"); pc(b, 7, (char)('0' + pad));
        ps(b, 9, "128K  +3  JNX128 JNX+3");
        for (r = 0; r < 4; r++) {
            pc(b + 1 + r, 1, rowname[r]);
            pn(b + 1 + r, 9, res8(estar[(0 * 2 + pad) * 4 + r]));
            pn(b + 1 + r, 14, res8(estar[(1 * 2 + pad) * 4 + r]));
            pn(b + 1 + r, 19, res8(jn[(0 * 2 + pad) * 4 + r]));
            pn(b + 1 + r, 26, res8(jn[(1 * 2 + pad) * 4 + r]));
        }
    }
    for (pad = 0; pad < 2; pad++) {
        ps(16 + pad, 0, "D PAD"); pc(16 + pad, 5, (char)('0' + pad));
        for (x = 0; x < 3; x++) {
            pc(16 + pad, 8 + x * 6, rowname[x]);
            v = dres[pad * 3 + x];
            if (v == 255) v = 253;
            pn(16 + pad, 10 + x * 6, v);
        }
    }
    ps(18, 0, "VERDICT");
    ps(18, 8, "                ");              /* clear: a longer earlier text must not show through */
    switch (verdict) {
    case 1: ps(18, 8, "T1 JNEXT TODAY"); break;
    case 2: ps(18, 8, "T2 VHDL OLD HC"); break;
    case 3: ps(18, 8, "T3 VHDL NEW HC"); break;
    case 4: ps(18, 8, "D=6 FUSE INT"); break;
    case 5: ps(18, 8, "MIXED"); break;
    case 6: ps(18, 8, "BAD SWEEP"); break;
    case 7: ps(18, 8, "INVALID TIMING"); break;
    case 8: ps(18, 8, "INVALID SELFTEST"); break;
    default: ps(18, 8, "NONE"); break;
    }
    ps(19, 0, "+3 I/O STRETCH");
    ps(19, 15, io_p3_same ? "NONE" : "DIFF");
    ps(20, 0, "ANCHOR"); pn(20, 7, anchor);
    ps(21, 0, "SELFTEST"); ps(21, 9, selftest_ok ? "OK" : "BAD");
    ps(22, 0, "D: 7=T1 0=T2 1=T3 6=FUSE INT");
    (void)t;
}

/* ---- measurement ---- */
static void set_timing(unsigned char t)     /* 0 = 128K, 1 = +3 */
{
    unsigned char v;
    if (ZXN_READ_REG(0x03) & 0x08) ZXN_WRITE_REG(0x03, 0x08);   /* user lock on: toggle it off */
    ZXN_WRITE_REG(0x03, t ? 0xB0 : 0xA0);
    gen_end(0); gen_trial(0, 0); run_frame();
    gen_end(0); gen_trial(0, 0); run_frame();
    v = (ZXN_READ_REG(0x03) >> 4) & 7;
    if (v != (t ? 3 : 2)) tim_ok = 0;
}

static unsigned char do_sweep(unsigned char pad, unsigned char row)
{
    unsigned int e;
    unsigned char rep;
    if (pad != cur_pad) {
        cur_pad = pad;
        gen_end(pad); gen_trial(row, 12); run_frame();      /* discard after a pad change */
    }
    gen_end(pad);
    for (e = 0; e < NE; e++)
        for (rep = 0; rep < REPS; rep++) {
            gen_trial(row, (unsigned char)e);
            run_frame();
            sw[rep][e] = result;
        }
#ifdef CALIB
    for (e = 0; e < NE; e++)
        if (sw[0][e] == 100) return (unsigned char)e;
    return NR_ESTAR_NOSTEP;
#else
    return find_estar(sw[0], sw[1], NE);
#endif
}

static void measure(void)
{
    unsigned char t, pad, row, a, b, x, same, i;
    for (t = 0; t < 2; t++) {
        set_timing(t);
        cur_pad = 255;
        for (pad = 0; pad < 2; pad++)
            for (row = 0; row < 4; row++)
                estar[(t * 2 + pad) * 4 + row] = do_sweep(pad, row);
    }
    /* verdict */
    verdict = 0;
    x = 0;                                   /* 1 = a sweep is bad */
    for (pad = 0; pad < 2; pad++)
        for (row = 0; row < 3; row++) {
            a = estar[(0 * 2 + pad) * 4 + row];
            b = estar[(1 * 2 + pad) * 4 + row];
            if (a >= NR_ESTAR_NOISY || b >= NR_ESTAR_NOISY) { x = 1; dres[pad * 3 + row] = 255; }
            else dres[pad * 3 + row] = (unsigned char)(b - a) & 7;
        }
    if (x) verdict = 6;
    else {
        same = 1;
        for (i = 1; i < 6; i++) if (dres[i] != dres[0]) same = 0;
        verdict = same ? classify(dres[0]) : 5;
    }
    /* a run whose timing setup or classifier is wrong has no hypothesis to offer */
    if (!tim_ok) verdict = 7;
    else if (!selftest_ok) verdict = 8;
    /* +3 I/O is never stretched iff the I row's total time to the step (delay base + e* + its
       11 T IN) equals the R row's modulo 8, on both pads */
    io_p3_same = 1;
    for (pad = 0; pad < 2; pad++) {
        a = estar[(1 * 2 + pad) * 4 + 0];
        b = estar[(1 * 2 + pad) * 4 + 3];
        if (a >= NR_ESTAR_NOISY || b >= NR_ESTAR_NOISY ||
            (((unsigned int)drow[0] + a) & 7) != (((unsigned int)drow[3] + b + 11) & 7)) io_p3_same = 0;
    }
    a = estar[0];
    anchor = (a >= NR_ESTAR_NOISY) ? 253 : (unsigned char)(a - jn[0]) & 7;
}

static void init(void)
{
    unsigned char c8;
    intrinsic_di();
    magic = 0;
    run = 0; stable = 1; tim_ok = 1; selftest_ok = 0;
    ZXN_WRITE_REG(0x07, 0x00);                 /* 3.5 MHz */
    c8 = ZXN_READ_REG(0x08);
    ZXN_WRITE_REG(0x08, c8 & 0x3F);            /* contention on */
    ZXN_WRITE_REG(0xC0, 0x00);                 /* pulse interrupts */
    ZXN_WRITE_REG(0xC4, 0x01);                 /* only the ULA frame interrupt */
    ZXN_WRITE_REG(0xC5, 0x00);
    ZXN_WRITE_REG(0xC6, 0x00);
    ZXN_WRITE_REG(0x22, 0x00);                 /* line interrupt off */
    ZXN_WRITE_REG(0x62, 0x00);                 /* Copper stopped */
    ZXN_WRITE_REG(0x64, 0x00);                 /* no vertical line offset: lines 99/185 stay in the display */
    ZXN_WRITE_REG(0x50, 0xFF);                 /* ROM in slots 0/1: ports 243B/253B uncontended */
    ZXN_WRITE_REG(0x51, 0xFF);
    memset((void *)0xBE00u, 0xBD, 257);        /* IM2 table: every vector -> 0xBDBD = RETI */
    *(unsigned char *)0xBDBDu = 0xED;
    *(unsigned char *)0xBDBEu = 0x4D;
    __asm
    ld a,0xBE
    ld i,a
    im 2
    __endasm;
    /* display hygiene for the photo: standard ULA screen, no Layer 2 / tilemap / sprites */
    ZXN_WRITE_REG(0x68, 0x00);
    ZXN_WRITE_REG(0x6B, 0x00);
    ZXN_WRITE_REG(0x15, 0x00);
    __asm
    xor a
    out (0xFF),a                        ; Timex mode 0, ULA frame interrupt enabled
    ld bc,0x123B
    out (c),a                           ; Layer 2 off
    out (0xFE),a                        ; black border
    __endasm;
    cls();
    magic = 0xD5D5;
}

int main(void)
{
    unsigned char i;
    init();
    selftest();
    for (;;) {
        measure();
        if (run == 0) { memcpy(estar1, estar, 16); }
        else for (i = 0; i < 16; i++) if (res8(estar1[i]) != res8(estar[i])) stable = 0;
        run++;
        show();
        run_done_hook();
    }
    return 0;
}
