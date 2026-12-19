/* Replay a nuvi 1390 gpslog.txt (written by apps/examples/nuvigps/gps_sta.c) through the real
 * subframe decoder (gps_nav.c) and measurement adapter (gps_sta_meas.c) on the host.
 *
 *   make -C tools/nuvi1390/gpssim && tools/nuvi1390/gpssim/replay1390 LOG [--since-convention] [--drain-tick]
 *
 * Uses the "SF ..." lines (raw 30-bit words + receive-tick tag) and the "BLK ..." lines (per-channel
 * ms/code/sync/cn0 at the block tick).  Prints statistics only - never coordinates (the log's
 * location is private): fixes, residual rms, PDOP, scatter of the fixes around their own mean, clock
 * bias drift, and whether the solution lies near the Earth's surface.
 *   --since-convention  old (wrong) A1: ms + code = time since the boundary (shows why it failed)
 *   --drain-tick        tie subframes to the log time of the SF line instead of the record tag
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gps_nav.h"
#include "gps_sta_meas.h"
#include "gps_state.h"

static const uint32_t g_parmask[6] = { 0xec7cd2, 0x763e69, 0xbb1f34, 0x5d8f9a, 0xaec7cd, 0x2dea27 };

static int parity(uint32_t d, int p29, int p30)         /* as gps_sta.c */
{
    static const uint8_t lead[6] = { 0, 1, 0, 1, 1, 0 };
    int out = 0;
    for (int k = 0; k < 6; k++) {
        uint32_t x = d & g_parmask[k];
        x ^= x >> 16; x ^= x >> 8; x ^= x >> 4; x ^= x >> 2; x ^= x >> 1;
        out = out << 1 | (((lead[k] ? p30 : p29) ^ (int)x) & 1);
    }
    return out;
}

static int sf_decode(const uint32_t raw[10], int mode, uint32_t w[10])   /* as gps_sta.c */
{
    int good = 0, p29 = 0, p30 = 0;
    for (int i = 0; i < 10; i++) {
        uint32_t d = (raw[i] >> 6) & 0xffffff;
        int par = raw[i] & 63;
        if (i == 0) { if ((d >> 16) == 0x74) d ^= 0xffffff; }
        else if (mode == 1 && p30) d ^= 0xffffff;
        good |= (i > 0 && parity(d, p29, p30) == par) << i;
        w[i] = d;
        p29 = par >> 1 & 1;
        p30 = par & 1;
    }
    return good;
}

static void put16(uint8_t *b, uint16_t v) { b[0] = v; b[1] = v >> 8; }
static void put32(uint8_t *b, uint32_t v) { b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24; }

static struct gnav g_nav;

/* --warm: per-session time to first fix (log seconds since the GPS task start), state capture */
#define MAXSESS 64
static double g_ttff[MAXSESS];
static int g_nsess_fix[MAXSESS];
static double g_sign_spread[2];                            /* sum of per-epoch offset std, sign +1 / -1 */
static int g_sign_n;

static void sign_test(const struct gnav *n)                /* offset spread for both Doppler signs */
{
    const double lam = 299792458.0 / 1575.42e6;
    for (int sg = 0; sg < 2; sg++) {
        double v[GNAV_NSAT]; int k = 0;
        for (int p = 1; p < GNAV_NSAT; p++) {
            const struct gnav_sat *sv = &n->sat[p];
            if (!sv->tracked || !sv->eph.valid || sv->doppler == 0) continue;
            double a[3], b[3], d[3], r = 0, rr = 0;
            gnav_sv_pos(&sv->eph, n->fix.tow - 0.5, a);
            gnav_sv_pos(&sv->eph, n->fix.tow + 0.5, b);
            for (int i = 0; i < 3; i++) { d[i] = (a[i] + b[i]) / 2 - n->fix.ecef[i]; r += d[i] * d[i]; }
            r = sqrt(r);
            for (int i = 0; i < 3; i++) rr += (b[i] - a[i]) * d[i] / r;
            v[k++] = sv->doppler - (sg ? -1 : 1) * (-rr / lam);
        }
        if (k < 4) return;
        double m = 0, q = 0;
        for (int i = 0; i < k; i++) m += v[i];
        m /= k;
        for (int i = 0; i < k; i++) q += (v[i] - m) * (v[i] - m);
        g_sign_spread[sg] += sqrt(q / k);
    }
    g_sign_n++;
}

