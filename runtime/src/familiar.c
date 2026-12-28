/* Familiar choice (Tower, Sumner). From level 30 a hero has a familiar, a bigger one from level 80: which animal it is
 * belongs to the class, its model sits in the class's effects bank (PLAYERS/<class>/SFX<colour>: FAMILIAR1, FAMILIAR2,
 * FAMILIAR_SPIT). Sumner's menu ("How Can I Help You?") has an entry "Familiar" from that level; it opens a menu
 * (invui.c draw_familiar_column) with the familiars of all eight classes.
 *
 * How it works. PlayerProcessFamiliar (63200) builds the animal from two templates per player ([BEB1A0 + p*8], +4), its
 * shot from a third ([BEB220 + p*4]); InitPlayerMissiles (2C960) looks them up in the player's effects bank (gt_fam_init
 * does it again, after it). A chosen
 * familiar comes from another class's bank, loaded into a model slot of its own: one more slot per player, made in
 * setup_player_models (64890) with the size of the game's effects slots. That needs 1.5 MB more in the game's memory
 * arena (A0A80) and more than 21 model slots, so the slot table moved to VA_SLOTS (all in lift.py SOURCE_PATCHES).
 * Damage is the game's own: only the look changes.
 *
 * The choice is saved per class in the player's save block: a word the game never uses, after the block's 32 items.
 * Everything here that changes the game runs on the game thread from pad input, which netplay keeps equal. */
#include <windows.h>
#include "rt.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int invui_enabled(void);
void win32_host_path(const char *path, char *host);

#define PL(p)        (0xBB4F60u + (uint32_t)(p) * 0x6140u)
#define VA_SCRATCH   0x00BFD400u   /* free: between the XBE image (ends BFCDC0) and the heap (C00000); BFD000, BFD800, BFDC00 = the slot tables */
#define VA_TEMPL     0x00BEB1A0u
#define VA_SPIT      0x00BEB220u
#define VA_SFX_BANK  0x00BCDA48u   /* + p * 4C: the player's effects bank (animation part) */
#define ANIM_SIZE    0xC000u
#define TREE_ID0     20u           /* animation bank ids (24): the game counts up from 0 and uses about 10 */
#define FAM_LEVEL    30

static struct { uint32_t slot, anim; int cls, col, ready; } g_bank[4];

typedef struct {
    int open, sel, closing, act_apply, click, buzz, wait;
    int dir; uint64_t repeat;
    uint8_t prev[8];
} FamUi;
static FamUi g_fam[4];
void fam_rb_vars(void) { void rb_var(void *p, size_t n); rb_var(g_bank, sizeof g_bank); rb_var(g_fam, sizeof g_fam); }   /* rollback (rb.c) */

static uint32_t call(X86Context *c, uint32_t esp, uint32_t fn, int n, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    X86Context sub = *c;
    uint32_t args[5] = { a, b, d, e, f };
    sub.esp = esp - 0x200u;
    guest_call(&sub, fn, n, args);
    return (uint32_t)sub.eax;
}

static uint32_t choice_va(uint32_t pl) { return pl + 0xF34u + (RD32(pl + 0xCu) & 15u) * 0x254u + 0x252u; }

/* 0..7 = the class whose familiar this hero has: the chosen one, else its own (secret characters: their base class) */
int fam_choice(int port) {
    static int force = -2;
    if (force == -2) { const char *e = getenv("GT_FAMILIAR"); force = e && *e ? atoi(e) : -1; }   /* test: 0..7 for everybody */
    if (force >= 0 && force < 8) return force;
    uint32_t pl = PL(port), v = RD16(choice_va(pl));
    if ((v & 0xFF00u) == 0xFA00u && (v & 0xFFu) >= 1 && (v & 0xFFu) <= 8) return (int)(v & 0xFFu) - 1;
    return (int)(RD32(pl + 0xCu) & 7u);
}
int fam_open(int port) { return port >= 0 && port < 4 && g_fam[port].open; }
int fam_sel(int port) { return g_fam[port].sel; }

/* setup_player_models (64890), at its end: the four extra slots */
void gt_fam_setup(X86Context *c, uint32_t esp) {
    for (int p = 0; p < 4; p++) {
        { gt_mark(VA_SCRATCH, 32); snprintf((char *)g_mem + VA_SCRATCH, 32, "familiar%d", p); }
        g_bank[p].slot = call(c, esp, 0x968F0u, 3, RD32(0xBCDA3Cu), RD32(0xBCDA44u), VA_SCRATCH, 0, 0);
        g_bank[p].anim = call(c, esp, 0xA0380u, 1, ANIM_SIZE, 0, 0, 0, 0);
        g_bank[p].cls = g_bank[p].col = -1; g_bank[p].ready = 0;
    }
    memset(g_fam, 0, sizeof g_fam);
}

