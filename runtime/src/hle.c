/* Host implementations of guest library functions (recomp/hle.txt).
 * XPP input: the game sees GT_PADS gamepads (default 1) on ports 0..N-1, fed by the host's controllers (pad_sdl.c)
 * (and the keyboard once there is a window).
 */
#include <windows.h>
#include <shlwapi.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rt.h"
#include "rb.h"
int fam_input(int port, uint16_t buttons, const uint8_t *analog, int16_t lx, int16_t ly);   /* familiar.c */

/* stdcall return: pop return address + nargs, set eax */
static void ret_std(X86Context *c, int nargs, uint32_t eax) {
    c->eax = eax;
    c->esp += 4 + 4 * nargs;
}

/* ---- host gamepads: SDL3 (every controller SDL knows, see pad_sdl.c); on Windows without SDL3.dll, XInput (loaded
 * dynamically so the exe runs without it) ---- */
static uint32_t (*host_xinput_get_state)(uint32_t, HostState *);
static uint32_t (*host_xinput_set_state)(uint32_t, uint16_t *);   /* XINPUT_VIBRATION: left, right */

static void host_xinput_init(void) {
    static int done;
    if (done++) return;
    { const char *e = getenv("GT_NOHOSTPAD"); if (e && *e == '1') return; }   /* test aid: scripted input only */
    if (pad_sdl_init()) {
        host_xinput_get_state = pad_sdl_get_state;
        host_xinput_set_state = pad_sdl_set_state;
        return;
    }
    HMODULE m = LoadLibraryA("xinput1_4.dll");
    if (!m) m = LoadLibraryA("xinput9_1_0.dll");
    if (m) host_xinput_get_state = (void *)GetProcAddress(m, "XInputGetState");
    if (m) host_xinput_set_state = (void *)GetProcAddress(m, "XInputSetState");
}

#define PAD_HANDLE 0x7A000000u   /* port in low bits */
#define ERROR_DEVICE_NOT_CONNECTED_ 1167

static uint32_t packet;
int net_active(void); int net_players(void); void net_pad(int port, uint8_t *pad20);   /* net.c */

/* ---- scripted input: GT_INPUT="t:button[:hold[:port]],..." (guest seconds; hold default 0.2; port 1-4, default 1) ----
 * buttons: up down left right start back a b x y black white lt rt lthumb rthumb,
 * left stick: su sd sl sr (full deflection); right stick: ru rd rl rr; host LB/RB (L1/R1): lb rb;
 * "exit" = test cheat (player 0 stands on an exit, see 0x51100);
 * "rs" = the F1 key (opens / closes RECOMP SETTINGS), works without window focus;
 * "t:exit:hold:NUM" picks the exit numbered NUM (hex, e.g. 702 = Tower pad III) instead of the nearest.
 * "@VA[:min]" (VA = a function listed in recomp/hooks.txt) is an anchor: the times of the events after it count
 * from the first call of that function after the previous anchor fired, and at least min seconds after it (or
 * after t=0 for the first anchor); until then those events are inactive. "@f:text[:min]" fires instead when the
 * game opens a file whose guest path contains text (case-insensitive). */
typedef struct { double t, hold; uint16_t digital, host; int analog; int stick; int cheat; int anchor; int port; int rs; } ScriptEv;
static ScriptEv script[8192];
static int n_script = -1;
typedef struct { uint32_t va; double t, min; int armed, fired; char file[48]; } Anchor;
static Anchor anchors[256];
static int n_anchors;

static void script_init(void) {
    n_script = 0;
    const char *e = getenv("GT_INPUT");
    if (!e) return;
    static char buf[1 << 18];
    if (*e == '@') {   /* GT_INPUT=@file: read the events from a file (environment strings stop at 32767 chars) */
        FILE *f = fopen(e + 1, "rb");
        size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f) fclose(f);
        buf[n] = 0;
        if (!f) LOG("[input] cannot open %s\n", e + 1);
    } else {
        strncpy(buf, e, sizeof buf - 1);
        buf[sizeof buf - 1] = 0;
    }
    int anchor = -1;
    for (char *tok = strtok(buf, ","); tok && n_script < 8192; tok = strtok(NULL, ",")) {
        char name[16] = {0};
        double t = 0, hold = 0.2;
        unsigned va;
        double min = 0;
        char fname[48];
        if (!strncmp(tok, "@f:", 3) && sscanf(tok + 3, "%47[^:]:%lf", fname, &min) >= 1 && n_anchors < 256) {
            anchors[n_anchors] = (Anchor){0, 0, min, n_anchors == 0, 0, {0}};
            strcpy(anchors[n_anchors].file, fname);
            anchor = n_anchors++;
            continue;
        }
        if (tok[0] == '@' && sscanf(tok + 1, "%x:%lf", &va, &min) >= 1 && n_anchors < 256) {
            anchors[n_anchors] = (Anchor){va, 0, min, n_anchors == 0, 0, {0}};
            anchor = n_anchors++;
            continue;
        }
        int port = 1;
        if (sscanf(tok, "%lf:%15[a-z]:%lf:%d", &t, name, &hold, &port) < 2) continue;
        static const char *dn[] = {"up", "down", "left", "right", "start", "back", "lthumb", "rthumb"};
        static const char *an[] = {"a", "b", "x", "y", "black", "white", "lt", "rt"};
        ScriptEv *ev = &script[n_script];
        static const char *sn[] = {"su", "sd", "sl", "sr", "ru", "rd", "rl", "rr"};
        ev->t = t; ev->hold = hold; ev->digital = 0; ev->host = 0; ev->analog = -1; ev->stick = -1; ev->cheat = 0;
        ev->rs = !strcmp(name, "rs");
        ev->anchor = anchor;
        ev->port = port - 1;
        if (!strcmp(name, "exit")) {   /* "t:exit[:hold[:NUM]]": NUM (hex) = exit number to touch, default nearest */
            unsigned num = 0;
            ev->port = 0;
            ev->cheat = sscanf(tok, "%*f:%*[a-z]:%*f:%x", &num) == 1 ? (int)(0x10000 | num) : 1;
        }
        for (int i = 0; i < 8; i++) if (!strcmp(name, dn[i])) ev->digital = (uint16_t)(1u << i);
        for (int i = 0; i < 8; i++) if (!strcmp(name, an[i])) ev->analog = i;
        for (int i = 0; i < 8; i++) if (!strcmp(name, sn[i])) ev->stick = i;
        if (!strcmp(name, "lb")) ev->host = 0x0100;
        if (!strcmp(name, "rb")) ev->host = 0x0200;
        if (!strcmp(name, "rclick")) ev->host = 0x0080;   /* the host pad's right stick click (item wheel: favourite) */
        if (ev->digital || ev->host || ev->analog >= 0 || ev->stick >= 0 || ev->cheat || ev->rs) n_script++;
        else LOG("[input] unknown button '%s'\n", name);
    }
    LOG("[input] %d scripted events, %d anchors\n", n_script, n_anchors);
}

static void anchor_event(uint32_t va, const char *path) {
    if (n_script < 0) script_init();
    for (int i = 0; i < n_anchors; i++) {
        if (!anchors[i].armed || anchors[i].fired) continue;
        if (path ? !anchors[i].file[0] || !StrStrIA(path, anchors[i].file) : anchors[i].va != va) continue;
        double now = sched_now_100ns() / 1e7;
        if (now < (i ? anchors[i - 1].t : 0) + anchors[i].min) continue;
        anchors[i].fired = 1;
        anchors[i].t = sched_now_100ns() / 1e7;
        if (i + 1 < n_anchors) anchors[i + 1].armed = 1;
        LOG("[input] anchor %d (@%s) at t=%.1f\n", i, path ? anchors[i].file : "hook", anchors[i].t);
    }
}

