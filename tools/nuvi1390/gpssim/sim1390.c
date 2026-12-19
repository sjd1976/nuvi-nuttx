/* Host test of the nuvi 1390 GPS measurement path:
 *   synthetic RPC 0x1b blocks + RPC 0x16 subframes -> gps_sta_meas.c -> gps_nav.c fix.
 * Real broadcast ephemerides/subframes come from a 52 capture (gps_nav.c's packet decoder),
 * the receiver position is derived from the satellite geometry at run time (no location in
 * code or output: only errors are printed).
 *   make -C tools/nuvi1390/gpssim && tools/nuvi1390/gpssim/sim1390 CAPTURE.bin
 *   CAPTURE.bin: a local MT3328 raw binary GPS capture (not committed)
 * Exit status 0 = all expected-pass scenarios passed (and the expected-fail one failed).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gps_nav.h"
#include "gps_sta_meas.h"

#define C_LIGHT 299792458.0
#define OMEGA_E 7.2921151467e-5
#define MU      3.986005e14
#define F_REL   (-4.442807633e-10)
#define D2R     (3.1415926535898 / 180.0)
#define NS      GNAV_NSAT

static struct gnav g_src, g_nav;
static double g_rx[3];                       /* receiver ECEF (derived, never printed) */
static int g_vis[NS];                        /* PRNs with ephemeris, visible */

static double wk(double t) { return t > 302400 ? t - 604800 : t < -302400 ? t + 604800 : t; }

static double ecc(const struct gnav_eph *e, double tk)
{
    double a = e->sqrta * e->sqrta, n = sqrt(MU / (a * a * a)) + e->dn, m = e->m0 + n * tk, E = m;
    for (int i = 0; i < 30; i++) E = m + e->e * sin(E);
    return E;
}

static double dtsv(const struct gnav_eph *e, double t)  /* as gps_nav.c sv_at() */
{
    double dt = wk(t - e->toc), d = e->af0 + e->af1 * dt + e->af2 * dt * dt - e->tgd;
    return d + F_REL * e->e * e->sqrta * sin(ecc(e, wk(t - d - e->toe)));
}

static double rand_n(void)                   /* ~N(0,1) */
{
    double s = 0;
    for (int i = 0; i < 12; i++) s += rand() / (double)RAND_MAX;
    return s - 6;
}

/* satellite clock transmit time of the signal received at true GPS time tr */
static double tx_sv(int p, double tr)
{
    const struct gnav_eph *e = &g_src.sat[p].eph;
    double tx = tr - 0.075, s[3];
    for (int it = 0; it < 6; it++) {
        gnav_sv_pos(e, tx, s);
        double th = OMEGA_E * (tr - tx);
        double sx = s[0] * cos(th) + s[1] * sin(th), sy = -s[0] * sin(th) + s[1] * cos(th);
        double dx = sx - g_rx[0], dy = sy - g_rx[1], dz = s[2] - g_rx[2];
        tx = tr - sqrt(dx * dx + dy * dy + dz * dz) / C_LIGHT;
    }
    return tx + dtsv(e, tx);
}

static double elev(int p, double t)
{
    double s[3], lat, lon, h;
    gnav_sv_pos(&g_src.sat[p].eph, t, s);
    gnav_ecef2lla(g_rx, &lat, &lon, &h);
    double sl = sin(lat * D2R), cl = cos(lat * D2R), so = sin(lon * D2R), co = cos(lon * D2R);
    double dx = s[0] - g_rx[0], dy = s[1] - g_rx[1], dz = s[2] - g_rx[2];
    double e = -so * dx + co * dy, n = -sl * co * dx - sl * so * dy + cl * dz;
    double u = cl * co * dx + cl * so * dy + sl * dz;
    return atan2(u, sqrt(e * e + n * n)) / D2R;
}

static void put16(uint8_t *b, uint16_t v) { b[0] = v; b[1] = v >> 8; }
static void put32(uint8_t *b, uint32_t v) { b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24; }