/* Point the player's three templates at the chosen familiar. */
static void fam_apply(X86Context *c, uint32_t esp, int p) {
    uint32_t pl = PL(p), bank = RD32(VA_SFX_BANK + (uint32_t)p * 0x4Cu);
    int cls = fam_choice(p), own = (int)(RD32(pl + 0xCu) & 7u), col = (int)RD32(pl + 4u);
    if (col < 0 || col > 3) col = p;
    if (cls != own && g_bank[p].anim) {
        if (!g_bank[p].ready || g_bank[p].cls != cls || g_bank[p].col != col) {
            uint32_t path = VA_SCRATCH, slot = g_bank[p].slot;
            char cn[8] = { 0 }, on[8] = { 0 };
            memcpy(cn, g_mem + 0x123B18u + (uint32_t)cls * 4u, 4);
            memcpy(on, g_mem + RD32(0x123BB4u + (uint32_t)col * 4u), 4);
            { gt_mark(path, 40); snprintf((char *)g_mem + path, 40, "players/%s/sfx%s", cn, on); }
            { gt_mark(VA_SCRATCH + 0x40u, 5); memcpy(g_mem + VA_SCRATCH + 0x40u, "anim", 5); }
            /* as load_player_model (650F0) loads the effects bank */
            call(c, esp, 0x96C30u, 5, path, RD32(0xBCDA3Cu), 0, 0, slot);
            uint32_t got = call(c, esp, 0xA0110u, 4, path, VA_SCRATCH + 0x40u, ANIM_SIZE, g_bank[p].anim, 0);
            call(c, esp, 0x16000u, 3, g_bank[p].anim, slot, TREE_ID0 + (uint32_t)p, 0, 0);
            call(c, esp, 0x16960u, 2, g_bank[p].anim, slot, 0, 0, 0);
            g_bank[p].cls = cls; g_bank[p].col = col; g_bank[p].ready = 1;
            LOG("[familiar] P%d: %s in slot %u (%u bytes of animation)\n", p + 1, (char *)g_mem + path, slot, got);
        }
        bank = g_bank[p].anim;
    }
    static const char *const nm[3] = { "FAMILIAR1", "FAMILIAR2", "FAMILIAR_SPIT" };
    uint32_t t[3];
    for (int i = 0; i < 3; i++) {
        { gt_mark(VA_SCRATCH, 32); snprintf((char *)g_mem + VA_SCRATCH, 32, "%s", nm[i]); }
        t[i] = call(c, esp, 0x16160u, 3, bank, VA_SCRATCH, 1, 0, 0);
    }
    WR32(VA_TEMPL + (uint32_t)p * 8u, t[0]); WR32(VA_TEMPL + (uint32_t)p * 8u + 4u, t[1]);
    WR32(VA_SPIT + (uint32_t)p * 4u, t[2]);
    if (cls != own) LOG("[familiar] P%d: templates %08X %08X %08X\n", p + 1, t[0], t[1], t[2]);
}

/* load_player (65A10), after the look-up of InitPlayerMissiles. The game does that look-up in levels only; here also in the
 * Tower, so the hero shows the familiar there too and a choice is seen at once. */
void gt_fam_init(X86Context *c, uint32_t esp, uint32_t pl) {
    uint32_t p = RD32(pl);
    if (p < 4) fam_apply(c, esp, (int)p);
}

/* PlayerProcessFamiliar (63200), at its start: the class data it takes the animal's place from (+164, relative to the hero:
 * the falcon's model lies lower than the others, its class lifts it). The game keeps the 16 class files (136AD0) as read:
 * u32 offset of the entries, u32 count; an entry = tag, offset, size, 0. */
#define VA_FAMDATA   0x00BFD5C0u
static uint32_t class_data(int cls) {
    uint32_t f = RD32(0x136AD0u + (uint32_t)cls * 4u), n = RD32(0xBB4EA0u + (uint32_t)cls * 4u);
    if (!f || n < 0x200u || f + n > RAM_SIZE) return 0;
    uint32_t dir = RD32(f), cnt = RD32(f + 4u);
    for (uint32_t i = 0; i < cnt && dir + (i + 1u) * 16u <= n; i++)
        if (RD32(f + dir + i * 16u) == 0x50444154u) {   /* 'PDAT' */
            uint32_t o = RD32(f + dir + i * 16u + 4u);
            return o + 0x170u <= n ? f + o : 0;
        }
    return 0;
}
void gt_fam_data(uint32_t pl) {
    uint32_t p = RD32(pl), d = 0;
    if (p > 3) return;
    int cls = fam_choice((int)p);
    if (cls != (int)(RD32(pl + 0xCu) & 7u)) d = class_data(cls);
    WR32(VA_FAMDATA + p * 4u, d ? d : RD32(0xBB4EE0u + p * 4u));
}

