/* Host test: feed a captured raw nuvi 52 GPS RX log (as written by the
 * unit's "gps start <rawfile>") through the on-device navigation code
 * (apps/examples/nuvigps/gps_nav.c) and print the fixes.  "-" instead of a
 * log runs a built-in simulation (Greenwich).
 *   make -C tools/gpsnav_host && tools/gpsnav_host/test_nav LOG.bin [every]
 *   tools/gpsnav_host/test_nav -
 */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "gps_nav.h"

static struct gnav g_n;

static int sim_run(void)
{
    gnav_init(&g_n);
    for (int k = 0; k < 120; k++) {
        gnav_sim(&g_n, 51.4769, -0.0005, 46.0, 2446, 160000.0 + k);
        if (k % 10 == 9) {
            struct gnav_fix *f = &g_n.fix;
            int trk = 0;
            for (int p = 1; p < GNAV_NSAT; p++) trk += g_n.sat[p].tracked;
            printf("t %3d tracked %2d fix %d nsv %2d  %.6f %.6f %.1f  rms %.1f HDOP %.2f\n", k + 1, trk, f->valid,
                   f->nsv, f->lat, f->lon, f->alt, f->rms, f->hdop);
        }
    }
    for (int p = 1; p < GNAV_NSAT; p++)
        if (g_n.sat[p].el_valid)
            printf("PRN %2d az %5.1f el %5.1f cn0 %d used %d\n", p, g_n.sat[p].az, g_n.sat[p].el, g_n.sat[p].cn0, g_n.sat[p].used);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: test_nav LOG.bin [every]   (raw GPS RX log)\n"
                        "       test_nav -                 (built-in simulation)\n");
        return 2;
    }
    if (argv[1][0] == '-') return sim_run();
    FILE *f = fopen(argv[1], "rb");
    int every = argc > 2 ? atoi(argv[2]) : 20;
    static unsigned char buf[1 << 22];
    size_t len, off;
    unsigned last = 0;

    if (!f) { perror(argv[1]); return 1; }
    len = fread(buf, 1, sizeof(buf), f);
    gnav_init(&g_n);
    for (off = 0; off < len; off += 37) {           /* odd chunks: test the framer */
        size_t k = len - off < 37 ? len - off : 37;
        gnav_feed(&g_n, buf + off, (int)k, NULL, NULL);
        if (g_n.fixes != last) {
            last = g_n.fixes;
            if (every <= 1 || g_n.fixes % every == 1) {
                struct gnav_fix *x = &g_n.fix;
                printf("epoch %4u fix %4u  %d SVs  %.6f %.6f alt %6.1f  TOW %.3f week %d  rms %.1f  "
                       "HDOP %.2f VDOP %.2f  v %.2f m/s\n", g_n.epochs, g_n.fixes, x->nsv, x->lat, x->lon,
                       x->alt, x->tow, x->week, x->rms, x->hdop, x->vdop, x->speed);
            }
        }
    }
    printf("epochs %u packets %u badck %u fixes %u first fix at epoch %u almanacs %d\n",
           g_n.epochs, g_n.packets, g_n.badck, g_n.fixes, g_n.first_fix_epoch, g_n.nalm);
    for (int p = 1; p < GNAV_NSAT; p++) {
        struct gnav_sat *s = &g_n.sat[p];
        if (s->alm.valid && s->eph.valid) {
            double a[3], b[3];
            gnav_sv_pos(&s->alm, g_n.tow, a); gnav_sv_pos(&s->eph, g_n.tow, b);
            printf("  PRN %2d almanac vs ephemeris position: %.1f km apart\n", p,
                   sqrt((a[0]-b[0])*(a[0]-b[0])+(a[1]-b[1])*(a[1]-b[1])+(a[2]-b[2])*(a[2]-b[2]))/1e3);
        }
    }
    for (int p = 1; p < GNAV_NSAT; p++) {
        struct gnav_sat *s = &g_n.sat[p];
        if (!s->seen_epoch) continue;
        printf("PRN %2d cn0 %2d sf %3u eph %d  az %5.1f el %5.1f  dop %7.1f\n", p, s->cn0, s->subframes,
               s->eph.valid, s->el_valid ? s->az : -1, s->el_valid ? s->el : -99, s->doppler);
    }
    return 0;
}