struct scen {
    const char *name;
    int expect_pass;
    double sf_delay;          /* s from the subframe's last bit to the 0x16 queue */
    double noise_m;           /* pseudorange noise (1 sigma) */
    double drift_ppm;         /* coprocessor tick rate error */
    uint32_t tick0;           /* tick at t0 (near 2^32: tests the wrap) */
    int flip_frac;            /* 1: old reading of A1 (value = time SINCE the boundary) */
    double tag_err;           /* s added to the subframe record's tick tag (A3: tag = boundary - 19 ms) */
    double dur;
};

/* one satellite's subframe (24-bit data words) ending at transmit time E */
static void make_sf(int p, double E, uint32_t w[10])
{
    long k = lround(E / 6.0);                           /* TOW count = end of this subframe */
    int sid = (int)(((k - 1) % 5 + 5) % 5) + 1;          /* subframe starting at 6(k-1) */
    memset(w, 0, 10 * sizeof(w[0]));
    w[0] = 0x8b0000;
    w[1] = (uint32_t)(k % 100800) << 7 | (uint32_t)sid << 2;
    if (sid <= 3)
        for (int i = 2; i < 10; i++) w[i] = g_src.sat[p].sf[sid][i];
}

static int run(const struct scen *sc, double t0)
{
    double rate = GSM_TICKS_S * (1 + sc->drift_ppm * 1e-6);
    double acq[NS], wsync[NS], next_end[NS];
    int bitonly = 0, nfix = 0, nblk_after = 0, used_bitonly = 0;
    double first_fix = -1, perr_max = 0, terr_max = 0, pdop_at_max = 0, perr_sum2 = 0, pdop_max = 0, worst_ratio = 0;
    struct gsm_stats tot = {0};

    srand(1390);
    gnav_init(&g_nav);
    gsm_reset();

    /* acquisition schedule: one satellite every 2 s; word sync 7 s later; the last one bit-sync only
       (its ephemeris is pre-loaded, as if kept from earlier) */
    int k = 0;
    for (int p = 1; p < NS; p++) {
        acq[p] = wsync[p] = 1e9;
        if (!g_vis[p]) continue;
        acq[p] = t0 + 2 + 2.0 * k;
        wsync[p] = acq[p] + 7;
        bitonly = p;
        k++;
    }
    wsync[bitonly] = 1e9;
    for (int sid = 1; sid <= 3; sid++) gnav_subframe(&g_nav, bitonly, g_src.sat[bitonly].sf[sid]);
    for (int p = 1; p < NS; p++) next_end[p] = 6.0 * ceil((wsync[p] < 1e8 ? wsync[p] : 1e9) / 6.0) + 6.0;

    double tr_of_tick_base = t0;           /* tick sc->tick0 at true GPS time t0 */
    uint32_t tick_arm = sc->tick0 + (uint32_t)lround(1.0 * GSM_TICKS_S);
    for (double tp = t0; tp < t0 + sc->dur; tp += 0.25) {
        /* subframes: those whose end has been received sc->sf_delay before this poll */
        for (int p = 1; p < NS; p++) {
            if (!g_vis[p] || p == bitonly) continue;
            for (;;) {
                double E = next_end[p];
                if (E > 1e8) break;
                double tr = E + 0.075;                       /* rx time of the subframe end */
                for (int it = 0; it < 4; it++) tr += E - tx_sv(p, tr);
                if (tr + sc->sf_delay > tp) break;
                uint32_t w[10];
                make_sf(p, E, w);
                /* record tag (+0x2c): 19 ms before the subframe-end boundary is received (live, A3) */
                uint32_t tag = sc->tick0 + (uint32_t)(int64_t)llround((tr - 0.019 + sc->tag_err - tr_of_tick_base) * rate);
                if (gnav_subframe(&g_nav, p, w)) gsm_subframe(p, w, tag);
                next_end[p] = E + 6.0;
            }
        }

        /* measurement block when the armed tick has passed */
        double t_arm = tr_of_tick_base + (int32_t)(tick_arm - sc->tick0) / rate;
        if (t_arm > tp) continue;
        uint8_t blk[GSM_BLKSIZE];
        uint32_t mask = 0;
        int ch = 0;
        memset(blk, 0, sizeof(blk));
        for (int p = 1; p < NS && ch < 16; p++) {
            if (!g_vis[p] || t_arm < acq[p] + 1) continue;
            uint8_t *m = blk + 0x18 * ch;
            int sync = t_arm >= wsync[p];
            double tx = tx_sv(p, t_arm) + rand_n() * sc->noise_m / C_LIGHT;
            double mod = sync ? 0.6 : 0.02, frac = fmod(tx, mod);
            if (!sc->flip_frac) frac = frac > 0 ? mod - frac : 0;   /* live A1: time UNTIL the boundary */
            double msf = frac * 1000.0;
            uint32_t ms = (uint32_t)floor(msf);
            double code = llround((msf - ms) * GSM_CODE_UNIT);
            if (code >= GSM_CODE_UNIT) { code = 0; ms++; }
            put16(m, p);
            put16(m + 2, ms);
            put32(m + 4, (uint32_t)code);
            put32(m + 8, (uint32_t)(int32_t)(-1200 * 4194304.0 / 4092.0));
            put16(m + 0xc, sync);
            put32(m + 0x10, (uint32_t)((t_arm - acq[p]) * 1000));
            put32(m + 0x14, (uint32_t)pow(10, (38 + p % 7) / 10.0));
            mask |= 1u << ch;
            ch++;
        }
        put32(blk + 0x180, tick_arm);
        put32(blk + 0x18c, mask);

        struct gsm_stats st;
        gsm_block(&g_nav, blk, &st);
        tot.nrec += st.nrec; tot.nword += st.nword; tot.by_anchor += st.by_anchor;
        tot.by_ref += st.by_ref; tot.by_fix += st.by_fix; tot.unresolved += st.unresolved;
        if (first_fix >= 0) nblk_after++;
        if (st.fix) {
            struct gnav_fix *f = &g_nav.fix;
            double dx = f->ecef[0] - g_rx[0], dy = f->ecef[1] - g_rx[1], dz = f->ecef[2] - g_rx[2];
            double pe = sqrt(dx * dx + dy * dy + dz * dz), te = fabs(wk(f->tow - t_arm));
            if (first_fix < 0) { first_fix = t_arm - t0; nblk_after = 1; }
            nfix++;
            if (pe > perr_max) { perr_max = pe; pdop_at_max = f->pdop; }
            if (f->pdop > pdop_max) pdop_max = f->pdop;
            perr_sum2 += pe * pe;
            if (sc->noise_m > 0 && pe / (sc->noise_m * f->pdop) > worst_ratio) worst_ratio = pe / (sc->noise_m * f->pdop);
            if (te > terr_max) terr_max = te;
            if (g_nav.sat[bitonly].used) used_bitonly++;
        }
        tick_arm += 1019577u;                  /* gps_sta.c: rpc 0x21(tick + TICKS_S) */
    }

    /* exact (no noise): conversion check, cm level.  Noisy: rms <= 10 m and every fix within
       4 sigma * PDOP (geometry of the few satellites in the capture limits it, not the conversion). */
    double rms = nfix ? sqrt(perr_sum2 / nfix) : 1e9;
    int pass = first_fix >= 0 && nfix == nblk_after && used_bitonly > 0 &&
               (sc->noise_m == 0 ? perr_max < 0.1 && terr_max < 1e-9
                                 : rms <= 10.0 && worst_ratio <= 4.0 && terr_max < 1e-6);
    printf("%-34s first fix %5.0f s  fixes %3d/%3d  max pos err %9.2f m  max time err %10.3e s  "
           "rms %6.2f m  PDOP max %5.1f (at worst %5.1f)  bit-only PRN used %3d  | records %d word %d anchor %d ref %d fix %d unresolved %d  -> %s%s\n",
           sc->name, first_fix, nfix, nblk_after, nfix ? perr_max : -1, nfix ? terr_max : -1, nfix ? sqrt(perr_sum2 / nfix) : -1, pdop_max, pdop_at_max, used_bitonly,
           tot.nrec, tot.nword, tot.by_anchor, tot.by_ref, tot.by_fix, tot.unresolved, pass ? "PASS" : "FAIL",
           sc->expect_pass == pass ? "" : "  (UNEXPECTED)");
    return sc->expect_pass == pass;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: sim1390 CAPTURE.bin  (local MT3328 binary capture for ephemerides)\n");
        return 2;
    }
    const char *path = argv[1];
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    static uint8_t buf[1 << 22];
    size_t len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    gnav_init(&g_src);
    gnav_feed(&g_src, buf, (int)len, NULL, NULL);

    /* satellites with a full real ephemeris; reference time = the capture's last TOW (they were in view) */
    int ne = 0;
    for (int p = 1; p < NS; p++)
        if (g_src.sat[p].eph.valid && (g_src.sat[p].sfhave & 0x0e) == 0x0e) ne++;
    if (ne < 5) { fprintf(stderr, "only %d ephemerides in %s\n", ne, path); return 2; }
    double t0 = 6.0 * floor(g_src.tow / 6.0) + 0.37;

    /* receiver: on the ellipsoid under the mean satellite direction (+120 m) */
    double u[3] = {0, 0, 0}, s[3], lat, lon, h;
    for (int p = 1; p < NS; p++) {
        if (!g_src.sat[p].eph.valid) continue;
        gnav_sv_pos(&g_src.sat[p].eph, t0, s);
        double r = sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        for (int i = 0; i < 3; i++) u[i] += s[i] / r;
    }
    for (int i = 0; i < 3; i++) u[i] *= 6.4e6 / sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    gnav_ecef2lla(u, &lat, &lon, &h);
    gnav_lla2ecef(lat, lon, 120.0, g_rx);
    int nv = 0;
    for (int p = 1; p < NS; p++)
        if (g_src.sat[p].eph.valid && g_src.sat[p].eph.health == 0 && elev(p, t0) > 5 && elev(p, t0 + 300) > 5) {
            g_vis[p] = 1;
            nv++;
        }
    printf("capture: %d real ephemerides (week %d); %d satellites visible from the derived receiver position\n",
           ne, g_src.week, nv);
    if (nv < 5) { fprintf(stderr, "need >= 5 visible satellites\n"); return 2; }

    static const struct scen sc[] = {
        { "exact (no noise)",                 1, 0.02, 0.0,  3.0, 0xfffe0000u, 0,  0.00, 240 },
        { "nominal 3 m noise",                1, 0.02, 3.0,  3.0, 0xfffe0000u, 0,  0.00, 240 },
        { "tick wrap later, -25 ppm clock",   1, 0.02, 3.0,-25.0, 0xffb00000u, 0,  0.00, 240 },
        { "slow subframe delivery 0.70 s",    1, 0.70, 3.0,  3.0, 0x12345678u, 0,  0.00, 240 },
        { "tag 0.25 s off (still nearest)",   1, 0.02, 3.0,  3.0, 0x00000100u, 0,  0.25, 240 },
        { "tag 0.35 s off (violates A3)",     0, 0.02, 3.0,  3.0, 0x00000100u, 0,  0.35, 240 },
        { "value read as 'since' (old A1)",   0, 0.02, 3.0,  3.0, 0x00000100u, 1,  0.00, 240 },
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof(sc) / sizeof(sc[0]); i++) ok &= run(&sc[i], t0);
    printf("%s\n", ok ? "ALL AS EXPECTED" : "SOME SCENARIOS UNEXPECTED");
    return ok ? 0 : 1;
}