/* SetupPlayerTexMods (64EC0) and DoPlayerTexMods (64F10): the same for the extra bank */
void gt_fam_texmods(X86Context *c, uint32_t esp, uint32_t p, int run) {
    if (p > 3 || !g_bank[p].ready) return;
    if (run) call(c, esp, 0x16A80u, 1, g_bank[p].anim, 0, 0, 0, 0);
    else call(c, esp, 0x16960u, 2, g_bank[p].anim, g_bank[p].slot, 0, 0, 0);
}

static int in_tower(int p) {
    return RD32(0xBD4D60u) == 0x4010u && RD32(0xBD4C00u) == 13u && RD32(PL(p) + 0xE8u) && RD32(PL(p) + 0x74u);
}

/* HintMenu (61310): Sumner's menu, at 122E18 (+1C = its entries of 24 bytes: text, id, ...; a text of 0 ends the list). From
 * level 30 it gets a list with one entry more; the game works out its size again (+10, +14, +18, +84). */
#define VA_ITEMS     0x00BFD480u
#define VA_WORD      0x00BFD460u
#define ID_FAMILIAR  0x40u         /* the game's ids end at 2A here; an unknown one does nothing in DoOptions */
void gt_fam_menu(uint32_t p) {
    const uint32_t menu = 0x122E18u, own = 0x122D50u;
    int on = p < 4 && invui_enabled() && (int32_t)RD32(PL(p) + 0x6108u) >= FAM_LEVEL && in_tower((int)p);
    uint32_t want = on ? VA_ITEMS : own;
    if (on) {
        { gt_mark(VA_WORD, 9); memcpy(g_mem + VA_WORD, "Familiar", 9); }
        { gt_mark(VA_ITEMS, 6 * 0x24); memcpy(g_mem + VA_ITEMS, g_mem + own, 4 * 0x24); }
        memset(g_mem + VA_ITEMS + 4 * 0x24, 0, 2 * 0x24);
        WR32(VA_ITEMS + 4 * 0x24, VA_WORD); WR32(VA_ITEMS + 4 * 0x24 + 4, ID_FAMILIAR);
    }
    if (RD32(menu + 0x1Cu) == want) return;
    WR32(menu + 0x1Cu, want);
    WR32(menu + 0x10u, 0xFFFFFFFFu); WR32(menu + 0x14u, 0xFFFFFFFFu); WR32(menu + 0x18u, 0xFFFFFFFFu);
    WR32(menu + 0x84u, 0); WR32(menu + 0x74u, 0);
}

/* DoOptions (602A0), Sumner's menu, with what was picked. 1 = "Familiar": the menu closes, ours opens */
int gt_fam_pick(uint32_t id, uint32_t p) {
    if (id != ID_FAMILIAR) return 0;
    if (p < 4 && in_tower((int)p)) {
        FamUi *u = &g_fam[p];
        memset(u, 0, sizeof *u);
        u->open = 1; u->sel = fam_choice((int)p);
        memset(u->prev, 255, sizeof u->prev);   /* buttons still held do not count */
        LOG("[familiar] P%d: menu, level %d, now %d\n", p + 1, (int)RD32(PL(p) + 0x6108u), u->sel);
    }
    return 1;
}

/* Every pad read (hle.c). 1 = the menu owns this pad. */
int fam_input(int port, uint16_t buttons, const uint8_t *analog, int16_t lx, int16_t ly) {
    if (port < 0 || port > 3) return 0;
    FamUi *u = &g_fam[port];
    if (!u->open && !u->closing) return 0;
    if (u->closing) {   /* the button that closed it must be let go first */
        int held = 0;
        for (int i = 0; i < 4; i++) held |= analog[i] > 30;
        if (!held || !in_tower(port)) u->closing = 0;
        return held;
    }
    if (!in_tower(port)) { u->open = 0; return 0; }
    int pressed[8];
    for (int i = 0; i < 8; i++) pressed[i] = analog[i] > 30 && u->prev[i] <= 30;
    memcpy(u->prev, analog, 8);
    int dir = (buttons & 1) ? 1 : (buttons & 2) ? 2 : (buttons & 4) ? 3 : (buttons & 8) ? 4 : 0;
    if (!dir) dir = ly > 16000 ? 1 : ly < -16000 ? 2 : lx < -16000 ? 3 : lx > 16000 ? 4 : 0;
    uint64_t now = sched_now_100ns();
    if (dir && (dir != u->dir || now >= u->repeat)) {
        int x = u->sel % 3, y = u->sel / 3;
        int n = y == 2 ? 2 : 3;   /* three, three and two */
        if (dir == 1) y = (y + 2) % 3; else if (dir == 2) y = (y + 1) % 3;
        else if (dir == 3) x = (x + n - 1) % n; else x = (x + 1) % n;
        if (y == 2 && x > 1) x = 1;
        u->sel = y * 3 + x; u->click = 1;
        u->repeat = now + (dir != u->dir ? 3500000u : 1500000u);
    }
    u->dir = dir;
    if (pressed[0]) {
        if (u->sel != fam_choice(port)) {
            uint32_t pl = PL(port);
            WR16(choice_va(pl), (uint16_t)(u->sel == (int)(RD32(pl + 0xCu) & 7u) ? 0 : 0xFA01u + (uint32_t)u->sel));
            u->act_apply = 1; u->wait = 0;
        }
        u->open = 0; u->closing = 1; u->click = 1;
    } else if (pressed[1]) { u->open = 0; u->closing = 1; u->click = 1; }
    return 1;
}

