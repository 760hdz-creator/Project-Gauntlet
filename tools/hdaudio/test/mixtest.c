/* Runs the game's real mixer (runtime/src/dsound.c, with hdaudio.c beside it) without the game. Built twice by mixtest.py: with
 * the current dsound.c, and with an older one (-DOLD) as the reference for "HD audio off changes nothing". */
#include DSOUND
#include <stdio.h>
uint8_t *g_mem; int g_rs_gen, g_det = 1, g_log_kernel;
uint64_t g_now;
uint32_t mem_alloc(uint32_t n, uint32_t a) { static uint32_t at = 0x1000000; at = (at + a - 1) / a * a; uint32_t r = at; at += n; return r; }
uint32_t karea_alloc(uint32_t n) { return mem_alloc(n, 16); }
uint64_t sched_now_100ns(void) { return g_now; }
void rt_fatal(const char *f, ...) { printf("fatal: %s\n", f); fflush(stdout); _exit(3); }
void sched_time_read(void) {}
void sched_maybe_yield(void) {}
uint32_t handle_object(uint32_t h) { (void)h; return 0; }
void achv_mix(float *o, int n, float g) { (void)o; (void)n; (void)g; }

#define X __declspec(dllexport)
X void t_init(void) {
    g_mem = VirtualAlloc(NULL, 1u << 28, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    InitializeCriticalSection(&g_lock); dsound_volumes();
}
X void t_settings(const char *kv) { _putenv(kv); g_rs_gen++; dsound_volumes(); }
X void t_write(uint32_t at, const void *p, uint32_t n) { memcpy(g_mem + at, p, n); }
X int t_voice(uint32_t data, uint32_t bytes, uint32_t rate) {
    Voice *v = &g_voices[g_nvoices]; memset(v, 0, sizeof *v); v->guest = g_nvoices + 1; v->fmt = (Fmt){ 0x69, 1, 36, 4, rate }; v->adpcm_block = -1; v->data = data; v->bytes = bytes;
#ifndef OLD
    hda_reset(&g_hd[g_nvoices]);
#endif
    return g_nvoices++;
}
static void call(uint32_t va, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {        /* through the API the game uses */
    X86Context c; memset(&c, 0, sizeof c); c.esp = 0x10000; WR32(c.esp, 0);
    WR32(c.esp + 4, a0); WR32(c.esp + 8, a1); WR32(c.esp + 12, a2); WR32(c.esp + 16, a3); dsound_hle(&c, va);
}
X void t_play(int i, int loop) { call(0xD5A62, i + 1, 0, 0, (loop ? 1 : 0) | 2); }
X void t_data(int i, uint32_t data, uint32_t bytes) { call(0xD6295, i + 1, data, bytes, 0); }
X void t_volume(int i, int v, int l, int r) { g_voices[i].volume = v; g_voices[i].bin_vol[0] = l; g_voices[i].bin_vol[1] = r; }
X void t_freq(int i, uint32_t f) { g_voices[i].freq = f; }
X void t_silence(void) { for (int i = 0; i < g_nvoices; i++) g_voices[i].playing = 0; }
X double t_pos(int i) { return g_voices[i].playing ? g_voices[i].pos : -1; }
X void t_mix(int16_t *o, int n) { mix(o, n); g_now += n * 10000000ull / 48000; }
#ifndef OLD
X int t_on(void) { return hda_on(); }
X int t_tune(int i) { return g_hd[i].m > .99f ? g_hd[i].tune : -1; }
X int t_snd(int i) { return g_hd[i].snd; }
#endif