/* entry hook (recomp/hooks.txt): fires the armed anchor on this VA and arms the next one */
void x86_hook(X86Context *c, uint32_t va) {
    if (va == 0x667E0) {   /* damage_player(player, float amount, ...): GT_DMGLOG=1 logs each hit (60 fps research) */
        static int on = -1;
        if (on < 0) on = getenv("GT_DMGLOG") != NULL;
        if (on) {
            uint32_t ab = RD32(c->esp + 8); float amt; memcpy(&amt, &ab, 4);
            LOG("[dmg] t=%.2f amount %.1f enemy %08X caller %X\n", sched_now_100ns() / 1e7, amt,
                c->edi, RD32(c->esp));
        }
        return;
    }
    if (va == 0x343E0) {   /* CritterUpdateHealthMeter(esi = critter): meter id short at +0x44C, health float +0x4B0.
                            * GT_BOSSHP=<n> (test cheat): clamp the health of critters with a meter (bosses) to n. */
        static double cap = -2;
        if (cap == -2) { const char *e = getenv("GT_BOSSHP"); cap = e ? atof(e) : -1; }
        if (cap >= 0 && (int16_t)RD16(c->esi + 0x44C) >= 0) {
            uint32_t hb = RD32(c->esi + 0x4B0); float hp; memcpy(&hp, &hb, 4);
            if (hp > cap) {
                static int logged;
                if (!logged++) LOG("[cheat] boss %08X health %.0f -> %.0f\n", c->esi, hp, cap);
                float f = (float)cap; memcpy(&hb, &f, 4); WR32(c->esi + 0x4B0, hb);
            }
        }
        return;
    }
    if (va == 0x1B8B0 || va == 0x1B670 || va == 0x1B980 || va == 0x872A0 || va == 0x85990) {   /* caption trace */
        static int on = -1;
        if (on < 0) on = getenv("GT_TEXTLOG") != NULL;   /* debug: caption / speech trace */
        if (!on) return;
        static int n;
        if (va == 0x872A0) {   /* speech state: timer [137BF8], id [137BFC], player [129C20], [137C00], [137C04] */
            static uint32_t last[5];
            uint32_t cur[5] = {RD32(0x137BF8), RD32(0x137BFC), RD32(0x129C20), RD32(0x137C04), RD32(0x129C2C)};
            if (memcmp(cur + 1, last + 1, 16) || ((cur[0] != 0) != (last[0] != 0)))
                LOG("[caption] speech t=%.1f timer %.2f id %X player %d c04 %X c2c %X\n", sched_now_100ns() / 1e7,
                    *(float *)&cur[0], cur[1], (int)cur[2], cur[3], cur[4]);
            memcpy(last, cur, sizeof cur);
        }
        if (va != 0x872A0 && n++ < 200) {
            char str[64] = "";
            uint32_t a0 = RD32(c->esp + 4);
            if (a0 > 0x10000 && a0 < 0x4000000) { memcpy(str, g_mem + a0, 63); for (int i = 0; i < 63; i++) if (str[i] && (str[i] < 32 || str[i] > 126)) str[i] = '.'; }
            LOG("[caption] %X t=%.1f args %08X %08X %08X %08X \"%s\"\n", va, sched_now_100ns() / 1e7, a0,
                RD32(c->esp + 8), RD32(c->esp + 12), RD32(c->esp + 16), str);
        }
        return;
    }
    if (va == 0x20B80 || va == 0x20E00 || va == 0x95B00) {   /* text trace: each distinct (va, args, string) once */
        static int on = -1;
        if (on < 0) on = getenv("GT_TEXTLOG") != NULL;
        if (!on) return;
        static uint32_t seen[512][3];
        static int ns;
        uint32_t a[6];
        for (int i = 0; i < 6; i++) a[i] = RD32(c->esp + 4 + i * 4);
        char str[48] = "";
        for (int i = 0; i < 6 && !str[0]; i++)
            if (a[i] > 0x10000 && a[i] < 0x4000000 && g_mem[a[i]] >= 32 && g_mem[a[i]] < 127) {
                int k = 0;
                while (k < 47 && g_mem[a[i] + k] >= 32 && g_mem[a[i] + k] < 127) { str[k] = g_mem[a[i] + k]; k++; }
                str[k] = 0;
                if (k < 2) str[0] = 0;
            }
        uint32_t h = 2166136261u;
        for (const char *q = str; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
        int dup = 0;
        for (int i = 0; i < ns; i++) if (seen[i][0] == va && seen[i][1] == h && seen[i][2] == a[0]) { dup = 1; break; }
        if (!dup && ns < 512) {
            seen[ns][0] = va; seen[ns][1] = h; seen[ns][2] = a[0]; ns++;
            LOG("[text] %X t=%.1f ecx %08X args %08X %08X %08X %08X %08X %08X \"%s\"\n", va, sched_now_100ns() / 1e7,
                c->ecx, a[0], a[1], a[2], a[3], a[4], a[5], str);
        }
        return;
    }
    if (va == 0x77490) {   /* do_player_select: player states (+0xE8) and select-screen flags, logged on change */
        static uint32_t last[6] = {9, 9, 9, 9, 9, 9};
        uint32_t cur[6];
        for (int i = 0; i < 4; i++) cur[i] = RD32(0xBB4F60 + i * 0x6140 + 0xE8);
        cur[4] = RD32(0x136F84); cur[5] = RD32(0x136F7C);
        {   /* slot animation table 136D60 + i*0x84: +0x18 blit, +0x1C state, +0x20 frame */
            static uint32_t ls[4][3];
            for (int i = 0; i < 4; i++) {
                uint32_t b = 0x136D60 + i * 0x84, v[3] = {RD32(b + 0x18), RD32(b + 0x1C), RD32(b + 0x20)};
                if (v[0] != ls[i][0] || v[1] != ls[i][1])
                    LOG("[select] t=%.1f slot %d blit %08X state %X frame %X\n", sched_now_100ns() / 1e7, i, v[0], v[1], v[2]);
                memcpy(ls[i], v, sizeof v);
            }
        }
        {   /* player 1's class under the cursor (+0x10, the number useable_class 74E70 tests) and the unlock word (+0xBF0) */
            static uint32_t lc = 0xFFFFFFFFu;
            uint32_t c = RD32(0xBB4F60 + 0x10) | (uint32_t)RD16(0xBB4F60 + 0xBF0) << 16;
            if (c != lc) { lc = c; LOG("[select] t=%.1f p1 class %u type %u unlock word %04X\n", sched_now_100ns() / 1e7, c & 0xFFFF, RD32(0xBB4F60 + 0x8), c >> 16); }
        }
        if (memcmp(cur, last, sizeof cur)) {
            LOG("[select] t=%.1f e8 %X %X %X %X  f84 %X f7c %X\n", sched_now_100ns() / 1e7, cur[0], cur[1], cur[2], cur[3], cur[4], cur[5]);
            memcpy(last, cur, sizeof cur);
        }
        return;
    }
    if (va == 0x1BEA0) {   /* DoGoodWizard: level id, caption sound [133C20], timer [133C4C], [134128], [13412C], [BED368] */
        static uint32_t last[6];
        uint32_t cur[6] = {RD32(0xBED088), RD32(0x133C20), RD32(0x134128), RD32(0xBED368), RD32(0x133CBC), RD32(0x13412C)};
        if (memcmp(cur, last, 20))
            LOG("[wiz] t=%.1f level %X snd %X 134128 %X d368 %X cbc %X 13412c %08X\n", sched_now_100ns() / 1e7,
                cur[0], cur[1], cur[2], cur[3], cur[4], cur[5]);
        memcpy(last, cur, sizeof cur);
        return;
    }
    if (va == 0x88E60 || va == 0x892D0 || va == 0x89720 || va == 0x256E0) {   /* help/event-camera trace */
        static double lt[4] = {-99, -99, -99, -99};
        int k = va == 0x88E60 ? 0 : va == 0x892D0 ? 1 : va == 0x89720 ? 2 : 3;
        double now = sched_now_100ns() / 1e7;
        if (now - lt[k] > 2.0) {
            LOG("[help] %X t=%.1f args %08X %08X %08X %08X\n", va, now, RD32(c->esp + 4), RD32(c->esp + 8),
                RD32(c->esp + 12), RD32(c->esp + 16));
            lt[k] = now;
        }
        return;
    }
    if (va == 0x945F0 || va == 0x946F0 || va == 0x94690 || va == 0x946C0) {   /* blit creation: callers, first time each */
        static uint32_t seen[1024];
        static int ns;
        uint32_t ret = RD32(c->esp), key = ret ^ (va << 20);
        int dup = 0;
        for (int i = 0; i < ns; i++) if (seen[i] == key) { dup = 1; break; }
        if (!dup && ns < 1024) {
            seen[ns++] = key;
            uint32_t r2 = 0;
            for (uint32_t a = c->esp + 4; a < c->esp + 0x200; a += 4) {
                uint32_t v = RD32(a);
                if (v >= 0x11000 && v < 0xB0000 && g_mem[v - 5] == 0xE8) { r2 = v; break; }
            }
            LOG("[blit] %X t=%.1f ret %X caller %X args %08X %08X %08X %08X\n", va, sched_now_100ns() / 1e7, ret, r2,
                RD32(c->esp + 4), RD32(c->esp + 8), RD32(c->esp + 12), RD32(c->esp + 16));
        }
        return;
    }
    if (va == 0x87770) {   /* Tower/Sumner state machine: state [137C0C], speech timer/id, trigger cam [134218..24] */
        {   /* GT_TOWERSTATE=state:seconds (test): put the Tower state machine into that state once, after that many seconds; 100 to 112 = the speech of a new runestone 1 to 13 */
            static int st = -2; static double at; if (st == -2) { const char *e = getenv("GT_TOWERSTATE"); st = -1; if (e) { st = atoi(e); const char *k = strchr(e, ':'); at = k ? atof(k + 1) : 0; } }
            if (st >= 0 && sched_now_100ns() / 1e7 >= at) { if (st >= 100) { float half = 0.5f; gt_mark(0x137BF8, 4); memcpy(g_mem + 0x137BF8, &half, 4); WR32(0x137BFC, (uint32_t)st); WR32(0x137C00, 0); } else WR32(0x137C0C, (uint32_t)st); LOG("[sumner] test: %s set to %X\n", st >= 100 ? "speech" : "state", st); st = -1; }
        }
        static uint32_t last[4] = {~0u};
        uint32_t cur[4] = {RD32(0x137C0C), RD32(0x137BFC), RD32(0x134218), RD32(0xBD4D60)};
        if (memcmp(cur, last, sizeof cur)) {
            uint32_t tb = RD32(0x137BF8);
            LOG("[sumner] t=%.1f state %X speech %X timer %.2f trigcam %X 4d60 %X 134220 %d 134224 %d\n", sched_now_100ns() / 1e7,
                cur[0], cur[1], *(float *)&tb, cur[2], cur[3], (int)RD32(0x134220), (int)RD32(0x134224));
            memcpy(last, cur, sizeof cur);
        }
        return;
    }
    if (va == 0x1BA30) {   /* init_gamemovie(int id), cdecl: id 0x2C = "victory", 0x2B = "garm", else the level's
                            * movie (level data +0x34). Skipped while [136248] != 0, [1349F8] & 0x10 or [BD4C10] != 0. */
        { void achv_movie(uint32_t id); achv_movie(RD32(c->esp + 4)); }   /* 0x2C: the victory ending (achv.c) */
        LOG("[movie] init_gamemovie(%X) t=%.1f ret=%08X level %X skip %X %X %X\n", RD32(c->esp + 4),
            sched_now_100ns() / 1e7, RD32(c->esp), RD32(0xBED088), RD32(0x136248), RD32(0x1349F8), RD32(0xBD4C10));
        /* the current world record [135638]: level count int16 +0x18, level records at [+0x1C] (stride 0x10C,
         * name suffix at +8, level id at +0x44); listed once per world */
        static int scanned;
        if (!scanned++)   /* every level record in memory with a special id (most levels have -1) */
            for (uint32_t r = 0x100000; r < 0x3F00000; r += 4) {
                uint8_t *s = g_mem + r + 8;
                if (s[0] < 'A' || s[0] > 'Z' || s[1] < '1' || s[1] > '9' || s[2]) continue;
                int32_t id = (int32_t)RD32(r + 0x44);
                if (id >= 0 && id < 0x60) LOG("[movie]   record %08X %s id %X\n", r, (const char *)s, id);
            }
        static uint32_t listed_world;
        uint32_t w = RD32(0x135638);
        if (w && w != listed_world) {
            listed_world = w;
            uint32_t r = RD32(w + 0x1C);
            for (int i = 0, n = (int16_t)RD16(w + 0x18); i < n && i < 16; i++, r += 0x10C)
                LOG("[movie]   level %d: %.8s id %X\n", i, (const char *)(g_mem + r + 8), RD32(r + 0x44));
        }
        return;
    }
    if (va == 0x85E20 || va == 0x85CA0) {   /* PlayerHasShard / PlayerHasRune(int player (-1 = any), int bit or mask),
                            * cdecl (TOWER.OBJ). Each active player (+0xE8 != 0) keeps shard bits in the word at
                            * player + 0xF38 + slot [+0xC] * 0x254 and rune bits at +0xF3A (OR'd with +0x366C /
                            * +0x366E for the current game). Worlds 5..13 are gated by 86D40: world 5 needs shards
                            * 0x1FE (the eight realm shards, bits 1..8), world 6 shards 0x3FE and runes 0xFFF,
                            * world 8 shards 0x7FE. GT_SHARDS=<hex> / GT_RUNES=<hex> (test cheats) OR those bits in. */
        static int sh = -2, ru = -2, cgen;
        extern int g_rs_gen;
        if (sh == -2 || cgen != g_rs_gen) {   /* RECOMP SETTINGS > Cheats changes them live */
            cgen = g_rs_gen;
            const char *e = getenv("GT_SHARDS"); sh = e ? (int)strtol(e, NULL, 16) : 0;
            e = getenv("GT_RUNES"); ru = e ? (int)strtol(e, NULL, 16) : 0;
        }
        {   /* GT_RUNENEW=<hex> (test): rune bits found in this game (+0x366E), as if picked up in the level just played */
            static int rn = -1; if (rn < 0) { const char *e = getenv("GT_RUNENEW"); rn = e ? (int)strtol(e, NULL, 16) : 0; }
            if (rn && va == 0x85CA0)
                for (uint32_t p = 0xBB4F60; p < 0xBB4F60 + 4 * 0x6140; p += 0x6140)
                    if (RD32(p + 0xE8)) WR16(p + 0x366E, (uint16_t)(RD16(p + 0x366E) | rn));
        }
        int m = va == 0x85E20 ? sh : ru;
        if (m)
            for (uint32_t p = 0xBB4F60; p < 0xBB4F60 + 4 * 0x6140; p += 0x6140)
                if (RD32(p + 0xE8)) {
                    uint32_t w = p + (va == 0x85E20 ? 0xF38 : 0xF3A) + RD32(p + 0xC) * 0x254;
                    WR16(w, (uint16_t)(RD16(w) | m));
                }
        return;
    }
    if (va == 0x39870) {   /* CritterBossAI(critter), cdecl. Critter +4 = descriptor, +8 = state (0 = inactive;
                            * CritterActivate 34250 sets 3), +0x4B0 health. While inactive the boss activates when
                            * [BEB25C] (now) >= [BEAD34] (activation time, set from now when descriptor byte +0x5C
                            * is not negative) and either descriptor float +0xEC <= 0 or 35F70 (player distance)
                            * <= +0xEC. GT_BOSSLOG=1 logs this every 5 s per boss. */
        {   /* the HUD's boss bar (invui.c) reads this boss while the game keeps calling its AI */
            extern uint32_t g_boss_critter; extern double g_boss_seen;
            g_boss_critter = RD32(c->esp + 4); g_boss_seen = sched_now_100ns() / 1e7;
        }
        static int bosslog = -1;
        static double last;
        if (bosslog < 0) { const char *e = getenv("GT_BOSSLOG"); bosslog = e && *e == '1'; }
        double now = sched_now_100ns() / 1e7;
        if (bosslog && now - last > 5) {
            last = now;
            uint32_t cr = RD32(c->esp + 4), d = RD32(cr + 4);
            float hp, rng, act, t, cp[3], pp[3];
            uint32_t v;
            v = RD32(cr + 0x4B0); memcpy(&hp, &v, 4);
            v = RD32(d + 0xEC); memcpy(&rng, &v, 4);
            v = RD32(0xBEAD34); memcpy(&act, &v, 4);
            v = RD32(0xBEB25C); memcpy(&t, &v, 4);
            memcpy(cp, g_mem + cr + 0x44, 12);
            memcpy(pp, g_mem + 0xBB4F60 + 0x44, 12);
            LOG("[boss] t=%.1f critter %08X state %d hp %.0f d5c %02X range %.1f act %.2f now %.2f pos %.1f %.1f %.1f p0 %.1f %.1f %.1f\n",
                now, cr, RD32(cr + 8), hp, g_mem[d + 0x5C], rng, act, t, cp[0], cp[1], cp[2], pp[0], pp[1], pp[2]);
            int nd = (int16_t)RD16(cr + 0x12A);   /* MaxPlayerDist 35F70: max of floats at +0x134 (stride 0x24) */
            for (int i = 0; i < nd && i < 8; i++) {
                float f; v = RD32(cr + 0x134 + i * 0x24); memcpy(&f, &v, 4);
                LOG("[boss]   dist[%d] %.1f (entry %08X %08X)\n", i, f, RD32(cr + 0x130 + i * 0x24), RD32(cr + 0x138 + i * 0x24));
            }
            if (!nd) LOG("[boss]   no distance entries (+0x12A = 0)\n");
        }
        return;
    }
    if (va == 0x54D40u) {   /* player touches an item (GT_ITEMFIX=2: caller and item, when they change) */
        static int on = -1; static uint32_t lr, li;
        if (on < 0) { const char *e = getenv("GT_ITEMFIX"); on = e && atoi(e) == 2; }
        uint32_t r = RD32(c->esp), it = RD32(c->esp + 8);
        if (on && (r != lr || it != li)) {
            lr = r; li = it;
            extern float g_it_ps[3], g_it_np[3], g_it_rad;
            float *ip = (float *)(g_mem + it + 0x54), *pp = (float *)(g_mem + 0xBB4F60u + 0x44);
            LOG("[pick] 54D40 from %05X item %08X type %d sub %d c4=%04X at %.2f %.2f %.2f; test pos %.2f %.2f %.2f probe %.2f %.2f %.2f radius %.2f; player %.2f %.2f %.2f; ticks %u\n",
                r, it, RD32(RD32(it)), RD32(RD32(it) + 4), RD16(it + 0xC4), ip[0], ip[1], ip[2], g_it_ps[0], g_it_ps[1], g_it_ps[2],
                g_it_np[0], g_it_np[1], g_it_np[2], g_it_rad, pp[0], pp[1], pp[2], RD32(0xBEB238u));
        }
        return;
    }
    extern void gt_pin_report_x(void);
    if (va == 0x860D0u) {   /* PlayerGiveCrystal: one line per crystal picked up (bug reports, GitHub issue #5) */
        LOG("[crystal] picked up at t=%.1f s (%u ticks per frame)\n", sched_now_100ns() / 1e7, RD32(0xBEB238u));
        gt_pin_report_x();
    }
    static int hooklog = -1;
    if (hooklog < 0) { const char *e = getenv("GT_HOOKLOG"); hooklog = e && *e == '1'; }
    if (hooklog) LOG("[hook] %05X t=%.1f s ret=%08X\n", va, sched_now_100ns() / 1e7, RD32(c->esp));
    anchor_event(va, NULL);
}

/* fs: a guest file was opened */
static int g_cloud9;   /* the level being loaded is levelS9 (Cloud9, the Spire bonus level) */
void script_file_event(const char *path) {
    const char *l = strstr(path, "levels\\level");
    if (l) g_cloud9 = !strncmp(l + 12, "S9\\", 3);
    anchor_event(0, path);
}

/* GT_SKIPCLOUD9=1 (launcher cheat, Reddit request: the cloud bonus level in Spire is near impossible to finish):
 * Cloud9 counts as completed 2 s after it starts. Same path as picking up the last coin (item pickup 5016B): the
 * game's PlayersGiveSecretCoin (86C70) adds a coin for every joined player and, at the level's count [BD4AD8], sets
 * the secret-level bit and returns 1; then the level timer [BD4CB8] = 1 s with [BD4CEC] = 1, and do_wave_timer
 * (46C70) exits the level when it runs out. [BD4C00] == 0xC: secret level running. */
static void gt_cloud9_poll(X86Context *c) {
    static int on = -1, done; static uint64_t t0;
    if (on < 0) { const char *e = getenv("GT_SKIPCLOUD9"); on = e && *e == '1'; }
    if (!on) return;
    if (!g_cloud9 || RD32(0xBD4D60u) != 0x4010u || RD32(0xBD4C00u) != 0xCu) { t0 = 0; done = 0; return; }
    uint64_t now = sched_now_100ns();
    if (!t0) t0 = now;
    if (done || now - t0 < 20000000) return;
    done = 1;
    int n = (int)RD32(0xBD4AD8u), r = 0, k;
    for (k = 0; k < n + 1 && k < 1000 && !r; k++) {
        X86Context sub = *c;
        sub.esp = c->esp - 256;
        guest_call(&sub, 0x86C70, 0, NULL);
        r = (int)sub.eax;
    }
    if (r) {
        uint32_t one = 0x3F800000u;
        WR32(0xBD4CB8u, one);
        WR32(0xBD4CECu, 1);
    }
    LOG("[cheat] Cloud9 skipped: %d coins given (level needs %d), completed %d\n", k, n, r);
}

/* GT_GORE (option, default 0 = off; any other number = on): blood when an enemy is hit or dies. This poll (game thread,
 * pad read) watches the enemy slots (0xBD4D80 + i * 0x394) and only reads them: health is the float +0x200 (damage_enemy
 * 3DD70 takes it down), enemy_dies (3DA90) sets +0xB4 = 8, the feet are at +0x34, the size is +0x23C. A hit throws a few
 * drops, a kill more of them and a pool; gpu_d3d11.c flies and draws them.
 * A kill also gets the game's own burst (AddEnemyHitCol 7B150, as at 3E389: pos, attach 0, kind 0, death 1, type, scale)
 * once more, GT_GORESCALE percent of the enemy's size (default 180); only where the game itself uses BLOODFX2 (not types
 * 5, 0xB, 0x15, 0x1D), and only for red blood. The low-violence flag [BD4C2C] turns everything off. */
/* what an enemy type bleeds: 0 blood, 1 green, 2 old dark blood, -1 nothing (armour, bones, wood, stone, spirits).
 * Types: the name table at 0x11CAD0. */
static int gore_fluid(uint32_t type) {
    switch (type) {
    case 0: case 9: case 12: case 14: case 0x15: return 1;                 /* scorpion, spider, maggot, plague, acid */
    case 8: case 13: return 2;                                             /* mummy, zombie */
    case 5: case 0xB: case 19: case 20: case 26: case 0x1D: case 30: return -1;   /* knight, treefolk, skeleton, ghost, whirlwind, golem, death */
    default: return 0;
    }
}
static void gt_gore_poll(X86Context *c) {
    static int n = -1, logon, gen; static float k;
    static struct { uint32_t type; float hp; int dying, seen; uint64_t hit; } was[64];
    extern int g_rs_gen;   /* rsettings.c: Gore can change in game (RECOMP SETTINGS) */
    if (n < 0 || gen != g_rs_gen) {
        gen = g_rs_gen;
        const char *e = getenv("GT_GORE"); n = e ? atoi(e) : 0;
        e = getenv("GT_GORESCALE"); k = (e ? (float)atof(e) : 180.0f) / 100.0f;
        logon = getenv("GT_GORELOG") != NULL;
    }
    if (n <= 0 || RD32(0xBD4D60u) != 0x4010u) { memset(was, 0, sizeof was); return; }
    uint64_t now = sched_now_100ns();
    for (int i = 0; i < 64; i++) {
        uint32_t en = 0xBD4D80u + (uint32_t)i * 0x394u, ty = RD32(en);
        float hp, sc, p[3];
        int dying = RD32(en + 0xB4u) == 8, seen = was[i].seen && was[i].type == ty, fluid = gore_fluid(ty);
        memcpy(&hp, g_mem + en + 0x200u, 4); memcpy(&sc, g_mem + en + 0x23Cu, 4); memcpy(p, g_mem + en + 0x34u, 12);
        int died = dying && !was[i].dying, hit = seen && !dying && !was[i].dying && hp < was[i].hp && now - was[i].hit > 1000000;
        was[i].type = ty; was[i].hp = hp; was[i].dying = dying; was[i].seen = 1;
        if (logon && died && fluid < 0) LOG("[gore] enemy %d type %u died: it does not bleed\n", i, ty);
        if (!(died || hit) || fluid < 0 || RD32(0xBD4C2Cu)) continue;
        if (hit) was[i].hit = now;
        if (!(sc > 0.05f && sc < 20.0f)) sc = 1.0f;
        float dir[2] = {0, 0}, best = 1e9f;   /* away from the nearest player */
        for (int j = 0; j < 4; j++) {
            float q[3]; memcpy(q, g_mem + 0xBB4F60u + (uint32_t)j * 0x6140u + 0x44u, 12);
            float dx = p[0] - q[0], dz = p[2] - q[2], d = sqrtf(dx * dx + dz * dz);
            if ((q[0] || q[1] || q[2]) && d < best) { best = d; dir[0] = d > 0.01f ? dx / d : 0; dir[1] = d > 0.01f ? dz / d : 0; }
        }
        float wound[3] = { p[0], p[1] + 1.1f * sc, p[2] };
        int drops = died ? 9 + i % 4 : 3 + i % 2;
        gpu_gore_drops(wound, p[1], dir, sc, drops, fluid);
        if (died) gpu_gore_stain(p[0], p[1], p[2], sc * 0.9f * k / 1.8f, fluid);
        if (logon) LOG("[gore] %s enemy %d type %u at %.1f %.1f %.1f size %.2f health %.1f: %d drops, fluid %d\n", died ? "stain at kill," : "hit,",
                       i, ty, p[0], p[1], p[2], sc, hp, drops, fluid);
        if (died && !fluid) {
            float s2 = sc * k; uint32_t sw; memcpy(&sw, &s2, 4);
            uint32_t pos = c->esp - 0x100u;   /* between the caller's stack and the sub-call stack (which starts 0x400 lower) */
            gt_mark(pos, 12); memcpy(g_mem + pos, p, 12);
            uint32_t args[6] = { pos, 0, 0, 1, ty, sw };
            X86Context sub = *c;
            sub.esp = c->esp - 0x400u;
            guest_call(&sub, 0x7B150, 6, args);
        }
    }
}

static int ev_active(const ScriptEv *ev, double now) {
    double base = 0;
    if (ev->anchor >= 0) {
        if (!anchors[ev->anchor].fired) return 0;
        base = anchors[ev->anchor].t;
    }
    return now >= base + ev->t && now < base + ev->t + ev->hold;
}

/* keyboard, only while one of our windows has focus */
static int our_focus(void) {
    DWORD pid = 0;
    HWND f = GetForegroundWindow();
    if (!f) return 0;
    GetWindowThreadProcessId(f, &pid);
    return pid == GetCurrentProcessId();
}
static int key(int vk) { return vk && (GetAsyncKeyState(vk) & 0x8000) != 0; }

/* Remapping (the launcher writes these to settings.ini):
 * GT_KEYS = 18 hex virtual-key codes, 0 = unbound, in the order D-pad up/down/left/right, START, BACK, A, B, X, Y,
 *   Black, White, LT, RT, left stick up/down/left/right.
 * GT_PADMAP = 14 host sources for D-pad up/down/left/right, START, BACK, A, B, X, Y, Black, White, LT, RT:
 *   0..15 = XInput wButtons bit, 16 = left trigger, 17 = right trigger, 18 = none. Stick clicks and sticks are fixed.
 * GT_PADMAP2, GT_PADMAP3, GT_PADMAP4 = the same for players 2 to 4; a player without one has player 1's. */
static int kb_map[18] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_BACK, 'Z', 'X', 'C', 'V', 'F', 'G', 'Q', 'E',
                         'W', 'S', 'A', 'D'};
