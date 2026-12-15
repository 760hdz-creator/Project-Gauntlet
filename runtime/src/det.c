/* Deterministic mode: the base for netplay (lockstep), where every machine runs the same frames from the same inputs.
 *
 * GT_DET=1 turns it on (netplay turns it on by itself). Guest time then follows scheduler rounds instead of the host
 * clock (sched.c), DSOUND mixes on guest time (dsound.c), KeTickCount and KeQuerySystemTime follow guest time
 * (kernel.c). This file holds the per-frame hook and the checks used to prove two runs match:
 *   GT_DETHASH=<n>     log "[det] f=<frame> ..." hashes of guest RAM every n frames (compare two logs line by line)
 *   GT_DETDUMP=<f,...> write out/detdump_f<frame>.bin (all 64 MB of guest RAM) at those frames, for diffing
 *   GT_DETEPOCH=<n>    the date the guest sees at time 0, FILETIME units (default 2026-01-01)
 *   GT_DETWATCH=<hex,...> log every change of these guest dwords: frame, guest time, the thread whose slice changed it
 *                      and its return address (find what writes a value that differs between machines)
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

extern uint64_t g_det_epoch;   /* kernel.c */
void dsound_det_pump(void);    /* dsound.c */
void net_round(void);          /* net.c */
void net_frame_end(uint32_t frame);
uint32_t g_det_frame;          /* frames ended since boot (deterministic mode) */

static uint32_t hash_every;
static uint32_t dump_at[16];
static int ndump;
static uint32_t watch_at[8], watch_val[8];
static int nwatch;

void det_init(void) {
    const char *e = getenv("GT_DET");
    if (e && *e == '1') g_det = 1;
    if (!g_det) return;
    e = getenv("GT_DETEPOCH");
    g_det_epoch = e ? strtoull(e, NULL, 10) : 134116992000000000ull;   /* 2026-01-01 00:00 UTC */
    e = getenv("GT_DETHASH");
    hash_every = e ? (uint32_t)atoi(e) : 0;
    e = getenv("GT_DETDUMP");
    while (e && *e && ndump < 16) {
        dump_at[ndump++] = (uint32_t)strtoul(e, (char **)&e, 10);
        while (*e == ',' || *e == ' ') e++;
    }
    e = getenv("GT_DETWATCH");
    while (e && *e && nwatch < 8) {
        watch_at[nwatch] = (uint32_t)strtoul(e, (char **)&e, 16);
        watch_val[nwatch] = 0;
        nwatch++;
        while (*e == ',' || *e == ' ') e++;
    }
    /* The game's object culling (lift.py patch on 94A80) decides which objects it updates, so it must not follow this
     * machine's screen shape or camera zoom: every peer culls for the widest view the renderer allows (g_wide <= 3)
     * and for a zoom of 2. The draw distance (g_cull_far, GT_DRAWDIST) is a session setting. */
    { extern float g_cull_x, g_cull_zoom; g_cull_x = 1.0f / 3.0f; g_cull_zoom = 0.5f; }
    LOG("[det] deterministic mode on (hash every %u frames, %d dumps)\n", hash_every, ndump);
}

/* sched.c: after each guest slice (GT_DETWATCH) */
void det_slice_end(uint32_t kthread, uint32_t eip_hint) {
    for (int i = 0; i < nwatch; i++) {
        uint32_t v = RD32(watch_at[i]);
        if (v == watch_val[i]) continue;
        LOG("[det] watch %08X: %08X -> %08X f=%u t=%.4f thread %08X ret %08X\n", watch_at[i], watch_val[i], v, g_det_frame,
            sched_now_100ns() / 1e7, kthread, eip_hint);
        watch_val[i] = v;
    }
}
int det_watching(void) { return nwatch; }

void det_round(void) {
    dsound_det_pump();
    net_round();
}

/* Guest RAM hashes: all of RAM, the XBE's data + BSS (game globals, players at BB4F60), and the heap. */
static void det_hash_log(uint32_t f) {
    uint64_t all = XXH3_64bits(g_mem, RAM_SIZE);
    uint64_t data = XXH3_64bits(g_mem + 0x116320, 0xADC3FC);
    uint64_t heap = XXH3_64bits(g_mem + 0xC00000, 0x3F00000 - 0xC00000);
    uint64_t players = XXH3_64bits(g_mem + 0xBB4F60, 4 * 0x6140);
    LOG("[det] f=%u t=%.3f all %016llX data %016llX heap %016llX players %016llX\n", f, sched_now_100ns() / 1e7,
        (unsigned long long)all, (unsigned long long)data, (unsigned long long)heap, (unsigned long long)players);
}

uint64_t det_state_hash(void) { return XXH3_64bits(g_mem + 0x116320, 0xADC3FC); }

/* lift.py SOURCE_PATCHES: 95FB0 calls this once per frame, when it stores the frame's time ([148218]). */
void gt_frame_end(void) {
    if (!g_det) return;
    uint32_t f = ++g_det_frame;
    if (hash_every && f % hash_every == 0) det_hash_log(f);
    for (int i = 0; i < ndump; i++) {
        if (dump_at[i] != f) continue;
        char path[64];
        snprintf(path, sizeof path, "out/detdump_f%05u.bin", f);
        FILE *o = fopen(path, "wb");
        if (o) { fwrite(g_mem, 1, RAM_SIZE, o); fclose(o); LOG("[det] dumped %s\n", path); }
    }
    net_frame_end(f);
}