static int run(FILE *f, int since, int drain, const struct gst *pre, struct gst *cap)
{
    int cur = -1;                                          /* session index */
    gnav_init(&g_nav);
    gsm_reset();
    if (pre) gst_apply(pre, &g_nav);
    for (int i = 0; i < MAXSESS; i++) { g_ttff[i] = -1; g_nsess_fix[i] = 0; }

    static char line[8192];
    int nsf = 0, nsf_ok = 0, nblk = 0, nfix = 0, sessions = 0;
    double last_t = -1, last_blk_t = 0;
    uint32_t last_blk_tick = 0;
    unsigned long first_tick = 0;
    int have_first = 0;
    double sum[3] = { 0 }, sum2 = 0, rms_sum = 0, rms_max = 0, pdop_max = 0, alt_dev_max = 0;
    double fx[4096][3];
    double clk[4096], clk_t[4096];
    int nsv_hist[17] = { 0 };
    struct gsm_stats tot = { 0 };

    while (fgets(line, sizeof(line), f)) {
        double t;
        char *p;
        if (strstr(line, "=== gps start")) {               /* new session: as gps_sta.c on start */
            gnav_init(&g_nav);
            gsm_reset();
            if (pre) gst_apply(pre, &g_nav);
            sessions++;
            if (cur < MAXSESS - 1) cur++;
            continue;
        }
        if (strstr(line, "coprocessor restart")) { gsm_reset(); continue; }
        if (sscanf(line, " %lf", &t) != 1) continue;
        if ((p = strstr(line, " SF prn ")) != NULL) {
            int prn, mode;
            unsigned good, sid;
            unsigned long tow;
            uint32_t raw[10], w[10], tag;
            char *q = strstr(p, " w ");
            if (sscanf(p, " SF prn %d mode %d good %x sid %u tow %lu", &prn, &mode, &good, &sid, &tow) != 5 || !q) continue;
            q += 3;
            int ok = 1;
            for (int i = 0; i < 10; i++) {
                unsigned long v;
                int n;
                if (sscanf(q, "%lx%n", &v, &n) != 1) { ok = 0; break; }
                raw[i] = (uint32_t)v;
                q += n;
            }
            unsigned long tg;
            if (!ok || sscanf(q, " t %lx", &tg) != 1) continue;
            tag = (uint32_t)tg;
            nsf++;
            if (mode < 1 || mode > 2) continue;
            if ((sf_decode(raw, mode, w) & 0x3fe) != 0x3fe) continue;
            if (!gnav_subframe(&g_nav, prn, w)) continue;
            if (pre) gst_age_check(&g_nav);                /* as gps_sta.c after a live subframe */
            nsf_ok++;
            if (drain && last_blk_tick)                    /* log time -> tick via the last block */
                tag = last_blk_tick + (uint32_t)(int32_t)llround((t - last_blk_t) * GSM_TICKS_S);
            gsm_subframe(prn, w, tag);
            continue;
        }
        if ((p = strstr(line, " BLK ")) != NULL) {
            unsigned long n, tick, msc, mask;
            if (sscanf(p, " BLK %lu tick %lu ms %lx mask %lx", &n, &tick, &msc, &mask) != 4) continue;
            uint8_t blk[GSM_BLKSIZE];
            memset(blk, 0, sizeof(blk));
            char *q = p;
            uint32_t m2 = 0;
            while ((q = strstr(q, "| ch")) != NULL) {
                int ch, prn, sync, cn0;
                unsigned long ms, code, lock;
                long dop;
                if (sscanf(q, "| ch%d prn %d ms %lu code %lu dop %ld sync %d lock %lu cn0 %d",
                           &ch, &prn, &ms, &code, &dop, &sync, &lock, &cn0) == 8 && ch >= 0 && ch < 16) {
                    uint8_t *m = blk + 0x18 * ch;
                    if (since) {                           /* reproduce the old reading */
                        double mod = sync == 1 ? 600.0 : 20.0;
                        double v = fmod(ms + code / GSM_CODE_UNIT, mod);
                        double f2 = v > 0 ? mod - v : 0;
                        ms = (unsigned long)floor(f2);
                        code = (unsigned long)llround((f2 - ms) * GSM_CODE_UNIT);
                    }
                    put16(m, prn); put16(m + 2, ms); put32(m + 4, code); put32(m + 8, (uint32_t)dop);
                    put16(m + 0xc, sync); put32(m + 0x10, lock);
                    put32(m + 0x14, (uint32_t)pow(10, cn0 / 10.0) + 1);
                    m2 |= 1u << ch;
                }
                q += 4;
            }
            put32(blk + 0x180, tick);
            put32(blk + 0x18c, m2 & mask);
            last_blk_tick = tick;
            if (!have_first) { first_tick = tick; have_first = 1; }
            last_blk_t = t;
            nblk++;
            struct gsm_stats st;
            gsm_block(&g_nav, blk, &st);
            tot.nrec += st.nrec; tot.nword += st.nword; tot.by_anchor += st.by_anchor; tot.by_ref += st.by_ref;
            tot.by_fix += st.by_fix; tot.unresolved += st.unresolved; tot.nmeas += st.nmeas;
            if (st.fix) {
                if (cur >= 0) { if (g_ttff[cur] < 0) g_ttff[cur] = t; g_nsess_fix[cur]++; }
                if (cap) { gst_nco_update(cap, &g_nav); sign_test(&g_nav); }
            }
            if (st.fix && nfix < 4096) {
                struct gnav_fix *fx1 = &g_nav.fix;
                memcpy(fx[nfix], fx1->ecef, sizeof(fx[0]));
                clk[nfix] = fx1->tow;                       /* GPS time of the fix ... */
                clk_t[nfix] = (double)(uint32_t)(tick - (unsigned long)first_tick) / GSM_TICKS_S;   /* ... vs tick */
                for (int k = 0; k < 3; k++) sum[k] += fx1->ecef[k];
                rms_sum += fx1->rms;
                if (fx1->rms > rms_max) rms_max = fx1->rms;
                if (fx1->pdop > pdop_max) pdop_max = fx1->pdop;
                double r = sqrt(fx1->ecef[0] * fx1->ecef[0] + fx1->ecef[1] * fx1->ecef[1] + fx1->ecef[2] * fx1->ecef[2]);
                double dev = fabs(r - 6371000.0);                 /* crude: within ~25 km of a sphere */
                if (dev > alt_dev_max) alt_dev_max = dev;
                nsv_hist[fx1->nsv > 16 ? 16 : fx1->nsv]++;
                nfix++;
            }
            last_t = t;
        }
    }
    if (cap) gst_capture(cap, &g_nav);

    printf("sessions %d  subframes %d (decoded+taken %d)  blocks %d  week %d\n", sessions, nsf, nsf_ok, nblk, g_nav.week);
    printf("records %d word-sync %d anchored %d by-ref %d by-fix %d unresolved %d  measurements %d\n",
           tot.nrec, tot.nword, tot.by_anchor, tot.by_ref, tot.by_fix, tot.unresolved, tot.nmeas);
    int neph = 0;
    for (int i = 1; i < GNAV_NSAT; i++) neph += g_nav.sat[i].eph.valid;
    printf("satellites with a valid ephemeris at the end: %d\n", neph);
    printf("fixes %d", nfix);
    if (nfix) {
        double mean[3] = { sum[0] / nfix, sum[1] / nfix, sum[2] / nfix };
        double maxd = 0;
        for (int i = 0; i < nfix; i++) {
            double d2 = 0;
            for (int k = 0; k < 3; k++) d2 += (fx[i][k] - mean[k]) * (fx[i][k] - mean[k]);
            sum2 += d2;
            if (sqrt(d2) > maxd) maxd = sqrt(d2);
        }
        /* clock bias: linear fit residual (drift is fine, jumps are not) */
        double st = 0, sc = 0, stt = 0, stc = 0;
        for (int i = 0; i < nfix; i++) { st += clk_t[i]; sc += clk[i]; stt += clk_t[i] * clk_t[i]; stc += clk_t[i] * clk[i]; }
        double den = nfix * stt - st * st, b = den != 0 ? (nfix * stc - st * sc) / den : 0, a = (sc - b * st) / nfix, cres = 0;
        for (int i = 0; i < nfix; i++) { double e = clk[i] - (a + b * clk_t[i]); cres += e * e; }
        printf("  scatter around their mean: rms %.1f m, max %.1f m  residual rms mean %.1f m max %.1f m  PDOP max %.1f\n",
               sqrt(sum2 / nfix), maxd, rms_sum / nfix, rms_max, pdop_max);
        printf("  GPS time of fix vs tick: rate error %.2f ppm, scatter about the line %.1f m (x c);  |r| - 6371 km max %.1f km (plausible: %s)\n",
               (b - 1) * 1e6, sqrt(cres / nfix) * 299792458.0, alt_dev_max / 1000, alt_dev_max < 25000 ? "yes" : "NO");
        printf("  satellites per fix:");
        for (int i = 4; i <= 16; i++) if (nsv_hist[i]) printf(" %d:%d", i, nsv_hist[i]);
        printf("\n");
    } else {
        printf("\n");
    }
    (void)last_t;
    return sessions;
}