static int pad_maps[4][14] = {{0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 9, 8, 16, 17}};   /* by host pad = player */
static void parse_map(const char *name, int *dst, int n, int max) {
    const char *e = getenv(name);
    if (!e || !*e) return;
    int v[18], k = 0;
    for (const char *p = e; k < n;) {
        char *end;
        long x = strtol(p, &end, name[3] == 'K' ? 16 : 10);
        if (end == p || x < 0 || x > max) return;
        v[k++] = (int)x;
        if (*end != ',') break;
        p = end + 1;
    }
    if (k != n) { LOG("[input] %s ignored: needs %d values\n", name, n); return; }
    memcpy(dst, v, sizeof *dst * n);
    LOG("[input] %s applied\n", name);
}
static void maps_init(void) {   /* again when RECOMP SETTINGS > Controls changes GT_PADMAP (g_rs_gen) */
    static int gen = -1, kb_def[18], pad_def[14];
    extern int g_rs_gen;
    if (gen == g_rs_gen) return;
    if (gen < 0) { memcpy(kb_def, kb_map, sizeof kb_def); memcpy(pad_def, pad_maps[0], sizeof pad_def); }
    gen = g_rs_gen;
    memcpy(kb_map, kb_def, sizeof kb_def);
    memcpy(pad_maps[0], pad_def, sizeof pad_def);
    parse_map("GT_KEYS", kb_map, 18, 255);
    parse_map("GT_PADMAP", pad_maps[0], 14, 18);
    static const char *const more[3] = {"GT_PADMAP2", "GT_PADMAP3", "GT_PADMAP4"};
    for (int p = 1; p < 4; p++) {
        memcpy(pad_maps[p], pad_maps[0], sizeof pad_maps[p]);
        parse_map(more[p - 1], pad_maps[p], 14, 18);
    }
}
static int pad_src(const HostState *h, int s) {
    if (s < 16) return h->Gamepad.wButtons & (1u << s) ? 255 : 0;
    if (s == 16) return h->Gamepad.bLeftTrigger;
    if (s == 17) return h->Gamepad.bRightTrigger;
    return 0;
}

/* button prompts (input_glyph): is a host pad on the port, and was the keyboard (port 0) used after it */
static RB_KEEP int pad_seen[4], kb_last;

static void key_name(int vk, char out[8]) {
    static const struct { int vk; const char *s; } k[] = {
        {0x08, "Bksp"}, {0x09, "Tab"}, {0x0D, "Enter"}, {0x10, "Shift"}, {0x11, "Ctrl"}, {0x12, "Alt"}, {0x1B, "Esc"},
        {0x20, "Space"}, {0x25, "Left"}, {0x26, "Up"}, {0x27, "Right"}, {0x28, "Down"}, {0xA0, "Shift"},
        {0xA1, "Shift"}, {0xA2, "Ctrl"}, {0xA3, "Ctrl"}, {0xA4, "Alt"}, {0xA5, "Alt"},
    };
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) { out[0] = (char)vk; out[1] = 0; return; }
    if (vk >= 0x60 && vk <= 0x69) { snprintf(out, 8, "Num%d", vk - 0x60); return; }
    if (vk >= 0x70 && vk <= 0x7B) { snprintf(out, 8, "F%d", vk - 0x6F); return; }
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (k[i].vk == vk) { snprintf(out, 8, "%s", k[i].s); return; }
    snprintf(out, 8, "#%02X", vk & 0xFF);
}

/* RECOMP SETTINGS in the game's pause menus: the Tower Menu (header 121560) and the in-level Game Menu (121880).
 * A menu header points (+0x1C) to its item list: 0x24-byte items {text, action, ...} ending with an empty item,
 * packed in the xbe data with no room to grow. Each list is copied once into guest memory with "Recomp Settings"
 * (action 7E, unknown to the game) right after "Settings". DoOptions passes the chosen action to gt_options_action
 * (lift.py SOURCE_PATCHES), which opens the page for the menu's player ([1368F4]) and tells the game it was nothing.
 * GT_RSMENU=0: no item (F1 still opens the page). */
#define RS_ACTION 0x7Eu
static void rs_menu_add(uint32_t hdr) {
    uint32_t items = RD32(hdr + 0x1C);
    int n = 0;
    while (n < 16 && RD32(items + (uint32_t)n * 0x24u)) n++;
    if (n < 1 || n >= 16) { LOG("[rs] menu %06X not found (%d items)\n", hdr, n); return; }
    extern int ui_lang(void);   /* uilang.c; online every PC needs the same memory: English */
    static const char kText[3][16] = { "Recomp Settings", "Options Recomp", "Recomp Optionen" };   /* no accents, no hyphen: the game's font has none */
    char text[16]; memcpy(text, kText[g_det ? 0 : ui_lang()], sizeof text);
    uint32_t sz = (uint32_t)(n + 2) * 0x24u, mem = mem_alloc(sz + sizeof text, 16);
    if (!mem) return;
    gt_mark(mem, sz + sizeof text); memset(g_mem + mem, 0, sz + sizeof text);
    memcpy(g_mem + mem, g_mem + items, 0x24);                                  /* Settings */
    memcpy(g_mem + mem + 0x48, g_mem + items + 0x24, (size_t)(n - 1) * 0x24u); /* the rest, after ours */
    memcpy(g_mem + mem + sz, text, sizeof text);
    WR32(mem + 0x24, mem + sz);
    WR32(mem + 0x28, RS_ACTION);
    WR32(hdr + 0x1C, mem);
    if (n >= 5) {   /* header +0x34 = item text scale (1.0): six rows at 1.0 run into the title, 0.8 fits the scroll */
        float f = 0.8f; uint32_t u; memcpy(&u, &f, 4); WR32(hdr + 0x34, u);
    }
    LOG("[rs] menu %06X: %d items + Recomp Settings at %08X\n", hdr, n, mem);
}
static void rs_menu_install(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("GT_RSMENU");
    if (e && *e == '0') return;
    rs_menu_add(0x121560u);   /* Tower Menu */
    rs_menu_add(0x121880u);   /* Game Menu (in a level) */
}

int gt_options_action(uint32_t action) {
    if (action != RS_ACTION) return 0;
    if (net_active()) return 1;   /* netplay: settings stay the host's, and nothing could close the page again */
    uint32_t port = RD32(0x1368F4u);
    invui_rs_toggle(port < 4 ? (int)port : 0);
    return 1;
}

/* Netplay sampling (hle_net_sample): fill_state leaves out everything that changes the game from this PC's local input
 * (item wheel, shop, RECOMP SETTINGS): net_filter_state applies the wheel and the shop to the session pads instead, the
 * same on every PC. net_host_bits = the host buttons the wheel needs (LB 0x100, RB 0x200, L3 0x40, R3 0x80). */
static int net_sampling;
static uint16_t net_host_bits;

