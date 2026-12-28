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
#include "rb.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

extern uint64_t g_det_epoch;   /* kernel.c */
void dsound_det_pump(void);    /* dsound.c */
void net_round(void);          /* net.c */
void net_frame_end(uint32_t frame);
extern int g_net_rb;
uint8_t g_page_w[(1u << 20) + 8];   /* x86rt.h: pages written since the last saved state (rb.c) */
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
     * machine's screen shape or camera zoom. Here: the widest view the renderer allows (g_wide <= 3) and a zoom of 2. Netplay
     * replaces it each frame by the widest view a player has (net.c view_apply). The draw distance (g_cull_far, GT_DRAWDIST) is a session setting. */
    { extern float g_cull_x, g_cull_zoom; g_cull_x = 1.0f / 3.0f; g_cull_zoom = 0.5f; }
    rb_init();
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
uint64_t det_game_hash(void);
static void det_hash_log(uint32_t f) {
    uint64_t all = XXH3_64bits(g_mem, RAM_SIZE);
    uint64_t data = XXH3_64bits(g_mem + 0x116320, 0xADC3FC);
    uint64_t heap = XXH3_64bits(g_mem + 0xC00000, 0x3F00000 - 0xC00000);
    uint64_t players = XXH3_64bits(g_mem + 0xBB4F60, 4 * 0x6140);
    LOG("[det] f=%u t=%.3f all %016llX data %016llX heap %016llX players %016llX game %016llX\n", f, sched_now_100ns() / 1e7,
        (unsigned long long)all, (unsigned long long)data, (unsigned long long)heap, (unsigned long long)players, (unsigned long long)det_game_hash());
}

/* rollback: the hash two PCs compare. Not in it: what only the drawing writes, which frames played again skip (sDrawGeom's variables and
 * vertex scratch, Direct3D's place in the push buffer and its time stamps). */
uint64_t det_game_hash(void) {
    static const uint32_t draws[][2] = { {0x12F730, 0x12F764}, {0x12F974, 0x12F97C}, {0x130498, 0x13049C}, {0x13198C, 0x1319B0},
        {0x131EA0, 0x1320C0} /* the C library's open files (_iob[3..19]): holds the address of a file's buffer, which depends on the textures loaded */,
        /* the list of texts to draw (counts, 4 KB of letters, 500 entries of 0x2C): the HD HUD leaves out some of the game's */
        {0x1418C8, 0x1418CC}, {0x14195C, 0x141960}, {0x141968, 0x14196C}, {0x14198C, 0x141990}, {0x1419D0, 0x147FC0},
        {0x14EAD0, 0x14EB60}, {0x14EC58, 0x14F120}, {0x150900, 0x150940},
        {0x150AD0, 0x150B80}, {0x150BB0, 0x150BB4}, {0x150F30, 0x150FB0} /* textures in video memory (pb_texture.obj) */, {0x159500, 0x159700}, {0xB88640, 0xB88650}, {0xB88910, 0xB88924},
        {0xB8A108, 0xB8A10C} /* count of 2D pieces drawn: smaller with the HD HUD, which leaves out some of the game's */ };   /* found with GT_RBFIND=1 (rb.c) */
    enum { ND = sizeof draws / sizeof draws[0] };
    uint64_t h[ND + 2]; int n = 0; uint32_t at = 0x116320;
    for (int i = 0; i < ND; i++) { h[n++] = XXH3_64bits(g_mem + at, draws[i][0] - at); at = draws[i][1]; }
    h[n++] = XXH3_64bits(g_mem + at, 0xBF271C - at); h[n++] = sched_now_100ns();
    return XXH3_64bits(h, 8 * (size_t)n);
}

uint64_t det_state_hash(void) { return det_game_hash(); }   /* lockstep: the HD HUD may differ there too */

static void det_dump(uint32_t f) {
    for (int i = 0; i < ndump; i++) {
        if (dump_at[i] != f) continue;
        char path[64];
        { extern int g_net; const char *n = getenv("GT_NETHDDN"); snprintf(path, sizeof path, "out/detdump_f%05u%s%s.bin", f, g_net ? "_n" : "", g_net ? (g_net == 1 ? "host" : n && *n ? n : "guest") : ""); }
        FILE *o = fopen(path, "wb");
        if (o) { fwrite(g_mem, 1, RAM_SIZE, o); fclose(o); LOG("[det] dumped %s\n", path); }
    }
}

/* rollback in netplay (rb.c): a state was saved at the end of frame f, maybe not for the last time; its hashes are logged once it is
 * confirmed. A dump is written each time: the last one counts. */
static char kept[16][200]; static uint32_t kept_f[16];
void det_rb_keep(uint32_t f) {
    det_dump(f);
    if (!hash_every || f % hash_every) return;
    static int blocks = -1; if (blocks < 0) { const char *e = getenv("GT_NETBLOCKS"); blocks = e && *e ? atoi(e) : 0; }
    if (blocks) {   /* test: out/rbblk/<frame>_<n>.bin, a hash of every 256 bytes of the game's data, to find what differs */
        char p[64]; snprintf(p, sizeof p, "out/rbblk/%u_%d.bin", f, blocks); FILE *o = fopen(p, "wb");
        if (o) { static uint32_t b[(0xBF2720 - 0x116300) / 256 + 1]; uint32_t n = 0; for (uint32_t a = 0x116300; a < 0xBF2720; a += 256) b[n++] = (uint32_t)XXH3_64bits(g_mem + a, 256); fwrite(b, 4, n, o); fclose(o); }
    }
    int i = (int)(f / hash_every % 16);
    kept_f[i] = f;
    snprintf(kept[i], sizeof kept[i], "[det] f=%u t=%.3f all %016llX data %016llX heap %016llX players %016llX\n", f, sched_now_100ns() / 1e7,
             (unsigned long long)XXH3_64bits(g_mem, RAM_SIZE), (unsigned long long)det_game_hash(),
             (unsigned long long)XXH3_64bits(g_mem + 0xC00000, 0x3F00000 - 0xC00000), (unsigned long long)XXH3_64bits(g_mem + 0xBB4F60, 4 * 0x6140));
}
void det_rb_say(uint32_t confirmed) {
    for (;;) {
        int b = -1;
        for (int i = 0; i < 16; i++) if (kept_f[i] && kept_f[i] <= confirmed && (b < 0 || kept_f[i] < kept_f[b])) b = i;
        if (b < 0) return;
        LOG("%s", kept[b]); kept_f[b] = 0;
    }
}

/* lift.py SOURCE_PATCHES: 95FB0 calls this once per frame, when it stores the frame's time ([148218]). */
void gt_frame_end(void) {
    if (!g_det) return;
    uint32_t f = ++g_det_frame;
    if (g_net_rb) { rb_frame_over(); return; }   /* hashes and dumps: when the frame is confirmed (det_rb_keep) */
    if (hash_every && f % hash_every == 0 && !g_rb_taken_back) det_hash_log(f);
    det_dump(f);
    net_frame_end(f);
    if (g_rb) rb_frame_over();
}