int main(int argc, char **argv)
{
    int since = 0, drain = 0, warm = 0, stale = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--since-convention")) since = 1;
        else if (!strcmp(argv[i], "--drain-tick")) drain = 1;
        else if (!strcmp(argv[i], "--warm")) warm = 1;
        else if (!strcmp(argv[i], "--stale")) { warm = 1; stale = 1; }  /* saved orbits 5 h older than the log */
        else path = argv[i];
    }
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f) { fprintf(stderr, "usage: replay1390 gpslog.txt [--since-convention] [--drain-tick] [--warm]\n"); return 2; }
    if (!warm) { run(f, since, drain, NULL, NULL); fclose(f); return 0; }

    /* pass 1: cold, as logged; capture the state at the end (what the unit would have saved) */
    static struct gst cap;
    memset(&cap, 0, sizeof(cap));
    printf("--- pass 1: cold (as recorded)\n");
    int ns = run(f, since, drain, NULL, &cap);
    double cold[MAXSESS]; int coldn[MAXSESS];
    memcpy(cold, g_ttff, sizeof(cold)); memcpy(coldn, g_nsess_fix, sizeof(coldn));

    /* the state round-trips through the file format */
    static uint8_t img[GST_FILE_MAX];
    static struct gst back;
    int len = gst_serialize(&cap, img, sizeof(img));
    int ok = len > 0 && gst_parse(&back, img, len) == 0 && !memcmp(&back, &cap, sizeof(cap));
    int ne = 0, na = 0;
    for (int p = 1; p < GNAV_NSAT; p++) { ne += !!(cap.eph_mask & (1u << p)); na += !!(cap.alm_mask & (1u << p)); }
    uint8_t order[33];
    int nord = gst_order(&back, order);
    printf("state: %d B (round trip %s), %d ephemerides, %d almanac, position %s, nco %s (%+.0f, %d fixes), "
           "%d satellites ranked up\n", len, ok ? "OK" : "FAILED", ne, na, cap.pos_valid ? "yes" : "no",
           cap.nco_valid ? "yes" : "no", cap.nco, cap.nco_n, nord);
    if (g_sign_n)
        printf("Doppler sign test over %d fixes: offset spread %.0f (sign +1) vs %.0f (sign -1) NCO units -> %+d\n",
               g_sign_n, g_sign_spread[0] / g_sign_n, g_sign_spread[1] / g_sign_n,
               g_sign_spread[0] <= g_sign_spread[1] ? 1 : -1);

    /* pass 2: every session again with the state preloaded (ephemerides from the end of the log: the same
     * broadcast set, i.e. a restart within its validity) */
    if (stale)
        for (int p = 1; p < GNAV_NSAT; p++) { back.eph[p].toe -= 5 * 3600.0; back.eph[p].toc -= 5 * 3600.0; }
    rewind(f);
    printf("--- pass 2: warm (state preloaded%s)\n", stale ? ", ephemerides made 5 h stale" : "");
    run(f, since, drain, &back, NULL);
    fclose(f);
    printf("--- time to first fix per session (log s since GPS start; acquisition itself is not modelled)\n");
    for (int i = 0; i < ns && i < MAXSESS; i++)
        if (cold[i] >= 0 || g_ttff[i] >= 0)
            printf("session %d: cold %s%.1f s (%d fixes)  warm %s%.1f s (%d fixes)\n", i + 1,
                   cold[i] < 0 ? "none " : "", cold[i], coldn[i], g_ttff[i] < 0 ? "none " : "", g_ttff[i], g_nsess_fix[i]);
    return 0;
}