/* XINPUT_STATE: dwPacketNumber, wButtons, bAnalogButtons[8] (A B X Y BLACK WHITE LT RT), sThumbLX LY RX RY */
static void fill_state(uint32_t dst, int port) {
    HostState h;
    memset(&h, 0, sizeof h);
    host_xinput_init();
    int pad_ok = host_xinput_get_state && host_xinput_get_state((DWORD)port, &h) == 0;
    if (port >= 0 && port < 4) {
        pad_seen[port] = pad_ok;
        if (port == 0 && pad_ok && (h.Gamepad.wButtons || h.Gamepad.bLeftTrigger > 30 || h.Gamepad.bRightTrigger > 30
                                    || abs(h.Gamepad.sThumbLX) > 12000 || abs(h.Gamepad.sThumbLY) > 12000))
            kb_last = 0;
    }
    maps_init();
    const int *pad_map = pad_maps[port >= 0 && port < 4 ? port : 0];
    rs_menu_install();
    if (n_script < 0) script_init();
    if (n_script > 0) {   /* scripted host-side input (right stick, LB/RB) before the wheel and the button maps see it */
        double now = sched_now_100ns() / 1e7;
        for (int i = 0; i < n_script; i++) {
            if (script[i].port != port || !ev_active(&script[i], now)) continue;
            h.Gamepad.wButtons |= script[i].host;
            switch (script[i].stick) {
            case 4: h.Gamepad.sThumbRY = 32767; break;
            case 5: h.Gamepad.sThumbRY = -32767; break;
            case 6: h.Gamepad.sThumbRX = -32767; break;
            case 7: h.Gamepad.sThumbRX = 32767; break;
            }
        }
    }
    /* L3 + R3 pressed together (both sticks clicked) open / close RECOMP SETTINGS, like F1. The game does not see the
     * two clicks. */
    if (port >= 0 && port < 4) {
        static RB_KEEP int both_prev[4];
        int both = (h.Gamepad.wButtons & 0x00C0) == 0x00C0;
        if (both && !both_prev[port] && !net_active()) invui_rs_toggle(port);   /* netplay: settings stay the host's */
        both_prev[port] = both;
        if (both) h.Gamepad.wButtons &= (uint16_t)~0x00C0u;
    }
    /* Live camera (gpu_d3d11.c zoom_frame): while the left stick is held down (L3), the right stick moves the picture
     * and the triggers zoom (LT out, RT in); L3 with both triggers pulled goes back to the set view (L3 + R3 opens
     * RECOMP SETTINGS now). The game and the item wheel do not see the right stick, R3 and the triggers meanwhile. Keyboard: PageUp / PageDown zoom, numpad 4 6 8 2 move, Home resets.
     * GT_CAMPAD=0 switches the pad part off. */
    if (port >= 0 && port < 4) {
        extern float g_cam_live[3];
        static int on = -1, on_gen = -1; extern int g_rs_gen;
        if (on_gen != g_rs_gen) { on_gen = g_rs_gen; const char *e = getenv("GT_CAMPAD"); on = !(e && *e == '0'); }
        static RB_KEEP double last[4];
        double now = sched_now_100ns() / 1e7;
        float dt = (float)(now - last[port]); last[port] = now;
        if (dt < 0) dt = 0; if (dt > 0.05f) dt = 0.05f;
        float zi = 0, px = 0, py = 0; int reset = 0;
        /* GITHUB #11: when Controls maps a game button to L3 (pad_map source 6), L3 belongs to the game: the pad part
         * stays off, so a mapped trigger (attack on RT) plus L3 neither zooms nor loses the trigger press. */
        int l3_mapped = 0;
        for (int i = 0; i < 14; i++) if (pad_map[i] == 6) l3_mapped = 1;
        if (on && !l3_mapped && (h.Gamepad.wButtons & 0x0040)) {
            if (h.Gamepad.bLeftTrigger > 200 && h.Gamepad.bRightTrigger > 200) reset = 1;
            if (abs(h.Gamepad.sThumbRX) > 8000) px = h.Gamepad.sThumbRX / 32767.0f;
            if (abs(h.Gamepad.sThumbRY) > 8000) py = h.Gamepad.sThumbRY / 32767.0f;
            zi = reset ? 0 : (h.Gamepad.bRightTrigger - h.Gamepad.bLeftTrigger) / 255.0f;
            h.Gamepad.sThumbRX = h.Gamepad.sThumbRY = 0; h.Gamepad.bLeftTrigger = h.Gamepad.bRightTrigger = 0;
            h.Gamepad.wButtons &= (uint16_t)~0x0080u;
        }
        if (port == 0 && our_focus()) {
            if (key(VK_PRIOR)) zi += 1; if (key(VK_NEXT)) zi -= 1;
            if (key(VK_NUMPAD6)) px += 1; if (key(VK_NUMPAD4)) px -= 1;
            if (key(VK_NUMPAD8)) py += 1; if (key(VK_NUMPAD2)) py -= 1;
            if (key(VK_HOME)) reset = 1;
        }
        g_cam_live[0] *= 1.0f - zi * dt * 0.9f;        /* zoom in = a smaller factor */
        g_cam_live[1] -= px * dt * 0.8f;               /* stick right: see more on the right = the picture moves left */
        g_cam_live[2] += py * dt * 0.8f;               /* stick up: see more above = the picture moves down */
        if (g_cam_live[0] < 0.6f) g_cam_live[0] = 0.6f; if (g_cam_live[0] > 2.0f) g_cam_live[0] = 2.0f;
        for (int i = 1; i < 3; i++) { if (g_cam_live[i] < -0.5f) g_cam_live[i] = -0.5f; if (g_cam_live[i] > 0.5f) g_cam_live[i] = 0.5f; }
        if (reset) { g_cam_live[0] = 1.0f; g_cam_live[1] = g_cam_live[2] = 0.0f; }
    }
    /* GT_INVUI: while this player's item wheel is open, the right stick picks an item and LB/RB (L1/R1) turn the
     * page; the game does not see them meanwhile. */
    int wheel_open = 0;
    int r3_free = 1;   /* as GITHUB #11's L3: a game button mapped to R3 (pad_map source 7) keeps R3; no favourites then */
    for (int i = 0; i < 14; i++) if (pad_map[i] == 7) r3_free = 0;
    net_host_bits = (uint16_t)(h.Gamepad.wButtons & 0x03C0) | (r3_free ? 0 : 0x8000);
    if (!net_sampling && invui_enabled() && invui_wheel_input(port, h.Gamepad.sThumbRX, h.Gamepad.sThumbRY,
                                             (h.Gamepad.wButtons & 0x0100) != 0, (h.Gamepad.wButtons & 0x0200) != 0,
                                             r3_free && (h.Gamepad.wButtons & 0x00C0) == 0x0080)) {   /* R3 alone (L3 + R3 = settings) */
        wheel_open = 1;
        h.Gamepad.wButtons &= (uint16_t)~((r3_free && !(h.Gamepad.wButtons & 0x0040)) ? 0x0380u : 0x0300u);
        h.Gamepad.sThumbRX = h.Gamepad.sThumbRY = 0;
    }
    uint16_t b = h.Gamepad.wButtons;
    uint16_t buttons = (b & 0x0040 ? 0x40 : 0)    /* LTHUMB */
                     | (b & 0x0080 ? 0x80 : 0);   /* RTHUMB */
    for (int i = 0; i < 6; i++)                   /* dpad up/down/left/right, START, BACK (pad_map) */
        if (pad_src(&h, pad_map[i]) > 30) buttons |= 1u << i;
#ifndef __ANDROID__   /* the on-screen controls have no right stick: there the d-pad still steps through items */
    if (wheel_open) buttons &= (uint16_t)~0x000Cu;   /* wheel: the pad's right stick picks items, not its d-pad
                                                     * left/right (keyboard arrows below still step through items) */
#else
    (void)wheel_open;
#endif
    uint8_t analog[8];                            /* A B X Y BLACK WHITE LT RT */
    for (int i = 0; i < 8; i++) analog[i] = (uint8_t)pad_src(&h, pad_map[6 + i]);
    /* keyboard (kb_map; default arrows = dpad, Enter = START, Backspace = BACK, Z/X/C/V = A/B/X/Y, F/G = Black/White,
     * Q/E = LT/RT, WASD = left stick) */
    if (port == 0 && our_focus()) {
        for (int i = 0; i < 18; i++) if (kb_map[i] && key(kb_map[i])) kb_last = 1;
        for (int i = 0; i < 6; i++) if (key(kb_map[i])) buttons |= 1u << i;
        for (int i = 0; i < 8; i++) if (key(kb_map[6 + i])) analog[i] = 255;
        if (key(kb_map[14])) h.Gamepad.sThumbLY = 32767;
        if (key(kb_map[15])) h.Gamepad.sThumbLY = -32767;
        if (key(kb_map[16])) h.Gamepad.sThumbLX = -32767;
        if (key(kb_map[17])) h.Gamepad.sThumbLX = 32767;
    }
#ifndef __ANDROID__
    if (port == 0) {   /* Esc, unless the player gave it another job */
        extern int gpu_esc(void); int own = 0;
        for (int i = 0; i < 18; i++) if (kb_map[i] == VK_ESCAPE) own = 1;
        /* START pauses in a level or the Tower; in a menu Esc is B, one step back (START would pick the item there, "Quit Game" too).
         * What a press does is settled when it begins: the menu it opens must not get the B of the same press. */
        static RB_KEEP int esc; extern int invui_rs_is_open(void);
        if (own || !gpu_esc()) esc = 0;
        else if (!esc) esc = RD32(0xBD4D60u) == 0x4010u && !RD32(0x136978u) && !invui_rs_is_open() ? 1 : 2;   /* 136978: a menu of the game is open */
        if (esc == 1) buttons |= 0x10;
        if (esc == 2) analog[1] = 255;
        if (esc) kb_last = 1;
    }
#endif
    int rs_key = 0;   /* a scripted "rs" event on port 1 */
    if (n_script < 0) script_init();
    if (n_script > 0) {
        double now = sched_now_100ns() / 1e7;
        for (int i = 0; i < n_script; i++) {
            if (script[i].port != port || !ev_active(&script[i], now)) continue;
            buttons |= script[i].digital;
            rs_key |= script[i].rs;
            if (script[i].analog >= 0) analog[script[i].analog] = 255;
            switch (script[i].stick) {
            case 0: h.Gamepad.sThumbLY = 32767; break;
            case 1: h.Gamepad.sThumbLY = -32767; break;
            case 2: h.Gamepad.sThumbLX = -32767; break;
            case 3: h.Gamepad.sThumbLX = 32767; break;
            }
        }
    }
    {   /* RECOMP SETTINGS page (invui.c): F1 opens / closes it; while open it takes every pad's input */
        static RB_KEEP int f1_prev;
        if (port == 0) { int f1 = (our_focus() && key(VK_F1)) || rs_key; if (f1 && !f1_prev && !net_active()) invui_rs_toggle(0); f1_prev = f1; }
        if (!net_sampling && invui_rs_input(port, buttons, analog, h.Gamepad.sThumbLX, h.Gamepad.sThumbLY)) {
            buttons = 0; memset(analog, 0, sizeof analog);
            h.Gamepad.sThumbLX = h.Gamepad.sThumbLY = h.Gamepad.sThumbRX = h.Gamepad.sThumbRY = 0;
        }
    }
    /* GT_INVUI: on the shop screen this player's pad drives the HD shop (invui.c); the game's shop menu sees no
     * d-pad, stick, A/B/X/Y or shoulder input (invui_shop_tick presses its buttons for it). */
    if (!net_sampling && invui_enabled() && invui_shop_input(port, buttons, analog, h.Gamepad.sThumbLX, h.Gamepad.sThumbLY)) {
        buttons &= (uint16_t)~0x000Fu;
        memset(analog, 0, sizeof analog);
        h.Gamepad.sThumbLX = h.Gamepad.sThumbLY = 0;
    }
    if (!net_sampling && fam_input(port, buttons, analog, h.Gamepad.sThumbLX, h.Gamepad.sThumbLY)) {   /* Sumner's familiar menu */
        buttons = 0; memset(analog, 0, sizeof analog);
        h.Gamepad.sThumbLX = h.Gamepad.sThumbLY = h.Gamepad.sThumbRX = h.Gamepad.sThumbRY = 0;
    }
    WR32(dst, ++packet);
    WR16(dst + 4, buttons);
    gt_mark(dst + 6, 8); memcpy(g_mem + dst + 6, analog, 8);
    WR16(dst + 14, (uint16_t)h.Gamepad.sThumbLX);
    WR16(dst + 16, (uint16_t)h.Gamepad.sThumbLY);
    WR16(dst + 18, (uint16_t)h.Gamepad.sThumbRX);
    WR16(dst + 20, (uint16_t)h.Gamepad.sThumbRY);
}

/* Button prompts: how this port's player sees guest button `guest` (0..7 = A B X Y Black White LT RT), through
 * GT_PADMAP / GT_KEYS. Port 0 shows keys while the keyboard was used last (or no pad is there, desktop only). */
int input_glyph(int port, int guest, char text[8]) {
    text[0] = 0;
    if (port < 0 || port > 3 || guest < 0 || guest > 7) return GLYPH_NONE;
    maps_init();
    uint8_t face[4];
    int style = pad_sdl_style((uint32_t)port, face);
    static int forced = -1;
    if (forced < 0) { const char *e = getenv("GT_PADSTYLE"); forced = e && *e; }
#ifndef __ANDROID__
    if (style == PAD_STYLE_KEYBOARD || (!forced && port == 0 && (kb_last || !pad_seen[0]))) {
        int vk = kb_map[6 + guest];
        if (!vk) return GLYPH_NONE;
        key_name(vk, text);
        return GLYPH_KEY;
    }
#endif
    if (style == PAD_STYLE_NONE || style == PAD_STYLE_KEYBOARD) style = PAD_STYLE_XBOX;   /* XInput, touch */
    int ps = style == PAD_STYLE_PS, nin = style == PAD_STYLE_NINTENDO;
    int src = pad_maps[net_active() ? 0 : port][6 + guest];   /* netplay: everybody plays on the first pad of their own PC */
    static const char *pills[3][10] = {   /* d-pad U D L R, START, BACK, LS, RS, LB, RB */
        { "Up", "Down", "Left", "Right", "Menu", "View", "LS", "RS", "LB", "RB" },
        { "Up", "Down", "Left", "Right", "Opt", "Share", "L3", "R3", "L1", "R1" },
        { "Up", "Down", "Left", "Right", "+", "-", "LS", "RS", "L", "R" },
    };
    int row = ps ? 1 : nin ? 2 : 0;
    if (src >= 12 && src <= 15) {   /* face buttons: SOUTH EAST WEST NORTH */
        int lab = face[src - 12];
        if (ps) return GLYPH_PS_CROSS + (lab >= 5 && lab <= 8 ? lab - 5 : src - 12);
        if (lab < 1 || lab > 4) lab = (src - 12) + 1;   /* unknown: Xbox positions */
        if (lab >= 5) lab = (src - 12) + 1;
        if (nin) { text[0] = "ABXY"[lab - 1]; text[1] = 0; return GLYPH_LETTER; }
        return GLYPH_XBOX_A + (lab - 1);
    }
    if (src >= 0 && src <= 9) { snprintf(text, 8, "%s", pills[row][src]); return GLYPH_PILL; }
    if (src == 16 || src == 17) {
        snprintf(text, 8, "%s", src == 16 ? (ps ? "L2" : nin ? "ZL" : "LT") : (ps ? "R2" : nin ? "ZR" : "RT"));
        return GLYPH_PILL;
    }
    return GLYPH_NONE;
}

/* exit test cheat: F8 held (window focused) or a scripted "exit" event active.
 * Returns 0 (off), 1 (nearest exit) or 0x10000 | exit number. */
static int exit_cheat(void) {
    if (net_active()) {   /* netplay: it would run on one PC only; test: GT_NETEXIT=<second>:<exit number>[,<second>:<exit number>], 1 = the nearest exit, the same on every PC */
        static double at[2] = {-1}; static int num[2]; if (at[0] < 0) { const char *e = getenv("GT_NETEXIT"); at[0] = 0; if (e) sscanf(e, "%lf:%x,%lf:%x", &at[0], (unsigned *)&num[0], &at[1], (unsigned *)&num[1]); }
        double t = sched_now_100ns() / 1e7; for (int i = 0; i < 2; i++) if (at[i] > 0 && t >= at[i] && t < at[i] + 8) return num[i] == 1 ? 1 : 0x10000 | num[i];
        return 0;
    }
    if (n_script < 0) script_init();
    double now = sched_now_100ns() / 1e7;
    for (int i = 0; i < n_script; i++)
        if (script[i].cheat && ev_active(&script[i], now)) return script[i].cheat;
    if (our_focus() && key(VK_F8)) return 1;
    return 0;
}

static uint32_t pad_reported;   /* the ports XGetDeviceChanges last reported as inserted */

/* The game's ports with a controller: port 0 always (keyboard, touch), ports 1..3 while a host pad is connected
 * there, checked once a second, so a second player's pad shows up (and can join) as on the console.
 * GT_PADS=N (test aid, the launcher no longer sets it): ports 0..N-1, fixed. */
static uint32_t pad_mask(void) {
    if (net_active()) return (1u << net_players()) - 1;   /* netplay: one port per player in the session */
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("GT_PADS");
        n = e && *e ? atoi(e) : 0;
        if (n > 4) n = 4;
    }
    if (n > 0) return (1u << n) - 1;
    static uint32_t m = 1; static uint64_t next;
    uint64_t now = sched_now_100ns();
    if (now >= next) {
        next = now + 10000000;
        host_xinput_init();
        uint32_t k = 1;
        for (uint32_t p = 1; p < 4; p++) {
            HostState h;
            if (host_xinput_get_state && host_xinput_get_state(p, &h) == 0) k |= 1u << p;
        }
        if (k != m) LOG("[pad] controllers on ports %X (was %X)\n", k, m);
        m = k;
    }
    return m;
}
static int pad_ok(uint32_t h) { return (h & ~3u) == PAD_HANDLE && (pad_mask() >> (h & 3) & 1); }

/* rumble: what the game wants (goes back with a rollback state) and what the pads were told */
static WORD g_rumble[4][2]; static RB_KEEP WORD rumble_out[4][2];
static void rumble_send(int p) {
    rumble_out[p][0] = g_rumble[p][0]; rumble_out[p][1] = g_rumble[p][1];
    if (host_xinput_set_state) host_xinput_set_state((DWORD)p, rumble_out[p]);
}
void hle_rumble_sync(void) { for (int p = 0; p < 4; p++) if (memcmp(g_rumble[p], rumble_out[p], sizeof g_rumble[p])) rumble_send(p); }

/* Netplay (net.c): this PC's own pad, sampled once per frame (end of frame) and sent to the host: what port 0 would
 * read here (controller 1, keyboard, scripted input). The game then reads every port from the host's input sets. */
void hle_net_sample(uint8_t *pad20) {
    static uint32_t scratch;
    if (!scratch) scratch = karea_alloc(32);
    uint32_t keep = packet;
    net_sampling = 1;
    fill_state(scratch, 0);
    net_sampling = 0;
    packet = keep;
    memcpy(pad20, g_mem + scratch + 4, 18);
    memcpy(pad20 + 18, &net_host_bits, 2);
}

/* Netplay: what the game reads for a port = that player's session pad, through the item wheel and the shop as
 * fill_state does locally. dwPacketNumber counts reads per port (the same on every PC). */
static void net_fill_state(uint32_t dst, int port) {
    static uint32_t net_packet[4];
    uint8_t p[20];
    net_pad(port, p);
    uint16_t hb; memcpy(&hb, p + 18, 2);
    uint16_t buttons; memcpy(&buttons, p, 2);
    uint8_t analog[8]; memcpy(analog, p + 2, 8);
    int16_t lx, ly, rx, ry;
    memcpy(&lx, p + 10, 2); memcpy(&ly, p + 12, 2); memcpy(&rx, p + 14, 2); memcpy(&ry, p + 16, 2);
    int r3_free = !(hb & 0x8000);
    if (invui_enabled() && invui_wheel_input(port, rx, ry, (hb & 0x0100) != 0, (hb & 0x0200) != 0,
                                             r3_free && (hb & 0x00C0) == 0x0080)) {
        if (r3_free && !(hb & 0x0040)) buttons &= (uint16_t)~0x0080u;
        buttons &= (uint16_t)~0x000Cu;
        rx = ry = 0;
    }
    if (invui_enabled() && invui_shop_input(port, buttons, analog, lx, ly)) {
        buttons &= (uint16_t)~0x000Fu;
        memset(analog, 0, sizeof analog);
        lx = ly = 0;
    }
    if (fam_input(port, buttons, analog, lx, ly)) { buttons = 0; memset(analog, 0, sizeof analog); lx = ly = rx = ry = 0; }
    WR32(dst, ++net_packet[port & 3]);
    WR16(dst + 4, buttons);
    gt_mark(dst + 6, 8); memcpy(g_mem + dst + 6, analog, 8);
    WR16(dst + 14, (uint16_t)lx); WR16(dst + 16, (uint16_t)ly);
    WR16(dst + 18, (uint16_t)rx); WR16(dst + 20, (uint16_t)ry);
}

/* The select screen, after the game's own look for a new START (75A00, lift.py): the pads it left out; by BonfireOfDreams (Project
 * Gauntlet VR). Pad state now [1347AC], the frame before [1348F8], the pad's player or -1 [11B110]; 2FA40 gives the pad its player. */