/* Is a shot (or its flash) made from the player's extra bank still flying? Effects: BAF360, F0 bytes each, +18 = its tree
 * (0 = none), +20 = the animation it was made from (the template's +4), +68 = its end */
static int bank_busy(int p) {
    uint32_t a = g_bank[p].anim;
    if (!g_bank[p].ready) return 0;
    for (uint32_t e = 0xBAF360u; e < 0xBAF360u + (RD32(0xBAE838u) & 0xFFu) * 0xF0u; e += 0xF0u) {
        if (!(RDF32(e + 0x68u) > 0.0f)) continue;   /* its time is over: a free entry */
        uint32_t s = RD32(e + 0x20u);
        if (RD32(e + 0x18u) && s >= a && s < a + ANIM_SIZE) return 1;
    }
    return 0;
}

/* Once per frame on the game thread (hle.c, player 1's pad read) */
void fam_tick(X86Context *c) {
    for (int p = 0; p < 4; p++) {
        FamUi *u = &g_fam[p];
        uint32_t esp = c->esp - 0x100u;
        if (u->click) { u->click = 0; call(c, esp, 0x83980u, 2, (uint32_t)p, 0, 0, 0, 0); }
        static int log = -1; static uint8_t was[4];
        if (log < 0) { const char *e = getenv("GT_FAMLOG"); log = e && *e == '1'; }
        if (log) {   /* test: shots, by the template they are made from */
            uint8_t b = 0;
            for (uint32_t e = 0xBAF360u; e < 0xBAF360u + (RD32(0xBAE838u) & 0xFFu) * 0xF0u; e += 0xF0u) {
                uint32_t sp = RD32(VA_SPIT + (uint32_t)p * 4u);
                if (RDF32(e + 0x68u) > 0.0f && RD32(e + 0x18u) && sp && RD32(e + 0x20u) == RD32(sp + 4u)) b = 1;
            }
            if (b && !was[p]) LOG("[familiar] P%d: shot, busy %d\n", p + 1, bank_busy(p));
            was[p] = b;
        }
        if (!u->act_apply) continue;
        if (!in_tower(p)) { u->act_apply = 0; continue; }   /* the next level load does it */
        if (bank_busy(p) && ++u->wait < 300) continue;
        u->act_apply = 0;
        if (u->wait) LOG("[familiar] P%d: waited %d frames for its shots\n", p + 1, u->wait);
        if (RD32(PL(p) + 0x8ACu)) call(c, esp, 0x16480u, 1, PL(p) + 0x8ACu, 0, 0, 0, 0);   /* AtreeDelete the old animal */
        fam_apply(c, esp, p);
        LOG("[familiar] P%d: chose %d\n", p + 1, fam_choice(p));
    }
}

/* ---- pictures for the menu: drawn from the player's own game files (OBJECTS.PS2 / TEXTURES.PS2; format: tools/hdchar/
 * gdl_model.py), one frame of the flight ---- */