void gt_join_all(X86Context *c) {
    for (uint32_t i = 0; i < 4; i++) {
        if ((int32_t)RD32(0x11B110u + i * 4) >= 0 || !(RD32(0x1347ACu + i * 4) & ~RD32(0x1348F8u + i * 4) & 0x40000u)) continue;
        X86Context sub = *c; sub.esp = c->esp - 4096;
        guest_call(&sub, 0x2FA40, 1, &i);
    }
}
/* sSetTexture (A8050, lift.py SOURCE_PATCHES) is about to bind texture `id` (bank << 16 | index). When the texture's record
 * has no D3D texture (it could not be made: no memory, or it was freed while its "loaded" bits stayed set) the game
 * keeps the texture bound before, and the object shows someone else's picture. Clear the bits and load it again here, with
 * the reserve at the end of RAM open. The bank table: [[14EAAC]+30], count, then 16 bytes a bank from +4: header, .., state
 * (+C; 0 = ready). Header +48 = number of textures, +58 = their definitions (0x40 each, +1C = record), +78 = loaded bits. */
void f_000A8100(X86Context *c);
extern int g_mem_reserve;   /* memory.c */
uint32_t g_tex_repaired, g_tex_broken;   /* for the F12 report */
static uint32_t tex_record(uint32_t id, uint32_t *bits, uint32_t *state) {
    uint32_t top = RD32(0x14EAACu), tab = top ? RD32(top + 0x30u) : 0, bank = id >> 16, ix = id & 0xFFFFu;
    if (!tab || (int32_t)id < 0 || bank >= RD32(tab)) return 0;
    uint32_t h = RD32(tab + 4 + bank * 16);
    *state = RD32(tab + 16 + bank * 16);
    if (!h || ix >= RD32(h + 0x48u)) return 0;
    uint32_t def = RD32(h + 0x58u), rec = def && !(RD16(def + ix * 0x40u + 8) & 0x100u) ? RD32(def + ix * 0x40u + 0x1Cu) : 0;   /* 0x100: an empty one */
    *bits = RD32(h + 0x78u) ? RD32(h + 0x78u) + ix : 0;
    return rec;
}
/* Items with a player count (show_item 4D3F0, lift.py SOURCE_PATCHES): a level's list says for each item, trap and generator from
 * how many players on it is there, or for which number only. GT_FULLLEVELS=1 (cheat, a supporter's wish): always as for four.
 * Read when a level loads; online the host's value counts (net.c sim_keys). The levels hold about twice the items for four (A1:
 * 486, 252 of them for one player). Needs above 10 mean "only with exactly need - 10 players" (C1, D1, K1.. have helpers for
 * one player there): those keep the real number, or a player alone could get stuck. */
uint32_t gt_item_players(uint32_t n, uint32_t item) {
    static int on = -1, gen; extern int g_rs_gen;
    if (on < 0 || gen != g_rs_gen) { gen = g_rs_gen; const char *e = getenv("GT_FULLLEVELS"); on = e && *e == '1'; }
    return on && !(item && (int8_t)RD8(item + 0xCC) > 10) ? 4 : n;
}
/* Shots of the Wizard and the Sorceress (end of StartMissile 2CDD0, lift.py): kept so that the effects can let them give light
 * (gpu_d3d11.c fx_light_draw). Picture only, nothing of the game is changed. Effects are at BAF360 + index * F0, +14 = node. */
static struct { uint32_t idx, node, born; } g_spells[32]; static unsigned g_spell_at;
extern unsigned gt_frame_no(void);
void gt_spell(uint32_t idx, uint32_t pl) {
    if (idx > 0x400 || pl < 1 || pl > 4) return;
    uint32_t cls = RD32(0xBB4F60u + (pl - 1) * 0x6140u + 0x0Cu), e = 0xBAF360u + idx * 0xF0u;
    if (cls != 2 && cls != 6) return;
    g_spells[g_spell_at].idx = idx; g_spells[g_spell_at].node = RD32(e + 0x14); g_spells[g_spell_at].born = gt_frame_no();
    g_spell_at = (g_spell_at + 1) % 32;
}
int gt_spell_pos(int i, float p[3]) {
    if (i >= 32) return -1;
    uint32_t n = g_spells[i].node;
    if (n < 0x10000 || n > RAM_SIZE - 0x100 || gt_frame_no() - g_spells[i].born > 300 || RD32(0xBAF360u + g_spells[i].idx * 0xF0u + 0x14) != n) return 0;
    for (int k = 0; k < 3; k++) p[k] = RDF32(n + 0x30 + 4 * k);
    /* an effect that hangs on the hero has its place in the hero's space: out through the parents (+74; rows of 4 floats, place in the 4th) */
    uint32_t up = RD32(n + 0x74);
    for (int d = 0; d < 24 && up >= 0x10000 && up <= RAM_SIZE - 0x100; d++, up = RD32(up + 0x74)) {
        float q[3];
        for (int k = 0; k < 3; k++) q[k] = p[0] * RDF32(up + 4 * k) + p[1] * RDF32(up + 0x10 + 4 * k) + p[2] * RDF32(up + 0x20 + 4 * k) + RDF32(up + 0x30 + 4 * k);
        memcpy(p, q, sizeof q);
    }
    return 1;
}
unsigned gt_spell_born(int i) { return g_spells[i].born; }
int gt_spell_live(void) {                                  /* asked for every blended draw: once a frame is enough */
    static unsigned fr = ~0u; static int live;
    if (fr == gt_frame_no()) return live;
    fr = gt_frame_no(); live = 0;
    float p[3]; for (int i = 0; i < 32 && !live; i++) live = gt_spell_pos(i, p) == 1;
    return live;
}
void gt_tex_repair(X86Context *c, uint32_t id) {
    static int off = -1, busy;
    if (off < 0) { const char *e = getenv("GT_TEXREPAIR"); off = e && *e == '0'; }
    uint32_t bits = 0, state = 0, rec = tex_record(id, &bits, &state);
    if (!rec || !bits || state || busy || RD32(rec + 0x28u + 0x20u)) return;
    static int said;
    uint8_t had = RD8(bits);
    if (!off) {
        X86Context keep = *c;
        uint8_t f60 = RD8(0x150F60u), f90 = RD8(0x150F90u);
        busy = 1; g_mem_reserve = 1;
        WR8(bits, 0);
        c->esp -= 4; WR32(c->esp, id);
        c->esp -= 4; WR32(c->esp, 0xA8050u);
        f_000A8100(c);
        g_mem_reserve = 0; busy = 0;
        *c = keep;
        WR8(0x150F60u, f60); WR8(0x150F90u, f90);
    }
    int ok = RD32(rec + 0x28u + 0x20u) != 0;
    if (ok) g_tex_repaired++; else g_tex_broken++;
    if (said < 60) {
        said++;
        LOG("[tex] bank %u texture %u had no picture (loaded bits %02X): %s\n", id >> 16, id & 0xFFFF, had, off ? "left alone" : ok ? "loaded again" : "still none");
        if (said <= 3) mem_report("then", 0);
    }
}

/* Options that last between sessions (GitHub/Reddit report: the audio volume reset at every start).
 * The options block is [BCDC20..BCDC3F]: +0 sfx volume, +4 music volume (0..255, default 0x80), +8 stereo, then the
 * other menu options. init_prefs (5DDA0) resets it at boot; the game reads T:\GameOptions.opt (same 32 bytes) only
 * when a save loads (check_prefs_loaded 57CF0) and writes it only when a save is created (MemCardCreateGaunt 57550).
 * gt_prefs_poll (every XInputGetState) writes the file when the block changes; gt_prefs_restore (end of init_prefs,
 * lift.py SOURCE_PATCHES) loads it, so the game's own loader reads the same values. */
#define PREFS_VA   0xBCDC20u
extern char g_hdd_root[32];   /* fs.c: out\\hdd, or the netplay copy */
static const char *prefs_file(void) {
    static char p[80]; snprintf(p, sizeof p, "%s/p1/TDATA/4d57000e/GameOptions.opt", g_hdd_root);
    for (char *q = p; *q; q++) if (*q == '\\') *q = '/';
    return p;
}
#define PREFS_FILE prefs_file()
static uint8_t g_prefs[0x20];
static int g_prefs_on;            /* 1 after init_prefs ran: the block holds real options */
static uint64_t g_prefs_dirty;    /* time of the last unsaved change (0 = saved) */

void gt_prefs_restore(void) {
    uint8_t b[0x20];
    FILE *f = fopen(PREFS_FILE, "rb");
    size_t n = f ? fread(b, 1, sizeof b, f) : 0;
    if (f) fclose(f);
    uint32_t sfx, mus;
    memcpy(&sfx, b, 4); memcpy(&mus, b + 4, 4);
    if (n == sizeof b && sfx <= 255 && mus <= 255) {
        uint32_t st; memcpy(&st, b + 8, 4);
        if (st > 2) memcpy(b + 8, g_mem + PREFS_VA + 8, 4);   /* stereo: the file's (GITHUB #7: mono did not last); the
                                                                * console's audio flags when the file's value is odd */
        gt_mark(PREFS_VA, sizeof b); memcpy(g_mem + PREFS_VA, b, sizeof b);
        WR32(0x1186A8u, sfx);                       /* AudioSetVolSfx / AudioSetVolMusic globals */
        WR32(0x1186ACu, mus);
        LOG("[prefs] restored sfx %u music %u stereo %u\n", sfx, mus, RD32(PREFS_VA + 8));
    }
    memcpy(g_prefs, g_mem + PREFS_VA, sizeof g_prefs);
    g_prefs_on = 1;
    g_prefs_dirty = 0;
}

/* GT_TELEPORT=x,y,z[,s] (test aid): player 0 is moved there once per level, s (default 12) seconds after it starts.
 * gt_teleport_poll arms it; gt_floor_dbg applies it inside the player update (6EB50), which works on a local copy
 * of the position: the local copy and the player's copies (+0x44, +0x54, +0x64, +0xD0, +0x9E0) move by one delta. */
static int g_tp_on = -1, g_tp_armed;
static float g_tp[4] = {0, 0, 0, 12};

static int g_tp_next; static float g_tp2[4];
static void gt_teleport_poll(void) {
    static uint64_t t0; static int done;
    if (g_tp_on < 0) {
        const char *e = getenv("GT_TELEPORT");
        g_tp_on = e && sscanf(e, "%f,%f,%f,%f", &g_tp[0], &g_tp[1], &g_tp[2], &g_tp[3]) >= 3;
    }
    if (!g_tp_on) return;
    extern char g_level_file[16]; extern int g_level_epoch; static int ep = -1;   /* not in the Tower: it only opens a message scroll there */
    if (RD32(0xBD4D60u) != 0x4010u || ep != g_level_epoch || (!strcmp(g_level_file, "levelL1") && !getenv("GT_TPTOWER"))) { ep = g_level_epoch; t0 = 0; done = 0; g_tp_armed = 0; return; }
    uint64_t now = sched_now_100ns();
    if (!t0) t0 = now;
    static uint64_t chk; static int tries;   /* the game sometimes puts the player back at once: again, at most 12 times */
    if (done && !g_tp_armed && !(getenv("GT_TPRING"))) {
        float *q = (float *)(g_mem + 0xBB4F60u + 0x44), dx = q[0] - g_tp[0], dz = q[2] - g_tp[2];
        if (!chk) chk = now + 5000000;
        else if (now > chk && tries < 12) { chk = now + 5000000; if (dx * dx + dz * dz > 64) { tries++; g_tp_armed = 1; return; } tries = 12; }
    }
    if (done && g_tp_next && !g_tp_armed) { g_tp_next = 0; done = 0; chk = 0; tries = 0; memcpy(g_tp, g_tp2, sizeof g_tp); }
    if (done || now - t0 < (uint64_t)(g_tp[3] * 1e7)) return;
    /* GT_TPRING=<r> (test aid, floor mapping): instead of one teleport, hop every 3 s to 8 points on a circle of
     * radius r around the target, then 8 more at 2r. The [pos] log shows which points are open floor. */
    static float ring = -1, c0[3]; static int hop;
    if (ring < 0) { const char *e = getenv("GT_TPRING"); ring = e ? (float)atof(e) : 0; memcpy(c0, g_tp, 12); }
    if (ring > 0) {
        if (hop >= 16) { done = 1; return; }
        float r = ring * (float)(1 + hop / 8), an = (float)(hop % 8) * 0.78539816f;
        g_tp[0] = c0[0] + r * cosf(an); g_tp[2] = c0[2] + r * sinf(an);
        LOG("[ring] hop %d r %.1f angle %d\n", hop, r, (hop % 8) * 45);
        hop++; t0 = now - (uint64_t)(g_tp[3] * 1e7) + 30000000u;
        g_tp_armed = 1;
        return;
    }
    done = 1;
    g_tp_armed = 1;
    LOG("[teleport] armed t=%.1f: %.2f %.2f %.2f\n", now / 1e7, g_tp[0], g_tp[1], g_tp[2]);
    {   /* GT_TELEPORT2=x,y,z,s[;x,y,z,s...]: more places, each s seconds after the level's start */
        static const char *e; static int first = 1; float q[4];
        if (first) { first = 0; e = getenv("GT_TELEPORT2"); }
        if (e && sscanf(e, "%f,%f,%f,%f", &q[0], &q[1], &q[2], &q[3]) == 4) { g_tp_next = 1; memcpy(g_tp2, q, sizeof q); e = strchr(e, ';'); if (e) e++; }
    }
}

/* GT_FLOORLOG=1: player 0's PlayerCollideWalls (6BBA0) in the player update, logged when it took back most of the
 * move or returned non-zero. */
void gt_walls_dbg(int phase, uint32_t mv, uint32_t pos, uint32_t player, uint32_t ret) {
    static int on = -1;
    static uint32_t mvp, psp;
    static float m0[3];
    if (on < 0) { const char *e = getenv("GT_FLOORLOG"); on = e ? atoi(e) : 0; }
    if (!on || player != 0xBB4F60u) return;
    if (!phase) { mvp = mv; psp = pos; memcpy(m0, g_mem + mv, 12); return; }
    float m1[3], ps[3], py, fy;
    memcpy(m1, g_mem + mvp, 12); memcpy(ps, g_mem + psp, 12);
    memcpy(&py, g_mem + player + 0x48, 4); memcpy(&fy, g_mem + player + 0xA18, 4);
    float l0 = sqrtf(m0[0] * m0[0] + m0[2] * m0[2]), l1 = sqrtf(m1[0] * m1[0] + m1[2] * m1[2]);
    if (on < 2 && (l0 < 0.01f || (l1 > l0 * 0.5f && !ret))) return;
    LOG("[walls] t=%.2f pos %.2f %.2f %.2f y %.2f floorY %.2f move %.3f %.3f %.3f -> %.3f %.3f %.3f ret %d\n",
        sched_now_100ns() / 1e7, ps[0], ps[1], ps[2], py, fy, m0[0], m0[1], m0[2], m1[0], m1[1], m1[2], (int)ret);
}

/* 60 fps ledge fix (GitHub issue #2: stuck "running in place" at some ledges, Swamp D1, Sky Shipyards K3).
 * PlayerCollideFloor (6BDA0) probes the floor one radius ahead and, near an edge, takes back a distance that does
 * not shrink with the step (return 2: move -= probe offset). At 30 fps the step is longer than that pull-back; at
 * 60 fps it is half as long and the pull-back cancelled it every frame. On frames of one 60 Hz tick ([BEB238] == 1)
 * the check gets the 30 fps step (move x2) and half of its result is applied: it decides as at 30 fps while the
 * player covers the same distance per second. Every player. GT_FLOORFIX=0 turns it off (A/B tests). */
void gt_floor_step(int phase, uint32_t esp) {
    static int on = -1;
    static uint32_t mvp;
    if (on < 0) { const char *e = getenv("GT_FLOORFIX"); on = !(e && *e == '0'); }
    if (!phase) {
        mvp = 0;
        if (!on || RD32(0xBEB238u) != 1) return;
        mvp = RD32(esp + 8);   /* &move (PlayerCollideFloor reuses its argument slots: keep it) */
        gt_mark(mvp, 12); float *mv = (float *)(g_mem + mvp);
        for (int i = 0; i < 3; i++) mv[i] *= 2.0f;
    } else if (mvp) {
        gt_mark(mvp, 12); float *mv = (float *)(g_mem + mvp);
        for (int i = 0; i < 3; i++) mv[i] *= 0.5f;
        mvp = 0;
    }
}

static float g_pin_d = 8.0f, g_pin_step;   /* GT_PINTEST state */
float g_it_ps[3], g_it_np[3], g_it_rad;     /* last item test of player 0: pos, probe (before the 60 fps fix), radius */
void gt_pin_report_x(void) { if (g_pin_step > 0) LOG("[pin] pickup at distance %.2f, step %.3f per frame\n", g_pin_d, g_pin_step); }
/* 60 fps item pickup (GitHub issue #5). The player update (6EB50) tests items (6CA50, call at 6F2F6: player, &pos,
 * &newpos, ...) at pos + move BEFORE the walls clip the move. A player pushing into a wall therefore reaches one
 * frame's move past it: 1/30 s of movement on the Xbox, half that at 60 fps, so an item behind thin scenery (the
 * crystal behind the tree roots in the Mausoleum, G4) was out of reach. On 1-tick frames the test gets the 30 Hz
 * reach (pos + 2 * move); newpos is restored after the call. GT_ITEMFIX=0 off, GT_ITEMFIX=2 logs. */
void gt_item_step(int phase, uint32_t esp) {
    static int on = -1;
    static uint32_t npp;
    static float keep[3];
    if (on < 0) { const char *e = getenv("GT_ITEMFIX"); on = e ? atoi(e) : 1; }
    if (!phase) {
        npp = 0;
        if (RD32(esp) == 0xBB4F60u) { memcpy(g_it_ps, g_mem + RD32(esp + 4), 12); memcpy(g_it_np, g_mem + RD32(esp + 8), 12); memcpy(&g_it_rad, g_mem + esp + 12, 4); }
        {   /* GT_PINTEST=x,y,z,t (from guest second t; test aid, issue #5): while player 0 pushes the stick, it is held on the line through
             * the item at x,y,z, D in front of it along the move direction (as a wall would hold it), and D shrinks
             * 0.01 per 60 Hz tick from 8. The [crystal] line then gives the pickup reach for this frame rate. */
            static int pin = -1; static float pc[4];
            if (pin < 0) { const char *e = getenv("GT_PINTEST"); pin = e && sscanf(e, "%f,%f,%f,%f", &pc[0], &pc[1], &pc[2], &pc[3]) == 4; }
            if (pin && RD32(esp) == 0xBB4F60u && sched_now_100ns() / 1e7 > pc[3]) {
                float *np = (float *)(g_mem + RD32(esp + 8)), *ps = (float *)(g_mem + RD32(esp + 4));
                float dx = np[0] - ps[0], dz = np[2] - ps[2], len = sqrtf(dx * dx + dz * dz);
                {   /* the item nearest to x,y,z and what the item test (4F480) reads from it */
                    static int k; static uint32_t watch; static int gone;
                    if (watch && !gone && RD16(watch + 0xC4) == 0xFFFF) {
                        gone = 1;
                        LOG("[pin] item collected at distance %.2f, move %.3f per frame, %u ticks per frame\n", g_pin_d, g_pin_step, RD32(0xBEB238u));
                    }
                    if (k++ % 30 == 0) {
                        uint32_t q = RD32(0xBD48F8), best = 0; int n = (int)RD32(0xBD4ACC); float bd = 1e30f;
                        for (int i = 0; i < n && n < 4096; i++, q += 0xF0) {
                            if (!RD32(q)) continue;
                            float *ip = (float *)(g_mem + q + 0x54), d = 0;
                            for (int v = 0; v < 3; v++) d += (ip[v] - pc[v]) * (ip[v] - pc[v]);
                            if (d < bd) { bd = d; best = q; }
                        }
                        if (best && !watch) watch = best;
                        if (best) {
                            uint32_t de = RD32(best); float *ip = (float *)(g_mem + best + 0x54);
                            float rad, hh; memcpy(&rad, g_mem + de + 0xC, 4); memcpy(&hh, g_mem + de + 0x10, 4);
                            LOG("[pin] D %.2f item %08X type %d sub %d c4=%04X c8=%d cd=%d shape %d radius %.2f height %.2f at %.2f %.2f %.2f, player %.2f %.2f %.2f\n",
                                g_pin_d, best, RD32(de), RD32(de + 4), RD16(best + 0xC4), g_mem[best + 0xC8], g_mem[best + 0xCD],
                                (int16_t)RD16(de + 8), rad, hh, ip[0], ip[1], ip[2], ps[0], ps[1], ps[2]);
                        }
                    }
                }
                if (len > 0.01f && g_pin_d > 0) {
                    g_pin_step = len;
                    g_pin_d -= 0.01f * (float)RD32(0xBEB238u);
                    g_tp[0] = pc[0] - dx / len * g_pin_d; g_tp[1] = pc[1] - 1.38f; g_tp[2] = pc[2] - dz / len * g_pin_d;
                    g_tp_armed = 2;
                }
            }
        }
        if (!on || RD32(0xBEB238u) != 1) return;
        npp = RD32(esp + 8);
        gt_mark(npp, 12); float *np = (float *)(g_mem + npp), *ps = (float *)(g_mem + RD32(esp + 4));
        memcpy(keep, np, 12);
        for (int i = 0; i < 3; i++) np[i] = ps[i] + 2.0f * (np[i] - ps[i]);
        if (on == 2 && RD32(esp) == 0xBB4F60u) {
            static int n;
            if (n++ % 30 == 0) LOG("[item] pos %.2f %.2f %.2f probe %.2f %.2f %.2f (was %.2f %.2f %.2f)\n",
                                   ps[0], ps[1], ps[2], np[0], np[1], np[2], keep[0], keep[1], keep[2]);
        }
    } else {
        if (npp) { gt_mark(npp, 12); memcpy(g_mem + npp, keep, 12); }
        npp = 0;
        if (on == 2 && RD32(esp) == 0xBB4F60u) {   /* GT_ITEMFIX=2: the item the test returned, when it changes */
            static uint32_t last;
            uint32_t it = RD32(0xBB4F60u + 0xA0C);
            if (it != last) {
                last = it;
                if (it) LOG("[item] touch %08X type %d sub %d c4=%04X c8=%d e0=%X e8=%X pending %08X\n",
                            it, RD32(RD32(it)), RD32(RD32(it) + 4), RD16(it + 0xC4), g_mem[it + 0xC8], RD32(it + 0xE0),
                            RD32(it + 0xE8), RD32(0xBB4F60u + 0xA14));
                else LOG("[item] touch none\n");
            }
        }
    }
}

/* GT_FLOORLOG=1 (60 fps research, GitHub issue #2): player 0's PlayerCollideFloor (6BDA0) call in the player
 * update (6EB50, return 6F5EC), logged when the floor check took back most of the move.
 * Args at esp: player, &pos, &move, radius (float), height (float), walls result. */
void gt_floor_dbg(int phase, uint32_t esp, uint32_t ret) {
    static int on = -1;
    static float m0[3], rad, h;
    static uint32_t mvp, psp, wret;   /* PlayerCollideFloor reuses its argument slots: read them before the call */
    if (on < 0) { const char *e = getenv("GT_FLOORLOG"); on = e ? atoi(e) : 0; }
    if (!phase) {
        if (RD32(esp) != 0xBB4F60u) { mvp = 0; return; }
        mvp = RD32(esp + 8); psp = RD32(esp + 4); wret = RD32(esp + 20);
        memcpy(&rad, g_mem + esp + 12, 4); memcpy(&h, g_mem + esp + 16, 4);
    } else if (!mvp) return;
    gt_mark(mvp, 12); gt_mark(psp, 12);
    float *mv = (float *)(g_mem + mvp), *ps = (float *)(g_mem + psp);
    if (!phase && g_tp_armed) {
        int pinned = g_tp_armed == 2;
        g_tp_armed = 0;
        uint32_t p = 0xBB4F60u;
        float *a = (float *)(g_mem + p + 0x44), d[3];
        for (int k = 0; k < 3; k++) d[k] = g_tp[k] - a[k];
        static const uint32_t offs[] = {0x44, 0x54, 0x64, 0xD0, 0x9E0};
        for (int o = 0; o < 5; o++)
            for (int k = 0; k < 3; k++) { gt_mark(p + offs[o], 12); ((float *)(g_mem + p + offs[o]))[k] += d[k]; }
        for (int k = 0; k < 3; k++) ps[k] += d[k];
        if (pinned) mv[0] = mv[1] = mv[2] = 0;   /* GT_PINTEST: held in place, as by a wall */
        else LOG("[teleport] player 0 -> %.2f %.2f %.2f\n", g_tp[0], g_tp[1], g_tp[2]);
    }
    if (!on) return;
    if (!phase) { memcpy(m0, mv, 12); return; }
    float l0 = sqrtf(m0[0] * m0[0] + m0[2] * m0[2]), l1 = sqrtf(mv[0] * mv[0] + mv[2] * mv[2]);
    if (on < 2 && (l0 < 0.01f || l1 > l0 * 0.5f)) return;
    float fy;
    uint32_t w = RD32(0xBB4F60u + 0xA18); memcpy(&fy, &w, 4);
    LOG("[floor] t=%.2f pos %.2f %.2f %.2f move %.3f %.3f %.3f -> %.3f %.3f %.3f ret %d walls %d floorY %.2f poly %08X "
        "rad %.2f h %.2f\n", sched_now_100ns() / 1e7, ps[0], ps[1], ps[2], m0[0], m0[1], m0[2], mv[0], mv[1], mv[2],
        (int)ret, (int)wret, fy, RD32(0xBB4F60u + 0xA28), rad, h);
}

static void gt_prefs_poll(void) {
    if (!g_prefs_on) return;
    uint64_t now = sched_now_100ns();
    if (memcmp(g_prefs, g_mem + PREFS_VA, sizeof g_prefs)) {
        memcpy(g_prefs, g_mem + PREFS_VA, sizeof g_prefs);
        g_prefs_dirty = now ? now : 1;
    }
    if (g_prefs_dirty && now - g_prefs_dirty > 10000000) {   /* 1 s without changes: a slider is not moving */
        FILE *f = fopen(PREFS_FILE, "wb");
        if (f) {
            fwrite(g_prefs, 1, sizeof g_prefs, f);
            fclose(f);
            uint32_t sfx, mus;
            memcpy(&sfx, g_prefs, 4); memcpy(&mus, g_prefs + 4, 4);
            LOG("[prefs] saved sfx %u music %u\n", sfx, mus);
        }
        g_prefs_dirty = 0;
    }
}

/* GT_CRYSTALS=1 (cheat): every hero in the game gets all crystals (types 1 to 8, maximum at 129B0C) and all fangs,
 * feathers and claws (129E38). Called when a gate asks (863D0, 86740) and when a count is shown (86390): the gates read the count words themselves, so filling only what is
 * shown left them shut. */
void gt_crystals(void) {
    static int cheat = -1, cgen; extern int g_rs_gen;
    if (cheat < 0 || cgen != g_rs_gen) { cgen = g_rs_gen; const char *e = getenv("GT_CRYSTALS"); cheat = e ? atoi(e) : 0; }
    if (!cheat) return;
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t p = 0xBB4F60u + i * 0x6140u, slot = RD32(p + 0xC);
        if (!RD32(p + 0xE8) || slot > 0xFFu) continue;   /* +E8 = 0: nobody plays here */
        for (uint32_t t = 1; t <= 8; t++) {
            uint32_t w = p + 0xF52u + (slot * 0x12Au + t) * 2u;
            int v = (int16_t)RD16(w), max = (int)RD32(0x129B0Cu + t * 4u);
            if (v >= 0 && v < max) { WR16(w, (uint16_t)max); LOG("[cheat] P%u: crystals of colour %u: %d -> %d\n", i + 1, t, v, max); }
        }
        for (uint32_t t = 0; t <= 2; t++) {   /* fangs, feathers, claws: four more gates of the Tower */
            uint32_t w = p + 0xF4Cu + (slot * 0x12Au + t) * 2u;
            int v = (int16_t)RD16(w), max = (int)RD32(0x129E38u + t * 4u);
            if (v >= 0 && v < max) { WR16(w, (uint16_t)max); LOG("[cheat] P%u: gate item %u: %d -> %d\n", i + 1, t, v, max); }
        }
    }
}