static uint8_t *rd_file(const char *path, long *n) {
    char host[MAX_PATH];
#ifndef _WIN32
    win32_host_path(path, host);
#else
    snprintf(host, sizeof host, "%s", path);
#endif
    FILE *f = fopen(host, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = *n > 0x80 && *n < (4 << 20) ? (uint8_t *)calloc(1, (size_t)*n + 64) : NULL;
    if (b && fread(b, 1, (size_t)*n, f) != (size_t)*n) { free(b); b = NULL; }
    fclose(f);
    return b;
}

typedef struct { const char *obj; float m[4][3]; } PartPose;   /* where the part sits in that frame (row vectors) */
#define ID3 { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }
static const PartPose kFly[] = {
    { "DFL#0", { { .956f, .293f, 0 }, { -.293f, .956f, 0 }, { 0, 0, 1 }, { -.226f, 5.268f, -.943f } } },
    { "DFL#1", { { .956f, -.293f, 0 }, { .293f, .956f, 0 }, { 0, 0, 1 }, { -1.593f, 5.268f, -.943f } } },
    { "DFL#4", { { .956f, -.293f, 0 }, { .293f, .956f, 0 }, { 0, 0, 1 }, { -.292f, 4.905f, -1.295f } } },
    { "DFL#5", { { .956f, .293f, 0 }, { -.293f, .956f, 0 }, { 0, 0, 1 }, { -1.528f, 4.911f, -1.295f } } },
    { "DFL#2", { { 1, 0, 0 }, { 0, .999f, .046f }, { 0, -.046f, .999f }, { -.910f, 5.162f, -2.149f } } },
    { "DFL#3", { { 1, 0, 0 }, { 0, .991f, .133f }, { 0, -.133f, .991f }, { -.910f, 5.122f, -1.597f } } },
    { "DFL#6", { ID3, { -.910f, 5.092f, -.996f } } }, { NULL, { { 0 } } } };
static const PartPose kFly2[] = {
    { "DFL#0", { { .956f, .293f, 0 }, { -.293f, .956f, 0 }, { 0, 0, 1 }, { -.289f, 5.431f, -1.110f } } },
    { "DFL#1", { { .956f, -.293f, 0 }, { .293f, .956f, 0 }, { 0, 0, 1 }, { -1.911f, 5.431f, -1.110f } } },
    { "DFL#4", { { .956f, -.293f, 0 }, { .293f, .956f, 0 }, { 0, 0, 1 }, { -.367f, 5.000f, -1.528f } } },
    { "DFL#5", { { .956f, .293f, 0 }, { -.293f, .956f, 0 }, { 0, 0, 1 }, { -1.834f, 5.007f, -1.528f } } },
    { "DFL#2", { { 1, 0, 0 }, { 0, .999f, .046f }, { 0, -.046f, .999f }, { -1.100f, 5.305f, -2.547f } } },
    { "DFL#3", { { 1, 0, 0 }, { 0, .991f, .133f }, { 0, -.133f, .991f }, { -1.100f, 5.259f, -1.895f } } },
    { "DFL#6", { ID3, { -1.100f, 5.222f, -1.173f } } }, { NULL, { { 0 } } } };
static const PartPose kDragon[] = {
    { "NODE", { { 1, 0, -.020f }, { 0, 1, 0 }, { .020f, 0, 1 }, { -.912f, 5.050f, -.906f } } },
    { "DRGN_J", { { .999f, 0, -.042f }, { 0, 1, 0 }, { .042f, 0, .999f }, { -.900f, 4.942f, -.404f } } },
    { "DRGN_H", { { .999f, 0, -.042f }, { 0, 1, 0 }, { .042f, 0, .999f }, { -.901f, 5.017f, -.437f } } },
    { "DRG#0", { { .942f, 0, -.336f }, { 0, 1, 0 }, { .336f, 0, .942f }, { -1.132f, 5.059f, -2.530f } } },
    { "DRG#1", { { .931f, 0, -.365f }, { 0, 1, 0 }, { .365f, 0, .931f }, { -.997f, 5.080f, -2.165f } } },
    { "DRG#2", { { .993f, 0, -.119f }, { 0, 1, 0 }, { .119f, 0, .993f }, { -.926f, 5.085f, -1.876f } } },
    { "DRGN_B", { ID3, { -.914f, 5.101f, -1.206f } } },
    { "=FDRGN_GRE_22F02", { ID3, { -.32f, 1.84f, -.48f } } }, { NULL, { { 0 } } } };
static const PartPose kDragon2[] = {
    { "NODE", { { 1, 0, -.020f }, { 0, 1, 0 }, { .020f, 0, 1 }, { -1.239f, 5.171f, -1.066f } } },
    { "DRGN_J", { { .999f, 0, -.042f }, { 0, 1, 0 }, { .042f, 0, .999f }, { -1.224f, 5.043f, -.470f } } },
    { "DRGN_H", { { .999f, 0, -.042f }, { 0, 1, 0 }, { .042f, 0, .999f }, { -1.226f, 5.133f, -.509f } } },
    { "DRG#0", { { .942f, 0, -.336f }, { 0, 1, 0 }, { .336f, 0, .942f }, { -1.500f, 5.182f, -2.995f } } },
    { "DRG#1", { { .931f, 0, -.365f }, { 0, 1, 0 }, { .365f, 0, .931f }, { -1.340f, 5.207f, -2.561f } } },
    { "DRG#2", { { .993f, 0, -.119f }, { 0, 1, 0 }, { .119f, 0, .993f }, { -1.256f, 5.214f, -2.219f } } },
    { "DRGN_B", { ID3, { -1.241f, 5.232f, -1.422f } } },
    { "=FDRGN_RED_24F02", { ID3, { -.54f, 1.36f, -.56f } } }, { NULL, { { 0 } } } };
static const PartPose kMoth[] = {
    { "JOI#0", { ID3, { -1.234f, 5.568f, -.605f } } },
    { "JOI#1", { { .905f, -.426f, 0 }, { .426f, .905f, 0 }, { 0, 0, 1 }, { -1.237f, 5.568f, -.983f } } },
    { "JOI#2", { { .905f, .426f, 0 }, { -.426f, .905f, 0 }, { 0, 0, 1 }, { -1.237f, 5.568f, -1.046f } } }, { NULL, { { 0 } } } };
static const PartPose kMoth2[] = {
    { "JOI#0", { ID3, { -1.233f, 5.578f, -.744f } } },
    { "JOI#1", { { .905f, -.426f, 0 }, { .426f, .905f, 0 }, { 0, 0, 1 }, { -1.238f, 5.578f, -1.210f } } },
    { "JOI#2", { { .905f, .426f, 0 }, { -.426f, .905f, 0 }, { 0, 0, 1 }, { -1.238f, 5.578f, -1.286f } } }, { NULL, { { 0 } } } };
#define ONE(n) (const PartPose[]){ { "=" n, { ID3, { 0, 0, 0 } } }, { NULL, { { 0 } } } }

static uint32_t u32(const uint8_t *b) { uint32_t v; memcpy(&v, b, 4); return v; }
static uint32_t u16(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8; }

typedef struct { float p[3][3], uv[3][2]; uint32_t tex; } Tri;
typedef struct { Tri *t; int n, cap; } Tris;

/* the triangles of one object; every read is checked against the file's size */
static void obj_tris(const uint8_t *b, long bn, const char *name, const float m[4][3], Tris *out) {
    uint32_t nobj = u32(b + 0x44), otab = u32(b + 0x54), ntab = u32(b + 0x5C), k, idx = 0;
    if (nobj > 4096 || ntab + nobj * 24u > (uint32_t)bn || otab + nobj * 64u > (uint32_t)bn) return;
    for (k = 0; k < nobj; k++) if (!strncmp((const char *)b + ntab + k * 24u, name, 16)) { idx = u32(b + ntab + k * 24u + 20); break; }
    if (k == nobj || idx >= nobj) return;
    const uint8_t *e = b + otab + idx * 64u;
    uint32_t np = u32(e + 0xC), more = u32(e + 0x18), p = u32(e + 0x1C);
    if (np > 256 || (np > 1 && more + np * 8u > (uint32_t)bn)) return;
    for (uint32_t j = 0; j < np && p; j++) {
        const uint8_t *r = j ? b + more + (j - 1) * 8u : e + 0x10;
        uint32_t tex = u16(r + 2);
        if (!u16(r)) continue;
        if (p + 16 > (uint32_t)bn) return;
        uint32_t qwc = u16(b + p), total = qwc * 4 + 4, i = 2;
        if (p + (qwc + 1) * 16u > (uint32_t)bn) return;
        while (i + 8 < total && u32(b + p + i * 4)) {
            uint32_t n = u32(b + p + (i + 1) * 4);
            if (n < 3 || n > 1024) break;
            i += 5;
            uint32_t cmd = b[p + i * 4 + 3], pos = p + (i + 1) * 4, kind = cmd;
            i += cmd == 0x69 ? ((n * 48 + 0x4F) >> 5) + 1 : cmd == 0x6A ? ((n * 24 + 0x37) >> 5) + 1 : 3 * n + 4;
            uint32_t half = (n * 16 + 0x1F) >> 5, nrm = p + (i + 1) * 4;
            i += half + 1;
            if (i >= total) break;
            if ((u32(b + p + i * 4) & 0xFFF) == 3) i += half + 1;
            if (i >= total) break;
            uint32_t uc = b[p + i * 4 + 3], uv = p + (i + 1) * 4;
            i += (uc == 0x6D ? 2 * n : uc == 0x66 ? half : n) + 2;
            if (i > total) break;
            float (*v)[5] = (float (*)[5])malloc(n * sizeof *v);
            if (!v) return;
            for (uint32_t q = 0; q < n; q++) {
                float a[3];
                for (int x = 0; x < 3; x++) {
                    uint32_t o = q * 3 + (uint32_t)x;
                    a[x] = (kind == 0x69 ? (float)(int16_t)u16(b + pos + o * 2) : kind == 0x6A ? (float)(int8_t)b[pos + o] :
                            (float)(int32_t)u32(b + pos + o * 4)) / 128.0f;
                }
                for (int x = 0; x < 3; x++) v[q][x] = a[0] * m[0][x] + a[1] * m[1][x] + a[2] * m[2][x] + m[3][x];
                for (int x = 0; x < 2; x++)
                    v[q][3 + x] = uc == 0x6D ? (float)u16(b + uv + q * 8 + (uint32_t)x * 2) / 256.0f :
                                  uc == 0x66 ? (float)b[uv + q * 2 + (uint32_t)x] / 128.0f : (float)u16(b + uv + q * 4 + (uint32_t)x * 2) / 256.0f;
            }
            for (uint32_t q = 2; q < n; q++) {
                if (u16(b + nrm + q * 2) >> 15) continue;
                if (out->n == out->cap) {
                    int nc = out->cap ? out->cap * 2 : 512;
                    Tri *nt = (Tri *)realloc(out->t, (size_t)nc * sizeof *nt);
                    if (!nt) break;
                    out->t = nt; out->cap = nc;
                }
                Tri *t = &out->t[out->n++];
                t->tex = tex;
                for (int w = 0; w < 3; w++) { memcpy(t->p[w], v[q - 2 + (uint32_t)w], 12); memcpy(t->uv[w], v[q - 2 + (uint32_t)w] + 3, 8); }
            }
            free(v);
        }
        p += (qwc + 1) * 16u;
    }
}

static int wrapi(float f, int n) { int v = (int)floorf(f * (float)n) % n; return v < 0 ? v + n : v; }

/* one texel: r, g, b, a (0..255); 0 = no texture there */
static int texel(const uint8_t *b, long bn, const uint8_t *tx, long tn, uint32_t tex, float u, float v, float c[4]) {
    uint32_t ttab = u32(b + 0x58), nt = u32(b + 0x48);
    if (tex >= nt || ttab + tex * 64u + 64u > (uint32_t)bn) return 0;
    const uint8_t *d = b + ttab + tex * 64u;
    int f = d[0], w = (int)u16(d + 0x16), h = (int)u16(d + 0x18);
    int bits8 = f == 0x42 || f == 0x30, wide = f == 0x42 || f == 0x22;
    if ((!bits8 && f != 0x22 && f != 0x10) || w < 1 || h < 1 || w > 1024 || h > 1024) return 0;
    uint32_t off = u32(d + 0xC), ncl = bits8 ? 256u : 16u, px = off + ncl * (wide ? 4u : 2u);
    if (off > (uint32_t)tn || px + (uint32_t)(w * h) / (bits8 ? 1u : 2u) > (uint32_t)tn) return 0;
    uint32_t o = (uint32_t)(wrapi(v, h) * w + wrapi(u, w)), i = bits8 ? tx[px + o] : (tx[px + o / 2] >> ((o & 1) * 4)) & 15u;
    if (bits8) i = (i & ~0x18u) | ((i & 8u) << 1) | ((i & 16u) >> 1);   /* PS2 palette order */
    if (wide) {
        const uint8_t *q = tx + off + i * 4;
        c[0] = q[0]; c[1] = q[1]; c[2] = q[2]; c[3] = q[3] >= 128 ? 255.0f : q[3] * 2.0f;
    } else {
        uint32_t q = u16(tx + off + i * 2);
        c[0] = (q & 31) * 8.2f; c[1] = (q >> 5 & 31) * 8.2f; c[2] = (q >> 10 & 31) * 8.2f; c[3] = q >> 15 ? 255.0f : 0.0f;
    }
    return 1;
}

/* class 0..7, form 0 / 1 (level 30 / 80) -> S x S RGBA. 0 = the game's files are missing */
int fam_picture(int cls, int form, uint32_t *out, int S) {
    static const char *const dir[8] = { "WAR", "VAL", "WIZ", "ARC", "DWF", "KNI", "SOR", "JES" };
    const PartPose *set[8][2] = {
        { kFly, kFly2 }, { ONE("FLCN_RDY2F02"), ONE("FEAGL_RDY4F02") }, { kDragon, kDragon2 }, { kMoth, kMoth2 },
        { ONE("DWF_02F01"), ONE("DWF_04F01") }, { ONE("KNI_00F01"), ONE("KNI_02F01") }, { ONE("SOR_00F01"), ONE("SOR_02F01") },
        { ONE("JES_02F01"), ONE("JES_04F01") } };
    char f[96]; long bn = 0, tn = 0;
    snprintf(f, sizeof f, "game/PLAYERS/%s/SFXBLU/OBJECTS.PS2", dir[cls]);
    uint8_t *b = rd_file(f, &bn);
    snprintf(f, sizeof f, "game/PLAYERS/%s/SFXBLU/TEXTURES.PS2", dir[cls]);
    uint8_t *tx = rd_file(f, &tn);
    Tris T = { 0 };
    if (b && tx && u32(b + 0x40) == 0xF00B000Du)
        for (const PartPose *q = set[cls][form]; q->obj; q++) {
            char nm[20];
            if (q->obj[0] == '=') snprintf(nm, sizeof nm, "%s", q->obj + 1);
            else snprintf(nm, sizeof nm, "FAMILIAR%d%s", form + 1, q->obj);
            obj_tris(b, bn, nm, q->m, &T);
        }
    int N = S * 3, ok = 0;
    float *z = (float *)malloc((size_t)N * N * sizeof *z), *im = (float *)calloc((size_t)N * N * 4, sizeof *im);
    if (T.n && z && im) {
        const float yaw = cls == 3 ? 0.35f : 0.62f, up = cls == 3 ? 1.15f : 0.62f;   /* from the front, a little above; the butterfly more, for its wings */
        const float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(up), sp = sinf(up);
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
        for (int i = 0; i < T.n; i++) for (int k = 0; k < 3; k++) {
            float *p = T.t[i].p[k], x = cy * p[0] + sy * p[2], w = -sy * p[0] + cy * p[2], y = cp * p[1] - sp * w, d = sp * p[1] + cp * w;
            p[0] = x; p[1] = y; p[2] = d;
            for (int a = 0; a < 2; a++) { if (p[a] < lo[a]) lo[a] = p[a]; if (p[a] > hi[a]) hi[a] = p[a]; }
        }
        float ext = fmaxf(hi[0] - lo[0], hi[1] - lo[1]), k = (float)N * 0.96f / (ext > 1e-6f ? ext : 1.0f);
        for (int i = 0; i < N * N; i++) z[i] = -1e9f;
        for (int i = 0; i < T.n; i++) {
            Tri *t = &T.t[i];
            float X[3], Y[3];
            for (int a = 0; a < 3; a++) {
                X[a] = (float)N * 0.5f + (t->p[a][0] - (lo[0] + hi[0]) * 0.5f) * k;
                Y[a] = (float)N * 0.5f - (t->p[a][1] - (lo[1] + hi[1]) * 0.5f) * k;
            }
            float den = (Y[1] - Y[2]) * (X[0] - X[2]) + (X[2] - X[1]) * (Y[0] - Y[2]);
            if (fabsf(den) < 1e-5f) continue;
            float a[3], g[3];
            for (int q = 0; q < 3; q++) { a[q] = t->p[1][q] - t->p[0][q]; g[q] = t->p[2][q] - t->p[0][q]; }
            float nx = a[1] * g[2] - a[2] * g[1], ny = a[2] * g[0] - a[0] * g[2], nz = a[0] * g[1] - a[1] * g[0];
            float light = 0.75f + 0.55f * fabsf(nz) / (sqrtf(nx * nx + ny * ny + nz * nz) + 1e-9f);
            int x0 = (int)fmaxf(0, fminf(X[0], fminf(X[1], X[2]))), x1 = (int)fminf((float)N - 1, fmaxf(X[0], fmaxf(X[1], X[2])) + 1);
            int y0 = (int)fmaxf(0, fminf(Y[0], fminf(Y[1], Y[2]))), y1 = (int)fminf((float)N - 1, fmaxf(Y[0], fmaxf(Y[1], Y[2])) + 1);
            for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
                float w0 = ((Y[1] - Y[2]) * ((float)x - X[2]) + (X[2] - X[1]) * ((float)y - Y[2])) / den;
                float w1 = ((Y[2] - Y[0]) * ((float)x - X[2]) + (X[0] - X[2]) * ((float)y - Y[2])) / den, w2 = 1.0f - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                float d = w0 * t->p[0][2] + w1 * t->p[1][2] + w2 * t->p[2][2], c[4];
                if (d <= z[y * N + x]) continue;
                if (!texel(b, bn, tx, tn, t->tex, w0 * t->uv[0][0] + w1 * t->uv[1][0] + w2 * t->uv[2][0],
                           w0 * t->uv[0][1] + w1 * t->uv[1][1] + w2 * t->uv[2][1], c) || c[3] < 60) continue;
                if (cls == 3 && c[0] + c[1] + c[2] < 90) continue;   /* the butterfly's wings are lit onto the picture: black = nothing */
                z[y * N + x] = d;
                float *o = im + (y * N + x) * 4;
                for (int q = 0; q < 3; q++) o[q] = fminf(255.0f, c[q] * light);
                o[3] = 255.0f;
            }
        }
        for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) {
            float c[4] = { 0 };
            for (int v = 0; v < 9; v++) { float *o = im + ((y * 3 + v / 3) * N + x * 3 + v % 3) * 4; for (int q = 0; q < 4; q++) c[q] += o[q]; }
            float n = c[3] / 255.0f;
            uint32_t r = n > 0 ? (uint32_t)(c[0] / n) : 0, gg = n > 0 ? (uint32_t)(c[1] / n) : 0, bb = n > 0 ? (uint32_t)(c[2] / n) : 0;
            out[y * S + x] = r | gg << 8 | bb << 16 | (uint32_t)(c[3] / 9.0f) << 24;
        }
        ok = 1;
    }
    LOG("[familiar] picture %s %d: %d triangles%s\n", dir[cls], form + 1, T.n, ok ? "" : " (none)");
    free(z); free(im); free(T.t); free(b); free(tx);
    return ok;
}