void x86_hle(X86Context *c, uint32_t va) {
    sched_maybe_yield();
    switch (va) {
    case 0x86390: { /* int PlayerNumCrystals(int player, int type), cdecl (TOWER.OBJ).
                     * Players at 0xBB4F60 (stride 0x6140); count words at +0xF52 indexed by save slot [+0xC] * 0x12A
                     * + type; a negative count means "has all" (the per-type maximum at 0x129B0C).
                     * The cheat GT_CRYSTALS: gt_crystals above. */
        gt_crystals();
        uint32_t p = 0xBB4F60 + ARG(0) * 0x6140, type = ARG(1);
        uint32_t w = p + 0xF52 + (RD32(p + 0xC) * 0x12A + type) * 2;
        int max = (int)RD32(0x129B0C + type * 4);
        int v = (int16_t)RD16(w);
        if (v < 0) v = max;
        c->eax = (uint32_t)v;
        c->esp += 4;
        return;
    }
    case 0x51100: { /* int player_collis_exit(Player *p), cdecl (ITEMS.OBJ): the exit number the player stands on.
                     * Default -1 when [BD4C10] != 0, else 0. p+0xA10 = touched item; an exit item has type
                     * [[item]] == 9 (subtype [+4] 0x32 excluded) and its number at +0xDC (int16). Items at [BD48F8]
                     * (stride 0xF0, count [BD4ACC], +0xC4 == -1 = unused). The debug sound call under
                     * [BD4D60] & 0x8000 is skipped.
                     * Test cheat (F8 / scripted "exit"): on press, every player touches the exit nearest to player 0.
                     * Items and players keep their position at +0x44 (x, y up, z); players also keep pos + (0, 4.4, 0)
                     * at +0x54 and pos + (0, 2.5, 0) at +0x64, which move by the same delta. Collision then finds the
                     * exit, and ProcessItems / do_players run the real exit sequence. */
        uint32_t p = ARG(0);
        int r = RD32(0xBD4C10) ? -1 : 0;
        uint32_t it = RD32(p + 0xA10);
        if (it) {
            uint32_t d = RD32(it);
            if (RD32(d) == 9 && RD32(d + 4) != 0x32) r = (int16_t)RD16(it + 0xDC);
        }
        /* The cheat touches the exit for every player: all_players_go_to_same_level (67170) only changes the level
         * when each player in state 1 (playing) or 4 (exiting) is in state 4 on the same exit number, so with two
         * players touching it for player 0 alone never left the level. The exit is chosen from player 0's position,
         * so every player gets the same one. */
        int want = p >= 0xBB4F60 && p < 0xBB4F60 + 4 * 0x6140 && (p - 0xBB4F60) % 0x6140 == 0 ? exit_cheat() : 0;
        if (want) {
            /* the active exit item (type 9; subtype 0x32 = Tower hub pad) nearest to player 0, or the one numbered NUM */
            uint32_t a = RD32(0xBD48F8), best = 0;
            int n = (int)RD32(0xBD4ACC);
            float pp[3], bd = 1e30f;
            memcpy(pp, g_mem + 0xBB4F60 + 0x44, 12);
            static int exitlist = -1, listed_n = -1;
            static double listed_t;
            double now_s = sched_now_100ns() / 1e7;
            if (exitlist < 0) { const char *e = getenv("GT_EXITLIST"); exitlist = e && *e == '1'; }
            if (exitlist && (listed_n != n || now_s - listed_t > 10)) {   /* GT_EXITLIST=1: list the exit items
                                                                         * when the item count changes, or every 10 s */
                listed_n = n;
                listed_t = now_s;
                uint32_t q = a;
                for (int i = 0; i < n; i++, q += 0xF0) {
                    if ((int16_t)RD16(q + 0xC4) == -1 || RD32(RD32(q)) != 9) continue;
                    float ip[3];
                    memcpy(ip, g_mem + q + 0x44, 12);
                    LOG("[exits] %08X sub %X num %04X c4=%04X pos %.1f %.1f %.1f\n", q, RD32(RD32(q) + 4),
                        RD16(q + 0xDC), RD16(q + 0xC4), ip[0], ip[1], ip[2]);
                }
            }
            for (int i = 0; i < n; i++, a += 0xF0) {
                if ((int16_t)RD16(a + 0xC4) == -1 || RD32(RD32(a)) != 9) continue;
                if (want != 1 && (uint16_t)RD16(a + 0xDC) != (want & 0xFFFF)) continue;
                /* nearest-exit mode skips secret-level exits (number 0x0Cxx, levelS*: they return to the level) */
                if (want == 1 && ((uint16_t)RD16(a + 0xDC) >> 8) == 0x0C) continue;
                float ip[3], d = 0;
                memcpy(ip, g_mem + a + 0x44, 12);
                for (int v = 0; v < 3; v++) d += (ip[v] - pp[v]) * (ip[v] - pp[v]);
                if (d < bd) { bd = d; best = a; }
            }
            if (best) {
                WR32(p + 0xA10, best);
                /* +0xE0 = mask of the players touching the exit (bit = port): ProcessItems (5429E) only runs the
                 * exit when it equals the mask of the players in the exit state */
                WR32(best + 0xE0, RD32(best + 0xE0) | 1u << ((p - 0xBB4F60) / 0x6140));
                if (RD32(RD32(best) + 4) != 0x32) r = (int16_t)RD16(best + 0xDC);
                static int logged_p[4];
                int pi = (int)((p - 0xBB4F60) / 0x6140), logged = logged_p[pi]++;
                /* waves done in the exit's world: byte at p + 0x3474 + slot * 0xE + world (world = num >> 8) */
                int num = (int16_t)RD16(best + 0xDC), world = num > 0 ? (num >> 8) & 0xF : 0;
                if (logged % 30 == 0) LOG("[cheat] P%d touch exit %X sub %d num %X c4=%04X waves[%d]=%02X dist %.1f ab4=%d e8=%d c10=%d c24=%d cbc=%d ce0=%d e8s %d %d %d %d\n",
                    pi + 1, best, RD32(RD32(best) + 4), num & 0xFFFF, RD16(best + 0xC4), world,
                    g_mem[p + 0x3474 + RD32(p + 0xC) * 0xE + world], sqrtf(bd), (int16_t)RD16(p + 0xAB4),
                    RD32(p + 0xE8), RD32(0xBD4C10), RD32(0xBD4C24), RD32(0xBD4CBC), RD32(0xBD4CE0),
                    RD32(0xBB4F60 + 0xE8), RD32(0xBB4F60 + 0x6140 + 0xE8), RD32(0xBB4F60 + 2 * 0x6140 + 0xE8), RD32(0xBB4F60 + 3 * 0x6140 + 0xE8));
            }
        }
        c->eax = (uint32_t)r;
        c->esp += 4;
        return;
    }
    case 0xB1B72: /* DWORD GetTickCount(void): polled in timing loops, so it yields (above) */
        sched_time_read();
        c->eax = (uint32_t)(sched_now_100ns() / 10000);
        {   /* GT_TICKLOG=1: histogram of GetTickCount callers every 10 s (timing research) */
            static int on = -1; static uint32_t ra[64], cnt[64]; static uint64_t next;
            if (on < 0) on = getenv("GT_TICKLOG") != NULL;
            if (on) {
                uint32_t r = RD32(c->esp);
                int i = 0;
                while (i < 64 && ra[i] && ra[i] != r) i++;
                if (i < 64) { ra[i] = r; cnt[i]++; }
                uint64_t now = sched_now_100ns();
                if (now > next) {
                    next = now + 100000000ull;
                    for (int k = 0; k < 64 && ra[k]; k++) { LOG("[tick] %08X x%u\n", ra[k], cnt[k]); cnt[k] = 0; }
                }
            }
        }
        c->esp += 4;
        return;
    case 0x10F49F: /* VOID XInitDevices(DWORD n, PXDEVICE_PREALLOC_TYPE types) */
        ret_std(c, 2, 0);
        return;
    case 0x10F4A4: /* DWORD XGetDevices(PXPP_DEVICE_TYPE type) */
        ret_std(c, 1, pad_mask());
        return;
    case 0x10F4C6: { /* BOOL XGetDeviceChanges(type, PDWORD inserted, PDWORD removed) */
        uint32_t ins = ARG(1), rem = ARG(2);
        uint32_t cur = pad_mask(), in = cur & ~pad_reported, out = pad_reported & ~cur;
        if (ins) WR32(ins, in);
        if (rem) WR32(rem, out);
        pad_reported = cur;
        ret_std(c, 3, (in | out) != 0);
        return;
    }
    case 0x10F447: { /* DWORD XInputSetState(HANDLE, PXINPUT_FEEDBACK): rumble. XINPUT_FEEDBACK_HEADER = dwStatus,
                      * hEvent, Reserved[58]; then wLeftMotorSpeed (+0x42), wRightMotorSpeed (+0x44). The game skips a
                      * new request while dwStatus == ERROR_IO_PENDING (997), so the request completes at once. */
        uint32_t h = ARG(0), fb = ARG(1);
        host_xinput_init();
        if (host_xinput_set_state) {
            int p = (int)((h - PAD_HANDLE) & 3);
            g_rumble[p][0] = RD16(fb + 0x42); g_rumble[p][1] = RD16(fb + 0x44);
            if (!g_rb_fast) rumble_send(p);
        }
        WR32(fb, 0);
        ret_std(c, 2, 997);
        return;
    }
    case 0x10F199: /* HANDLE XInputOpen(type, DWORD port, DWORD slot, PXINPUT_POLLING_PARAMETERS) */
        LOG("[pad] XInputOpen port %u slot %u t=%.1f\n", ARG(1), ARG(2), sched_now_100ns() / 1e7);
        ret_std(c, 4, ARG(1) < 4 && (pad_mask() >> ARG(1) & 1) ? PAD_HANDLE | ARG(1) : 0);
        return;
    case 0x10F1EF: /* VOID XInputClose(HANDLE) */
        ret_std(c, 1, 0);
        return;
    case 0x10F1FB: { /* DWORD XInputGetCapabilities(HANDLE, PXINPUT_CAPABILITIES) */
        uint32_t caps = ARG(1);
        gt_mark(caps, 26); memset(g_mem + caps, 0, 26);
        WR8(caps, 1);                        /* SubType: gamepad */
        WR16(caps + 4, 0x00FF);              /* In.Gamepad: every digital button */
        memset(g_mem + caps + 6, 0xFF, 8);   /* analog buttons: full range */
        WR16(caps + 14, 0xFFFF); WR16(caps + 16, 0xFFFF); WR16(caps + 18, 0xFFFF); WR16(caps + 20, 0xFFFF);
        WR16(caps + 22, 0xFFFF); WR16(caps + 24, 0xFFFF); /* Out: rumble motors */
        ret_std(c, 2, pad_ok(ARG(0)) ? 0 : ERROR_DEVICE_NOT_CONNECTED_);
        return;
    }
    case 0x10F3D8: { /* DWORD XInputGetState(HANDLE, PXINPUT_STATE) */
        uint32_t h = ARG(0);
        if (!pad_ok(h)) { ret_std(c, 2, ERROR_DEVICE_NOT_CONNECTED_); return; }
        if (net_active()) net_fill_state(ARG(1), (int)(h & 3));
        else fill_state(ARG(1), (int)(h & 3));
        if (g_rb_wrong) { uint32_t p = ARG(1); WR16(p + 14, (uint16_t)(RD16(p + 14) ? 0 : 32767)); WR16(p + 16, (uint16_t)(RD16(p + 16) ? 0 : 0x8001)); WR8(p + 6, (uint8_t)(RD8(p + 6) ? 0 : 255)); }   /* rb.c test: a missed prediction */
        gt_prefs_poll();
        if ((h & 3) == 0) { void fam_tick(X86Context *); fam_tick(c); }   /* familiar.c */
        if ((h & 3) == 0) gt_teleport_poll();
        if ((h & 3) == 0) gt_cloud9_poll(c);
        if ((h & 3) == 0) gt_gore_poll(c);
        if ((h & 3) == 0) {   /* GT_INVLOG=1: player 0's powerup slots (time, type, flags) when they change */
            static int il = -1; static uint8_t last[31 * 16];
            if (il < 0) { const char *e = getenv("GT_INVLOG"); il = e && *e == '1'; }
            uint8_t *sl = g_mem + 0xBB4F60u + 0x130u;
            if (il && memcmp(last, sl, sizeof last)) {
                for (int i = 0; i < 31; i++) {
                    float t; memcpy(&t, sl + i * 16, 4);
                    float o; memcpy(&o, last + i * 16, 4);
                    if ((t != 0.0f) != (o != 0.0f) || memcmp(sl + i * 16 + 4, last + i * 16 + 4, 12))
                        LOG("[inv] slot %d time %.1f type %u +8 %08X flags %08X state %u\n", i, t, RD32(0xBB4F60u + 0x134u + i * 16),
                            RD32(0xBB4F60u + 0x138u + i * 16), RD32(0xBB4F60u + 0x13Cu + i * 16), g_mem[0xBB4F60u + 0x330u + i]);
                }
                memcpy(last, sl, sizeof last);
            }
        }
        {   /* GT_TURBOLOG=1: player 0 turbo meter (+0x98C) and the value its meter shows (+0x990) every 0.25 s, with
             * the buttons held (proof that a turbo attack empties the HUD arc) */
            static int on = -1; static uint64_t next;
            if (on < 0) on = getenv("GT_TURBOLOG") != NULL;
            uint64_t now = sched_now_100ns();
            if (on && (h & 3) == 0 && now > next) {
                next = now + 2500000;
                uint32_t a = RD32(0xBB4F60u + 0x98C), b = RD32(0xBB4F60u + 0x990); float fa, fb;
                memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                uint32_t st = ARG(1);
                LOG("[turbo] t=%.2f meter %.1f shown %.1f buttons %04X analog %02X %02X %02X %02X %02X %02X %02X %02X\n",
                    now / 1e7, fa, fb, RD16(st + 4), g_mem[st + 6], g_mem[st + 7], g_mem[st + 8], g_mem[st + 9],
                    g_mem[st + 10], g_mem[st + 11], g_mem[st + 12], g_mem[st + 13]);   /* XINPUT_GAMEPAD at +4 */
            }
        }
        {   /* GT_POSLOG=1: player 0 position (parent-relative floats at +0x44) every 0.5 s (frame-rate research) */
            static int on = -1; static uint64_t next;
            if (on < 0) on = getenv("GT_POSLOG") != NULL;
            uint64_t now = sched_now_100ns();
            if (on && now > next) {
                next = now + 5000000;
                float v[3];
                for (int k = 0; k < 3; k++) { uint32_t w = RD32(0xBB4F60u + 0x44 + k * 4); memcpy(&v[k], &w, 4); }
                int ne = 0;   /* enemy slots (0xBD4D80, stride 0x394): non-zero state */
                for (int k = 0; k < 64; k++) ne += RD32(0xBD4D80u + k * 0x394u) != 0;
                uint32_t fy = RD32(0xBB4F60u + 0xA18); float fyf; memcpy(&fyf, &fy, 4);
                LOG("[pos] t=%.1f %.2f %.2f %.2f enemies %d floor %.2f wobj %08X\n", now / 1e7, v[0], v[1], v[2], ne,
                    fyf, RD32(0xBB4F60u + 0xA28));
                /* GT_ITEMLIST=1 (with GT_POSLOG): every level item (type, subtype, number, position) when the count
                 * changes. Items at [BD48F8] (stride 0xF0, count [BD4ACC], +0xC4 == -1 = unused), info [[item]]. */
                static int il = -1, il_n = -1;
                if (il < 0) { const char *e = getenv("GT_ITEMLIST"); il = e && *e == '1'; }
                int n = (int)RD32(0xBD4ACC);
                if (il && n > 0 && n < 4096) { extern void item_here(uint32_t first, int count); item_here(RD32(0xBD48F8), n); }
                if (il && n != il_n && n > 0 && n < 4096) {
                    il_n = n;
                    uint32_t q = RD32(0xBD48F8);
                    for (int i = 0; i < n; i++, q += 0xF0) {
                        if ((int16_t)RD16(q + 0xC4) == -1 || !RD32(q)) continue;
                        float ip[3];
                        memcpy(ip, g_mem + q + 0x44, 12);
                        extern uint32_t item_name(uint32_t rec, char out[17]); char nm[17]; item_name(q, nm);
                        LOG("[item] %3d %08X type %d sub %d num %X amount %d secs %.1f pos %.1f %.1f %.1f %s\n", i, q, RD32(RD32(q)),
                            RD32(RD32(q) + 4), RD32(q + 0xDC), (int)RD32(q + 0xE0), RDF32(q + 0xE4), ip[0], ip[1], ip[2], nm);
                    }
                }
            }
        }
        {   /* GT_GOD=1 (test cheat): keep every living player at full health. Health = float at player + 0x3658
             * (players 0xBB4F60, stride 0x6140); max as player_max_health (66EC0): (level - 1) * [1149A8] +
             * [114C50], capped at [114C48], level = player + 0x6108. */
            static int god = -1, ggen; extern int g_rs_gen;
            if (god < 0 || ggen != g_rs_gen) { ggen = g_rs_gen; const char *e = getenv("GT_GOD"); god = e ? atoi(e) : 0; }
            if (god) {
                double k, b; float cap;
                uint64_t kb = RD64(0x1149A8), bb = RD64(0x114C50); uint32_t cb = RD32(0x114C48);
                memcpy(&k, &kb, 8); memcpy(&b, &bb, 8); memcpy(&cap, &cb, 4);
                for (int i = 0; i < 4; i++) {
                    uint32_t p = 0xBB4F60u + (uint32_t)i * 0x6140u;
                    uint32_t hb = RD32(p + 0x3658); float hp; memcpy(&hp, &hb, 4);
                    if (!(hp > 0.0f)) continue;
                    double m = ((int32_t)RD32(p + 0x6108) - 1) * k + b;
                    float mf = (float)(m > cap ? cap : m);
                    if (hp < mf) { memcpy(&hb, &mf, 4); WR32(p + 0x3658, hb); }
                }
            }
        }
        {   /* GT_BOSSTIMER=1 (cheat, GitHub issue #10): in a boss fight the game runs a used item's time down 3 times
             * as fast (634D0, see lift.py SOURCE_PATCHES_ANY); with the cheat it runs at the normal rate there. */
            static int bgen = -1; extern int g_rs_gen, g_item_boss_x1;
            if (bgen != g_rs_gen) { bgen = g_rs_gen; const char *e = getenv("GT_BOSSTIMER"); g_item_boss_x1 = e && *e == '1'; }
            /* GT_PUPLOG=1 (test): once a second, player 1's running items (slot:time) and the boss words the item
             * update reads. GT_PUPLOG=2 also switches held items ON, so a scripted run has timers to watch. */
            static int plog = -1; static double plast;
            if (plog < 0) { const char *e = getenv("GT_PUPLOG"); plog = e ? atoi(e) : 0; }
            if (plog && RD32(0xBD4D60u) == 0x4010u) {
                double now = sched_now_100ns() / 1e7;
                uint32_t p = 0xBB4F60u;
                if (plog >= 2) for (int k = 0; k < 31; k++) if (g_mem[p + 0x330 + k] == 1 && RD32(p + 0x130 + k * 0x10)) { gt_mark(p + 0x330 + k, 1); g_mem[p + 0x330 + k] = 2; }
                if (now - plast >= 1.0) {
                    plast = now;
                    char line[200]; int n = 0;
                    for (int k = 0; k < 31 && n < 150; k++) {
                        uint32_t tb = RD32(p + 0x130 + k * 0x10); float t; memcpy(&t, &tb, 4);
                        if (g_mem[p + 0x330 + k] == 2 && t > 0) n += snprintf(line + n, sizeof line - n, " %d:%.2f", k, t);
                    }
                    line[n] = 0;
                    LOG("[pup] t=%.2f speed %.2f boss %d active %u hold %u cheat %d items%s\n", now, RDF32(p + 0x110), (int32_t)RD32(0xBED088u), RD32(0x1341FCu), RD32(0x134200u), g_item_boss_x1, line);
                }
            }
        }
        {   /* GT_ARENALOG=1 (test): the game's model slots (limit 21), animation banks (limit 24) and free memory, on a change. */
            static int al = -1; static uint32_t last;
            if (al < 0) { const char *e = getenv("GT_ARENALOG"); al = e && *e == '1'; }
            if (al && RD32(0xB88870u)) {
                uint32_t nm = RD32(RD32(0xB88870u)), nb = RD32(0x1334C8u), fr = RD32(0xB8916Cu) - RD32(0xB891A0u);
                if ((nm ^ nb << 8 ^ fr) != last) {
                    last = nm ^ nb << 8 ^ fr;
                    LOG("[arena] mode %X level %u models %u banks %u free %u KB table %08X\n", RD32(0xBD4D60u), RD32(0xBD4C00u), nm, nb, fr >> 10, RD32(0xB88870u));
                }
            }
        }
        {   /* GT_ALLCHARS=1 (cheat): every secret character can be picked. The game's useable_class (74E70) allows
             * class numbers 8 and up only when bit (class - 8) of the word at player + 0xBF0 is set; the cheat keeps
             * the low eight bits set in all four player slots (the select screen runs before a slot has joined). */
            static int allc = -1, agen; extern int g_rs_gen;
            if (allc < 0 || agen != g_rs_gen) { agen = g_rs_gen; const char *e = getenv("GT_ALLCHARS"); allc = e && *e == '1'; }
            if (allc)
                for (int i = 0; i < 4; i++) {
                    uint32_t p = 0xBB4F60u + (uint32_t)i * 0x6140u;
                    uint16_t m = RD16(p + 0xBF0);
                    if ((m & 0xFF) != 0xFF) WR16(p + 0xBF0, (uint16_t)(m | 0xFF));
                }
        }
        {   /* GT_TESTCLASS=<0..15> (test runs only): player 1's class is held at this number (0 war, 1 val, 2 wiz, 3 arc,
             * 4 dwf, 5 kni, 6 sor, 7 jes, 8.. secret), so a scripted run gets a known character whatever the select
             * screen's cursor did. */
            static int tc = -2;
            if (tc == -2) { const char *e = getenv("GT_TESTCLASS"); tc = e && *e ? atoi(e) & 15 : -1; }
            if (tc >= 0) { WR32(0xBB4F60u + 0x0Cu, (uint32_t)tc); WR32(0xBB4F60u + 0x08u, (uint32_t)(tc < 8 ? tc : tc - 8)); }
            static int tk = -2;   /* GT_TESTCOL=<0..3>: and the colour: 0 yellow, 1 blue, 2 red, 3 green */
            if (tk == -2) { const char *e = getenv("GT_TESTCOL"); tk = e && *e ? atoi(e) & 3 : -1; }
            if (tk >= 0) WR32(0xBB4F60u + 0x04u, (uint32_t)tk);
            {   /* GT_TESTSWAP=31,33,20: hero of the 1st, 2nd .. visit to the select screen: class (hex digit) and colour */
                static const char *sw; static int si, vis = -1, in; if (!si) { si = 1; sw = getenv("GT_TESTSWAP"); }
                if (sw) {
                    int sel = RD32(0xBD4D60u) == 0x400Bu; if (sel && !in) vis++; in = sel;
                    int k = vis < 0 ? 0 : vis, n = (int)(strlen(sw) + 1) / 3; if (k >= n) k = n - 1;
                    int cl = sw[k * 3] <= '9' ? sw[k * 3] - '0' : (sw[k * 3] | 32) - 'a' + 10;
                    WR32(0xBB4F60u + 0x0Cu, (uint32_t)cl); WR32(0xBB4F60u + 0x08u, (uint32_t)(cl < 8 ? cl : cl - 8)); WR32(0xBB4F60u + 0x04u, (uint32_t)(sw[k * 3 + 1] - '0'));
                }
            }
        }
        {   /* Launcher cheats, applied to every living player (players 0xBB4F60, stride 0x6140, health float +0x3658).
             * GT_GOLD=1: gold (+0x3668, the game caps it at 99999) kept at 99999.
             * GT_MAXLEVEL=1: level (+0x6108) set to 99 with its experience (+0x3664, threshold as ModifyExp 67A30:
             * level n needs n*0x11F8 - 0x1B0D0 above level 60), then PlayerUpdateAtts (61F20) recomputes the stats. */
            static int gold = -1, maxlv = -1, mgen; extern int g_rs_gen;
            if (mgen != g_rs_gen) { mgen = g_rs_gen; gold = maxlv = -1; }
            if (gold < 0) { const char *e = getenv("GT_GOLD"); gold = e && *e == '1'; }
            if (maxlv < 0) { const char *e = getenv("GT_MAXLEVEL"); maxlv = e && *e == '1'; }
            if (gold || maxlv)
                for (int i = 0; i < 4; i++) {
                    uint32_t p = 0xBB4F60u + (uint32_t)i * 0x6140u;
                    uint32_t hb = RD32(p + 0x3658); float hp; memcpy(&hp, &hb, 4);
                    if (!(hp > 0.0f) || !RD32(p + 0xE8)) continue;   /* +0xE8: 0 while the slot has not joined */
                    {   /* GT_UNLOCK=<pad, hex> (test aid, e.g. 703 = Mausoleum): the earlier waves of that world count as
                         * done from the moment the player joins, so the hub shows the pad as open when it loads */
                        static int unl = -1;
                        if (unl < 0) { const char *e = getenv("GT_UNLOCK"); unl = e ? (int)strtol(e, NULL, 16) : 0; }
                        if (unl > 0xFF) gt_mark(p + 0x3474, 0xE0), g_mem[p + 0x3474 + RD32(p + 0xC) * 0xE + ((unl >> 8) & 0xF)] |= (uint8_t)((1u << (unl & 7)) - 1u);
                    }
                    if (gold && RD32(p + 0x3668) != 99999) WR32(p + 0x3668, 99999);
                    int lv = (int32_t)RD32(p + 0x6108);
                    {   /* GT_TESTLEVEL=n (test, with GT_GOLD=1): every hero is level n, without its experience points */
                        const char *tl = getenv("GT_TESTLEVEL");
                        if (tl && *tl && lv >= 1) WR32(p + 0x6108, (uint32_t)atoi(tl));
                    }
                    if (maxlv && lv >= 1 && lv < 99) {
                        WR32(p + 0x6108, 99);
                        uint32_t need = 99 * 0x11F8 - 0x1B0D0;
                        if (RD32(p + 0x3664) < need) WR32(p + 0x3664, need);
                        uint32_t args[3] = {p, RD32(p + 0xC), 0};
                        X86Context sub = *c;
                        sub.esp = c->esp - 256;
                        guest_call(&sub, 0x61F20, 3, args);
                        LOG("[cheat] player %d level %d -> 99\n", i, lv);
                    }
                }
            {   /* Poison gas stays its whole time. The game has 64 effect slots; when they are full (the blood of the enemies in the
                 * gas is enough) StartFX (7AD50) throws out the effect that ends first, unless bit 31 of its flags is set. */
                static int keep = -1; if (keep < 0) { const char *e = getenv("GT_GASKEEP"); keep = !e || atoi(e); }
                uint32_t cnt = RD32(0xBAE838u);
                for (uint32_t k = 0; keep && k < cnt && k < 64; k++) {
                    uint32_t e = 0xBAF360u + k * 0xF0u, ty = RD32(e + 0x60);
                    if (ty >= 0x18 && ty <= 0x1B && RD32(e + 0x14) && RD32(e + 0xB4) == 0x800u) WR32(e + 0x64, RD32(e + 0x64) | 0x80000000u);
                    /* The magic of a potion too (StartMagicFX 7BB00 puts its kind, 1 to 4, at +B4; 12756C = the effect of each kind): in a big fight
                     * it was thrown out like the gas, and a fire spell could not be seen at all. */
                    uint32_t mk = RD32(e + 0xB4);
                    if (mk >= 1 && mk <= 4 && ty == RD32(0x12756Cu + mk * 4) && RD32(e + 0x14)) WR32(e + 0x64, RD32(e + 0x64) | 0x80000000u);
                }
            }
            {   /* GT_FXTEST=1,2,3,4,16,19 (test aid): starts these effects in turn, one every 5 s, beside player 0: 1 to 4 the
                 * magic of a potion (StartMagicFX), 5 to 8 its shield, hex 10 and up a type of StartExplosion (16 explosion, 19 poison
                 * gas), hex 40 and up effect n - 40 of the game's table (5C chest ring, 5E and 5F broken things, 4C 4F 52 55 deaths by an element). */
                static const char *ft; static int fi, fk; static unsigned fnext, fill;
                if (fill && gt_frame_no() >= fill) {      /* GT_FXFILL=1: 15 frames later all 64 slots get effects that end after it, as in a big fight */
                    fill = 0; uint32_t pos = c->esp - 0x100u; memcpy(g_mem + pos, g_mem + 0xBB4F60u + 0x44, 12); WRF32(pos, RDF32(pos) + 14);
                    for (int k = 0; k < 130; k++) {
                        X86Context sub = *c; sub.esp = c->esp - 0x400u; uint32_t args[5] = {k & 1 ? 0x5Eu : 0x4Cu, pos, 0, 0, 0x800}; guest_call(&sub, 0x7B0B0, 5, args); if (!k || k == 129) LOG("[fxtest] filler %d: entry %d\n", k, (int)sub.eax);
                        if (sub.eax < 64) { uint32_t e = 0xBAF360u + sub.eax * 0xF0u; WRF32(e + 0x68, RDF32(0xBEB258u) + 6); }
                    }
                    LOG("[fxtest] frame %u: table filled, %u in use\n", gt_frame_no(), RD32(0xBAE838u));
                }
                if (!fi) { fi = 1; ft = getenv("GT_FXTEST"); }
                if (ft && *ft) {
                    if (RD32(0xBD4D60u) != 0x4010u || !RD32(0xBB4F60u + 0xE8)) fnext = gt_frame_no() + 300;
                    else if (gt_frame_no() >= fnext) {
                        const char *q = ft; int n = 1; for (const char *k = ft; *k; k++) n += *k == ',';
                        for (int k = fk % n; k; k--) q = strchr(q, ',') + 1;
                        uint32_t kind = (uint32_t)strtoul(q, NULL, 16), pos = c->esp - 0x100u, dmg, rad; float w[3], fd = 1, fr = 32;
                        memcpy(&dmg, &fd, 4); memcpy(&rad, &fr, 4); memcpy(w, g_mem + 0xBB4F60u + 0x44, 12);
                        w[0] += kind < 0x10 ? 0 : 7.0f; memcpy(g_mem + pos, w, 12); fk++; fnext = gt_frame_no() + 200;
                        X86Context sub = *c; sub.esp = c->esp - 0x400u;
                        if (kind >= 5 && kind <= 8) {
                            fr = 20; memcpy(&rad, &fr, 4);
                            uint32_t args[5] = {0, dmg, rad, kind - 4, 0}; guest_call(&sub, 0x7BE90, 5, args);
                            uint32_t at[2] = {RD32(0xBAF374u + sub.eax * 0xF0u), RD32(0xBB4F60u + 0x74u)}; sub.esp = c->esp - 0x400u; guest_call(&sub, 0x9CFF0, 2, at);
                        } else if (kind >= 0x40) { uint32_t args[5] = {kind - 0x40u, pos, 0, 0, 0x800}; guest_call(&sub, 0x7B0B0, 5, args); }
                        else if (kind < 0x10) { uint32_t args[5] = {pos, dmg, rad, kind, 0}; guest_call(&sub, 0x7BB00, 5, args); }
                        else { uint32_t args[4] = {pos - 0x30u, dmg, kind, 0}; guest_call(&sub, 0x7B5D0, 4, args); }
                        LOG("[fxtest] frame %u: effect %X, entry %d\n", gt_frame_no(), kind, (int)sub.eax);
                        if (sub.eax < 64) { uint32_t e = 0xBAF360u + sub.eax * 0xF0u; LOG("[fxtest] type %X flags %08X kind %X table %X\n", RD32(e + 0x60), RD32(e + 0x64), RD32(e + 0xB4), RD32(0x12756Cu + (kind & 7) * 4)); }
                        if (getenv("GT_FXFILL")) fill = gt_frame_no() + 15;
                    }
                }
            }
            /* GT_POWERUPS=1 (test cheat, inventory UI): once per level, joined players get five powerups through
             * PlayerAddPowerup (62140; cdecl player, type, attributeadd (float), specialflags, seconds): Fire Shield,
             * FireBall, Speed, Magic, XRay. GT_POWERUPS=2: twelve (wheel pages), timers 20 s + 15 s per item.
             * Level = game mode [BD4D60] 0x4010. */
            static int pups = -1, pups_done;
            if (pups < 0) { const char *e = getenv("GT_POWERUPS"); pups = e ? atoi(e) : 0; }
            if (pups) {
                if (RD32(0xBD4D60u) != 0x4010u) pups_done = 0;
                else if (!pups_done) {
                    static const uint32_t set[12][2] = {{6, 0x1}, {5, 0x40000}, {7, 0}, {8, 0}, {9, 0x2},
                                                        {9, 0x1}, {9, 0x4}, {9, 0x100}, {6, 0x2},
                                                        {5, 0x100000}, {5, 0x80000}, {9, 0x80000}};
                    int nset = pups >= 2 ? 12 : 5;
                    uint32_t all[31][2];
                    if (pups == 5) {   /* GT_POWERUPS=5 (test): a real speed boost and the shop's old one */
                        nset = 2; all[0][0] = 7; all[0][1] = 0; all[1][0] = 9; all[1][1] = 0x10000u;
                    } else if (pups == 6) {   /* GT_POWERUPS=6 (test): only the shop's old one */
                        nset = 1; all[0][0] = 9; all[0][1] = 0x10000u;
                    } else if (pups == 7) {   /* GT_POWERUPS=7 (test): Invulnerable, switched on */
                        nset = 1; all[0][0] = 6; all[0][1] = 0x10000u;
                    } else if (pups == 4) {   /* GT_POWERUPS=4 (test): the four amulets (type 5, value 1..4) */
                        for (nset = 0; nset < 4; nset++) { all[nset][0] = 5; all[nset][1] = (uint32_t)nset + 1; }
                    } else if (pups == 3) {   /* GT_POWERUPS=3: the first 31 items of the mini_inv_items table (0x123788) */
                        uint32_t cnt = RD32(0x123B0Cu);
                        nset = 0;
                        for (uint32_t e = 0; e < cnt && e < 128 && nset < 31; e++) {
                            uint32_t ty = RD32(0x123788u + e * 12u), fl = RD32(0x123788u + e * 12u + 4u);
                            if (ty < 5 || ty > 9 || (fl & 0xF000u && ty == 9)) continue;   /* skip boss pieces */
                            all[nset][0] = ty; all[nset][1] = fl; nset++;
                        }
                    }
                    float one = 1.0f;
                    uint32_t one_b;
                    memcpy(&one_b, &one, 4);
                    for (int i = 0; i < 4; i++) {
                        uint32_t p = 0xBB4F60u + (uint32_t)i * 0x6140u;
                        if (!RD32(p + 0xE8)) continue;
                        for (int k = 0; k < nset; k++) {
                            float secs = pups == 2 ? 20.0f + 15.0f * (float)k : 120.0f;
                            uint32_t secs_b;
                            memcpy(&secs_b, &secs, 4);
                            uint32_t ty = pups >= 3 ? all[k][0] : set[k][0], fl = pups >= 3 ? all[k][1] : set[k][1];
                            uint32_t args[5] = {p, ty, one_b, fl, secs_b};
                            X86Context sub = *c;
                            sub.esp = c->esp - 256;
                            guest_call(&sub, 0x62140, 5, args);
                        }
                        if (pups == 7) for (uint32_t k = 0; k < 32; k++) if (RD32(p + 0x130u + k * 0x10u) & 0x7FFFFFFFu) { gt_mark(p + 0x330u + k, 1); g_mem[p + 0x330u + k] = 2; }   /* switched on */
                        LOG("[cheat] player %d: %d powerups\n", i, nset);
                    }
                    pups_done = 1;
                }
            }
        }
        ret_std(c, 2, 0);
        return;
    }
    default:
        if (dsound_hle(c, va)) return;
        rt_fatal("no HLE implementation for %08X", va);
    }
}
