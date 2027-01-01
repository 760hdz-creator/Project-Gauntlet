/*
 * runtime/src/invui.c — HD Inventory UI Overlay for Gauntlet: Dark Legacy (Xbox recomp)
 *
 * Renders two native-resolution D3D11 UI overlays before IDXGISwapChain_Present:
 *   1. In-level Mini Inventory: a radial item wheel per player,
 *      with active powerups around an ornate double ring and the selected item's name,
 *      ON/OFF state, and remaining time inside the center hub.
 *   2. Full Inventory Panel: Clean per-player HD panel/grid showing player header,
 *      gargoyle items (fangs/feather/claw), 8 crystals, 8 boss shards, and 9 legend items.
 *
 * Pure C (COBJMACROS, clang / llvm-mingw, DXVK-safe, no C++, no external font library).
 * On by default; GT_INVUI=0 (launcher "Classic inventory") keeps the game's own inventory.
 * Optional HD PNG icon directory:   GT_INVUI_DIR (default: "invui")
 *   Expected filenames: invui/<texture_name>.png (e.g. invui/fangs.png, invui/fire_shield.png)
 *   Optional HD font atlas (16x6 ASCII 32..127 grid): invui/font.png
 */

#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "rb.h"
#include <time.h>
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#ifdef _WIN32
#include <wincodec.h>
#else
#include "linux/stb_image.h"   /* PNG decoding (linux/stb_image.c) */
#endif

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Runtime integration header
 * Point this include at whichever header defines RD8/RD16/RD32/RDF32 & LOG.
 * ========================================================================= */
#include "hdstatus.h"
#include "rt.h"   /* RD8/RD16/RD32/RDF32 (guest memory), LOG */
#include "invui.h"
#include "rsettings.h"   /* live settings (RECOMP SETTINGS page) */
#include "uilang.h"      /* the page's language (GT_UILANG) */
#include "achv.h"        /* achievements: pop-up and ACHIEVEMENTS page */

/* =========================================================================
 * Tunable Size & Layout Constants (640x480 logical space -> scaled to bb_w x bb_h)
 *
 * Design rules:
 *   - Game 4:3 safe area is x: 32..611 (580px wide), y: 16..463 (448px tall).
 *   - 4 player columns span x = 32..608 (4 x 144px slots; each slot holds a
 *     128px-wide column with 8px gutters on each side so players never overlap).
 *   - Mini-inventory wheels sit along the bottom edge, never covering the center
 *     play area (y = 140..310).
 *   - 1-player mode scales up modestly while staying compact; 2-4 players shrink
 *     to fit strictly inside each player's own 128px column.
 * ========================================================================= */

/* Logical 4:3 reference dimensions */
#define INVUI_REF_W               640.0f
#define INVUI_REF_H               480.0f

/* 4-player column grid inside the 640x480 safe area */
#define INVUI_COL_X0              32.0f   /* Left edge of P1 slot (safe area x=32) */
#define INVUI_COL_STRIDE          144.0f  /* Slot stride: 32 + 4*144 = 608 (safe x<=611) */
#define INVUI_COL_USABLE_W        128.0f  /* Matches game's 128px per-player column */

/* Mini-inventory radial wheel sizing (1 player vs 2-4 players) */
#define INVUI_WHEEL_RADIUS_1P     62.0f   /* Ring centerline radius (total dia ~128px) */
#define INVUI_WHEEL_INNER_1P      35.0f   /* Center hub radius */
#define INVUI_WHEEL_ICON_1P       26.0f   /* Powerup icon square size */
#define INVUI_WHEEL_CY_1P         299.0f  /* Y center: ring sits just above the player HUD panel (top ~381) */

#define INVUI_WHEEL_RADIUS_MP     46.0f   /* Ring centerline radius (total dia ~100px <= 128px) */
#define INVUI_WHEEL_INNER_MP      26.0f   /* Center hub radius */
#define INVUI_WHEEL_ICON_MP       20.0f   /* Powerup icon square size */
#define INVUI_WHEEL_CY_MP         319.0f  /* Y center: just above the HUD panel */

#define INVUI_WHEEL_PAGE          8       /* Icons per wheel page; more items = more pages (dots show which) */
#define INVUI_TRAY_ICON_1P        15.0f   /* In-use tray (above the HUD box while the wheel is closed) */
#define INVUI_TRAY_ICON_MP        12.0f
#define INVUI_TRAY_BOTTOM_Y       379.0f  /* Tray icons end just above the HUD panel top (~381) */
#define INVUI_WHEEL_SLIDE_Y       16.0f   /* Subtle vertical slide during open/close */

/* Full inventory panel sizing (1 player vs 2-4 players) */
#define INVUI_PANEL_W_1P          196.0f  /* Compact single-player card width */
#define INVUI_PANEL_H_1P          382.0f  /* Compact card height inside y=48..430 */
#define INVUI_PANEL_X_1P          40.0f   /* Left-aligned in P1 quadrant */
#define INVUI_PANEL_Y_1P          48.0f

#define INVUI_PANEL_W_MP          128.0f  /* Strictly fits 128px game column */
#define INVUI_PANEL_H_MP          348.0f  /* Compact card height inside y=66..414 */
#define INVUI_PANEL_Y_MP          66.0f
#define INVUI_PANEL_SLIDE_Y       14.0f   /* Subtle slide during open/close */

/* Typography scale in 640x480 logical pixels (multiplied by native ui_scale) */
#define INVUI_FONT_TINY           5.8f
#define INVUI_FONT_SMALL          6.8f
#define INVUI_FONT_MED            8.2f
#define INVUI_FONT_TITLE          9.6f

/* =========================================================================
 * Guest Memory Addresses & Offsets (Default.xbe / shell3D.pdb)
 * ========================================================================= */
#define VA_PLAYERS                0xBB4F60u
#define PLAYER_STRIDE             0x6140u

#define OFF_PL_TYPE               0x0008u
#define OFF_PL_ALTTYPE            0x000Cu
#define OFF_PL_JOINED             0x00E8u
#define OFF_PL_POWERUPS           0x0130u  /* P_POWERUP[32], stride 0x10 */
/* Slots the game's mini inventory walks (find_next_selectable_item 61440): 0..30, present when the time is
 * not 0.0. Some items keep a negative time (GitHub issue #4: fire breath, hammer did not show with "> 0"). */
#define INVUI_SLOTS               31
#define OFF_PL_POWERUP_STATES     0x0330u  /* uint8_t[32]: 2=on, 3=off */
#define OFF_PL_NPOWERUPS          0x0350u
#define OFF_PL_SAVE_STUFF_BASE    0x0F34u  /* + alttype * 0x254 */
#define SAVE_STUFF_STRIDE         0x0254u
#define OFF_PL_TURBO              0x098Cu  /* float 0..100: turbo meter (draw_power_meter 67F90) */
#define OFF_PL_TURBO_SHOWN        0x0990u  /* float: the value the game's meter shows, eased toward +0x98C */
#define OFF_PL_HEALTH             0x3658u
#define OFF_PL_KEYS               0x365Cu
#define OFF_PL_NUMPOTIONS         0x3660u
#define OFF_PL_GOLD               0x3668u
#define OFF_PL_POTIONTYPE         0x60E4u  /* int[9]: kind of each potion carried, the last is used first */
#define OFF_PL_LV                 0x6108u

#define OFF_STUFF_POTIONS         0x000u   /* int16 */
#define OFF_STUFF_KEYS            0x002u   /* int16 */
#define OFF_STUFF_SHARDS          0x004u   /* uint16 */
#define OFF_STUFF_RUNES           0x006u   /* uint16 */
#define OFF_STUFF_LEGEND_ITEMS    0x008u   /* uint16 */
#define OFF_STUFF_GARG_ITEMS      0x018u   /* int16[3]: fangs, feather, claw */
#define OFF_STUFF_CRYSTALS        0x01Eu   /* int16[8] */
#define OFF_STUFF_GOLD            0x030u   /* int32 */

#define VA_GAME_MODE              0xBD4D60u /* 0x4010 = in level */
#define VA_PAUSED                 0x1343A8u
#define VA_PANEL_STATE            0x1362D0u /* int32[4]: 0 opening, 1 open, 2 closing */
#define VA_PANEL_TIMER            0x1362F4u /* int32[4] */
#define VA_FULL_INV_UP            0x136548u /* int32 */
#define VA_MINI_INV_STATE         0xBCD960u /* stride 0x28 */
#define MINI_INV_STRIDE           0x28u
#define VA_MINI_INV_ITEMS         0x123788u /* mini_inv_item[75], stride 12 */
#define VA_MINI_INV_COUNT         0x123B0Cu

/* =========================================================================
 * Static Game Tables
 * ========================================================================= */
static const char *const kClassNames[16] = {
    "WARRIOR", "VALKYRIE", "WIZARD", "ARCHER",
    "DWARF", "KNIGHT", "SORCERESS", "JESTER",
    "MINOTAUR", "FALCONESS", "JACKAL", "TIGRESS",
    "OGRE", "UNICORN", "MEDUSA", "HYENA"
};

/* Classic Gauntlet per-port accent colors (P1 Red, P2 Blue, P3 Gold, P4 Green) */
static const float kPortColor[4][4] = {
    { 0.92f, 0.28f, 0.24f, 1.0f },
    { 0.28f, 0.58f, 0.96f, 1.0f },
    { 0.96f, 0.80f, 0.24f, 1.0f },
    { 0.28f, 0.86f, 0.44f, 1.0f }
};

typedef struct {
    const char *tex_name;
    const char *label;
    int         max_count;
    float       color[3];
} GargItemDef;

static const GargItemDef kGargItems[3] = {
    { "fangs",   "FANGS",   12, { 0.94f, 0.90f, 0.80f } },
    { "feather", "FEATHER", 20, { 0.72f, 0.86f, 0.96f } },
    { "claw",    "CLAW",    28, { 0.90f, 0.64f, 0.42f } }
};

typedef struct {
    const char *tex_name;
    const char *short_name;
    int         max_count;
    float       color[3];
} CrystalDef;

static const CrystalDef kCrystals[8] = {
    { "orange_crystle", "ORG",  15, { 1.00f, 0.56f, 0.14f } },
    { "red_crystle",    "RED", 100, { 0.96f, 0.24f, 0.24f } },
    { "purple_crystle", "PRP", 125, { 0.74f, 0.36f, 0.96f } },
    { "cyan_crystle",   "CYN", 150, { 0.24f, 0.88f, 0.96f } },
    { "green_crystle",  "GRN", 175, { 0.26f, 0.88f, 0.38f } },
    { "yellow_crystle", "YLW", 200, { 0.98f, 0.88f, 0.22f } },
    { "white_crystle",  "WHT", 225, { 0.94f, 0.96f, 1.00f } },
    { "black_crystle",  "BLK", 250, { 0.42f, 0.40f, 0.52f } }
};

typedef struct {
    const char *tex_name;
    const char *short_name;
    int         bit_index;
} SlotItemDef;

static const SlotItemDef kBossShards[8] = {
    { "litch_piece",   "LT", 0 },
    { "dragon_piece",  "DR", 1 },
    { "chimera_piece", "CH", 2 },
    { "plague_piece",  "PL", 3 },
    { "dryder_piece",  "DY", 4 },
    { "genie_piece",   "GN", 5 },
    { "yetti_piece",   "YT", 6 },
    { "wraith_piece",  "WR", 7 }
};

/* 9 valid legend items (slots 6 and 8 in the 12-entry game table are unused) */
static const SlotItemDef kLegendItems[9] = {
    { "scimitar",    "SC", 0 },
    { "ice_ax",      "AX", 1 },
    { "lamp",        "LP", 2 },
    { "billows",     "BL", 3 },
    { "soul_savior", "SS", 4 },
    { "book",        "BK", 5 },
    { "fire_scroll", "FS", 7 },
    { "lantern",     "LN", 9 },
    { "javilin",     "JV", 10 }
};

/* =========================================================================
 * Enable Flag & Frame Heartbeat (set by HLE hooks during draw_inventory_panel)
 * ========================================================================= */
static uint32_t g_frame_id = 1;
static float hud_panel_cx(int port);   /* centre of a player's HUD panel: the wheel and the tray sit over it */
static float hud_wheel_cy(int port, float cy, float r);
static float hud_tray_y(int port, float iy, float isz);
static int hud_wheel_below(int port);   /* Gothic HUD, a top corner: the wheel hangs under the panel, its hints go under the wheel */
static uint32_t g_panel_seen_frame[4] = { 0, 0, 0, 0 };
static float    g_panel_game_alpha[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

int invui_enabled(void) {
    static int init = 0;
    static int on = 0;
    if (!init) {
        const char *e = getenv("GT_INVUI");
        on = !(e && e[0] == '0');   /* default on; GT_INVUI=0 (launcher "Classic inventory") = original UI */
        init = 1;
    }
    return on;
}

/* Called by HLE hook for print_n_of_m / disp_piece so we know exactly which
 * ports ran draw_inventory_panel() on this frame (zero false positives). */
void invui_notify_panel(int port, float alpha) {
    if (port < 0 || port >= 4) return;
    g_panel_seen_frame[port] = g_frame_id;
    if (alpha >= 0.0f && alpha <= 1.0f) {
        g_panel_game_alpha[port] = alpha;
    }
}

/* =========================================================================
 * Guest Memory Helpers
 * ========================================================================= */
static void read_guest_cstr(uint32_t va, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!va || va < 0x10000u) return;
    size_t i = 0;
    for (; i + 1 < cap; i++) {
        uint8_t c = RD8(va + (uint32_t)i);
        if (c == 0) break;
        dst[i] = (c >= 32 && c < 127) ? (char)c : ' ';
    }
    dst[i] = '\0';
}

/* Amulets (GitHub #7): powerup type 5 with a VALUE 1..4 in the flags word, not a bit; the game's names table has
 * none, so its catch-all "Weapon" matched. Order from the game's files: shop.wad Fire/Electric/Light/Acid Amulet are
 * shop types 0x14..0x17, and the XBE's shop map (0x127988) gives those type 5 with 1, 2, 3, 4. */
static const char *amulet_name(int type, uint32_t flags) {
    static const char *const k[4] = { "Fire Amulet", "Electric Amulet", "Light Amulet", "Acid Amulet" };
    return type == 5 && flags >= 1 && flags <= 4 ? k[flags - 1] : NULL;
}
static void lookup_powerup_name(int type, int flags, char *out, size_t cap) {
    const char *am = amulet_name(type, (uint32_t)flags);
    if (am) { snprintf(out, cap, "%s", am); return; }
    uint32_t count = RD32(VA_MINI_INV_COUNT);
    if (count > 128) count = 75;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t entry = VA_MINI_INV_ITEMS + i * 12u;
        int itype = (int)RD32(entry + 0);
        int iflags = (int)RD32(entry + 4);
        if (itype == type && (flags & iflags) == iflags) {
            uint32_t name_va = RD32(entry + 8);
            read_guest_cstr(name_va, out, cap);
            if (out[0]) return;
        }
    }
    switch (type) {
        case 5: snprintf(out, cap, "Weapon"); break;
        case 6: snprintf(out, cap, "Armor"); break;
        case 7: snprintf(out, cap, "Speed"); break;
        case 8: snprintf(out, cap, "Magic"); break;
        case 9: snprintf(out, cap, "Special"); break;
        default: snprintf(out, cap, "Item"); break;
    }
}

/* Convert an item name like "Fire Shield" -> "fire_shield" for PNG lookup */
static void sanitize_tex_name(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c)) {
            dst[j++] = (char)tolower(c);
        } else if ((c == ' ' || c == '-' || c == '_') && j > 0 && dst[j - 1] != '_') {
            dst[j++] = '_';
        }
    }
    while (j > 0 && dst[j - 1] == '_') j--;
    dst[j] = '\0';
}

static void make_monogram(const char *name, char out[3]) {
    out[0] = '?'; out[1] = '\0'; out[2] = '\0';
    if (!name || !name[0]) return;
    int n = 0;
    int take_next = 1;
    for (int i = 0; name[i] && n < 2; i++) {
        unsigned char c = (unsigned char)name[i];
        if (isalnum(c) && (take_next || (i > 0 && isupper(c) && islower((unsigned char)name[i - 1])))) {
            out[n++] = (char)toupper(c);
            take_next = 0;
        } else if (c == ' ' || c == '_' || c == '-') {
            take_next = 1;
        }
    }
    if (n == 1 && name[1] && isalnum((unsigned char)name[1])) {
        out[1] = (char)toupper((unsigned char)name[1]);
        out[2] = '\0';
    } else {
        out[n] = '\0';
    }
}

static void powerup_category_color(int type, float out[3]) {
    switch (type) {
        case 5: out[0] = 0.96f; out[1] = 0.42f; out[2] = 0.24f; break; /* Weapon: ember orange */
        case 6: out[0] = 0.34f; out[1] = 0.66f; out[2] = 0.96f; break; /* Armor: steel blue */
        case 7: out[0] = 0.32f; out[1] = 0.90f; out[2] = 0.56f; break; /* Speed: emerald */
        case 8: out[0] = 0.78f; out[1] = 0.42f; out[2] = 0.96f; break; /* Magic: violet */
        case 9: out[0] = 0.96f; out[1] = 0.80f; out[2] = 0.30f; break; /* Special: gold */
        default: out[0] = 0.78f; out[1] = 0.78f; out[2] = 0.82f; break;
    }
}

/* =========================================================================
 * Built-in 8x8 Bitmap Font (ASCII 32..126) — Zero External Dependencies
 * ========================================================================= */
static const uint8_t kFont8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* '!' */
    {0x36,0x36,0x14,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00}, /* '#' */
    {0x0C,0x3E,0x03,0x1E,0x30,0x1F,0x0C,0x00}, /* '$' */
    {0x00,0x63,0x33,0x18,0x0C,0x66,0x63,0x00}, /* '%' */
    {0x1C,0x36,0x1C,0x6E,0x3B,0x33,0x6E,0x00}, /* '&' */
    {0x06,0x06,0x03,0x00,0x00,0x00,0x00,0x00}, /* ''' */
    {0x18,0x0C,0x06,0x06,0x06,0x0C,0x18,0x00}, /* '(' */
    {0x06,0x0C,0x18,0x18,0x18,0x0C,0x06,0x00}, /* ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* '*' */
    {0x00,0x0C,0x0C,0x3F,0x0C,0x0C,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x06}, /* ',' */
    {0x00,0x00,0x00,0x3F,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x00}, /* '.' */
    {0x60,0x30,0x18,0x0C,0x06,0x03,0x01,0x00}, /* '/' */
    {0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00}, /* '0' */
    {0x0C,0x0E,0x0C,0x0C,0x0C,0x0C,0x3F,0x00}, /* '1' */
    {0x1E,0x33,0x30,0x1C,0x06,0x33,0x3F,0x00}, /* '2' */
    {0x1E,0x33,0x30,0x1C,0x30,0x33,0x1E,0x00}, /* '3' */
    {0x38,0x3C,0x36,0x33,0x7F,0x30,0x78,0x00}, /* '4' */
    {0x3F,0x03,0x1F,0x30,0x30,0x33,0x1E,0x00}, /* '5' */
    {0x1C,0x06,0x03,0x1F,0x33,0x33,0x1E,0x00}, /* '6' */
    {0x3F,0x33,0x30,0x18,0x0C,0x0C,0x0C,0x00}, /* '7' */
    {0x1E,0x33,0x33,0x1E,0x33,0x33,0x1E,0x00}, /* '8' */
    {0x1E,0x33,0x33,0x3E,0x30,0x18,0x0E,0x00}, /* '9' */
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x00}, /* ':' */
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x06}, /* ';' */
    {0x18,0x0C,0x06,0x03,0x06,0x0C,0x18,0x00}, /* '<' */
    {0x00,0x00,0x3F,0x00,0x00,0x3F,0x00,0x00}, /* '=' */
    {0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00}, /* '>' */
    {0x1E,0x33,0x30,0x18,0x0C,0x00,0x0C,0x00}, /* '?' */
    {0x3E,0x63,0x7B,0x7B,0x7B,0x03,0x1E,0x00}, /* '@' */
    {0x0C,0x1E,0x33,0x33,0x3F,0x33,0x33,0x00}, /* 'A' */
    {0x3F,0x66,0x66,0x3E,0x66,0x66,0x3F,0x00}, /* 'B' */
    {0x3C,0x66,0x03,0x03,0x03,0x66,0x3C,0x00}, /* 'C' */
    {0x1F,0x36,0x66,0x66,0x66,0x36,0x1F,0x00}, /* 'D' */
    {0x7F,0x46,0x16,0x1E,0x16,0x46,0x7F,0x00}, /* 'E' */
    {0x7F,0x46,0x16,0x1E,0x16,0x06,0x0F,0x00}, /* 'F' */
    {0x3C,0x66,0x03,0x03,0x73,0x66,0x7C,0x00}, /* 'G' */
    {0x33,0x33,0x33,0x3F,0x33,0x33,0x33,0x00}, /* 'H' */
    {0x1E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00}, /* 'I' */
    {0x78,0x30,0x30,0x30,0x33,0x33,0x1E,0x00}, /* 'J' */
    {0x67,0x66,0x36,0x1E,0x36,0x66,0x67,0x00}, /* 'K' */
    {0x0F,0x06,0x06,0x06,0x46,0x66,0x7F,0x00}, /* 'L' */
    {0x63,0x77,0x7F,0x7F,0x6B,0x63,0x63,0x00}, /* 'M' */
    {0x63,0x67,0x6F,0x7B,0x73,0x63,0x63,0x00}, /* 'N' */
    {0x1C,0x36,0x63,0x63,0x63,0x36,0x1C,0x00}, /* 'O' */
    {0x3F,0x66,0x66,0x3E,0x06,0x06,0x0F,0x00}, /* 'P' */
    {0x1E,0x33,0x33,0x33,0x3B,0x1E,0x38,0x00}, /* 'Q' */
    {0x3F,0x66,0x66,0x3E,0x36,0x66,0x67,0x00}, /* 'R' */
    {0x1E,0x33,0x07,0x0E,0x38,0x33,0x1E,0x00}, /* 'S' */
    {0x3F,0x2D,0x0C,0x0C,0x0C,0x0C,0x1E,0x00}, /* 'T' */
    {0x33,0x33,0x33,0x33,0x33,0x33,0x3F,0x00}, /* 'U' */
    {0x33,0x33,0x33,0x33,0x33,0x1E,0x0C,0x00}, /* 'V' */
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, /* 'W' */
    {0x63,0x63,0x36,0x1C,0x1C,0x36,0x63,0x00}, /* 'X' */
    {0x33,0x33,0x33,0x1E,0x0C,0x0C,0x1E,0x00}, /* 'Y' */
    {0x7F,0x63,0x31,0x18,0x4C,0x66,0x7F,0x00}, /* 'Z' */
    {0x1E,0x06,0x06,0x06,0x06,0x06,0x1E,0x00}, /* '[' */
    {0x03,0x06,0x0C,0x18,0x30,0x60,0x40,0x00}, /* '\' */
    {0x1E,0x18,0x18,0x18,0x18,0x18,0x1E,0x00}, /* ']' */
    {0x08,0x1C,0x36,0x63,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, /* '_' */
    {0x0C,0x0C,0x18,0x00,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x1E,0x30,0x3E,0x33,0x6E,0x00}, /* 'a' */
    {0x07,0x06,0x06,0x3E,0x66,0x66,0x3B,0x00}, /* 'b' */
    {0x00,0x00,0x1E,0x33,0x03,0x33,0x1E,0x00}, /* 'c' */
    {0x38,0x30,0x30,0x3E,0x33,0x33,0x6E,0x00}, /* 'd' */
    {0x00,0x00,0x1E,0x33,0x3F,0x03,0x1E,0x00}, /* 'e' */
    {0x1C,0x36,0x06,0x0F,0x06,0x06,0x0F,0x00}, /* 'f' */
    {0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x1F}, /* 'g' */
    {0x07,0x06,0x36,0x6E,0x66,0x66,0x67,0x00}, /* 'h' */
    {0x0C,0x00,0x0E,0x0C,0x0C,0x0C,0x1E,0x00}, /* 'i' */
    {0x30,0x00,0x30,0x30,0x30,0x33,0x33,0x1E}, /* 'j' */
    {0x07,0x06,0x66,0x36,0x1E,0x36,0x67,0x00}, /* 'k' */
    {0x0E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00}, /* 'l' */
    {0x00,0x00,0x33,0x7F,0x7F,0x6B,0x63,0x00}, /* 'm' */
    {0x00,0x00,0x1F,0x33,0x33,0x33,0x33,0x00}, /* 'n' */
    {0x00,0x00,0x1E,0x33,0x33,0x33,0x1E,0x00}, /* 'o' */
    {0x00,0x00,0x3B,0x66,0x66,0x3E,0x06,0x0F}, /* 'p' */
    {0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x78}, /* 'q' */
    {0x00,0x00,0x3B,0x6E,0x66,0x06,0x0F,0x00}, /* 'r' */
    {0x00,0x00,0x3E,0x03,0x1E,0x30,0x1F,0x00}, /* 's' */
    {0x08,0x0C,0x3E,0x0C,0x0C,0x2C,0x18,0x00}, /* 't' */
    {0x00,0x00,0x33,0x33,0x33,0x33,0x6E,0x00}, /* 'u' */
    {0x00,0x00,0x33,0x33,0x33,0x1E,0x0C,0x00}, /* 'v' */
    {0x00,0x00,0x63,0x6B,0x7F,0x7F,0x36,0x00}, /* 'w' */
    {0x00,0x00,0x63,0x36,0x1C,0x36,0x63,0x00}, /* 'x' */
    {0x00,0x00,0x33,0x33,0x33,0x3E,0x30,0x1F}, /* 'y' */
    {0x00,0x00,0x3F,0x19,0x0C,0x26,0x3F,0x00}, /* 'z' */
    {0x38,0x0C,0x0C,0x07,0x0C,0x0C,0x38,0x00}, /* '{' */
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, /* '|' */
    {0x07,0x0C,0x0C,0x38,0x0C,0x0C,0x07,0x00}, /* '}' */
    {0x6E,0x3B,0x00,0x00,0x00,0x00,0x00,0x00}  /* '~' */
};

/* =========================================================================
 * D3D11 Shaders (HLSL 5.0, DXVK/Adreno-safe: no SV_Position readback in PS)
 * ========================================================================= */
static const char *const kInvuiVsSrc =
    "cbuffer CB : register(b0) { float4 scale_off; };\n"
    "struct VSIn {\n"
    "  float2 pos    : POSITION;\n"
    "  float2 uv     : TEXCOORD0;\n"
    "  float4 col    : COLOR0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "struct VSOut {\n"
    "  float4 pos    : SV_Position;\n"
    "  float2 uv     : TEXCOORD0;\n"
    "  float4 col    : COLOR0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "VSOut main(VSIn v) {\n"
    "  VSOut o;\n"
    "  o.pos = float4(v.pos.x * scale_off.x + scale_off.z, v.pos.y * scale_off.y + scale_off.w, 0.0, 1.0);\n"
    "  o.uv = v.uv;\n"
    "  o.col = v.col;\n"
    "  o.params = v.params;\n"
    "  return o;\n"
    "}\n";

/*
 * params.x = mode:
 *   0 = Textured quad (icon or bitmap font atlas)
 *   1 = SDF rounded rectangle: uv in [-1,1], params.y = halfW_px, params.z = halfH_px, params.w = radius_px
 *   2 = SDF rounded border:    uv in [-1,1], params.y = halfW_px, params.z = halfH_px, params.w = radius_px + 1000*thick
 *   3 = ornate radial ring: uv in [-1,1], params.y = outer_px, params.z = inner_ratio, params.w = slot_count
 *   4 = SDF disc / circular badge: uv in [-1,1], params.y = radius_px, params.z = ring_thick_px (0=filled)
 *   5 = SDF progress arc: uv in [-1,1], params.y = radius_px, params.z = thick_px, params.w = frac (0..1)
 *   6 = recoloured texture: luminance x col.rgb x params.y, mixed params.z toward grey (HUD panels in the
 *       player's colour)
 */
static const char *const kInvuiPsSrc =
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn {\n"
    "  float4 pos    : SV_Position;\n"
    "  float2 uv     : TEXCOORD0;\n"
    "  float4 col    : COLOR0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "float sdRoundBox(float2 p, float2 b, float r) {\n"
    "  float2 q = abs(p) - b + r;\n"
    "  return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;\n"
    "}\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "  int mode = (int)(i.params.x + 0.5);\n"
    "  float4 c = i.col;\n"
    "  float tw, th; tex0.GetDimensions(tw, th);\n"
    "  float2 gx = ddx(i.uv) * float2(tw, th), gy = ddy(i.uv) * float2(tw, th);\n"
    "  float lod = 0.5 * log2(max(max(dot(gx, gx), dot(gy, gy)), 1e-8));\n"      /* pictures without smaller copies: always level 0 */
    "  if (mode == 0) {\n"
    "    float4 t = tex0.SampleLevel(smp0, i.uv, max(lod - 0.25, 0.0));\n"
    "    c *= t;\n"
    "  } else if (mode == 1) {\n"
    "    float2 half_sz = i.params.yz;\n"
    "    float r = i.params.w;\n"
    "    float d = sdRoundBox(i.uv * half_sz, half_sz - 1.0, r);\n"
    "    c.a *= saturate(0.5 - d);\n"
    "  } else if (mode == 2) {\n"
    "    float2 half_sz = i.params.yz;\n"
    "    float thick = floor(i.params.w / 1000.0);\n"
    "    float r = i.params.w - thick * 1000.0;\n"
    "    float d = sdRoundBox(i.uv * half_sz, half_sz - 1.0, r);\n"
    "    float a = saturate(0.5 - abs(d + thick * 0.5) + thick * 0.5);\n"
    "    c.a *= a;\n"
    "  } else if (mode == 3) {\n"
    "    float outer_px = i.params.y;\n"
    "    float inner_r  = i.params.z;\n"
    "    float slots    = max(i.params.w, 1.0);\n"
    "    float r = length(i.uv);\n"
    "    float ang = atan2(i.uv.y, i.uv.x);\n"
    "    /* Soft twilight backdrop disc */\n"
    "    float bg = smoothstep(0.99, 0.94, r) * 0.66;\n"
    "    /* Ornate double outer ring + inner hub ring */\n"
    "    float ring_outer = smoothstep(0.028, 0.008, abs(r - 0.90));\n"
    "    float ring_mid   = smoothstep(0.014, 0.004, abs(r - 0.72)) * 0.55;\n"
    "    float ring_hub   = smoothstep(0.024, 0.006, abs(r - inner_r));\n"
    "    float ring_hub2  = smoothstep(0.012, 0.004, abs(r - (inner_r + 0.055))) * 0.48;\n"
    "    /* Engraved filigree wave between outer and mid rings */\n"
    "    float wave_r = 0.81 + 0.032 * sin(ang * max(slots, 8.0));\n"
    "    float filigree = smoothstep(0.015, 0.004, abs(r - wave_r)) * 0.42;\n"
    "    /* Subtle radial spokes toward each slot */\n"
    "    float spoke_ang = abs(sin((ang + 1.5707963) * slots * 0.5));\n"
    "    float spoke = smoothstep(0.055, 0.012, spoke_ang) * step(inner_r + 0.05, r) * step(r, 0.89) * 0.16;\n"
    "    /* Combine dark glass base with ivory-gold ornament */\n"
    "    float orn = saturate(ring_outer + ring_mid + ring_hub + ring_hub2 + filigree + spoke);\n"
    "    float3 base_col = float3(0.06, 0.07, 0.10);\n"
    "    float3 rim_col  = c.rgb;\n"
    "    float3 rgb = lerp(base_col, rim_col, orn);\n"
    "    float a = saturate(max(bg, orn * 0.95)) * c.a;\n"
    "    return float4(rgb * a, a);\n"
    "  } else if (mode == 4) {\n"
    "    float rad = i.params.y;\n"
    "    float thick = i.params.z;\n"
    "    float d = (length(i.uv) - 1.0) * rad + 1.0;\n"
    "    float a = (thick > 0.0) ? saturate(0.5 - abs(d + thick * 0.5) + thick * 0.5) : saturate(0.5 - d);\n"
    "    c.a *= a;\n"
    "  } else if (mode == 5) {\n"
    "    float rad = i.params.y;\n"
    "    float thick = i.params.z;\n"
    "    float frac = saturate(i.params.w);\n"
    "    float d = (length(i.uv) - 1.0) * rad + 1.0;\n"
    "    float ring = saturate(0.5 - abs(d + thick * 0.5) + thick * 0.5);\n"
    "    float a0 = atan2(i.uv.x, -i.uv.y);\n"
    "    float norm_a = (a0 < 0.0) ? (a0 + 6.2831853) / 6.2831853 : a0 / 6.2831853;\n"
    "    float mask = step(norm_a, frac);\n"
    "    c.a *= ring * mask;\n"
    "  } else if (mode == 6) {\n"                      /* recolour: the texture's light and shade in the colour c.rgb */
    "    float4 t = tex0.SampleLevel(smp0, i.uv, 0.0);\n"
    "    float l = dot(t.rgb, float3(0.299, 0.587, 0.114));\n"
    "    float3 h = c.rgb * l * i.params.y;\n"
    "    c = float4(lerp(h, l.xxx, i.params.z) + max(h - 1.0, 0.0).yzx * 0.25 + max(h - 1.0, 0.0).zxy * 0.25, c.a * t.a);\n"
    "  } else if (mode == 7) {\n"                      /* Gothic HUD orb: liquid of colour c.rgb in a glass ball; y = fill 0..1, z = time (s), w = glow */
    "    float2 p = i.uv * 2.0 - 1.0; float d = length(p);\n"
    "    float m = 1.0 - smoothstep(1.0 - fwidth(d) * 1.5, 1.0, d);\n"
    "    float f = i.params.y, t = i.params.z;\n"
    "    float sy = 0.92 - 1.84 * f + 0.030 * sin(p.x * 6.0 + t * 2.1) + 0.018 * sin(p.x * 11.0 - t * 3.3);\n"
    "    if (f <= 0.001) sy = 2.0;\n"
    "    float liq = smoothstep(sy - 0.02, sy + 0.02, p.y);\n"
    "    float z = sqrt(saturate(1.0 - d * d));\n"
    "    float sw = 0.5 + 0.5 * sin(p.x * 3.0 + p.y * 4.0 + t * 0.9 + sin(p.y * 5.0 - t * 0.7));\n"
    "    float3 base = c.rgb * (0.16 + 0.98 * z * z) * (0.80 + 0.20 * sw) * (1.08 - 0.30 * p.y);\n"
    "    base += c.rgb * 0.55 * pow(saturate(1.0 - abs(p.y - sy) * 7.0), 2.0);\n"      /* the bright line of the surface */
    "    base += (c.rgb + 0.25) * i.params.w * 0.45;\n"
    "    float3 empty = float3(0.030, 0.030, 0.045) * (0.6 + 0.8 * z) + c.rgb * 0.05;\n"
    "    c = float4(lerp(empty, base, liq), c.a * m * lerp(0.80, 1.0, liq));\n"
    "  } else if (mode == 8) {\n"                      /* a soft round glow of colour c.rgb */
    "    float d = length(i.uv * 2.0 - 1.0);\n"
    "    c.a *= pow(saturate(1.0 - d), 1.6);\n"
    "  } else if (mode == 9) {\n"                      /* light added to the picture: 4 x 4 pictures of an animation, y = picture 0..16 (blended with the next) */
    "    float f = floor(i.params.y), k = i.params.y - f, g = fmod(f + 1.0, 16.0), l = clamp(lod - 2.25, 0.0, 3.0);\n"
    "    float2 uv = clamp(i.uv, 0.04, 0.96);\n"
    "    float3 a = tex0.SampleLevel(smp0, (float2(fmod(f, 4.0), floor(f / 4.0)) + uv) * 0.25, l).rgb;\n"
    "    float3 b = tex0.SampleLevel(smp0, (float2(fmod(g, 4.0), floor(g / 4.0)) + uv) * 0.25, l).rgb;\n"
    "    return float4(lerp(a, b, k) * c.rgb * c.a, 0.0);\n"
    "  }\n"
    "  return float4(c.rgb * c.a, c.a);\n"
    "}\n";

/* =========================================================================
 * D3D11 Batching State
 * ========================================================================= */
#define INVUI_MAX_VERTS   16384
#define INVUI_MAX_BATCHES 256
#define INVUI_MAX_ICONS   160

typedef struct {
    float x, y;
    float u, v;
    float r, g, b, a;
    float p0, p1, p2, p3;
} InvuiVert;

typedef struct {
    ID3D11ShaderResourceView *srv;
    uint32_t                  start;
    uint32_t                  count;
} InvuiBatch;

typedef struct {
    char                      name[48];
    ID3D11ShaderResourceView *srv;
    int                       attempted;
} InvuiIconEntry;

typedef struct {
    int                       inited;
    int                       failed;
    ID3D11Device             *dev;
    ID3D11VertexShader       *vs;
    ID3D11PixelShader        *ps;
    ID3D11InputLayout        *il;
    ID3D11Buffer             *vb;
    ID3D11Buffer             *cb;
    ID3D11BlendState         *blend;
    ID3D11RasterizerState    *rs;
    ID3D11DepthStencilState  *dss;
    ID3D11SamplerState       *smp_linear;
    ID3D11SamplerState       *smp_point;
    ID3D11ShaderResourceView *font_srv;
    int                       font_is_hd;

    InvuiIconEntry            icons[INVUI_MAX_ICONS];
    int                       icon_count;

    InvuiVert                 verts[INVUI_MAX_VERTS];
    uint32_t                  vert_count;
    InvuiBatch                batches[INVUI_MAX_BATCHES];
    uint32_t                  batch_count;

    /* 4:3 -> backbuffer transform */
    float                     ox, oy, scale;
    float                     bb_w, bb_h;
} InvuiState;

static InvuiState g_ui;

/* =========================================================================
 * WIC PNG Loader (matches hdtex.c pattern, pure C COBJMACROS)
 * ========================================================================= */
static ID3D11ShaderResourceView *srv_from_rgba(ID3D11Device *dev, const void *px, UINT w, UINT h);
static ID3D11ShaderResourceView *g_ps_srv[4];   /* PlayStation cross, circle, square, triangle (white, alpha) */

static float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay, t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float ex = px - ax - t * dx, ey = py - ay - t * dy;
    return sqrtf(ex * ex + ey * ey);
}

/* 64x64 outlines, anti-aliased (coverage from the distance to the stroke). */
static void build_ps_symbols(ID3D11Device *dev) {
    enum { N = 64 };
    static uint8_t px[N * N * 4];
    const float c = N * 0.5f, w = N * 0.075f;   /* stroke half width */
    for (int k = 0; k < 4; k++) {
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                float fx = (float)x + 0.5f, fy = (float)y + 0.5f, d;
                switch (k) {
                case 0: {   /* cross */
                    float r = N * 0.33f;
                    d = fminf(seg_dist(fx, fy, c - r, c - r, c + r, c + r), seg_dist(fx, fy, c - r, c + r, c + r, c - r));
                    break;
                }
                case 1:     /* circle */
                    d = fabsf(sqrtf((fx - c) * (fx - c) + (fy - c) * (fy - c)) - N * 0.33f);
                    break;
                case 2: {   /* square */
                    float r = N * 0.30f, ax = fabsf(fx - c) - r, ay = fabsf(fy - c) - r;
                    float out = sqrtf(fmaxf(ax, 0) * fmaxf(ax, 0) + fmaxf(ay, 0) * fmaxf(ay, 0));
                    d = fabsf(out + fminf(fmaxf(ax, ay), 0));
                    break;
                }
                default: {  /* triangle, point up */
                    float r = N * 0.36f, x0 = c, y0 = c - r, x1 = c - r * 0.866f, y1 = c + r * 0.5f + 2.0f,
                          x2 = c + r * 0.866f;
                    d = fminf(fminf(seg_dist(fx, fy, x0, y0, x1, y1), seg_dist(fx, fy, x1, y1, x2, y1)),
                              seg_dist(fx, fy, x2, y1, x0, y0));
                    break;
                }
                }
                float cov = w + 0.5f - d;
                cov = cov < 0 ? 0 : cov > 1 ? 1 : cov;
                uint8_t *q = &px[(y * N + x) * 4];
                q[0] = q[1] = q[2] = 255;
                q[3] = (uint8_t)(cov * 255.0f + 0.5f);
            }
        g_ps_srv[k] = srv_from_rgba(dev, px, N, N);
    }
}

/* With smaller copies (mipmaps), each 2 x 2 pixels weighted by how solid they are: HUD art shown at a quarter of its
 * size shimmered without them. */
static ID3D11ShaderResourceView *srv_from_rgba_mips(ID3D11Device *dev, const uint8_t *px, UINT w, UINT h) {
    D3D11_SUBRESOURCE_DATA sd[12]; uint8_t *own[12] = { 0 };
    ID3D11Texture2D *tex = NULL; ID3D11ShaderResourceView *srv = NULL;
    UINT n = 0, lw = w, lh = h; const uint8_t *src = px;
    for (;;) {
        sd[n].pSysMem = src; sd[n].SysMemPitch = lw * 4; sd[n].SysMemSlicePitch = 0; n++;
        if (n == 12 || (lw == 1 && lh == 1)) break;
        UINT nw = lw > 1 ? lw / 2 : 1, nh = lh > 1 ? lh / 2 : 1;
        uint8_t *q = (uint8_t *)malloc((size_t)nw * nh * 4);
        if (!q) break;
        for (UINT y = 0; y < nh; y++)
            for (UINT x = 0; x < nw; x++) {
                UINT x1 = x * 2 + 1 < lw ? x * 2 + 1 : x * 2, y1 = y * 2 + 1 < lh ? y * 2 + 1 : y * 2;
                const uint8_t *t[4] = { src + (y * 2 * lw + x * 2) * 4, src + (y * 2 * lw + x1) * 4, src + (y1 * lw + x * 2) * 4, src + (y1 * lw + x1) * 4 };
                UINT a = t[0][3] + t[1][3] + t[2][3] + t[3][3];
                for (int c = 0; c < 3; c++)
                    q[(y * nw + x) * 4 + c] = (uint8_t)(a ? (t[0][c] * t[0][3] + t[1][c] * t[1][3] + t[2][c] * t[2][3] + t[3][c] * t[3][3] + a / 2) / a : 0);
                q[(y * nw + x) * 4 + 3] = (uint8_t)((a + 2) / 4);
            }
        own[n] = q; src = q; lw = nw; lh = nh;
    }
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = n; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, sd, &tex))) {
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv);
        ID3D11Texture2D_Release(tex);
    }
    for (UINT i = 0; i < n; i++) free(own[i]);
    return srv;
}
static int g_png_mips;   /* load_png_srv: the next pictures get mipmaps */

static ID3D11ShaderResourceView *srv_from_rgba(ID3D11Device *dev, const void *px, UINT w, UINT h) {
    if (g_png_mips) return srv_from_rgba_mips(dev, (const uint8_t *)px, w, h);
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {px, w * 4, 0};
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, &sd, &tex))) {
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv);
        ID3D11Texture2D_Release(tex);
    }
    return srv;
}

#ifndef _WIN32
static ID3D11ShaderResourceView *load_png_srv(ID3D11Device *dev, const char *path) {
    char host[MAX_PATH];
    int w = 0, h = 0, n = 0;
    win32_host_path(path, host);
    unsigned char *px = stbi_load(host, &w, &h, &n, 4);
    if (!px) return NULL;
    ID3D11ShaderResourceView *srv = NULL;
    if (w > 0 && h > 0 && w <= 2048 && h <= 2048) srv = srv_from_rgba(dev, px, (UINT)w, (UINT)h);
    stbi_image_free(px);
    return srv;
}
#else
static ID3D11ShaderResourceView *load_png_srv(ID3D11Device *dev, const char *path) {
    static IWICImagingFactory *wic = NULL;
    static int wic_tried = 0;
    if (!wic_tried) {
        wic_tried = 1;
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                         &IID_IWICImagingFactory, (void **)&wic);
    }
    if (!wic) return NULL;

    wchar_t wpath[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH)) return NULL;

    IWICBitmapDecoder *dec = NULL;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(
            wic, wpath, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) {
        return NULL;
    }

    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    uint8_t *pixels = NULL;

    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frame)) &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(wic, &conv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(
            conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        IWICBitmapFrameDecode_GetSize(frame, &w, &h);
        if (w > 0 && h > 0 && w <= 2048 && h <= 2048) {
            size_t stride = (size_t)w * 4u;
            pixels = (uint8_t *)malloc(stride * h);
            if (pixels && SUCCEEDED(IWICFormatConverter_CopyPixels(
                    conv, NULL, (UINT)stride, (UINT)(stride * h), pixels))) {
                srv = srv_from_rgba(dev, pixels, w, h);
            }
        }
    }

    if (pixels) free(pixels);
    if (conv)  IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec)   IWICBitmapDecoder_Release(dec);
    return srv;
}

#endif

static const char *invui_asset_dir(void) {
    const char *d = getenv("GT_INVUI_DIR");
    return (d && d[0]) ? d : "invui";
}

/* Original 32x32 item icons, read at runtime from the player's own game files (nothing is shipped).
 * game/INVENTORY/objects.ps2: 0x40-byte texture descriptors from 0xE0 (byte 0: 0x42 = 8-bit pixels with a
 * 32-bit CLUT, 0x30 = 8-bit pixels with a 16-bit RGBA5551 CLUT; u32 at +0xC = offset in textures.ps2), then
 * 0x24-byte records "SHP_<name>" (0x1E-byte name, u16 texture index at +0x1E).
 * textures.ps2: 256-entry CLUT (PS2 CSM1 order: index bits 3 and 4 swapped), then 32x32 indices. */
/* Icon for each powerup (type, flag bit) of the mini_inv_items table (0x123788); the game has no such table
 * (its mini inventory shows names only). Several bits share the closest icon. */
static const struct { int type; uint32_t bit; const char *shp; } kIconBit[] = {
    {9, 0x1, "LEVITATE"},        {9, 0x2, "XRAY_GLASSES"},     {9, 0x4, "INVISIBILTY"},    {9, 0x8, "HOURGLASS"},
    {9, 0x10, "CHAR_FIRE"},      {9, 0x20, "CHAR_ACID"},       {9, 0x40, "CHAR_LIGHTNING"}, {9, 0x80, "PHEONIX"},
    {9, 0x100, "GROWTH"},        {9, 0x200, "SHRINK"},         {9, 0x400, "POJOEGG"},      {9, 0x1000, "SCROLL"},
    {9, 0x2000, "SCROLL"},       {9, 0x4000, "SCROLL"},        {9, 0x8000, "SCROLL"},      {9, 0x10000, "EXTRA_SPEED"},
    {9, 0x20000, "HEALTH"},      {9, 0x40000, "MIKEY"},        {9, 0x80000, "TURBO_BOOST"}, {9, 0x100000, "MIKEY"},
    {9, 0x200000, "HANDOFDEATH"}, {9, 0x400000, "HEALTHVAMPIRE"},
    {6, 0x1, "FIRE_SHIELD"},     {6, 0x2, "LITNSHIELD"},       {6, 0x4, "LIGHT_AMULET"},   {6, 0x8, "GASMASK"},
    {6, 0x10, "HALO"},           {6, 0x100, "FIRE_AMULET"},    {6, 0x200, "ELECT_AMULET"}, {6, 0x400, "LIGHT_AMULET"},
    {6, 0x800, "ACID_AMULET"},   {6, 0x1000, "HALO"},          {6, 0x2000, "GASMASK"},     {6, 0x10000, "INVULN"},
    {6, 0x20000, "REFLECTIV_SHIELD"}, {6, 0x40000, "REFLECTIV_SHIELD"}, {6, 0x80000, "HALO"},
    {6, 0x100000, "SUPER_INVULN"}, {6, 0x200000, "FIRE_SHIELD"}, {6, 0x400000, "LITNSHIELD"},
    {6, 0x800000, "REFLECTIV_SHIELD"}, {6, 0x1000000, "REFLECTIV_SHIELD"},
    {5, 0x10, "HAMMER"},         {5, 0x20, "HAMMER"},          {5, 0x40, "HAMMER"},        {5, 0x80, "ELECT_AMULET"},
    {5, 0x100, "HAMMER"},        {5, 0x200, "LIGHT_AMULET"},   {5, 0x400, "FIRE_AMULET"},  {5, 0x800, "ACID_AMULET"},
    {5, 0x1000, "ELECT_AMULET"}, {5, 0x2000, "SUPER_SHOT"},    {5, 0x10000, "TURBO_BOOST"}, {5, 0x20000, "SUPER_SHOT"},
    {5, 0x40000, "FIRE_AMULET"}, {5, 0x80000, "3WAY"},         {5, 0x100000, "SUPER_SHOT"}, {5, 0x200000, "REFLECTIVE_SHOT"},
    {5, 0x400000, "5WAY"},       {5, 0x800000, "HEALTHVAMPIRE"}, {5, 0x1000000, "SUPER_SHOT"}, {5, 0x2000000, "TURBO_BOOST"},
    {5, 0x4000000, "ACID_AMULET"}, {5, 0x8000000, "ACID_AMULET"}, {5, 0x10000000, "HAMMER"}, {5, 0x20000000, "RAPID_FIRE"},
    {5, 0x40000000, "SUPER_SHOT"},
};

/* Game icon name for a powerup: the lowest flag bit with an icon, else one per type. NULL = none (badge). */
static const char *powerup_shp(int type, uint32_t flags) {
    if (type == 5 && flags >= 1 && flags <= 4) {   /* amulets: a value, not bits (amulet_name) */
        static const char *const k[4] = { "FIRE_AMULET", "ELECT_AMULET", "LIGHT_AMULET", "ACID_AMULET" };
        return k[flags - 1];
    }
    for (int b = 0; b < 32; b++) {
        if (!(flags & (1u << b))) continue;
        for (size_t i = 0; i < sizeof(kIconBit) / sizeof(kIconBit[0]); i++)
            if (kIconBit[i].type == type && kIconBit[i].bit == (1u << b)) return kIconBit[i].shp;
    }
    switch (type) {
    case 5: return "SUPER_SHOT";
    case 6: return "REFLECTIV_SHIELD";
    case 7: return "EXTRA_SPEED";
    case 8: return "POTION";
    case 9: return "SCROLL";
    }
    return NULL;
}
static uint8_t *g_inv_ob, *g_inv_tx;
static long g_inv_obn, g_inv_txn;

static uint8_t *invui_read_file(const char *path, long *n) {
    char host[MAX_PATH];
#ifndef _WIN32
    win32_host_path(path, host);
#else
    snprintf(host, sizeof(host), "%s", path);
#endif
    FILE *f = fopen(host, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (*n > 0 && *n < (16 << 20)) ? (uint8_t *)malloc((size_t)*n) : NULL;
    if (b && fread(b, 1, (size_t)*n, f) != (size_t)*n) { free(b); b = NULL; }
    fclose(f);
    return b;
}

static uint32_t csm1(uint32_t i) { return (i & ~0x18u) | ((i & 8u) << 1) | ((i & 16u) >> 1); }

/* The shop's own icons (cherry, meat, stat boosts) are not in INVENTORY: they are in SELECT/OBJECTS.PS2 (same format). */
static uint8_t *g_sel_ob, *g_sel_tx;
static long g_sel_obn, g_sel_txn;

static ID3D11ShaderResourceView *icon_from_ps2(const uint8_t *ob, long obn, const uint8_t *tx, long txn, const char *want) {
    size_t wl = strlen(want);
    for (long o = 0xE0; o + 0x24 <= obn; o++) {
        if (_strnicmp((const char *)ob + o, want, wl) != 0 || ob[o + wl] != 0) continue;   /* names differ in case */
        uint32_t idx = ob[o + 0x1E] | (ob[o + 0x1F] << 8);
        long dbase = obn >= 0x5C ? (long)(ob[0x58] | (ob[0x59] << 8) | (ob[0x5A] << 16)) : 0xE0;   /* 0xE0, STATIC 0x260 */
        long d = dbase + (long)idx * 0x40;
        if (d + 0x10 > obn) return NULL;
        uint8_t fmt = ob[d];
        uint32_t off = ob[d + 0xC] | (ob[d + 0xD] << 8) | (ob[d + 0xE] << 16) | ((uint32_t)ob[d + 0xF] << 24);
        uint32_t tw = ob[o + 0x20] | (ob[o + 0x21] << 8), th = ob[o + 0x22] | (ob[o + 0x23] << 8);
        if (tw != 32 || th != 32) {   /* bigger art (the shop scroll): 8-bit with a 32-bit palette only */
            if (fmt != 0x42 || tw < 8 || th < 8 || tw > 512 || th > 512 || (long)off + 1024 + (long)(tw * th) > txn) return NULL;
            uint32_t *big = (uint32_t *)malloc((size_t)tw * th * 4);
            if (!big) return NULL;
            const uint8_t *pal = tx + off, *px = pal + 1024;
            for (uint32_t i = 0; i < tw * th; i++) {
                const uint8_t *c = pal + csm1(px[i]) * 4;
                uint32_t a = c[3] >= 0x80 ? 255u : c[3] * 2u;
                big[i] = c[0] | (c[1] << 8) | (c[2] << 16) | (a << 24);
            }
            ID3D11ShaderResourceView *bs = srv_from_rgba(g_ui.dev, big, (int)tw, (int)th);
            free(big);
            return bs;
        }
        uint32_t rgba[1024];
        if (fmt == 0x42 && (long)off + 2048 <= txn) {
            const uint8_t *pal = tx + off, *px = pal + 1024;
            for (int i = 0; i < 1024; i++) {
                const uint8_t *c = pal + csm1(px[i]) * 4;
                uint32_t a = c[3] >= 0x80 ? 255u : c[3] * 2u;
                rgba[i] = c[0] | (c[1] << 8) | (c[2] << 16) | (a << 24);
            }
        } else if (fmt == 0x30 && (long)off + 1536 <= txn) {
            const uint8_t *pal = tx + off, *px = pal + 512;
            for (int i = 0; i < 1024; i++) {
                uint32_t j = csm1(px[i]), v = pal[j * 2] | (pal[j * 2 + 1] << 8);
                rgba[i] = ((v & 31) * 255 / 31) | (((v >> 5) & 31) * 255 / 31 << 8) |
                          (((v >> 10) & 31) * 255 / 31 << 16) | ((v & 0x8000u) ? 0xFF000000u : 0);
            }
        } else {
            return NULL;
        }
        return srv_from_rgba(g_ui.dev, rgba, 32, 32);
    }
    return NULL;
}

static ID3D11ShaderResourceView *game_icon_srv(const char *shp) {   /* shp: "FIRE_SHIELD" etc. (any case) */
    static int tried, tried_sel;
    if (!tried) {
        tried = 1;
        g_inv_ob = invui_read_file("game/INVENTORY/objects.ps2", &g_inv_obn);
        g_inv_tx = invui_read_file("game/INVENTORY/textures.ps2", &g_inv_txn);
        LOG("[invui] game item icons: %s\n", (g_inv_ob && g_inv_tx) ? "loaded" : "not found (badges)");
    }
    char want[40];
    snprintf(want, sizeof(want), "SHP_%s", shp);
    ID3D11ShaderResourceView *srv = NULL;
    if (g_inv_ob && g_inv_tx) srv = icon_from_ps2(g_inv_ob, g_inv_obn, g_inv_tx, g_inv_txn, want);
    if (srv) return srv;
    if (!tried_sel) {
        tried_sel = 1;
        g_sel_ob = invui_read_file("game/SELECT/OBJECTS.PS2", &g_sel_obn);
        g_sel_tx = invui_read_file("game/SELECT/TEXTURES.PS2", &g_sel_txn);
        if (!g_sel_ob || !g_sel_tx) LOG("[invui] game/SELECT icons not found (shop food/stat icons use badges)\n");
    }
    if (g_sel_ob && g_sel_tx) srv = icon_from_ps2(g_sel_ob, g_sel_obn, g_sel_tx, g_sel_txn, want);
    return srv;
}

static ID3D11ShaderResourceView *get_icon_srv(const char *name) {
    if (!name || !name[0]) return NULL;
    for (int i = 0; i < g_ui.icon_count; i++) {
        if (strcmp(g_ui.icons[i].name, name) == 0) {
            return g_ui.icons[i].srv;
        }
    }
    if (g_ui.icon_count >= INVUI_MAX_ICONS) return NULL;
    InvuiIconEntry *e = &g_ui.icons[g_ui.icon_count++];
    snprintf(e->name, sizeof(e->name), "%s", name);
    e->attempted = 1;
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/%s.png", invui_asset_dir(), name);
    e->srv = load_png_srv(g_ui.dev, path);
    if (!e->srv && !_strnicmp(name, "SHP_", 4)) {      /* pictures of the new world items, when those are on (Items/icon_*.png) */
        const char *it = getenv("GT_ITEMS");
        if (!it || strcmp(it, "0")) { snprintf(path, sizeof(path), "%s/icon_%s.png", it && *it ? it : "Items", name + 4); e->srv = load_png_srv(g_ui.dev, path); }
    }
    if (!e->srv && !_strnicmp(name, "SHP_", 4)) e->srv = game_icon_srv(name + 4);   /* HD PNG wins; else the game's icon */
    if (!e->srv && !_strnicmp(name, "MENU:", 5)) {   /* the game's menu art (STATIC): "MENU:SCROLL_A" */
        static uint8_t *st_ob, *st_tx;
        static long st_obn, st_txn;
        static int st_tried;
        if (!st_tried) {
            st_tried = 1;
            st_ob = invui_read_file("game/STATIC/OBJECTS.PS2", &st_obn);
            st_tx = invui_read_file("game/STATIC/TEXTURES.PS2", &st_txn);
            if (!st_ob || !st_tx) LOG("[invui] game/STATIC menu art not found (wheel keeps the plain look)\n");
        }
        if (st_ob && st_tx) e->srv = icon_from_ps2(st_ob, st_obn, st_tx, st_txn, name + 5);
    }
    if (!e->srv && !_strnicmp(name, "SHOP_", 5)) {   /* the game's shop art (SELECT), by its full name */
        game_icon_srv("CHERRY");                       /* makes sure SELECT is loaded */
        if (g_sel_ob && g_sel_tx) e->srv = icon_from_ps2(g_sel_ob, g_sel_obn, g_sel_tx, g_sel_txn, name);
    }
    return e->srv;
}

/* Build 128x48 R8G8B8A8 bitmap font atlas (16 cols x 6 rows of 8x8 glyphs) */
static ID3D11ShaderResourceView *create_builtin_font_srv(ID3D11Device *dev) {
    enum { AW = 128, AH = 48 };
    uint8_t *rgba = (uint8_t *)calloc(AW * AH * 4, 1);
    if (!rgba) return NULL;

    for (int g = 0; g < 95; g++) {
        int gx = (g % 16) * 8;
        int gy = (g / 16) * 8;
        for (int row = 0; row < 8; row++) {
            uint8_t bits = kFont8x8[g][row];
            for (int col = 0; col < 8; col++) {
                if (bits & (1u << col)) {
                    int px = gx + col;
                    int py = gy + row;
                    uint8_t *p = &rgba[(py * AW + px) * 4];
                    p[0] = 255; p[1] = 255; p[2] = 255; p[3] = 255;
                }
            }
        }
    }

    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = AW;
    td.Height = AH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA sd = { rgba, AW * 4, 0 };
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, &sd, &tex))) {
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv);
        ID3D11Texture2D_Release(tex);
    }
    free(rgba);
    return srv;
}

/* =========================================================================
 * D3D11 Initialization
 * ========================================================================= */
typedef ID3DBlob *(*InvuiCompileFn)(const char *src, const char *target);

static int invui_init_d3d(ID3D11Device *dev, InvuiCompileFn compile_fn) {
    if (g_ui.inited) return !g_ui.failed;
    g_ui.inited = 1;
    g_ui.dev = dev;

    ID3DBlob *vsb = compile_fn(kInvuiVsSrc, "vs_5_0");
    ID3DBlob *psb = compile_fn(kInvuiPsSrc, "ps_5_0");
    if (!vsb || !psb) {
        if (vsb) ID3D10Blob_Release(vsb);
        if (psb) ID3D10Blob_Release(psb);
        LOG("[invui] shader compilation failed\n");
        g_ui.failed = 1;
        return 0;
    }

    HRESULT hr1 = ID3D11Device_CreateVertexShader(
        dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_ui.vs);
    HRESULT hr2 = ID3D11Device_CreatePixelShader(
        dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_ui.ps);

    D3D11_INPUT_ELEMENT_DESC ied[4] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    HRESULT hr3 = ID3D11Device_CreateInputLayout(
        dev, ied, 4, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &g_ui.il);

    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);

    if (FAILED(hr1) || FAILED(hr2) || FAILED(hr3)) {
        LOG("[invui] D3D11 shader/layout creation failed\n");
        g_ui.failed = 1;
        return 0;
    }

    D3D11_BUFFER_DESC vbd;
    memset(&vbd, 0, sizeof(vbd));
    vbd.ByteWidth = sizeof(InvuiVert) * INVUI_MAX_VERTS;
    vbd.Usage = D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(dev, &vbd, NULL, &g_ui.vb);

    D3D11_BUFFER_DESC cbd;
    memset(&cbd, 0, sizeof(cbd));
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ID3D11Device_CreateBuffer(dev, &cbd, NULL, &g_ui.cb);

    D3D11_BLEND_DESC bl;
    memset(&bl, 0, sizeof(bl));
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(dev, &bl, &g_ui.blend);

    D3D11_RASTERIZER_DESC rsd;
    memset(&rsd, 0, sizeof(rsd));
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.ScissorEnable = TRUE;
    rsd.DepthClipEnable = FALSE;
    ID3D11Device_CreateRasterizerState(dev, &rsd, &g_ui.rs);

    D3D11_DEPTH_STENCIL_DESC dsd;
    memset(&dsd, 0, sizeof(dsd));
    dsd.DepthEnable = FALSE;
    dsd.StencilEnable = FALSE;
    ID3D11Device_CreateDepthStencilState(dev, &dsd, &g_ui.dss);

    D3D11_SAMPLER_DESC sd;
    memset(&sd, 0, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(dev, &sd, &g_ui.smp_linear);

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    ID3D11Device_CreateSamplerState(dev, &sd, &g_ui.smp_point);

    /* Try optional HD font atlas first, fall back to built-in 8x8 atlas */
    char font_path[MAX_PATH];
    snprintf(font_path, sizeof(font_path), "%s/font.png", invui_asset_dir());
    g_ui.font_srv = load_png_srv(dev, font_path);
    if (g_ui.font_srv) {
        g_ui.font_is_hd = 1;
    } else {
        g_ui.font_srv = create_builtin_font_srv(dev);
        g_ui.font_is_hd = 0;
    }
    build_ps_symbols(dev);

    LOG("[invui] initialized (%s font)\n", g_ui.font_is_hd ? "HD PNG" : "built-in 8x8");
    return 1;
}

/* =========================================================================
 * Quad Batching & Coordinate Mapping (640x480 logical -> native backbuffer px)
 * ========================================================================= */
static inline float to_px_x(float vx) { return g_ui.ox + vx * g_ui.scale; }
static inline float to_px_y(float vy) { return g_ui.oy + vy * g_ui.scale; }
static inline float to_px_s(float vs) { return vs * g_ui.scale; }

static void push_quad_px(ID3D11ShaderResourceView *srv,
                         float x0, float y0, float x1, float y1,
                         float u0, float v0, float u1, float v1,
                         float r, float g, float b, float a,
                         float p0, float p1, float p2, float p3) {
    if (a <= 0.002f) return;
    if (g_ui.vert_count + 6 > INVUI_MAX_VERTS) return;

    if (g_ui.batch_count == 0 || g_ui.batches[g_ui.batch_count - 1].srv != srv) {
        if (g_ui.batch_count >= INVUI_MAX_BATCHES) return;
        InvuiBatch *bt = &g_ui.batches[g_ui.batch_count++];
        bt->srv = srv;
        bt->start = g_ui.vert_count;
        bt->count = 0;
    }

    InvuiVert *v = &g_ui.verts[g_ui.vert_count];
    v[0] = (InvuiVert){ x0, y0, u0, v0, r, g, b, a, p0, p1, p2, p3 };
    v[1] = (InvuiVert){ x1, y0, u1, v0, r, g, b, a, p0, p1, p2, p3 };
    v[2] = (InvuiVert){ x1, y1, u1, v1, r, g, b, a, p0, p1, p2, p3 };
    v[3] = (InvuiVert){ x0, y0, u0, v0, r, g, b, a, p0, p1, p2, p3 };
    v[4] = (InvuiVert){ x1, y1, u1, v1, r, g, b, a, p0, p1, p2, p3 };
    v[5] = (InvuiVert){ x0, y1, u0, v1, r, g, b, a, p0, p1, p2, p3 };

    g_ui.vert_count += 6;
    g_ui.batches[g_ui.batch_count - 1].count += 6;
}

static void draw_round_rect(float vx, float vy, float vw, float vh, float vr,
                            float r, float g, float b, float a) {
    float x0 = to_px_x(vx), y0 = to_px_y(vy);
    float w = to_px_s(vw), h = to_px_s(vh), rad = to_px_s(vr);
    push_quad_px(NULL, x0, y0, x0 + w, y0 + h, -1.f, -1.f, 1.f, 1.f,
                 r, g, b, a, 1.f, w * 0.5f, h * 0.5f, rad);
}

static void draw_round_border(float vx, float vy, float vw, float vh, float vr, float vthick,
                              float r, float g, float b, float a) {
    float x0 = to_px_x(vx), y0 = to_px_y(vy);
    float w = to_px_s(vw), h = to_px_s(vh);
    float rad = to_px_s(vr);
    float thick = floorf(to_px_s(vthick) + 0.5f);
    if (thick < 1.0f) thick = 1.0f;
    if (rad > 900.0f) rad = 900.0f;
    push_quad_px(NULL, x0, y0, x0 + w, y0 + h, -1.f, -1.f, 1.f, 1.f,
                 r, g, b, a, 2.f, w * 0.5f, h * 0.5f, thick * 1000.0f + rad);
}

static void draw_disc(float vcx, float vcy, float vrad, float vthick,
                      float r, float g, float b, float a) {
    float cx = to_px_x(vcx), cy = to_px_y(vcy), rad = to_px_s(vrad);
    float thick = (vthick > 0.0f) ? fmaxf(to_px_s(vthick), 1.0f) : 0.0f;
    push_quad_px(NULL, cx - rad, cy - rad, cx + rad, cy + rad, -1.f, -1.f, 1.f, 1.f,
                 r, g, b, a, 4.f, rad, thick, 0.f);
}

static void draw_arc(float vcx, float vcy, float vrad, float vthick, float frac,
                     float r, float g, float b, float a) {
    if (frac <= 0.001f) return;
    float cx = to_px_x(vcx), cy = to_px_y(vcy), rad = to_px_s(vrad);
    float thick = fmaxf(to_px_s(vthick), 1.2f);
    push_quad_px(NULL, cx - rad, cy - rad, cx + rad, cy + rad, -1.f, -1.f, 1.f, 1.f,
                 r, g, b, a, 5.f, rad, thick, frac);
}

static void draw_tex(ID3D11ShaderResourceView *srv, float vx, float vy, float vw, float vh,
                     float r, float g, float b, float a) {
    if (!srv) return;
    float x0 = to_px_x(vx), y0 = to_px_y(vy);
    float w = to_px_s(vw), h = to_px_s(vh);
    push_quad_px(srv, x0, y0, x0 + w, y0 + h, 0.f, 0.f, 1.f, 1.f,
                 r, g, b, a, 0.f, 0.f, 0.f, 0.f);
}

static void draw_tex_uv(ID3D11ShaderResourceView *srv, float vx, float vy, float vw, float vh,
                        float u0, float v0, float u1, float v1, float a) {
    if (!srv) return;
    float x0 = to_px_x(vx), y0 = to_px_y(vy);
    push_quad_px(srv, x0, y0, x0 + to_px_s(vw), y0 + to_px_s(vh), u0, v0, u1, v1, 1.f, 1.f, 1.f, a, 0.f, 0.f, 0.f, 0.f);
}

/* =========================================================================
 * Text Drawing (align: 0=left, 1=center, 2=right)
 * ========================================================================= */
/* Themed text: with the HUD art present (hud/font.png, a blackletter face) the wheel, the tray and the shop use it
 * instead of the built-in 8x8 font. Its cell is taller than its capitals (they span 0.23..0.80 of the cell), so the
 * cell is TFONT_CELL x the asked size and starts above the asked top. GT_UITHEME=0 keeps the plain look. */
static ID3D11ShaderResourceView *g_tfont;
static float g_tfont_adv[96];
#define TFONT_CELL 1.50f
#define TFONT_TOP  0.30f

/* Letters with an accent (Latin-1; only the RECOMP SETTINGS page and the achievement pop-up have them, uilang.c): the fonts are
 * ASCII, so the plain letter is drawn and the mark is made from the font's own ` ^ . and comma. Returns the plain letter;
 * *mark: 0 none, 1 grave, 2 acute, 3 circumflex, 4 two dots, 5 cedilla. Other bytes: '?'. */
static unsigned char letter_of(unsigned char ch, int *mark) {
    static const char base[] = "AAAAAA?CEEEEIIII?NOOOOO?OUUUUY??", kind[] = "12304005123412340012304001234200";
    *mark = 0;
    if (ch >= 32 && ch <= 127) return ch;
    if (ch < 0xC0) return '?';
    char b = base[(ch - 0xC0) & 31];
    *mark = kind[(ch - 0xC0) & 31] - '0';
    return (unsigned char)(ch >= 0xE0 && b != '?' ? b + 32 : b);
}
/* The mark over (cedilla: under) the plain letter: cell = the letter's square on screen (x0, y0, size sz, pixels), adv = its
 * width in cells. The boxes are where the marks' shapes are in their own cells: HUD font (font.png), built-in 8x8 font. */
static int g_mark_hud;      /* 1: the HUD's own copy of the font (hud_text) */
static void draw_mark(ID3D11ShaderResourceView *srv, int mark, unsigned char base, float x0, float y0, float sz, float adv,
                      float r, float g, float b, float a) {
    static const struct { char ch; float u0, v0, u1, v1, k, low, cap; } kBox[2][6] = {   /* low, cap: the mark's top over a small letter, a capital */
        { { 0 }, { '`', 0.045f, 0.21f, 0.185f, 0.36f, 0.90f, 0.265f, 0.075f }, { '`', 0.045f, 0.21f, 0.185f, 0.36f, 0.90f, 0.265f, 0.075f },
          { '^', 0.055f, 0.23f, 0.35f, 0.42f, 0.70f, 0.265f, 0.080f }, { '.', 0.055f, 0.67f, 0.195f, 0.80f, 0.72f, 0.285f, 0.095f },
          { ',', 0.065f, 0.65f, 0.185f, 0.87f, 0.80f, 0.770f, 0.780f } },
        { { 0 }, { '`', 0.25f, 0.0f, 0.625f, 0.375f, 0.66f, 0.0f, -0.27f }, { '`', 0.25f, 0.0f, 0.625f, 0.375f, 0.66f, 0.0f, -0.27f },
          { '^', 0.0f, 0.0f, 0.875f, 0.5f, 0.55f, -0.04f, -0.30f }, { '.', 0.25f, 0.625f, 0.5f, 0.875f, 0.60f, 0.04f, -0.20f },
          { ',', 0.125f, 0.625f, 0.5f, 1.0f, 0.66f, 0.80f, 0.80f } } };
    int plain = srv != g_tfont && !g_mark_hud;
    float u0 = kBox[plain][mark].u0, v0 = kBox[plain][mark].v0, u1 = kBox[plain][mark].u1, v1 = kBox[plain][mark].v1, k = kBox[plain][mark].k;
    float w = (u1 - u0) * k, h = (v1 - v0) * k, y = base >= 'a' ? kBox[plain][mark].low : kBox[plain][mark].cap;
    float mid = plain ? 0.40f : adv * 0.5f + 0.03f;   /* the middle of the letter's shape */
    int idx = kBox[plain][mark].ch - 32, col = idx % 16, row = idx / 16;
    for (int i = 0; i < (mark == 4 ? 2 : 1); i++) {
        float x = mark == 4 ? mid + (i ? 0.012f : -0.012f - w) : mid - w * 0.5f;
        if (mark == 4 && plain) x += i ? 0.05f : -0.05f;
        float ua = ((float)col + (mark == 2 ? u1 : u0)) / 16.0f, ub = ((float)col + (mark == 2 ? u0 : u1)) / 16.0f;   /* acute: the grave mirrored */
        push_quad_px(srv, x0 + x * sz, y0 + y * sz, x0 + (x + w) * sz, y0 + (y + h) * sz, ua, ((float)row + v0) / 6.0f, ub, ((float)row + v1) / 6.0f,
                     r, g, b, a, 0.f, 0.f, 0.f, 0.f);
    }
}

static float measure_text_w(const char *s, float size_v) {
    if (!s) return 0.0f;
    if (g_tfont) {
        float w = 0;
        for (int m; *s; s++) w += g_tfont_adv[letter_of((unsigned char)*s, &m) - 32];
        return w * size_v * TFONT_CELL;
    }
    return (float)strlen(s) * (size_v * 0.78f);
}

static void draw_text_raw(const char *s, float vx, float vy, float size_v, int align,
                          float r, float g, float b, float a) {
    if (!s || !s[0] || a <= 0.002f) return;
    if (g_tfont) {
        float cell = size_v * TFONT_CELL, x0 = vx;
        if (align == 1) x0 -= measure_text_w(s, size_v) * 0.5f;
        else if (align == 2) x0 -= measure_text_w(s, size_v);
        float py0 = to_px_y(vy - size_v * TFONT_TOP), sz = to_px_s(cell);
        for (; *s; s++) {
            int mark;
            unsigned char ch = letter_of((unsigned char)*s, &mark);
            int idx = ch - 32, col = idx % 16, row = idx / 16;
            float px0 = to_px_x(x0);
            if (mark) draw_mark(g_tfont, mark, ch, px0, py0, sz, g_tfont_adv[idx], r, g, b, a);
            push_quad_px(g_tfont, px0, py0, px0 + sz, py0 + sz, col / 16.0f, row / 6.0f, (col + 1) / 16.0f, (row + 1) / 6.0f,
                         r, g, b, a, 0.f, 0.f, 0.f, 0.f);
            x0 += g_tfont_adv[idx] * cell;
        }
        return;
    }
    if (!g_ui.font_srv) return;
    float adv = size_v * 0.78f;
    float w = (float)strlen(s) * adv;
    float x = vx;
    if (align == 1) x -= w * 0.5f;
    else if (align == 2) x -= w;

    float gw_px = to_px_s(size_v);
    float gh_px = to_px_s(size_v);
    float adv_px = to_px_s(adv);
    float px = to_px_x(x);
    float py = to_px_y(vy);

    for (size_t i = 0; s[i]; i++) {
        int mark;
        unsigned char ch = letter_of((unsigned char)s[i], &mark);
        if (ch > 126) ch = '?';
        if (mark) draw_mark(g_ui.font_srv, mark, ch, px, py, gw_px, 0.78f, r, g, b, a);
        int idx = (int)(ch - 32);
        int col = idx % 16;
        int row = idx / 16;
        float u0 = (float)col / 16.0f;
        float v0 = (float)row / 6.0f;
        float u1 = (float)(col + 1) / 16.0f;
        float v1 = (float)(row + 1) / 6.0f;
        push_quad_px(g_ui.font_srv, px, py, px + gw_px, py + gh_px, u0, v0, u1, v1,
                     r, g, b, a, 0.f, 0.f, 0.f, 0.f);
        px += adv_px;
    }
}

static float g_text_shadow = 0.75f;   /* drop shadow strength of draw_text (0 on parchment) */

static void draw_text(const char *s, float vx, float vy, float size_v, int align,
                      float r, float g, float b, float a) {
    float sh = size_v * 0.11f;
    if (g_text_shadow > 0.0f) draw_text_raw(s, vx + sh, vy + sh, size_v, align, 0.0f, 0.0f, 0.0f, a * g_text_shadow);
    draw_text_raw(s, vx, vy, size_v, align, r, g, b, a);
}

/* Draw centered text wrapped to at most 2 lines inside max_w logical px */
static void draw_text_wrapped2(const char *s, float vcx, float vy, float size_v, float max_w,
                               float r, float g, float b, float a) {
    if (!s || !s[0]) return;
    if (measure_text_w(s, size_v) <= max_w) {
        draw_text(s, vcx, vy + size_v * 0.45f, size_v, 1, r, g, b, a);
        return;
    }
    char l1[32], l2[32];
    int len = (int)strlen(s);
    int split = len / 2;
    /* Prefer splitting at a space or CamelCase boundary near the middle */
    int best = -1, best_dist = 999;
    for (int i = 2; i < len - 1; i++) {
        if (s[i] == ' ' || (isupper((unsigned char)s[i]) && islower((unsigned char)s[i - 1]))) {
            int dist = abs(i - split);
            if (dist < best_dist) { best_dist = dist; best = i; }
        }
    }
    if (best < 0) {   /* one long word ("Invulnerable"): shrink it onto one line instead of cutting it */
        float fit = size_v * max_w / measure_text_w(s, size_v);
        if (fit >= size_v * 0.62f) {
            draw_text(s, vcx, vy + size_v * 0.45f + (size_v - fit) * 0.5f, fit, 1, r, g, b, a);
            return;
        }
    }
    if (best > 0) split = best;
    int n1 = (split < 31) ? split : 31;
    memcpy(l1, s, (size_t)n1);
    l1[n1] = '\0';
    const char *p2 = s + split;
    while (*p2 == ' ') p2++;
    snprintf(l2, sizeof(l2), "%s", p2);

    /* Shrink (not cut) when a line is still slightly wide */
    float w1 = measure_text_w(l1, size_v), w2 = measure_text_w(l2, size_v), wm = w1 > w2 ? w1 : w2;
    float sz = wm > max_w ? size_v * max_w / wm : size_v;
    draw_text(l1, vcx, vy, sz, 1, r, g, b, a);
    draw_text(l2, vcx, vy + size_v * 1.12f, sz, 1, r, g, b, a);
}

/* =========================================================================
 * Helper: Icon with Procedural Badge Fallback
 * ========================================================================= */
/* Texture key for a powerup: invui/<item_name>.png when the player supplies one, else invui/SHP_<icon>.png,
 * else the game's own icon. Items without any icon are logged once (they keep a letter badge). */
static void powerup_tex(int type, int flags, const char *item_name, char *out, size_t cap) {
    sanitize_tex_name(item_name, out, cap);
    if (get_icon_srv(out)) return;
    const char *shp = powerup_shp(type, (uint32_t)flags);
    if (shp) { snprintf(out, cap, "SHP_%s", shp); return; }
    static uint32_t seen[64]; static int n_seen;
    uint32_t key = ((uint32_t)type << 28) ^ (uint32_t)flags;
    for (int i = 0; i < n_seen; i++) if (seen[i] == key) return;
    if (n_seen < 64) seen[n_seen++] = key;
    LOG("[invui] no icon: type %d flags %08X \"%s\"\n", type, (uint32_t)flags, item_name);
}

static void draw_icon_or_badge(const char *tex_name, const char *fallback_label,
                               float vx, float vy, float size,
                               const float tint[3], float alpha, int owned) {
    ID3D11ShaderResourceView *srv = get_icon_srv(tex_name);
    if (srv) {
        if (owned) {
            draw_tex(srv, vx, vy, size, size, 1.0f, 1.0f, 1.0f, alpha);
        } else {
            draw_tex(srv, vx, vy, size, size, 0.25f, 0.25f, 0.30f, alpha * 0.42f);
        }
        return;
    }
    /* Crisp procedural badge fallback when PNG is not supplied */
    float cx = vx + size * 0.5f;
    float cy = vy + size * 0.5f;
    float rad = size * 0.46f;
    if (owned) {
        draw_disc(cx, cy, rad, 0.0f, tint[0] * 0.28f, tint[1] * 0.28f, tint[2] * 0.28f, alpha * 0.90f);
        draw_disc(cx, cy, rad, 1.1f, tint[0], tint[1], tint[2], alpha * 0.92f);
        char mono[3];
        make_monogram(fallback_label, mono);
        float ts = size * 0.40f;
        draw_text(mono, cx, cy - ts * 0.46f, ts, 1, 0.98f, 0.96f, 0.90f, alpha);
    } else {
        draw_disc(cx, cy, rad, 0.0f, 0.10f, 0.11f, 0.15f, alpha * 0.55f);
        draw_disc(cx, cy, rad, 0.9f, 0.30f, 0.32f, 0.38f, alpha * 0.40f);
    }
}

/* =========================================================================
 * 1. In-Level Mini Inventory: Radial Item Wheel
 * ========================================================================= */
/* Favourite items (GitHub #7 item 3): R3 on the wheel marks / unmarks the selected item. Up to 8, kept in GT_WHEELFAV
 * ("type:flags,..." hex, settings.ini) in the order marked; the wheel lists them first (so page 1), then the rest in
 * the game's slot order. Only our wheel's order changes: the player's slots stay where the game keeps them. */
#define WHEEL_FAV_MAX 8
static uint32_t g_fav[WHEEL_FAV_MAX][2]; static int g_fav_n = -1, g_fav_gen;
static void fav_load(void) {
    if (g_fav_n >= 0 && g_fav_gen == g_rs_gen) return;
    g_fav_gen = g_rs_gen; g_fav_n = 0;
    const char *e = getenv("GT_WHEELFAV");
    while (e && *e && g_fav_n < WHEEL_FAV_MAX) {
        unsigned t, f; int used = 0;
        if (sscanf(e, "%x:%x%n", &t, &f, &used) != 2) break;
        g_fav[g_fav_n][0] = t; g_fav[g_fav_n][1] = f; g_fav_n++;
        e += used; if (*e == ',') e++;
    }
}
static int fav_rank(uint32_t type, uint32_t flags) {
    fav_load();
    for (int i = 0; i < g_fav_n; i++) if (g_fav[i][0] == type && g_fav[i][1] == flags) return i;
    return WHEEL_FAV_MAX;
}
static void fav_toggle(uint32_t type, uint32_t flags) {
    fav_load();
    int r = fav_rank(type, flags);
    if (r < WHEEL_FAV_MAX) { memmove(g_fav[r], g_fav[r + 1], sizeof g_fav[0] * (size_t)(g_fav_n - r - 1)); g_fav_n--; }
    else if (g_fav_n < WHEEL_FAV_MAX) { g_fav[g_fav_n][0] = type; g_fav[g_fav_n][1] = flags; g_fav_n++; }
    else return;   /* full: unmark one first */
    char buf[WHEEL_FAV_MAX * 20] = "";
    for (int i = 0; i < g_fav_n; i++) { size_t l = strlen(buf); snprintf(buf + l, sizeof buf - l, "%s%X:%X", i ? "," : "", g_fav[i][0], g_fav[i][1]); }
    if (!g_rb) rs_set("GT_WHEELFAV", buf);   /* rollback: the mark may be taken back, so it lasts for this session only */
    g_fav_gen = g_rs_gen;
}
/* The wheel's list: this player's held slots, favourites first. Returns the count; *sel_pos = the selection's place. */
static int wheel_order(uint32_t pl_va, int sel, int slots[32], int *sel_pos) {
    int n = 0, rank[32];
    for (int i = 0; i < INVUI_SLOTS; i++) {
        uint32_t p = pl_va + OFF_PL_POWERUPS + (uint32_t)i * 0x10u;
        if (RDF32(p) == 0.0f) continue;
        int r = fav_rank(RD32(p + 4u), RD32(p + 0xCu)), k = n++;
        while (k > 0 && rank[k - 1] > r) { slots[k] = slots[k - 1]; rank[k] = rank[k - 1]; k--; }   /* stable: slot order within a rank */
        slots[k] = i; rank[k] = r;
    }
    *sel_pos = -1;
    for (int k = 0; k < n; k++) if (slots[k] == sel) *sel_pos = k;
    return n;
}

static void draw_mini_wheel(int port, int n_joined) {
    uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t mi_va = VA_MINI_INV_STATE + (uint32_t)port * MINI_INV_STRIDE;

    int state = (int)RD32(mi_va + 0x04u);
    if (state == 0) return;

    int sel   = (int)RD32(mi_va + 0x00u);
    int cnt   = (int)RD32(mi_va + 0x08u);
    float t   = (float)cnt / 128.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;

    /* Note: transition_counter counts 0->0x80 during BOTH opening (2) and closing (3) */
    float anim = 1.0f;
    if (state == 2) {
        float inv = 1.0f - t;
        anim = 1.0f - inv * inv * inv;        /* ease-out cubic */
    } else if (state == 3) {
        anim = 1.0f - t * t;                  /* ease-in quad */
    }
    if (anim <= 0.01f) return;

    /* Collect active powerup slots (timeleft > 0) */
    int active_slots[32];
    int sel_pos = -1;
    int active_count = wheel_order(pl_va, sel, active_slots, &sel_pos);
    if (active_count == 0) return;
    if (sel_pos < 0) {
        sel_pos = 0;
        sel = active_slots[0];
    }

    /* Compact sizing: slightly larger for 1P, strictly inside 128px column for 2-4P */
    int single = (n_joined <= 1);
    float ring_r  = (single ? INVUI_WHEEL_RADIUS_1P : INVUI_WHEEL_RADIUS_MP) * (0.82f + 0.18f * anim);
    float inner_r = (single ? INVUI_WHEEL_INNER_1P  : INVUI_WHEEL_INNER_MP)  * (0.82f + 0.18f * anim);
    float icon_sz = (single ? INVUI_WHEEL_ICON_1P   : INVUI_WHEEL_ICON_MP)   * (0.85f + 0.15f * anim);
    /* GT_WHEELSIZE percent (GitHub #7 item 12, "Item wheel size"): the whole wheel, hints included, is drawn scaled
     * about its centre (g_ui's transform, put back at the end); its place keeps the scaled size clear of the panel. */
    static int wsz = -1, wszgen; if (wsz < 0 || wszgen != g_rs_gen) { wszgen = g_rs_gen; const char *e = getenv("GT_WHEELSIZE");
        wsz = e && atoi(e) >= 60 && atoi(e) <= 160 ? atoi(e) : 100; }
    float wk = (float)wsz / 100.0f;
    float cy      = hud_wheel_cy(port, single ? INVUI_WHEEL_CY_1P : INVUI_WHEEL_CY_MP, (ring_r + icon_sz * 0.5f) * wk) + INVUI_WHEEL_SLIDE_Y * (1.0f - anim);
    float cx      = hud_panel_cx(port);
    /* GT_WHEELBG=0: no parchment and no ring behind the sockets (GITHUB #12: players who keep the wheel open). */
    static int wbg = -1, wgen; if (wbg < 0 || wgen != g_rs_gen) { wgen = g_rs_gen; const char *e = getenv("GT_WHEELBG"); wbg = !(e && *e == '0'); }
    {   /* GITHUB #12: a small Gothic panel (HUD size 70%) puts its centre near the screen's edge; keep the whole wheel
         * (parchment included) inside the visible picture. */
        float half = ((ring_r + icon_sz * 0.65f) * (single ? 2.36f : 2.22f) * 0.5f + 4.0f) * wk;
        if (g_ui.scale > 0) {
            float left = (0.0f - g_ui.ox) / g_ui.scale, right = ((float)g_ui.bb_w - g_ui.ox) / g_ui.scale;
            if (right - left > half * 2.0f) {
                if (cx - half < left) cx = left + half;
                if (cx + half > right) cx = right - half;
            }
        }
    }

    float saved_ox = g_ui.ox, saved_oy = g_ui.oy, saved_sc = g_ui.scale;
    if (wk != 1.0f) {   /* screen = ox + x * scale; keep (cx, cy) where it is and scale the rest about it */
        g_ui.ox = saved_ox + cx * saved_sc * (1.0f - wk); g_ui.oy = saved_oy + cy * saved_sc * (1.0f - wk); g_ui.scale = saved_sc * wk;
    }

    /* Pages of INVUI_WHEEL_PAGE: the page holding the selection fills the ring; the game's own
     * next/prev walks every slot, so stepping past a page's last item flips to the next page. */
    int pages = (active_count + INVUI_WHEEL_PAGE - 1) / INVUI_WHEEL_PAGE;
    int page = sel_pos / INVUI_WHEEL_PAGE;
    int win_start = page * INVUI_WHEEL_PAGE;
    int shown = active_count - win_start;
    if (shown > INVUI_WHEEL_PAGE) shown = INVUI_WHEEL_PAGE;

    /* 1. Ornate double ring backdrop (mode 3) */
    float outer_rad = ring_r + icon_sz * 0.65f;
    float outer_px  = to_px_s(outer_rad);
    float cx_px = to_px_x(cx), cy_px = to_px_y(cy);
    /* Warm ivory-gold filigree tinted subtly with player's accent */
    float rim_r = 0.76f * 0.86f + kPortColor[port][0] * 0.14f;   /* silver iron, as the HUD bar's frame */
    float rim_g = 0.79f * 0.86f + kPortColor[port][1] * 0.14f;
    float rim_b = 0.84f * 0.86f + kPortColor[port][2] * 0.14f;
    /* The game's menu art (STATIC, read from the player's files): the menu parchment under the wheel and the
     * horned crest on top (no side markers: owner found it cleaner without). Without it: the silver ring. */
    ID3D11ShaderResourceView *w_scr = g_tfont && wbg ? get_icon_srv("MENU:SCROLL_A") : NULL;
    ID3D11ShaderResourceView *w_cr = w_scr ? get_icon_srv("MENU:SLIDER") : NULL;
    int wparch = w_scr != NULL;
    if (wparch) {
        float side = outer_rad * (single ? 2.36f : 2.22f);   /* with neighbours: a gap between the scrolls */
        draw_tex(w_scr, cx - side * 0.5f, cy - side * 0.5f, side, side, 1.f, 1.f, 1.f, anim);
        draw_disc(cx, cy, ring_r, 0.9f, 0.27f, 0.13f, 0.05f, anim * 0.55f);          /* an inked circle through the sockets */
        float ch = outer_rad * 0.34f, cw = ch * 36.0f / 26.0f;                       /* crest: 36 x 26 texels of 64 x 64 */
        draw_tex_uv(w_cr, cx - cw * 0.5f, cy - side * 0.5f - ch * 0.30f, cw, ch, 0.f, 0.f, 36.f / 64.f, 26.f / 64.f, anim);
    } else if (wbg)
    push_quad_px(NULL,
                 cx_px - outer_px, cy_px - outer_px,
                 cx_px + outer_px, cy_px + outer_px,
                 -1.f, -1.f, 1.f, 1.f,
                 rim_r, rim_g, rim_b, anim,
                 3.f, outer_px, inner_r / outer_rad, (float)shown);

    /* 2. Powerup sockets & icons arranged around the ring (12 o'clock clockwise) */
    const float kTwoPi = 6.283185307f;
    const float kTop   = -1.570796327f;

    for (int k = 0; k < shown; k++) {
        int slot = active_slots[win_start + k];
        uint32_t p_va = pl_va + OFF_PL_POWERUPS + (uint32_t)slot * 0x10u;
        float tl    = RDF32(p_va + 0x00u);
        int   ptype = (int)RD32(p_va + 0x04u);
        int   flags = (int)RD32(p_va + 0x0Cu);
        uint8_t pst = RD8(pl_va + OFF_PL_POWERUP_STATES + (uint32_t)slot);
        int is_on   = (pst == 2);
        int is_sel  = (slot == sel);

        float ang = kTop + kTwoPi * ((float)k / (float)shown);
        float ix  = cx + cosf(ang) * ring_r;
        float iy  = cy + sinf(ang) * ring_r;

        float cat_col[3];
        powerup_category_color(ptype, cat_col);

        /* Socket disc behind each icon */
        float sock_r = icon_sz * (is_sel ? 0.68f : 0.56f);
        if (is_sel) {
            /* Golden selection halo */
            draw_disc(ix, iy, sock_r + 2.2f, 0.0f, 0.98f, 0.84f, 0.34f, anim * 0.35f);
            draw_disc(ix, iy, sock_r, 0.0f, 0.20f, 0.09f, 0.28f, anim * 0.94f);
            draw_disc(ix, iy, sock_r, 1.6f, 1.00f, 0.88f, 0.42f, anim);
        } else {
            if (wparch) draw_disc(ix, iy, sock_r, 0.0f, 0.15f, 0.08f, 0.03f, anim * 0.62f);
            else draw_disc(ix, iy, sock_r, 0.0f, 0.07f, 0.05f, 0.075f, anim * 0.92f);
            if (is_on) {
                draw_disc(ix, iy, sock_r, 1.0f, wparch ? 0.10f : 0.44f, wparch ? 0.42f : 0.88f, wparch ? 0.16f : 0.56f, anim * 0.85f);
            } else if (wparch) {
                draw_disc(ix, iy, sock_r, 0.9f, 0.20f, 0.09f, 0.03f, anim * 0.9f);
            } else {
                draw_disc(ix, iy, sock_r, 0.9f, 0.60f, 0.62f, 0.67f, anim * 0.75f);
            }
        }

        /* Item icon (HD PNG if available, otherwise category badge + monogram) */
        char item_name[48], tex_name[48];
        lookup_powerup_name(ptype, flags, item_name, sizeof(item_name));
        powerup_tex(ptype, flags, item_name, tex_name, sizeof(tex_name));

        float draw_sz = icon_sz * (is_sel ? 1.08f : 0.90f);
        draw_icon_or_badge(tex_name, item_name,
                           ix - draw_sz * 0.5f, iy - draw_sz * 0.5f, draw_sz,
                           cat_col, anim * (is_on ? 1.0f : 0.58f), 1);
        if (fav_rank((uint32_t)ptype, (uint32_t)flags) < WHEEL_FAV_MAX) {   /* favourite: a gold pin at the socket's top right */
            float fx = ix + sock_r * 0.72f, fy = iy - sock_r * 0.72f, fr = sock_r * 0.28f;
            draw_disc(fx, fy, fr, 0.0f, 0.10f, 0.06f, 0.02f, anim);
            draw_disc(fx, fy, fr * 0.78f, 0.0f, 1.00f, 0.84f, 0.30f, anim);
            draw_disc(fx, fy, fr * 0.30f, 0.0f, 1.00f, 0.97f, 0.85f, anim);
        }

        /* Small remaining-time arc around the socket (normalized against 60s reference) */
        if (tl > 0.0f && tl < 3600.0f) {
            float frac = tl / 60.0f;
            if (frac > 1.0f) frac = 1.0f;
            draw_arc(ix, iy, sock_r + 1.0f, 1.1f, frac,
                     is_on ? 0.38f : 0.55f, is_on ? 0.92f : 0.55f, is_on ? 0.62f : 0.60f,
                     anim * 0.85f);
        }
    }

    /* 3. Center hub: Selected Item Name + ON/OFF State + Time Left */
    uint32_t sel_va = pl_va + OFF_PL_POWERUPS + (uint32_t)sel * 0x10u;
    float sel_tl    = RDF32(sel_va + 0x00u);
    int   sel_type  = (int)RD32(sel_va + 0x04u);
    int   sel_flags = (int)RD32(sel_va + 0x0Cu);
    uint8_t sel_st  = RD8(pl_va + OFF_PL_POWERUP_STATES + (uint32_t)sel);

    char sel_name[48];
    uint32_t lbl_va = RD32(mi_va + 0x24u);
    read_guest_cstr(lbl_va, sel_name, sizeof(sel_name));
    if (!sel_name[0] || amulet_name(sel_type, (uint32_t)sel_flags)) {   /* the game's own label calls amulets "Weapon" */
        lookup_powerup_name(sel_type, sel_flags, sel_name, sizeof(sel_name));
    }

    /* Dark frosted center hub fill */
    if (!wparch) draw_disc(cx, cy, inner_r - 0.8f, 0.0f, 0.085f, 0.06f, 0.085f, anim * 0.93f);
    /* on the parchment: a dark plate with light lettering, as the shop's description card (owner: ink was hard to read) */
    if (wparch) {
        draw_disc(cx, cy, inner_r - 0.5f, 0.0f, 0.085f, 0.050f, 0.030f, anim * 0.94f);
        draw_disc(cx, cy, inner_r - 0.5f, 1.0f, 0.62f, 0.44f, 0.16f, anim * 0.95f);
    }

    float name_sz = (single ? INVUI_FONT_SMALL : INVUI_FONT_TINY) * (g_tfont ? 1.30f : 1.0f);   /* blackletter runs narrow */
    float stat_sz = (single ? INVUI_FONT_TINY  : (INVUI_FONT_TINY * 0.90f)) * (g_tfont ? 1.25f : 1.0f);

    /* Selected item name (top half of hub, wrapped to 2 lines) */
    draw_text_wrapped2(sel_name, cx, cy - inner_r * 0.62f, name_sz, inner_r * 1.72f,
                       1.00f, wparch ? 0.86f : 0.88f, wparch ? 0.45f : 0.60f, anim);

    /* ON / OFF pill badge */
    const char *st_txt = (sel_st == 2) ? "ON" : "OFF";   /* 1 = held, never switched on; 3 = off */
    float pill_w = single ? 24.0f : 20.0f;
    float pill_h = single ? 9.5f  : 8.2f;
    float pill_y = cy + inner_r * 0.08f;
    if (sel_st == 2) {
        draw_round_rect(cx - pill_w * 0.5f, pill_y, pill_w, pill_h, 3.5f, 0.14f, 0.46f, 0.26f, anim * 0.95f);
        draw_round_border(cx - pill_w * 0.5f, pill_y, pill_w, pill_h, 3.5f, 0.8f, 0.42f, 0.94f, 0.58f, anim);
        draw_text(st_txt, cx, pill_y + pill_h * 0.18f, stat_sz, 1, 0.88f, 1.00f, 0.90f, anim);
    } else {
        draw_round_rect(cx - pill_w * 0.5f, pill_y, pill_w, pill_h, 3.5f, 0.36f, 0.14f, 0.16f, anim * 0.92f);
        draw_round_border(cx - pill_w * 0.5f, pill_y, pill_w, pill_h, 3.5f, 0.8f, 0.84f, 0.36f, 0.38f, anim * 0.9f);
        draw_text(st_txt, cx, pill_y + pill_h * 0.18f, stat_sz, 1, 0.98f, 0.78f, 0.78f, anim);
    }

    /* Remaining time readout */
    char time_buf[24];
    if (sel_tl > 0.0f && sel_tl < 3600.0f) {
        int secs = (int)ceilf(sel_tl);
        if (secs >= 60) snprintf(time_buf, sizeof(time_buf), "%d:%02d", secs / 60, secs % 60);
        else            snprintf(time_buf, sizeof(time_buf), "%ds", secs);
    } else if (sel_tl < 0.0f && RDF32(sel_va + 0x08u) >= 1.0f) {
        /* counted items (hammer, fire breath, ...): negative time, uses left as a float at +8 */
        snprintf(time_buf, sizeof(time_buf), "x%d", (int)RDF32(sel_va + 0x08u));
    } else {
        snprintf(time_buf, sizeof(time_buf), "INF");
    }
    draw_text(time_buf, cx, pill_y + pill_h + 2.2f, stat_sz, 1, wparch ? 0.96f : 0.78f, wparch ? 0.91f : 0.84f, wparch ? 0.78f : 0.94f, anim * 0.95f);

    /* Control hints above the wheel (below it is the HUD panel):
     *   row A: [L1]  page dots (or "3/7" on a single page)  [R1]   - L1/R1 turn the page (dim with one page)
     *   row B: d-pad with the up arm lit + "Toggle On/Off"
     * The right stick picks the item (d-pad left/right are off while the wheel is open, hle.c fill_state). */
    float fs_hint = single ? INVUI_FONT_SMALL : INVUI_FONT_TINY * 0.85f;
    float row_a = cy - outer_rad * (wparch ? 1.18f : 1.0f) - (wparch ? 12.0f : 7.5f);
    float row_b = row_a - (single ? 13.0f : 10.0f);
    if (hud_wheel_below(port)) {   /* over the wheel is the player's panel: both rows under the wheel */
        row_a = cy + outer_rad * (wparch ? 1.18f : 1.0f) + (wparch ? 12.0f : 7.5f);
        row_b = row_a + (single ? 13.0f : 10.0f);
    }
    float pg_a = anim * (pages > 1 ? 1.0f : 0.40f);
    float bw = single ? 15.5f : 11.5f, bh = single ? 9.5f : 7.2f;
    float mid_w = pages > 1 ? (float)(pages - 1) * 7.0f + 6.0f : measure_text_w("00/00", fs_hint);
    float bx_l = cx - mid_w * 0.5f - 4.0f - bw, bx_r = cx + mid_w * 0.5f + 4.0f;
    for (int side = 0; side < 2; side++) {
        float bx = side ? bx_r : bx_l;
        draw_round_rect(bx, row_a - bh * 0.5f, bw, bh, 2.6f, 0.07f, 0.08f, 0.11f, pg_a * 0.92f);
        draw_round_border(bx, row_a - bh * 0.5f, bw, bh, 2.6f, 0.8f,
                          0.55f + kPortColor[port][0] * 0.45f, 0.55f + kPortColor[port][1] * 0.45f,
                          0.55f + kPortColor[port][2] * 0.45f, pg_a);
        draw_text(side ? "R1" : "L1", bx + bw * 0.5f, row_a - fs_hint * 0.5f, fs_hint, 1, 0.98f, 0.95f, 0.86f, pg_a);
    }
    if (pages > 1) {
        for (int pg = 0; pg < pages; pg++) {
            float dx = cx + ((float)pg - (float)(pages - 1) * 0.5f) * 7.0f;
            if (pg == page) draw_disc(dx, row_a, 2.4f, 0.0f, 1.00f, 0.88f, 0.42f, anim);
            else { draw_disc(dx, row_a, 2.3f, 0.0f, 0.05f, 0.06f, 0.09f, anim * 0.85f);
                   draw_disc(dx, row_a, 1.7f, 0.0f, 0.82f, 0.83f, 0.88f, anim); }
        }
    } else {
        char cap_buf[16];
        snprintf(cap_buf, sizeof(cap_buf), "%d/%d", sel_pos + 1, active_count);
        draw_text(cap_buf, cx, row_a - fs_hint * 0.5f, fs_hint, 1,
                  kPortColor[port][0], kPortColor[port][1], kPortColor[port][2], anim * 0.92f);
    }

    /* row B: right stick + "Select", then d-pad (up lit) + "Toggle On/Off" */
    const char *sel_txt = "Select", *tog = single ? "Toggle On/Off   R3 Favourite" : "Toggle On/Off";
    float arm = single ? 5.2f : 3.9f, aw = arm * 0.62f;
    float sw = measure_text_w(sel_txt, fs_hint), tw = measure_text_w(tog, fs_hint);
    float total = arm * 2.0f + 3.0f + sw + 7.0f + arm * 2.0f + 3.0f + tw;
    float stx = cx - total * 0.5f + arm;                             /* right-stick center */
    draw_disc(stx, row_b, arm, 0.0f, 0.22f, 0.24f, 0.30f, anim * 0.95f);
    draw_disc(stx, row_b, arm, 0.9f, 1.00f, 0.88f, 0.42f, anim);
    draw_disc(stx, row_b, arm * 0.45f, 0.0f, 0.40f, 0.42f, 0.50f, anim);
    draw_text("R", stx, row_b - fs_hint * 0.42f, fs_hint * 0.85f, 1, 1.00f, 0.95f, 0.80f, anim);
    draw_text(sel_txt, stx + arm + 3.0f, row_b - fs_hint * 0.5f, fs_hint, 0, 0.94f, 0.92f, 0.86f, anim * 0.95f);
    float dpx = stx + arm + 3.0f + sw + 7.0f + arm;                  /* d-pad center; text follows it */
    draw_round_rect(dpx - aw * 0.5f, row_b - arm, aw, arm * 2.0f, 0.8f, 0.30f, 0.32f, 0.38f, anim * 0.95f);
    draw_round_rect(dpx - arm, row_b - aw * 0.5f, arm * 2.0f, aw, 0.8f, 0.30f, 0.32f, 0.38f, anim * 0.95f);
    draw_round_rect(dpx - aw * 0.5f, row_b - arm, aw, arm - 0.5f, 0.8f, 1.00f, 0.88f, 0.42f, anim);
    draw_text(tog, dpx + arm + 3.0f, row_b - fs_hint * 0.5f, fs_hint, 0, 0.94f, 0.92f, 0.86f, anim * 0.95f);
    g_ui.ox = saved_ox; g_ui.oy = saved_oy; g_ui.scale = saved_sc;
}

/* =========================================================================
 * In-use tray: while the wheel is closed, every item switched on (state 2; 1 = held, 3 = off are
 * left out) shows as a small icon with its time left, in a row just above the player's HUD box.
 * ========================================================================= */
static void draw_active_tray(int port, int n_joined) {
    uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t mi_va = VA_MINI_INV_STATE + (uint32_t)port * MINI_INV_STRIDE;
    if (RD32(mi_va + 0x04u) != 0) return;            /* wheel open/opening/closing: it shows them */

    int slots[32], n = 0;
    for (int i = 0; i < INVUI_SLOTS; i++) {
        uint32_t p_va = pl_va + OFF_PL_POWERUPS + (uint32_t)i * 0x10u;
        uint8_t st = RD8(pl_va + OFF_PL_POWERUP_STATES + (uint32_t)i);
        if (RDF32(p_va) != 0.0f && st == 2) slots[n++] = i;   /* 2 = switched on (its clock runs) */
    }
    if (n == 0) return;

    int single = (n_joined <= 1);
    float isz = single ? INVUI_TRAY_ICON_1P : INVUI_TRAY_ICON_MP;
    float step = isz + 3.0f;
    int per_row = (int)(INVUI_COL_USABLE_W / step);
    int shown = n > per_row ? per_row : n;
    float cx = hud_panel_cx(port);
    float x0 = cx - (float)shown * step * 0.5f + 1.5f;
    float iy = hud_tray_y(port, INVUI_TRAY_BOTTOM_Y - isz, isz);
    float fs = INVUI_FONT_TINY * (single ? 0.92f : 0.82f);
    int blink = (g_frame_id / 15) & 1;

    for (int k = 0; k < shown; k++) {
        uint32_t p_va = pl_va + OFF_PL_POWERUPS + (uint32_t)slots[k] * 0x10u;
        float tl = RDF32(p_va);
        int ptype = (int)RD32(p_va + 0x04u), flags = (int)RD32(p_va + 0x0Cu);
        char name[48], tex[48];
        lookup_powerup_name(ptype, flags, name, sizeof(name));
        powerup_tex(ptype, flags, name, tex, sizeof(tex));
        float col[3];
        powerup_category_color(ptype, col);
        float ix = x0 + (float)k * step, icx = ix + isz * 0.5f, icy = iy + isz * 0.5f;
        int low = tl < 10.0f;

        draw_disc(icx, icy, isz * 0.62f, 0.0f, 0.05f, 0.06f, 0.09f, 0.78f);
        if (tl < 3600.0f) {                            /* time-left ring, 60 s = full */
            float frac = tl / 60.0f;
            if (frac > 1.0f) frac = 1.0f;
            draw_arc(icx, icy, isz * 0.62f, 1.0f, frac, low ? 0.96f : 0.98f, low ? 0.34f : 0.84f,
                     low ? 0.30f : 0.40f, 0.95f);
        }
        draw_icon_or_badge(tex, name, ix, iy, isz, col, (low && blink) ? 0.55f : 1.0f, 1);

        if (tl < 3600.0f) {                            /* seconds left on a dark tag over the icon's lower edge */
            char tb[8];
            int secs = (int)ceilf(tl);
            snprintf(tb, sizeof(tb), "%d", secs > 999 ? 999 : secs);
            float tw = (float)strlen(tb) * fs * 0.78f;
            float ty = iy + isz - fs * 0.55f;
            draw_round_rect(icx - tw * 0.5f - 1.2f, ty - 0.8f, tw + 2.4f, fs + 1.4f, 1.8f, 0.03f, 0.04f, 0.06f, 0.82f);
            draw_text(tb, icx, ty, fs, 1, low ? 1.0f : 0.94f, low ? 0.45f : 0.95f, low ? 0.42f : 0.98f, 1.0f);
        }
    }
    if (n > shown) {
        char more[8];
        snprintf(more, sizeof(more), "+%d", n - shown);
        draw_text(more, x0 + (float)shown * step + 2.0f, iy + isz * 0.3f, fs, 0, 0.9f, 0.9f, 0.9f, 0.9f);
    }
}

/* =========================================================================
 * 2. Full Inventory Panel: Clean HD Panel / Grid per Player
 * ========================================================================= */
static void draw_full_panel(int port, int n_joined) {
    /* Authoritative trigger: draw_inventory_panel() called our HLE hook this frame */
    int seen = (g_panel_seen_frame[port] == g_frame_id);
    int full_up = (int)RD32(VA_FULL_INV_UP);
    if (!seen && !full_up) return;

    uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    if (RD32(pl_va + OFF_PL_JOINED) == 0) return;

    int pstate = (int)RD32(VA_PANEL_STATE + (uint32_t)port * 4u);
    int ptimer = (int)RD32(VA_PANEL_TIMER + (uint32_t)port * 4u);

    /* Match game timing: state 0 opening (0..120, fade in cleanly), 1 open, 2 closing (0..15) */
    float anim = 1.0f;
    if (pstate == 0) {
        float t = (float)ptimer / 20.0f;
        if (t > 1.0f) t = 1.0f;
        float inv = 1.0f - t;
        anim = 1.0f - inv * inv * inv;
    } else if (pstate == 2) {
        float t = (float)ptimer / 15.0f;
        if (t > 1.0f) t = 1.0f;
        anim = 1.0f - t;
    }
    if (anim <= 0.01f) return;

    int single = (n_joined <= 1);
    float pw = single ? INVUI_PANEL_W_1P : INVUI_PANEL_W_MP;
    float ph = single ? INVUI_PANEL_H_1P : INVUI_PANEL_H_MP;
    float px = single ? INVUI_PANEL_X_1P
                      : (INVUI_COL_X0 + (float)port * INVUI_COL_STRIDE + (INVUI_COL_STRIDE - pw) * 0.5f);
    float py = (single ? INVUI_PANEL_Y_1P : INVUI_PANEL_Y_MP) + INVUI_PANEL_SLIDE_Y * (1.0f - anim);

    /* Read character data from guest memory */
    int ptype   = (int)RD32(pl_va + OFF_PL_TYPE);
    int alttype = (int)RD32(pl_va + OFF_PL_ALTTYPE);
    int lv      = (int)RD32(pl_va + OFF_PL_LV);
    if (ptype < 0 || ptype >= 16) ptype = 0;
    if (alttype < 0 || alttype >= 16) alttype = 0;

    uint32_t stuff_va = pl_va + OFF_PL_SAVE_STUFF_BASE + (uint32_t)alttype * SAVE_STUFF_STRIDE;
    uint16_t shards_mask = RD16(stuff_va + OFF_STUFF_SHARDS);
    uint16_t legend_mask = RD16(stuff_va + OFF_STUFF_LEGEND_ITEMS);
    int32_t  gold        = (int32_t)RD32(stuff_va + OFF_STUFF_GOLD);
    int16_t  keys        = (int16_t)RD16(stuff_va + OFF_STUFF_KEYS);
    int16_t  potions     = (int16_t)RD16(stuff_va + OFF_STUFF_POTIONS);

    const float *pc = kPortColor[port];
    float pad = single ? 8.0f : 5.5f;
    float inner_w = pw - pad * 2.0f;
    float y = py + pad;

    /* Outer card container */
    draw_round_rect(px, py, pw, ph, 7.0f, 0.06f, 0.07f, 0.11f, anim * 0.90f);
    draw_round_border(px, py, pw, ph, 7.0f, 1.3f, pc[0] * 0.75f + 0.20f, pc[1] * 0.75f + 0.20f, pc[2] * 0.75f + 0.20f, anim * 0.85f);

    /* --- Header --- */
    float hdr_h = single ? 30.0f : 27.0f;
    draw_round_rect(px + pad, y, inner_w, hdr_h, 4.5f, pc[0] * 0.22f, pc[1] * 0.22f, pc[2] * 0.22f, anim * 0.92f);
    char hdr[40];
    snprintf(hdr, sizeof(hdr), "P%d %s", port + 1, kClassNames[ptype]);
    draw_text(hdr, px + pad + 4.0f, y + 4.0f, single ? INVUI_FONT_MED : INVUI_FONT_SMALL, 0,
              0.98f, 0.96f, 0.90f, anim);
    char lv_buf[16];
    snprintf(lv_buf, sizeof(lv_buf), "LV%d", lv);
    draw_text(lv_buf, px + pw - pad - 4.0f, y + 4.5f, INVUI_FONT_TINY, 2,
              0.98f, 0.86f, 0.42f, anim);

    char stat_buf[48];
    snprintf(stat_buf, sizeof(stat_buf), "G:%d K:%d P:%d", gold, (int)keys, (int)potions);
    draw_text(stat_buf, px + pad + 4.0f, y + hdr_h - 9.5f, INVUI_FONT_TINY * 0.92f, 0,
              0.76f, 0.82f, 0.90f, anim * 0.95f);
    y += hdr_h + 6.0f;

    /* --- Section 1: Gargoyle Items (Fangs / Feather / Claw) --- */
    draw_text("GARGOYLE", px + pad + 1.0f, y, INVUI_FONT_TINY, 0, 0.78f, 0.74f, 0.62f, anim);
    y += 8.5f;
    float garg_row_h = single ? 18.0f : 16.5f;
    for (int i = 0; i < 3; i++) {
        int16_t val = (int16_t)RD16(stuff_va + OFF_STUFF_GARG_ITEMS + (uint32_t)i * 2u);
        if (val < 0) val = 0;
        float frac = (kGargItems[i].max_count > 0) ? ((float)val / (float)kGargItems[i].max_count) : 0.0f;
        if (frac > 1.0f) frac = 1.0f;

        draw_round_rect(px + pad, y, inner_w, garg_row_h - 2.0f, 3.5f, 0.11f, 0.12f, 0.17f, anim * 0.88f);
        float ic = garg_row_h - 4.5f;
        draw_icon_or_badge(kGargItems[i].tex_name, kGargItems[i].label,
                           px + pad + 2.5f, y + 1.2f, ic, kGargItems[i].color, anim, val > 0);

        float tx = px + pad + ic + 5.5f;
        float bar_w = inner_w - (ic + 9.0f);
        draw_text(kGargItems[i].label, tx, y + 2.2f, INVUI_FONT_TINY * 0.92f, 0, 0.90f, 0.90f, 0.94f, anim);
        char cnt_buf[16];
        snprintf(cnt_buf, sizeof(cnt_buf), "%d/%d", (int)val, kGargItems[i].max_count);
        draw_text(cnt_buf, px + pw - pad - 3.5f, y + 2.2f, INVUI_FONT_TINY * 0.92f, 2, 0.96f, 0.88f, 0.56f, anim);

        /* Thin progress bar */
        float by = y + garg_row_h - 6.0f;
        draw_round_rect(tx, by, bar_w, 2.8f, 1.2f, 0.18f, 0.20f, 0.26f, anim * 0.90f);
        if (frac > 0.005f) {
            draw_round_rect(tx, by, bar_w * frac, 2.8f, 1.2f,
                            kGargItems[i].color[0], kGargItems[i].color[1], kGargItems[i].color[2], anim);
        }
        y += garg_row_h;
    }
    y += 4.5f;

    /* --- Section 2: 8 Crystals (2 columns x 4 rows) --- */
    draw_text("CRYSTALS", px + pad + 1.0f, y, INVUI_FONT_TINY, 0, 0.78f, 0.74f, 0.62f, anim);
    y += 8.5f;
    float cry_gap = 3.5f;
    float cry_w = (inner_w - cry_gap) * 0.5f;
    float cry_h = single ? 16.0f : 14.5f;
    for (int i = 0; i < 8; i++) {
        int col = i / 4; /* 0..3 left column, 4..7 right column (matches game layout) */
        int row = i % 4;
        float cx = px + pad + (float)col * (cry_w + cry_gap);
        float cy = y + (float)row * (cry_h + 2.0f);
        int16_t val = (int16_t)RD16(stuff_va + OFF_STUFF_CRYSTALS + (uint32_t)i * 2u);
        if (val < 0) val = 0;

        draw_round_rect(cx, cy, cry_w, cry_h, 3.0f, 0.10f, 0.11f, 0.16f, anim * 0.88f);
        float ic = cry_h - 3.5f;
        draw_icon_or_badge(kCrystals[i].tex_name, kCrystals[i].short_name,
                           cx + 2.0f, cy + 1.7f, ic, kCrystals[i].color, anim, val > 0);
        char cbuf[16];
        snprintf(cbuf, sizeof(cbuf), "%d/%d", (int)val, kCrystals[i].max_count);
        draw_text(cbuf, cx + cry_w - 2.5f, cy + (cry_h - INVUI_FONT_TINY * 0.9f) * 0.5f,
                  INVUI_FONT_TINY * 0.88f, 2,
                  (val >= kCrystals[i].max_count) ? 0.44f : 0.90f,
                  (val >= kCrystals[i].max_count) ? 0.96f : 0.92f,
                  (val >= kCrystals[i].max_count) ? 0.56f : 0.96f, anim);
    }
    y += 4.0f * (cry_h + 2.0f) + 5.0f;

    /* --- Section 3: 8 Boss Shards (4x2 grid) --- */
    draw_text("BOSS SHARDS", px + pad + 1.0f, y, INVUI_FONT_TINY, 0, 0.78f, 0.74f, 0.62f, anim);
    y += 8.5f;
    float sh_gap = 3.0f;
    float sh_cell = (inner_w - sh_gap * 3.0f) / 4.0f;
    float sh_h = single ? 24.0f : 20.5f;
    const float shard_tint[3] = { 0.88f, 0.68f, 0.28f };
    for (int i = 0; i < 8; i++) {
        int col = i % 4;
        int row = i / 4;
        float sx = px + pad + (float)col * (sh_cell + sh_gap);
        float sy = y + (float)row * (sh_h + sh_gap);
        int owned = (shards_mask & (1u << kBossShards[i].bit_index)) != 0;

        draw_round_rect(sx, sy, sh_cell, sh_h, 3.0f,
                        owned ? 0.16f : 0.09f, owned ? 0.14f : 0.10f, owned ? 0.12f : 0.14f, anim * 0.90f);
        if (owned) {
            draw_round_border(sx, sy, sh_cell, sh_h, 3.0f, 0.8f, 0.92f, 0.76f, 0.34f, anim * 0.85f);
        }
        float ic = fminf(sh_cell, sh_h) - 4.0f;
        draw_icon_or_badge(kBossShards[i].tex_name, kBossShards[i].short_name,
                           sx + (sh_cell - ic) * 0.5f, sy + (sh_h - ic) * 0.5f, ic,
                           shard_tint, anim, owned);
    }
    y += 2.0f * (sh_h + sh_gap) + 5.0f;

    /* --- Section 4: 9 Legend Items (3x3 grid) --- */
    draw_text("LEGEND ITEMS", px + pad + 1.0f, y, INVUI_FONT_TINY, 0, 0.78f, 0.74f, 0.62f, anim);
    y += 8.5f;
    float lg_gap = 3.0f;
    float lg_cell = (inner_w - lg_gap * 2.0f) / 3.0f;
    float lg_h = single ? 24.0f : 21.0f;
    const float leg_tint[3] = { 0.42f, 0.84f, 0.96f };
    for (int i = 0; i < 9; i++) {
        int col = i % 3;
        int row = i / 3;
        float lx = px + pad + (float)col * (lg_cell + lg_gap);
        float ly = y + (float)row * (lg_h + lg_gap);
        int owned = (legend_mask & (1u << kLegendItems[i].bit_index)) != 0;

        draw_round_rect(lx, ly, lg_cell, lg_h, 3.0f,
                        owned ? 0.12f : 0.09f, owned ? 0.16f : 0.10f, owned ? 0.22f : 0.14f, anim * 0.90f);
        if (owned) {
            draw_round_border(lx, ly, lg_cell, lg_h, 3.0f, 0.8f, 0.48f, 0.86f, 0.98f, anim * 0.85f);
        }
        float ic = fminf(lg_cell, lg_h) - 4.0f;
        draw_icon_or_badge(kLegendItems[i].tex_name, kLegendItems[i].short_name,
                           lx + (lg_cell - ic) * 0.5f, ly + (lg_h - ic) * 0.5f, ic,
                           leg_tint, anim, owned);
    }

    /* --- Footer: Continue prompt when not closing --- */
    if (pstate != 2) {
        float fy = py + ph - pad - 11.5f;
        draw_round_rect(px + pad + 10.0f, fy, inner_w - 20.0f, 11.5f, 4.0f,
                        pc[0] * 0.24f, pc[1] * 0.24f, pc[2] * 0.24f, anim * 0.88f);
        draw_text("CONTINUE", px + pw * 0.5f, fy + 2.5f, INVUI_FONT_TINY, 1,
                  0.98f, 0.94f, 0.76f, anim);
    }
}

/* =========================================================================
 * Flush Batched Quads to D3D11 Back Buffer
 * ========================================================================= */
static void invui_flush(ID3D11DeviceContext *ctx, ID3D11RenderTargetView *bb_rtv,
                        uint32_t bb_w, uint32_t bb_h) {
    if (g_ui.vert_count == 0 || g_ui.batch_count == 0) return;

    D3D11_MAPPED_SUBRESOURCE mr;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_ui.vb, 0,
                                       D3D11_MAP_WRITE_DISCARD, 0, &mr))) {
        return;
    }
    memcpy(mr.pData, g_ui.verts, g_ui.vert_count * sizeof(InvuiVert));
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_ui.vb, 0);

    float cb_data[4] = {
        2.0f / (float)bb_w,
        -2.0f / (float)bb_h,
        -1.0f,
        1.0f
    };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_ui.cb, 0, NULL, cb_data, 0, 0);

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)bb_w, (float)bb_h, 0.0f, 1.0f };
    D3D11_RECT sc = { 0, 0, (LONG)bb_w, (LONG)bb_h };
    UINT stride = sizeof(InvuiVert), offset = 0;

    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bb_rtv, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, g_ui.dss, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, g_ui.blend, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_RSSetState(ctx, g_ui.rs);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);

    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, g_ui.il);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &g_ui.vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(ctx, g_ui.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &g_ui.cb);
    ID3D11DeviceContext_PSSetShader(ctx, g_ui.ps, NULL, 0);

    for (uint32_t i = 0; i < g_ui.batch_count; i++) {
        InvuiBatch *bt = &g_ui.batches[i];
        ID3D11SamplerState *smp = (bt->srv == g_ui.font_srv && !g_ui.font_is_hd)
                                  ? g_ui.smp_point : g_ui.smp_linear;
        ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &bt->srv);
        ID3D11DeviceContext_Draw(ctx, bt->count, bt->start);
    }

    ID3D11ShaderResourceView *null_srv = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &null_srv);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* =========================================================================
 * 3. HD Shop (Tower "Shop" and the shop after a level exit), one column per player.
 *
 * The game's shop (SHOP.OBJ) keeps running: do_shopping (7F610) is still called every frame for each player in
 * do_shop state 7, and every buy, sell and exit goes through its own code (gold, caps, sounds, PlayerProcessPowerups,
 * shop flags). lift.py SOURCE_PATCHES: do_shopping calls invui_shop_tick() first, which sets the game's cursor row
 * and injects one buy/sell button edge for that frame; write_shop_menu (7EEF0), draw_shop_screen (80500) and
 * show_gold (80A00) return early, so the game's scroll list, item icons and gold pile are not drawn. The game's
 * column frames, "Shop" banner (SHOP_TOP_<color>) and bottom stat bars stay.
 * Items the game itself cannot sell (counted items such as Hammer, Growth, chest-only powerups) are sold by the
 * host: the slot is cleared and the player gets the matching shop row's price x 3/4 (75 gold when there is none),
 * then the game's AudioPickup, PlayerProcessPowerups and shop recalculation run.
 * ========================================================================= */
#define VA_SHOP_TABLE      0xBADB50u   /* pointer to the SHOP.WAD 'ITEM' entries */
#define VA_SHOP_COUNT      0xBADAE0u   /* entries (34); row 0 = EXIT */
#define SHOP_ENTRY         0x50u       /* +0 icon name, +0x20 text, +0x44 type, +0x48 price, +0x4C amount */
#define VA_SHOP_MAP        0x127988u   /* [shop type] = {powerup type, flags}; 0 = not a powerup */
#define VA_SHOP_MODE       0x137408u   /* 0 = level end, 1 = Tower shop, 2 = Tower inventory */
#define VA_SHOP_LIMIT      0x1373F8u   /* [port]: last selectable row + 1 */
#define VA_SHOP_SCROLLING  0x137340u   /* [port]: write_shop_menu animating; non-zero blocks buy and sell */
#define VA_SHOP_SKIP       0xBACAE0u   /* [port * 0x40 + row]: 1 = row hidden (cannot buy, not owned) */
#define VA_SHOP_FLAGS      0xBACEE0u   /* [port * 0xC0 + row]: 2 = can buy, 4 = owned (sellable) */
#define VA_PAD_EDGES       0xBEADC8u   /* PLAYERCONTROL edges, stride 0x3C */
#define OFF_PL_SHOP_STATE  0x0BC8u     /* do_shop state; 7 = shopping */
#define OFF_PL_SHOP_CURSOR 0x0BCCu     /* shop row */
#define SHOP_EDGE_BUY      0x02000000u /* do_shopping tests 0x2040000 */
#define SHOP_EDGE_SELL     0x01000000u
#define SHOP_EDGE_MASK     (0x02040000u | 0x01000000u | 0x08080000u | 0x40000030u | 0x800000C0u | 0x30000000u)
#define FN_AUDIO_CLICK2    0x83980u    /* (port, dir) */
#define FN_AUDIO_BUZZER    0x84AB0u    /* () */
#define FN_AUDIO_PICKUP    0x84D20u    /* (port) */
#define FN_PROCESS_PU      0x634D0u    /* PlayerProcessPowerups(player) */
#define FN_SHOP_PARAMS     0x7EC60u    /* calculate_player_shopping_parameters(port) */
#define FN_SHOP_SKIPLIST   0x7F450u    /* make_skiplist(port) */
#define FN_SHOP_LASTIDX    0x7F530u    /* recalc_last_available_idx(port): [VA_SHOP_LIMIT] from gold and owned items */

#define SHOP_COLS     3
#define SHOP_ROWS     4
#define SHOP_PAGE     (SHOP_COLS * SHOP_ROWS)
#define SHOP_MAX      72
#define SHOP_HOST_FALLBACK_PRICE 75

/* The game's own player colors (shop_setup: SHOP_TOP_YEL / BLU / RED / GRE by port) */
static const float kShopColor[4][3] = {
    { 0.98f, 0.80f, 0.22f }, { 0.30f, 0.58f, 0.98f }, { 0.94f, 0.28f, 0.24f }, { 0.30f, 0.86f, 0.42f }
};

typedef struct {
    int  row;        /* shop row (>= 1), or -1 for a host-sold slot */
    int  slot;       /* powerup slot for host sales, else -1 */
    int  owned;      /* count shown on the badge */
    int  buy;        /* price, or -1 = cannot be bought here */
    int  sell;       /* sell price, or -1 */
    int  can_buy, can_sell;
    int  units;      /* sales needed to clear it: keys and potions sell one at a time */
    char name[40];
    char icon[40];
} ShopItem;

enum { SHOP_ACT_NONE, SHOP_ACT_BUY, SHOP_ACT_SELL, SHOP_ACT_SELLALL, SHOP_ACT_EXIT };

typedef struct {
    int      tab;            /* 0 = SHOP (buy items), 1 = OWNED (sell), 2 = STATS (buy stat upgrades); shown SHOP STATS OWNED */
    int      sel[3];         /* selected index per tab */
    int      act;            /* pending action, run by the next invui_shop_tick */
    int      dumped;         /* GT_SHOPLOG: table logged for this visit */
    int      confirm;        /* "Sell all?" is up: A / Y = yes, B = no, nothing else acts */
    int      act_row, act_slot;
    int      sellall;        /* Sell All in progress: one sale per frame */
    int      sellall_left;   /* safety bound */
    int      sellall_last, sellall_stuck;   /* stop when a sale does not lower the total */
    int      click, buzz;    /* sounds to play from the game thread */
    uint16_t prev_buttons;
    uint8_t  prev_analog[8];
    int      prev_stick;     /* 0 none, 1 up, 2 down, 3 left, 4 right */
    uint64_t repeat_at;
    int      repeat_dir;
    int      was_active;
    float    flash;          /* action highlight (seconds left) */
} ShopUi;

static ShopUi g_shop[4];

static int shop_log(void) {   /* GT_SHOPLOG=1: log every HD shop action */
    static int on = -1;
    if (on < 0) { const char *e = getenv("GT_SHOPLOG"); on = e && *e == '1'; }
    return on;
}

static uint32_t shop_entry(int row) { return RD32(VA_SHOP_TABLE) + (uint32_t)row * SHOP_ENTRY; }
static int shop_count(void) {
    int n = (int)RD32(VA_SHOP_COUNT);
    if (!RD32(VA_SHOP_TABLE) || n < 1) return 0;
    return n > 64 ? 64 : n;
}
/* End of ShopLoadData (7EDC8, lift.py): the speed powerup on the shelf. The game can sell it (shop type 28 in its map, 40 s
 * in do_shopping), only SHOP.WAD has no row for it. The rows stand in the order of their prices: the game counts on that.
 * The shop's own code gives 9/10000 there, which only sets a mark: the speed itself comes from type 7, the boost found in
 * levels (+4, 40 s, as in the shop). So the shop sells type 7 (this map and lift.py 0x7FBA9 / 0x7FBB3): one slot, real speed. */
uint32_t gt_shop_rows(uint32_t table) {
    WR32(VA_SHOP_MAP + 28u * 8u, 7u); WR32(VA_SHOP_MAP + 28u * 8u + 4u, 0u);
    static uint32_t mine;
    int n = (int)RD32(VA_SHOP_COUNT), at = 1;
    if (!table || n < 2 || n > 47) return table;
    for (int r = 1; r < n; r++) if (RD32(table + (uint32_t)r * SHOP_ENTRY + 0x44u) == 28u) return table;
    if (!mine) mine = mem_alloc(48u * SHOP_ENTRY, 16);
    if (!mine) return table;
    while (at < n && (int)RD32(table + (uint32_t)at * SHOP_ENTRY + 0x48u) <= 400) at++;
    uint32_t e = mine + (uint32_t)at * SHOP_ENTRY;
    { gt_mark(mine, (size_t)(n + 2) * SHOP_ENTRY); memcpy(g_mem + mine, g_mem + table, (size_t)at * SHOP_ENTRY); }
    memcpy(g_mem + e + SHOP_ENTRY, g_mem + table + (uint32_t)at * SHOP_ENTRY, (size_t)(n - at) * SHOP_ENTRY);
    memset(g_mem + e, 0, SHOP_ENTRY);
    memcpy(g_mem + e, "SHP_EXTRA_SPEED", 16);
    memcpy(g_mem + e + 0x20u, "Speed", 6);
    WR32(e + 0x44u, 28u); WR32(e + 0x48u, 400u); WR32(e + 0x4Cu, 1u);
    WR32(VA_SHOP_COUNT, (uint32_t)n + 1);
    return mine;
}
/* PlayerProcessPowerups (634D0, lift.py): a 9/10000 speed slot (sold by the shop on 2026-12-26) becomes the real boost, or
 * its time goes to the one the player already has. */
void gt_speed_merge(uint32_t pl) {
    uint32_t own = 0, old = 0;
    for (uint32_t s = 0; s < 32; s++) {
        uint32_t p = pl + OFF_PL_POWERUPS + s * 0x10u, t = RD32(p + 4u);
        if (RDF32(p) == 0.0f) continue;
        if (t == 7u && RD32(p + 0xCu) == 0u) own = p;
        if (t == 9u && RD32(p + 0xCu) == 0x10000u) old = p;
    }
    if (!old) return;
    if (!own) { WR32(old + 4u, 7u); WR32(old + 0xCu, 0u); }
    else {
        if (RDF32(own) > 0.0f && RDF32(old) > 0.0f) WRF32(own, RDF32(own) + RDF32(old));
        WR32(old, 0); WR32(old + 4u, 0); WR32(old + 8u, 0); WR32(old + 0xCu, 0);
    }
    LOG("[shop] old speed slot %s\n", own ? "added to the speed boost" : "made a speed boost");
}
static uint32_t shop_flags(int port, int row) { return RD32(VA_SHOP_FLAGS + ((uint32_t)port * 0xC0u + (uint32_t)row) * 4u); }
static int shop_row_ok(int port, int row) {   /* the game's cursor may only be set to these rows (else its skip loop spins) */
    return row >= 0 && row < (int)RD32(VA_SHOP_LIMIT + (uint32_t)port * 4u) && row < shop_count() &&
           RD32(VA_SHOP_SKIP + ((uint32_t)port * 0x40u + (uint32_t)row) * 4u) == 0;
}

/* This player is on the shop screen proper (do_shop state 7), not the gold piles / level-up / inventory pages. */
static int shop_active(int port) {
    if (!invui_enabled() || port < 0 || port > 3) return 0;
    if (RD32(VA_GAME_MODE) != 0x4012u || RD32(VA_SHOP_MODE) == 2u || shop_count() == 0) return 0;
    uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    /* the status word is 1 in the Tower but 5 after a level exit (GitHub issue #6): any non-zero is a player */
    return RD32(pl + OFF_PL_JOINED) != 0u && RD32(pl + OFF_PL_SHOP_STATE) == 7u;
}

static void shop_row_text(int row, char *out, size_t cap) {
    char raw[33];
    read_guest_cstr(shop_entry(row) + 0x20u, raw, sizeof raw);   /* '\n' became ' ' */
    size_t j = 0;
    for (size_t i = 0; raw[i] && j + 1 < cap; i++) {
        if (raw[i] == ' ' && (j == 0 || out[j - 1] == ' ' || out[j - 1] == '-' || raw[i + 1] == '-')) continue;
        out[j++] = raw[i];   /* "Hand\n-of-\nDeath" -> "Hand-of-Death" */
    }
    while (j && out[j - 1] == ' ') j--;
    out[j] = 0;
}

/* The powerup {type, flags} a shop row adds; 0 = not a powerup. Growth (type 19) adds 9/0x100 but the game's map
 * has no entry for it (so the game never sells it). */
static void shop_row_powerup(int row, uint32_t *pt, uint32_t *pf) {
    uint32_t type = RD32(shop_entry(row) + 0x44u);
    *pt = type < 64 ? RD32(VA_SHOP_MAP + type * 8u) : 0;
    *pf = type < 64 ? RD32(VA_SHOP_MAP + type * 8u + 4u) : 0;
    if (type == 19u && *pt == 0) { *pt = 9; *pf = 0x100; }
}

static int pu_slot(uint32_t pl, uint32_t pt, uint32_t pf) {
    if (!pt) return -1;
    for (int s = 0; s < INVUI_SLOTS; s++) {
        uint32_t p = pl + OFF_PL_POWERUPS + (uint32_t)s * 0x10u;
        if (RDF32(p) != 0.0f && RD32(p + 4u) == pt && RD32(p + 0xCu) == pf) return s;
    }
    return -1;
}

static int pu_count(uint32_t pl, int s) {   /* counted items keep time < 0 and their uses at +8 */
    uint32_t p = pl + OFF_PL_POWERUPS + (uint32_t)s * 0x10u;
    float t = RDF32(p), uses = RDF32(p + 8u);
    if (t < 0.0f && uses >= 1.0f && uses < 1000.0f) return (int)uses;
    return 1;
}

static int shop_row_owned(int port, int row) {
    uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t type = RD32(shop_entry(row) + 0x44u);
    if (type == 1u) return (int)RD32(pl + OFF_PL_KEYS);
    if (type == 3u) return (int)RD32(pl + OFF_PL_NUMPOTIONS);
    uint32_t pt, pf;
    shop_row_powerup(row, &pt, &pf);
    int s = pu_slot(pl, pt, pf);
    return s < 0 ? 0 : pu_count(pl, s);
}

/* Host sale price for a slot the game cannot sell: the shop row that adds the same powerup, else one of the same
 * powerup type sharing a flag bit, at the game's sell rate (price x 3/4). */
static int host_price(uint32_t type, uint32_t flags, int *row_out) {
    int n = shop_count(), best = -1;
    for (int r = 1; r < n; r++) {
        uint32_t pt, pf;
        shop_row_powerup(r, &pt, &pf);
        if (pt == type && pf == flags) { best = r; break; }
        if (best < 0 && pt == type && (pf & flags)) best = r;
    }
    if (row_out) *row_out = best;
    if (best < 0) return SHOP_HOST_FALLBACK_PRICE;
    return (int)RD32(shop_entry(best) + 0x48u) * 3 / 4;
}

static int shop_build(int port, int tab, ShopItem *it) {
    uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    int n = shop_count(), k = 0;
    int covered[32] = {0};
    for (int r = 1; r < n && k < SHOP_MAX; r++) {
        uint32_t fl = shop_flags(port, r), e = shop_entry(r);
        int listed_sell = (fl & 4u) && shop_row_ok(port, r);
        if (listed_sell) {
            uint32_t pt, pf;
            shop_row_powerup(r, &pt, &pf);
            int s = pu_slot(pl, pt, pf);
            if (s >= 0) covered[s] = 1;
        }
        if (tab == 1 && !listed_sell) continue;
        {   /* "Add 10 to Strength / Speed / Armor / Magic" (shop types 5..8) have their own tab */
            uint32_t ty = RD32(e + 0x44u);
            int stat = ty >= 5u && ty <= 8u;
            if ((tab == 0 && stat) || (tab == 2 && !stat)) continue;
        }
        ShopItem *x = &it[k++];
        memset(x, 0, sizeof *x);
        x->row = r; x->slot = -1;
        x->owned = shop_row_owned(port, r);
        x->buy = (int)RD32(e + 0x48u);
        x->sell = listed_sell ? x->buy * 3 / 4 : -1;
        x->can_buy = tab != 1 && (fl & 2u) && shop_row_ok(port, r);
        x->can_sell = tab == 1;
        x->units = 1;
        { uint32_t ty = RD32(e + 0x44u); if ((ty == 1u || ty == 3u) && x->owned > 1) x->units = x->owned; }
        shop_row_text(r, x->name, sizeof x->name);
        read_guest_cstr(e, x->icon, sizeof x->icon);
    }
    if (tab == 1) {   /* items the game cannot sell: counted (Hammer, Super Shot), Growth, chest-only powerups */
        for (int s = 0; s < INVUI_SLOTS && k < SHOP_MAX; s++) {
            uint32_t p = pl + OFF_PL_POWERUPS + (uint32_t)s * 0x10u;
            if (covered[s] || RDF32(p) == 0.0f) continue;
            uint32_t type = RD32(p + 4u), flags = RD32(p + 0xCu);
            if (type == 0u) continue;
            int row = -1;
            ShopItem *x = &it[k++];
            memset(x, 0, sizeof *x);
            x->row = -1; x->slot = s;
            x->owned = pu_count(pl, s);
            x->buy = -1;
            x->sell = host_price(type, flags, &row);
            x->can_sell = 1;
            x->units = 1;
            if (row > 0) {
                shop_row_text(row, x->name, sizeof x->name);
                read_guest_cstr(shop_entry(row), x->icon, sizeof x->icon);
            } else {
                lookup_powerup_name((int)type, (int)flags, x->name, sizeof x->name);
                const char *shp = powerup_shp((int)type, flags);
                snprintf(x->icon, sizeof x->icon, "SHP_%s", shp ? shp : "SCROLL");
            }
        }
    }
    return k;
}

/* ---- input (hle.c fill_state, XInputGetState): the player's pad drives this UI, the game sees none of it ---- */
static void shop_move(ShopUi *u, int n, int dir) {
    int *sel = &u->sel[u->tab];
    int s = *sel, ns = s;
    if (n <= 0) { *sel = 0; return; }
    switch (dir) {
    case 1: ns = s - SHOP_COLS; if (ns < 0) ns = s; break;                       /* up */
    case 2: ns = s + SHOP_COLS; if (ns >= n) ns = (s / SHOP_COLS + 1) * SHOP_COLS < n ? n - 1 : s; break;
    case 3: ns = s > 0 ? s - 1 : s; break;                                       /* left (wraps to the row above) */
    case 4: ns = s + 1 < n ? s + 1 : s; break;
    }
    if (ns != s) { *sel = ns; u->click = dir == 1 || dir == 3 ? 2 : 1; }
}

int invui_shop_input(int port, uint16_t buttons, const uint8_t *analog, int16_t lx, int16_t ly) {
    if (port < 0 || port > 3) return 0;
    ShopUi *u = &g_shop[port];
    if (!shop_active(port)) {
        if (u->was_active) { u->act = SHOP_ACT_NONE; u->sellall = 0; }
        u->was_active = 0;
        return 0;
    }
    if (!u->was_active) {   /* entering the shop: start on ALL, first item; ignore buttons still held */
        memset(u, 0, sizeof *u);
        u->was_active = 1;
        u->prev_buttons = buttons;
        memcpy(u->prev_analog, analog, 8);
        return 1;
    }
    int pressed[8];
    for (int i = 0; i < 8; i++) pressed[i] = analog[i] > 30 && u->prev_analog[i] <= 30;
    memcpy(u->prev_analog, analog, 8);
    uint16_t edge = (uint16_t)(buttons & ~u->prev_buttons);
    u->prev_buttons = buttons;
    if (u->sellall) return 1;   /* Sell All runs to the end */
    if (u->confirm) {           /* the question owns the pad: B here does not leave the shop */
        if (pressed[0] || pressed[3]) {
            u->confirm = 0;
            u->sellall = 1; u->sellall_left = 400; u->sellall_last = -1; u->sellall_stuck = 0;
            if (shop_log()) LOG("[shop] P%d sell all: confirmed\n", port + 1);
        } else if (pressed[1]) {
            u->confirm = 0; u->click = 2;
            if (shop_log()) LOG("[shop] P%d sell all: cancelled\n", port + 1);
        }
        return 1;
    }

    ShopItem items[SHOP_MAX];
    /* tabs: LB/RB (Xbox Black/White) or LT/RT */
    if (pressed[4] || pressed[5] || pressed[6] || pressed[7]) {
        static const int next[3] = { 2, 0, 1 }, prev[3] = { 1, 2, 0 };   /* shown order: SHOP, STATS, OWNED */
        static const char *const tn[3] = { "SHOP", "OWNED", "STATS" };
        u->tab = (pressed[4] || pressed[7]) ? next[u->tab] : prev[u->tab];   /* Black / RT = the right-hand pill */
        if (shop_log()) LOG("[shop] P%d tab %s\n", port + 1, tn[u->tab]);
        int n = shop_build(port, u->tab, items);
        if (u->sel[u->tab] >= n) u->sel[u->tab] = n > 0 ? n - 1 : 0;
        u->click = 1;
        return 1;
    }
    int n = shop_build(port, u->tab, items);
    if (u->sel[u->tab] >= n) u->sel[u->tab] = n > 0 ? n - 1 : 0;

    /* d-pad and left stick, with auto-repeat */
    int dir = (buttons & 1) ? 1 : (buttons & 2) ? 2 : (buttons & 4) ? 3 : (buttons & 8) ? 4 : 0;
    if (!dir) {
        if (ly > 16000) dir = 1; else if (ly < -16000) dir = 2;
        else if (lx < -16000) dir = 3; else if (lx > 16000) dir = 4;
    }
    uint64_t now = sched_now_100ns();
    if (dir && dir != u->repeat_dir) { shop_move(u, n, dir); u->repeat_at = now + 3500000; }
    else if (dir && now >= u->repeat_at) { shop_move(u, n, dir); u->repeat_at = now + 1200000; }
    u->repeat_dir = dir;
    (void)edge; (void)lx;

    ShopItem *x = n > 0 ? &items[u->sel[u->tab]] : NULL;
    if (pressed[1]) { u->act = SHOP_ACT_EXIT; u->act_row = 0; u->act_slot = -1; return 1; }                                  /* B */
    if (u->tab != 1 && pressed[0]) {                                                       /* A: buy */
        if (x && x->can_buy) { u->act = SHOP_ACT_BUY; u->act_row = x->row; }
        else u->buzz = 1;
    } else if (u->tab == 1 && pressed[2]) {                                                /* X: sell */
        if (x && x->can_sell) { u->act = SHOP_ACT_SELL; u->act_row = x->row; u->act_slot = x->slot; }
        else u->buzz = 1;
    } else if (u->tab == 1 && pressed[3]) {                                                /* Y: sell all */
        if (n > 0) { u->confirm = 1; u->click = 1; }       /* asks first (owner) */
        else u->buzz = 1;
    }
    return 1;
}

/* ---- game thread: do_shopping (7F610) entry, lift.py SOURCE_PATCHES ---- */
static void shop_call(X86Context *c, uint32_t esp, uint32_t fn, int nargs, uint32_t a0, uint32_t a1) {
    X86Context sub = *c;
    uint32_t args[2] = { a0, a1 };
    sub.esp = esp - 0x200u;
    guest_call(&sub, fn, nargs, args);
}

static void host_sell(X86Context *c, uint32_t esp, int port, int slot) {
    uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t p = pl + OFF_PL_POWERUPS + (uint32_t)slot * 0x10u;
    if (slot < 0 || slot >= INVUI_SLOTS || RDF32(p) == 0.0f) return;
    int price = host_price(RD32(p + 4u), RD32(p + 0xCu), NULL);
    LOG("[shop] P%d host sale: slot %d type %u flags %08X for %d\n", port + 1, slot, RD32(p + 4u), RD32(p + 0xCu), price);
    WR32(p, 0); WR32(p + 4u, 0); WR32(p + 8u, 0); WR32(p + 0xCu, 0);   /* as the game's sell: the whole slot */
    WR32(pl + OFF_PL_GOLD, RD32(pl + OFF_PL_GOLD) + (uint32_t)price);
    shop_call(c, esp, FN_AUDIO_PICKUP, 1, (uint32_t)port, 0);
    shop_call(c, esp, FN_PROCESS_PU, 1, pl, 0);
    shop_call(c, esp, FN_SHOP_PARAMS, 1, (uint32_t)port, 0);
    shop_call(c, esp, FN_SHOP_SKIPLIST, 1, (uint32_t)port, 0);
}

/* Set the game's cursor and press one button for this frame; do_shopping does the rest. */
static void shop_inject(int port, int row, uint32_t edge) {
    uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t e = VA_PAD_EDGES + (uint32_t)port * 0x3Cu;
    WR32(pl + OFF_PL_SHOP_CURSOR, (uint32_t)row);
    WR32(e, RD32(e) | edge);
}

void invui_shop_tick(X86Context *c, uint32_t port_u, uint32_t esp) {
    int port = (int)port_u;
    if (port < 0 || port > 3 || !shop_active(port)) return;
    ShopUi *u = &g_shop[port];
    uint32_t e = VA_PAD_EDGES + (uint32_t)port * 0x3Cu;
    WR32(e, RD32(e) & ~SHOP_EDGE_MASK);                 /* the game's own cursor moves, buys and sells are off */
    WR32(VA_SHOP_SCROLLING + (uint32_t)port * 4u, 0);   /* write_shop_menu does not run: never "scrolling" */
    shop_call(c, esp, FN_SHOP_LASTIDX, 1, (uint32_t)port, 0);   /* the game only refreshes it on cursor wrap: a sale
                                                              * that makes an item affordable must unlock it */

    if (shop_log() && !u->dumped) {   /* the whole table once per visit */
        u->dumped = 1;
        int n = shop_count();
        LOG("[shop] P%d table: %d rows, limit %u, mode %u, gold %d\n", port + 1, n, RD32(VA_SHOP_LIMIT + (uint32_t)port * 4u),
            RD32(VA_SHOP_MODE), (int)RD32(VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE + OFF_PL_GOLD));
        for (int r = 0; r < n; r++) {
            char ic[32], tx[40]; uint32_t en = shop_entry(r), pt, pf;
            read_guest_cstr(en, ic, sizeof ic); shop_row_text(r, tx, sizeof tx); shop_row_powerup(r, &pt, &pf);
            LOG("[shop]  row %2d type %2u price %5d amount %08X flags %X skip %u pu %u/%X icon %s [%s]\n", r, RD32(en + 0x44u),
                (int)RD32(en + 0x48u), RD32(en + 0x4Cu), shop_flags(port, r),
                RD32(VA_SHOP_SKIP + ((uint32_t)port * 0x40u + (uint32_t)r) * 4u), pt, pf, ic, tx);
        }
    }
    if (u->click) { shop_call(c, esp, FN_AUDIO_CLICK2, 2, (uint32_t)port, (uint32_t)(u->click - 1)); u->click = 0; }
    if (u->buzz) { shop_call(c, esp, FN_AUDIO_BUZZER, 0, 0, 0); u->buzz = 0; }

    if (u->sellall) {
        ShopItem items[SHOP_MAX];
        int n = shop_build(port, 1, items);
        int total = 0;
        for (int i = 0; i < n; i++) total += items[i].sell * items[i].units + 1;
        if (total == u->sellall_last) u->sellall_stuck++; else u->sellall_stuck = 0;
        u->sellall_last = total;
        if (n == 0 || u->sellall_left-- <= 0 || u->sellall_stuck >= 3) {
            if (n > 0) LOG("[shop] P%d sell all stopped with %d items left\n", port + 1, n);
            u->sellall = 0; u->sel[1] = 0;
            return;
        }
        if (shop_log()) LOG("[shop] P%d sell all: %s (row %d slot %d), gold %d\n", port + 1, items[0].name, items[0].row,
                            items[0].slot, (int)RD32(VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE + OFF_PL_GOLD));
        if (items[0].row > 0) shop_inject(port, items[0].row, SHOP_EDGE_SELL);
        else host_sell(c, esp, port, items[0].slot);
        u->flash = 0.25f;
        return;
    }
    /* GT_SHOPLOG=1: the player words a buy changed, logged a few frames after it (proof that a STATS buy raises
     * the stat; gold is pinned by GT_GOLD, so the stat word is the evidence) */
    static uint8_t snap[4][PLAYER_STRIDE];
    static int snap_wait[4];
    if (snap_wait[port] && --snap_wait[port] == 0) {
        const uint8_t *now = g_mem + VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        int nchg = 0;
        for (uint32_t o = 0; o + 4 <= PLAYER_STRIDE && nchg < 24; o += 4)
            if (memcmp(now + o, snap[port] + o, 4)) {
                uint32_t a, b; float fa, fb;
                memcpy(&a, snap[port] + o, 4); memcpy(&b, now + o, 4); memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                LOG("[shop] P%d after buy +%04X: %08X -> %08X (%d -> %d, %g -> %g)\n", port + 1, o, a, b, (int)a, (int)b, fa, fb);
                nchg++;
            }
    }
    int act = u->act;
    u->act = SHOP_ACT_NONE;
    if (act == SHOP_ACT_BUY && shop_log()) {
        memcpy(snap[port], g_mem + VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE, PLAYER_STRIDE);
        snap_wait[port] = 10;
    }
    if (act != SHOP_ACT_NONE && shop_log()) {
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        static const char *const names[] = { "none", "buy", "sell", "sell all", "exit" };
        LOG("[shop] P%d %s row %d slot %d: gold %d keys %d potions %d\n", port + 1, names[act], u->act_row, u->act_slot,
            (int)RD32(pl + OFF_PL_GOLD), (int)RD32(pl + OFF_PL_KEYS), (int)RD32(pl + OFF_PL_NUMPOTIONS));
    }
    switch (act) {
    case SHOP_ACT_BUY:
        if (shop_row_ok(port, u->act_row)) { shop_inject(port, u->act_row, SHOP_EDGE_BUY); u->flash = 0.25f; }
        else LOG("[shop] P%d buy: row %d not selectable\n", port + 1, u->act_row);
        break;
    case SHOP_ACT_SELL:
        if (u->act_row > 0) {
            if (shop_row_ok(port, u->act_row)) { shop_inject(port, u->act_row, SHOP_EDGE_SELL); u->flash = 0.25f; }
            else LOG("[shop] P%d sell: row %d not selectable\n", port + 1, u->act_row);
        } else {
            host_sell(c, esp, port, u->act_slot);
            u->flash = 0.25f;
        }
        break;
    case SHOP_ACT_EXIT:
        shop_inject(port, 0, SHOP_EDGE_BUY);   /* "buying" row 0 (EXIT) is the game's exit */
        break;
    }
}

/* ---- drawing ---- */
/* Text on one line inside max_w: shrink down to 70 %, then cut with "..". */
static void draw_text_fit(const char *s, float x, float y, float size, float max_w, int align,
                          float r, float g, float b, float a) {
    float w = measure_text_w(s, size);
    if (w <= max_w) { draw_text(s, x, y, size, align, r, g, b, a); return; }
    float fit = size * max_w / w;
    if (fit >= size * 0.70f) { draw_text(s, x, y + (size - fit) * 0.5f, fit, align, r, g, b, a); return; }
    float sz = size * 0.70f;
    char buf[64];
    int maxc = (int)(max_w / (sz * 0.78f)) - 2;
    if (maxc < 1) maxc = 1;
    if (maxc > 60) maxc = 60;
    snprintf(buf, sizeof buf, "%.*s..", maxc, s);
    draw_text(buf, x, y + (size - sz) * 0.5f, sz, align, r, g, b, a);
}

/* Button prompts in the player's own controller style (hle.c input_glyph: pad type, GT_PADMAP, keyboard).
 * size = the text size next to it; a glyph is size * 1.24 tall. */
static float glyph_w(int kind, const char *text, float size) {
    float h = size * 1.24f;
    if (kind == GLYPH_NONE) return 0.0f;
    if (kind == GLYPH_PILL || kind == GLYPH_KEY) return fmaxf(measure_text_w(text, size * 0.72f) + size * 0.62f, h);
    return h;
}

static void draw_glyph(int kind, const char *text, float x, float cy, float size, float a) {
    float h = size * 1.24f, rad = h * 0.5f, cx = x + rad, ts = size * 0.775f;
    static const float xb[4][3] = { {0.30f, 0.78f, 0.30f}, {0.88f, 0.24f, 0.20f}, {0.26f, 0.50f, 0.95f},
                                    {0.95f, 0.80f, 0.20f} };
    static const float psc[4][3] = { {0.50f, 0.68f, 1.00f}, {1.00f, 0.40f, 0.42f}, {0.98f, 0.56f, 0.86f},
                                     {0.30f, 0.86f, 0.70f} };
    switch (kind) {
    case GLYPH_XBOX_A: case GLYPH_XBOX_B: case GLYPH_XBOX_X: case GLYPH_XBOX_Y: {
        const float *k = xb[kind - GLYPH_XBOX_A];
        char l[2] = { "ABXY"[kind - GLYPH_XBOX_A], 0 };
        draw_disc(cx, cy, rad, 0.0f, k[0] * 0.55f, k[1] * 0.55f, k[2] * 0.55f, a);
        draw_disc(cx, cy, rad, 0.9f, k[0], k[1], k[2], a);
        draw_text_raw(l, cx - ts * 0.39f, cy - ts * 0.5f, ts, 0, 0.98f, 0.98f, 0.96f, a);
        break;
    }
    case GLYPH_PS_CROSS: case GLYPH_PS_CIRCLE: case GLYPH_PS_SQUARE: case GLYPH_PS_TRIANGLE: {
        const float *k = psc[kind - GLYPH_PS_CROSS];
        draw_disc(cx, cy, rad, 0.0f, 0.10f, 0.10f, 0.12f, a);
        draw_disc(cx, cy, rad, 0.7f, 0.62f, 0.64f, 0.68f, a);
        float sz = h * 0.80f;
        draw_tex(g_ps_srv[kind - GLYPH_PS_CROSS], cx - sz * 0.5f, cy - sz * 0.5f, sz, sz, k[0], k[1], k[2], a);
        break;
    }
    case GLYPH_LETTER:   /* Nintendo: plain grey buttons */
        draw_disc(cx, cy, rad, 0.0f, 0.20f, 0.20f, 0.22f, a);
        draw_disc(cx, cy, rad, 0.8f, 0.80f, 0.80f, 0.82f, a);
        draw_text_raw(text, cx - ts * 0.39f, cy - ts * 0.5f, ts, 0, 0.98f, 0.98f, 0.96f, a);
        break;
    case GLYPH_PILL: case GLYPH_KEY: {
        float w = glyph_w(kind, text, size), t = size * 0.72f;
        int key = kind == GLYPH_KEY;
        if (key) {   /* keycap */
            draw_round_rect(x, cy - rad, w, h, h * 0.22f, 0.86f, 0.86f, 0.83f, a);
            draw_round_rect(x, cy + rad - h * 0.16f, w, h * 0.16f, h * 0.08f, 0.58f, 0.58f, 0.56f, a);
        } else {
            draw_round_rect(x, cy - rad, w, h, rad, 0.16f, 0.17f, 0.20f, 0.95f * a);
            draw_round_border(x, cy - rad, w, h, rad, 0.7f, 0.70f, 0.72f, 0.76f, 0.85f * a);
        }
        draw_text_raw(text, x + w * 0.5f, cy - t * (key ? 0.58f : 0.5f), t, 1,
                      key ? 0.10f : 0.95f, key ? 0.10f : 0.95f, key ? 0.12f : 0.92f, a);
        break;
    }
    default:
        break;
    }
}

/* One prompt "(button) label" from x for guest button `guest`; returns the x after it. */
static float draw_prompt(int port, int guest, const char *label, float x, float y, float size, int enabled, float a) {
    char t[8];
    int kind = input_glyph(port, guest, t);
    float k = enabled ? 1.0f : 0.38f;
    float gw = glyph_w(kind, t, size);
    draw_glyph(kind, t, x, y + size * 0.5f, size, a * k);
    float tx = x + gw + (gw > 0 ? 2.0f : 0.0f);
    draw_text(label, tx, y, size, 0, 0.92f * k + 0.05f, 0.90f * k + 0.05f, 0.86f * k + 0.05f, a);
    return tx + measure_text_w(label, size) + 5.0f;
}

static float prompts_width(int port, const int *guest, const char **labels, int n, float size) {
    float w = 0;
    for (int i = 0; i < n; i++) {
        char t[8];
        float gw = glyph_w(input_glyph(port, guest[i], t), t, size);
        w += gw + (gw > 0 ? 2.0f : 0.0f) + measure_text_w(labels[i], size) + 5.0f;
    }
    return w - 5.0f;
}

/* The tab-switch buttons for the pills either side of the tabs: the shoulders (Black/White), or for the keyboard
 * the LT/RT keys (Q/E), which also switch and sit left/right. */
static int tab_glyph(int port, int right, char t[8]) {
    int kind = input_glyph(port, right ? 4 : 5, t);
    if (kind == GLYPH_KEY || kind == GLYPH_NONE) kind = input_glyph(port, right ? 7 : 6, t);
    return kind;
}

/* 4:3 game coordinates of each player's shop column (the game's frame): x 32 + 145 * port, y 16..380. */
static void draw_shop_column(int port, float dt) {
    ShopUi *u = &g_shop[port];
    if (!u->was_active) return;
    uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    const float *pc = kShopColor[port];
    ShopItem items[SHOP_MAX];
    int n = shop_build(port, u->tab, items);
    int sel = u->sel[u->tab];
    if (sel >= n) sel = n > 0 ? n - 1 : 0;
    if (u->flash > 0.0f) u->flash -= dt;

    const float col_x = 32.0f + 145.0f * (float)port, col_w = 145.0f;
    const float px = col_x + 9.0f, pw = col_w - 18.0f;    /* inside the frame's side ornaments */
    const float py = 50.0f, ph = 268.0f;                  /* below the "Shop" banner, above the bottom ornament */
    float a = 1.0f;

    /* panel */
    /* The game's own shop parchment (SELECT: SHOP_SCROLL_1 = upper half, SHOP_SCROLL_2 = lower half), read from the
     * player's game files like the icons: the panel is that scroll, the lettering is ink. Without it: dark stone. */
    ID3D11ShaderResourceView *sc1 = g_tfont ? get_icon_srv("SHOP_SCROLL_1") : NULL, *sc2 = sc1 ? get_icon_srv("SHOP_SCROLL_2") : NULL;
    int parch = sc1 && sc2;
    if (parch) {
        /* 128 x 256 over 128 x 64 texels: one scroll of 128 x 320. Its paper is the middle 76% of the width and
         * runs from 15% to 91% of the height (then the rolled end): placed so the paper covers the panel. */
        const float sw0 = 166.0f, sh0 = 368.0f, sx0 = col_x + (col_w - sw0) * 0.5f, sy0 = -13.0f;
        draw_tex(sc1, sx0, sy0, sw0, sh0 * 0.8f, 1.f, 1.f, 1.f, 1.f);
        draw_tex(sc2, sx0, sy0 + sh0 * 0.8f, sw0, sh0 * 0.2f, 1.f, 1.f, 1.f, 1.f);
        g_text_shadow = 0.0f;                              /* ink has no drop shadow */
    } else {
    draw_round_rect(px, py, pw, ph, 4.0f, 0.085f + pc[0] * 0.03f, 0.060f + pc[1] * 0.03f, 0.085f + pc[2] * 0.03f, 0.95f);
    draw_round_border(px, py, pw, ph, 4.0f, 1.6f, 0.74f, 0.77f, 0.82f, 0.95f);                     /* iron band */
    draw_round_border(px + 1.6f, py + 1.6f, pw - 3.2f, ph - 3.2f, 3.0f, 0.6f, 0.10f, 0.09f, 0.11f, 0.9f);
    draw_round_border(px + 3.0f, py + 3.0f, pw - 6.0f, ph - 6.0f, 2.5f, 0.6f, pc[0] * 0.8f, pc[1] * 0.8f, pc[2] * 0.8f, 0.55f);
    }
    /* ink on parchment / light on stone */
    const float ink[3] = { parch ? 0.34f : 0.98f, parch ? 0.04f : 0.86f, parch ? 0.02f : 0.46f };       /* headings: red ink */
    const float ink2[3] = { parch ? 0.16f : 0.90f, parch ? 0.08f : 0.92f, parch ? 0.03f : 0.88f };      /* body */
    const float inkd[3] = { parch ? 0.46f : 0.55f, parch ? 0.34f : 0.55f, parch ? 0.20f : 0.58f };      /* not available */
    const float cellf[4] = { parch ? 0.15f : 0.045f, parch ? 0.08f : 0.035f, parch ? 0.03f : 0.05f, parch ? 0.62f : 0.95f };
    const float cellb[3] = { parch ? 0.20f : 0.56f, parch ? 0.09f : 0.58f, parch ? 0.03f : 0.63f };

    /* tabs */
    const char *tabs[3] = { "SHOP", "STATS", "OWNED" };
    static const int kTabId[3] = { 0, 2, 1 };
    /* LB [SHOP] [STATS] [OWNED] RB: shoulder prompts (LT/RT also switch) */
    float ty = py + 8.0f, th = 17.0f, tgap = 3.0f;
    const float gs = 11.0f / 1.24f;                       /* glyphs 11 tall */
    char gt[2][8];
    int gk[2] = { tab_glyph(port, 0, gt[0]), tab_glyph(port, 1, gt[1]) };
    float sw = fmaxf(fmaxf(glyph_w(gk[0], gt[0], gs), glyph_w(gk[1], gt[1], gs)), 11.0f);
    float tw = (pw - 6.0f - 2.0f * (sw + 2.0f) - 2.0f * tgap) / 3.0f;
    for (int sd = 0; sd < 2; sd++) {
        float gw = glyph_w(gk[sd], gt[sd], gs);
        float sx0 = sd ? px + pw - 3.0f - sw : px + 3.0f;
        draw_glyph(gk[sd], gt[sd], sx0 + (sw - gw) * 0.5f, ty + th * 0.5f, gs, a);
    }
    for (int t = 0; t < 3; t++) {
        float tx = px + 3.0f + sw + 2.0f + (float)t * (tw + tgap);
        int on = u->tab == kTabId[t];
        if (on) {
            draw_round_rect(tx, ty, tw, th, 2.0f, 0.30f, 0.11f, 0.42f, 0.95f);       /* the game's menu purple */
            draw_round_border(tx, ty, tw, th, 2.0f, 1.0f, 1.00f, 0.86f, 0.45f, 1.0f);
        } else {
            if (parch) draw_round_rect(tx, ty, tw, th, 2.0f, 0.90f, 0.76f, 0.48f, 0.55f);   /* a lighter patch of paper */
            else draw_round_rect(tx, ty, tw, th, 2.0f, cellf[0], cellf[1], cellf[2], cellf[3] * 0.6f);
            draw_round_border(tx, ty, tw, th, 2.0f, 0.7f, cellb[0], cellb[1], cellb[2], 0.7f);
        }
        float ts = 6.2f;
        draw_text_fit(tabs[t], tx + tw * 0.5f, ty + (th - ts) * 0.5f, ts, tw - 4.0f, 1,
                      on ? 1.0f : ink2[0], on ? 0.90f : ink2[1], on ? 0.62f : ink2[2], a);
    }

    /* 3 x 4 grid */
    const float cell = 36.0f, gap = 4.0f;
    float gx = px + (pw - (cell * SHOP_COLS + gap * (SHOP_COLS - 1))) * 0.5f;
    float gy = ty + th + 10.0f;
    int pages = n > 0 ? (n + SHOP_PAGE - 1) / SHOP_PAGE : 1, page = sel / SHOP_PAGE;
    if (n == 0) {
        const char *msg = u->tab == 1 ? "No owned items" : "Nothing for sale";
        draw_text_fit(msg, px + pw * 0.5f, gy + (cell * SHOP_ROWS + gap * 3) * 0.5f - 4.0f, 6.6f, pw - 10.0f, 1,
                      ink2[0], ink2[1], ink2[2], a);
    }
    for (int i = 0; n > 0 && i < SHOP_PAGE; i++) {   /* empty tab: only the message */
        int idx = page * SHOP_PAGE + i;
        float cx = gx + (float)(i % SHOP_COLS) * (cell + gap), cy = gy + (float)(i / SHOP_COLS) * (cell + gap);
        draw_round_rect(cx, cy, cell, cell, 2.0f, cellf[0], cellf[1], cellf[2], cellf[3]);
        draw_round_border(cx, cy, cell, cell, 2.0f, 0.9f, cellb[0], cellb[1], cellb[2], 0.9f);
        if (idx >= n) continue;
        ShopItem *x = &items[idx];
        float ic = cell - 8.0f;
        float tint[3] = { pc[0], pc[1], pc[2] };
        ID3D11ShaderResourceView *srv = get_icon_srv(x->icon);
        if (!srv) {
            static char missing[24][40]; static int n_missing;
            int known = 0;
            for (int m = 0; m < n_missing; m++) if (!strcmp(missing[m], x->icon)) known = 1;
            if (!known && n_missing < 24) { snprintf(missing[n_missing++], 40, "%s", x->icon); LOG("[shop] no icon %s (badge)\n", x->icon); }
        }
        draw_icon_or_badge(x->icon, x->name, cx + 4.0f, cy + 4.0f, ic, tint, a, 1);   /* always lit (user request); Buy/price show what is affordable */
        if (x->owned > 0) {   /* quantity badge, top right */
            char q[12];
            snprintf(q, sizeof q, "x%d", x->owned > 999 ? 999 : x->owned);
            float qs = 5.2f, qw = measure_text_w(q, qs) + 3.0f;
            draw_round_rect(cx + cell - qw - 1.0f, cy + 1.0f, qw, qs + 2.6f, 1.8f, 0.05f, 0.05f, 0.06f, 0.88f);
            draw_round_border(cx + cell - qw - 1.0f, cy + 1.0f, qw, qs + 2.6f, 1.8f, 0.5f, 0.80f, 0.68f, 0.38f, 0.9f);
            draw_text_raw(q, cx + cell - qw + 0.5f, cy + 2.3f, qs, 0, 0.98f, 0.92f, 0.70f, a);
        }
        if (idx == sel) {
            float glow = u->flash > 0.0f ? 1.0f : 0.75f + 0.25f * sinf((float)(sched_now_100ns() % 20000000) * 3.1416e-7f);
            draw_round_border(cx - 1.5f, cy - 1.5f, cell + 3.0f, cell + 3.0f, 3.0f, 1.6f, 1.00f, 0.86f, 0.45f, glow);
            draw_round_border(cx - 3.0f, cy - 3.0f, cell + 6.0f, cell + 6.0f, 4.0f, 1.0f, 0.62f, 0.30f, 0.90f, glow * 0.6f);
        }
    }
    float gy_end = gy + cell * SHOP_ROWS + gap * (SHOP_ROWS - 1);
    if (pages > 1) {
        char pg[16];
        snprintf(pg, sizeof pg, "%d/%d", page + 1, pages);
        draw_text(pg, px + pw * 0.5f, gy_end + 2.0f, 5.2f, 1, ink2[0], ink2[1], ink2[2], a);
        if (page > 0) draw_text("<", px + pw * 0.5f - 18.0f, gy_end + 2.0f, 5.2f, 1, pc[0], pc[1], pc[2], a);
        if (page + 1 < pages) draw_text(">", px + pw * 0.5f + 18.0f, gy_end + 2.0f, 5.2f, 1, pc[0], pc[1], pc[2], a);
    }

    /* detail card */
    float dy = gy_end + 13.0f, dh = 36.0f, dx = px + 5.0f, dw = pw - 10.0f;
    /* the description card: a dark plate with light lettering, also on the parchment (ink on a translucent box was
     * hard to read: owner) */
    const float cdh[3] = { 1.00f, 0.86f, 0.45f }, cdb[3] = { 0.96f, 0.91f, 0.78f }, cdd[3] = { 0.62f, 0.55f, 0.46f };
    if (parch) {
        draw_round_rect(dx, dy, dw, dh, 2.0f, 0.085f, 0.050f, 0.030f, 0.94f);
        draw_round_border(dx, dy, dw, dh, 2.0f, 1.0f, 0.62f, 0.44f, 0.16f, 0.95f);
        g_text_shadow = 0.75f;
    } else {
    draw_round_rect(dx, dy, dw, dh, 2.0f, cellf[0], cellf[1], cellf[2], cellf[3] * 0.7f);
    draw_round_border(dx, dy, dw, dh, 2.0f, 0.9f, cellb[0], cellb[1], cellb[2], 0.9f);
    }
    int gold = (int)RD32(pl + OFF_PL_GOLD);
    if (n > 0) {
        ShopItem *x = &items[sel];
        float th2 = 26.0f;
        draw_round_rect(dx + 3.0f, dy + 4.0f, th2, th2, 2.0f, 0.12f, 0.12f, 0.14f, 1.0f);
        float tint[3] = { pc[0], pc[1], pc[2] };
        draw_icon_or_badge(x->icon, x->name, dx + 4.0f, dy + 5.0f, th2 - 2.0f, tint, a, 1);
        float tx = dx + th2 + 7.0f, tw = dw - th2 - 10.0f;
        char l1[64], l2[48];
        if (u->tab == 2) snprintf(l1, sizeof l1, "%s", x->name);   /* a stat upgrade is not an item: nothing to own */
        else snprintf(l1, sizeof l1, "%s - Owned: %d", x->name, x->owned);
        int ok;
        if (u->tab != 1) {
            if (x->buy >= 0) snprintf(l2, sizeof l2, "Buy: %dg", x->buy); else snprintf(l2, sizeof l2, "Buy: -");
            ok = x->can_buy;
        } else {
            if (x->sell >= 0) snprintf(l2, sizeof l2, "Sell: %dg", x->sell); else snprintf(l2, sizeof l2, "Sell: -");
            ok = x->can_sell;
        }
        const float *c2 = parch ? (ok ? cdb : cdd) : (ok ? ink2 : inkd);
        draw_text_fit(l1, tx, dy + 5.0f, 8.0f, tw, 0, parch ? cdh[0] : ink[0], parch ? cdh[1] : ink[1], parch ? cdh[2] : ink[2], a);
        draw_text_fit(l2, tx, dy + 19.0f, 8.0f, tw, 0, c2[0], c2[1], c2[2], a);
    } else {
        char g[32];
        snprintf(g, sizeof g, "Gold: %dg", gold);
        draw_text_fit(g, dx + dw * 0.5f, dy + 11.0f, 6.0f, dw - 6.0f, 1, parch ? cdh[0] : ink[0], parch ? cdh[1] : ink[1], parch ? cdh[2] : ink[2], a);
    }

    /* action bar */
    float ay = dy + dh + 10.0f, as = 6.4f;
    char all[32];
    int total = 0;
    if (u->tab == 1) for (int i = 0; i < n; i++) if (items[i].sell > 0) total += items[i].sell * items[i].units;
    snprintf(all, sizeof all, "Sell All (%dg)", total);
    const char *labels[3];
    int guest[3];                                       /* 0..3 = A B X Y */
    int en[3], np = 0;
    if (u->tab != 1) {
        guest[np] = 0; labels[np] = "Buy"; en[np++] = n > 0 && items[sel].can_buy;
    } else {
        guest[np] = 2; labels[np] = "Sell"; en[np++] = n > 0 && items[sel].can_sell;
        guest[np] = 3; labels[np] = all; en[np++] = total > 0;
    }
    guest[np] = 1; labels[np] = "Exit"; en[np++] = 1;
    float bw = prompts_width(port, guest, labels, np, as), avail = pw - 8.0f;
    while (bw > avail && as > 3.6f) { as *= 0.95f; bw = prompts_width(port, guest, labels, np, as); }
    float bx = px + (pw - bw) * 0.5f;
    g_text_shadow = 0.75f;
    if (u->confirm) {   /* "Sell all?" plate over the grid; its own two prompts replace the action bar */
        float qw = pw - 10.0f, qh = 74.0f, qx = px + 5.0f, qy = gy + 34.0f;
        char q2[40];
        snprintf(q2, sizeof q2, "for %dg?", total);
        draw_round_rect(qx - 2.0f, qy - 2.0f, qw + 4.0f, qh + 4.0f, 3.0f, 0.0f, 0.0f, 0.0f, 0.55f);
        draw_round_rect(qx, qy, qw, qh, 2.0f, 0.085f, 0.050f, 0.030f, 0.97f);
        draw_round_border(qx, qy, qw, qh, 2.0f, 1.2f, 1.00f, 0.86f, 0.45f, 1.0f);
        draw_text_fit("Sell all items", qx + qw * 0.5f, qy + 9.0f, 9.0f, qw - 8.0f, 1, 1.00f, 0.86f, 0.45f, a);
        draw_text_fit(q2, qx + qw * 0.5f, qy + 26.0f, 9.0f, qw - 8.0f, 1, 0.96f, 0.91f, 0.78f, a);
        const char *ql[2] = { "Yes", "No" };
        int qg[2] = { 0, 1 };
        float qs = 7.4f, qbw = prompts_width(port, qg, ql, 2, qs);
        float qbx = qx + (qw - qbw) * 0.5f;
        for (int i = 0; i < 2; i++) qbx = draw_prompt(port, qg[i], ql[i], qbx, qy + 50.0f, qs, 1, a);
        np = 0;
    }
    for (int i = 0; i < np; i++) bx = draw_prompt(port, guest[i], labels[i], bx, ay, as, en[i], a);
    (void)u->sellall;
}

/* The familiar menu (familiar.c), opened from Sumner's own menu: the eight familiars on the shop's scroll, in the
 * player's own column. */
int fam_open(int port); int fam_sel(int port); int fam_choice(int port);
int fam_picture(int cls, int form, uint32_t *out, int S);

static ID3D11ShaderResourceView *fam_icon(int cls, int form) {
    static struct { ID3D11ShaderResourceView *srv; int tried; } k[8][2];
    if (!k[cls][form].tried) {
        static uint32_t px[128 * 128];
        k[cls][form].tried = 1;
        if (fam_picture(cls, form, px, 128)) k[cls][form].srv = srv_from_rgba(g_ui.dev, px, 128, 128);
    }
    return k[cls][form].srv;
}

static void draw_familiar_column(int port) {
    static const char *const names[2][8] = {
        { "Dragonfly", "Falcon", "Green Dragon", "Blue Butterfly", "Owl", "Bone Bird", "Bat", "Winged Rat" },
        { "Red Dragonfly", "Eagle", "Red Dragon", "Gold Butterfly", "Golden Owl", "Reaper", "Red Bat", "Winged Pig" } };
    int sel = fam_sel(port), now = fam_choice(port), form = (int)RD32(VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE + OFF_PL_LV) >= 80;
    const float *pc = kShopColor[port];
    const float col_x = 32.0f + 145.0f * (float)port, col_w = 145.0f, px = col_x + 9.0f, pw = col_w - 18.0f, py = 50.0f;
    ID3D11ShaderResourceView *sc1 = g_tfont ? get_icon_srv("SHOP_SCROLL_1") : NULL, *sc2 = sc1 ? get_icon_srv("SHOP_SCROLL_2") : NULL;
    int parch = sc1 && sc2;
    if (parch) {
        const float sw = 166.0f, sh = 300.0f, sx = col_x + (col_w - sw) * 0.5f, sy = 0.0f;
        draw_tex(sc1, sx, sy, sw, sh * 0.8f, 1.f, 1.f, 1.f, 1.f);
        draw_tex(sc2, sx, sy + sh * 0.8f, sw, sh * 0.2f, 1.f, 1.f, 1.f, 1.f);
        g_text_shadow = 0.0f;
    } else {
        draw_round_rect(px, py, pw, 222.0f, 4.0f, 0.085f, 0.060f, 0.085f, 0.95f);
        draw_round_border(px, py, pw, 222.0f, 4.0f, 1.6f, 0.74f, 0.77f, 0.82f, 0.95f);
    }
    draw_text_fit("Your familiar", px + pw * 0.5f, py + 6.0f, 10.0f, pw - 14.0f, 1, parch ? 0.34f : 0.98f, parch ? 0.04f : 0.86f,
                  parch ? 0.02f : 0.46f, 1.0f);
    const float cell = 36.0f, gap = 4.0f, gx = px + (pw - cell * 3.0f - gap * 2.0f) * 0.5f, gy = py + 23.0f;
    for (int i = 0; i < 8; i++) {
        float cx = gx + (float)(i % 3) * (cell + gap) + (i > 5 ? (cell + gap) * 0.5f : 0.0f), cy = gy + (float)(i / 3) * (cell + gap), tint[3] = { pc[0], pc[1], pc[2] };
        draw_round_rect(cx, cy, cell, cell, 2.0f, 0.15f, 0.08f, 0.03f, 0.72f);
        draw_round_border(cx, cy, cell, cell, 2.0f, 0.9f, 0.20f, 0.09f, 0.03f, 0.9f);
        ID3D11ShaderResourceView *ic = fam_icon(i, form);
        if (ic) draw_tex(ic, cx + 2.0f, cy + 2.0f, cell - 4.0f, cell - 4.0f, 1.f, 1.f, 1.f, 1.f);
        else draw_icon_or_badge("", names[form][i], cx + 4.0f, cy + 4.0f, cell - 8.0f, tint, 1.0f, 1);
        if (i == now) {   /* the one the hero has: a green tick mark */
            draw_disc(cx + cell - 5.5f, cy + 5.5f, 4.6f, 0.0f, 0.06f, 0.30f, 0.08f, 1.0f);
            draw_disc(cx + cell - 5.5f, cy + 5.5f, 4.6f, 0.8f, 0.55f, 0.95f, 0.45f, 1.0f);
            draw_disc(cx + cell - 5.5f, cy + 5.5f, 2.0f, 0.0f, 0.55f, 0.95f, 0.45f, 1.0f);
        }
        if (i == sel) {
            float glow = 0.75f + 0.25f * sinf((float)(sched_now_100ns() % 20000000) * 3.1416e-7f);
            draw_round_border(cx - 1.5f, cy - 1.5f, cell + 3.0f, cell + 3.0f, 3.0f, 1.6f, 1.00f, 0.86f, 0.45f, glow);
            draw_round_border(cx - 3.0f, cy - 3.0f, cell + 6.0f, cell + 6.0f, 4.0f, 1.0f, 0.62f, 0.30f, 0.90f, glow * 0.6f);
        }
    }
    float dy = gy + cell * 3.0f + gap * 2.0f + 8.0f, dh = 27.0f, dx = px + 5.0f, dw = pw - 10.0f;
    draw_round_rect(dx, dy, dw, dh, 2.0f, 0.085f, 0.050f, 0.030f, 0.94f);
    draw_round_border(dx, dy, dw, dh, 2.0f, 1.0f, 0.62f, 0.44f, 0.16f, 0.95f);
    g_text_shadow = 0.75f;
    draw_text_fit(names[form][sel], dx + dw * 0.5f, dy + 4.0f, 8.6f, dw - 8.0f, 1, 1.00f, 0.86f, 0.45f, 1.0f);
    draw_text_fit(sel == now ? "With you now" : "Choose it", dx + dw * 0.5f, dy + 16.0f, 6.6f, dw - 8.0f, 1,
                  0.96f, 0.91f, 0.78f, 1.0f);
    const char *labels[2] = { sel == now ? "Keep" : "Choose", "Exit" };
    int guest[2] = { 0, 1 };
    float as = 6.4f, bx = px + (pw - prompts_width(port, guest, labels, 2, as)) * 0.5f;
    for (int i = 0; i < 2; i++) bx = draw_prompt(port, guest[i], labels[i], bx, dy + dh + 7.0f, as, 1, 1.0f);
}

/* The game's 2D (640x480, safe area 32..611 x 16..463) as presented: centered, 16 px cropped top and bottom
 * (GT_OVERSCAN, default on); widescreen keeps 4:3 proportions, 4:3 mode stretches 580 x 448 to the 4:3 box. */
static void draw_shop(float wide_k, float dt) {
    int any = 0;
    for (int p = 0; p < 4; p++) if ((shop_active(p) && g_shop[p].was_active) || fam_open(p)) any = 1;
    if (!any) return;
    static int overscan = -1;
    if (overscan < 0) { const char *e = getenv("GT_OVERSCAN"); overscan = !(e && *e == '0'); }
    float w = g_ui.bb_w, h = g_ui.bb_h;
    float sx, sy, ox, oy;
    if (wide_k > 1.0f) {
        float dh = overscan ? h * 480.f / 448.f : h;
        sx = sy = dh / 480.f;
        ox = w * 0.5f - 320.f * sx;
        oy = overscan ? -16.f * sy : 0.f;
    } else {
        float vw = w, vh = w * 3.f / 4.f;
        if (vh > h) { vh = h; vw = h * 4.f / 3.f; }
        sx = overscan ? vw / 580.f : vw / 640.f;
        sy = overscan ? vh / 448.f : vh / 480.f;
        ox = (w - vw) * 0.5f - (overscan ? 32.f * sx : 0.f);
        oy = (h - vh) * 0.5f - (overscan ? 16.f * sy : 0.f);
    }
    float save_ox = g_ui.ox, save_oy = g_ui.oy, save_s = g_ui.scale;
    for (int p = 0; p < 4; p++) {
        int fam = fam_open(p) && !shop_active(p);
        if (!shop_active(p) && !fam) continue;
        /* uniform scale sy; each column centered where the game's column is (4:3 mode is slightly non-uniform) */
        float cxg = 32.0f + 145.0f * (float)p + 72.5f;
        g_ui.scale = sy;
        g_ui.ox = ox + cxg * sx - cxg * sy;
        g_ui.oy = oy;
        if (fam) draw_familiar_column(p); else draw_shop_column(p, dt);
    }
    g_ui.ox = save_ox; g_ui.oy = save_oy; g_ui.scale = save_s;
}

/* =========================================================================
 * HD HUD (player panels drawn by the host)
 *
 * The game's HUD is 33 blits per player (del_player_blits 68E90: 6 at BCD860 + port*24, 12 at BCD780 + port*48,
 * 8 at BCDB40 + port*32, 4 at BCDBC0 + port*16, one each at 136A2C, 136A3C and BCD700 + port*4) plus the name
 * (MBDrawText 95B00). With the HUD art present, MBDrawBlits (94490) skips those blits and the host draws the
 * bar instead: one picture of the whole bar (four player panels in fixed colours, burgundy / amber / blue / green
 * for ports 0..3, and a centre section with a skull), the health arc, the name, GOLD / LEVEL / HEALTH with their
 * values. The bar is drawn only in a frame where the game wanted to draw a panel of its own (so menus and fades
 * still hide it, centre section included).
 *
 * Art is NOT in the repo (tools/hdtex/hud_bar.py prepares it): GT_HDHUD=<dir> (default "hud") with bar.png
 * (1608 px wide design space: panels at u 2 / 352 / 902 / 1252, 350 wide; centre 702..902; health arc dark),
 * bar_arc.png (the lit arc alone), bar_iron.png (the ironwork alone, drawn over dimmed panels), font.png (16x6
 * cells, ASCII 32..127, white) and font.txt (96 advances, fraction of a cell).
 * Without bar.png or font.png the game's own HUD stays. GT_HDHUD=0 turns it off, GT_HUDLOG=1 lists the blits.
 * ========================================================================= */
#define HUD_K          (624.0f / 576.0f)   /* the bar is as wide as the four frames of the select screen (logical x 12..633);
                                            * the game's own four panels are 576 wide: all sizes below scale with this */
#define HUD_X0         8.0f
#define HUD_W          (576.0f * HUD_K)
#define HUD_H          (103.0f * HUD_K)
#define HUD_Y0         (479.5f - HUD_H)     /* the 448-line safe area fills the window: the bar ends at the bottom edge */
#define HUD_REF_W      1608.0f  /* design space of the art, in its pixels */
#define HUD_U2X        (HUD_W / HUD_REF_W)
#define HUD_PANEL_U    350.0f
#define HUD_ARC_U0     17.0f    /* lit arc inside a panel: u 17..339 from the panel's left edge */
#define HUD_ARC_UW     322.0f
#define OFF_PL_NAME    0x0BE4u

static struct {
    int tried, ready, log;
    char entry[4][8];        /* name-entry lines the game drew this frame (mode 400B, y 340), in drawing order */
    int entry_n; uint32_t entry_frame; int entry_slot;
    char entry_typed[4];     /* that line is a name being typed (slot by slot), not a finished name */
    char cap[3][64]; int cap_y[3], cap_n; uint32_t cap_frame;   /* caption lines the game drew this frame (see below) */
    char lvname[40]; int lv_epoch; uint32_t lv_frame, lv_last;          /* level title (centre section), level load it belongs to */
    int menu, on_menus;      /* this frame is a 2D screen (select, name entry, stats); GT_HUDMENUS=0 hides the bar there */
    ID3D11ShaderResourceView *bar, *arc, *iron, *font;
    ID3D11ShaderResourceView *g_panel, *g_potion, *g_key, *g_coin;   /* HUDs/Gothic V1; all four or the Classic panels stay */
    ID3D11ShaderResourceView *v2_panel, *v2_pot[4], *v2_fx[4], *v2_key, *v2_coin;   /* HUDs/Gothic V2 (potions and their magic: fire, lightning, light, acid) */
    float adv[96];
    uint32_t seen[4];        /* frame id of the last game HUD blit per port */
    int own;                 /* our HUD replaces the game's in this frame. Always with bar.png; without it (the game
                              * ships only the font and the Gothic art) only while the Gothic panels can be drawn:
                              * every other screen keeps the game's own HUD (see draw_hud) */
} g_hud;
/* The frame in which draw_hud last drew our player panels on a screen without a level (shop, its Stats page, the
 * level-end pages): the game's own panel pieces there (key and potion icons, their counts, "LV 99") lay half under
 * ours and showed beside it (user: a potion clipped into the HUD in the shop). */
static uint32_t g_hud_menu_frame;
static int hud_menu_panels(void) { return g_hud.own && g_hud_menu_frame && g_hud_menu_frame + 2 >= g_frame_id; }

static const struct { uint32_t base, stride, n; } kHudBlits[] = {
    { 0xBCD860u, 24, 6 }, { 0xBCD780u, 48, 12 }, { 0xBCDB40u, 32, 8 }, { 0xBCDBC0u, 16, 4 },
    { 0x136A2Cu, 4, 1 },  { 0x136A3Cu, 4, 1 },   { 0xBCD700u, 4, 1 },
    { 0xBCD8E0u, 16, 4 },   /* the game's own turbo meter (draw_power_meter): it lay under the HD panel until the panels moved to the screen edges */
};

/* The HUD art: the folder HUDs next to the game, one folder in it per HUD ("Gothic V1", "Gothic V2", "Classic") and
 * the lettering they share. Installs from before 0.2.21 have the older folder "hud" (gothic/ in it, everything else
 * loose), and so does the texture pack, which brings the Classic bar: <pack>/hud, or beside it as in the pack's zip.
 * GT_HDHUD names another folder, looked in first (0 = none). */
static const struct { const char *now, *old; } kHudFile[] = {   /* the names in the older folder */
    { "Gothic V1/", "gothic/" }, { "Classic/", "" }, { "", "" },
};
static FILE *hud_open(const char *name, char path[MAX_PATH]) {
    const char *o = getenv("GT_HDHUD"), *t = getenv("GT_HDTEX");
    if (o && !strcmp(o, "0")) return NULL;
    char pack[MAX_PATH - 160] = "";
    if (!t || !t[0]) t = "textures";
    size_t n = strcspn(t, ";");
    if (strcmp(t, "0") && n < sizeof pack) {
        memcpy(pack, t, n); pack[n] = 0;
        while (n && (pack[n - 1] == '/' || pack[n - 1] == '\\')) pack[--n] = 0;
    }
    int k = 0;
    while (strncmp(name, kHudFile[k].now, strlen(kHudFile[k].now))) k++;
    const char *old = name + strlen(kHudFile[k].now);
    for (int i = 0; i < 8; i++) {
        static const char *const sub[4] = { "HUDs", "hud", "../HUDs", "../hud" };
        int older = i & 1;
        if (i < 2) { if (!o || !o[0]) continue; snprintf(path, MAX_PATH, "%s/%s%s", o, older ? kHudFile[k].old : "", older ? old : name); }
        else if (i < 4) snprintf(path, MAX_PATH, "%s/%s%s", sub[older], older ? kHudFile[k].old : "", older ? old : name);
        else { if (!pack[0]) break; snprintf(path, MAX_PATH, "%s/%s/%s%s", pack, sub[i - 4], older ? kHudFile[k].old : "", older ? old : name); }
        char host[MAX_PATH];
#ifndef _WIN32
        win32_host_path(path, host);
#else
        snprintf(host, sizeof host, "%s", path);
#endif
        FILE *f = fopen(host, "rb");
        if (f) return f;
    }
    return NULL;
}
static ID3D11ShaderResourceView *hud_png(ID3D11Device *dev, const char *name) {
    char path[MAX_PATH];
    FILE *f = hud_open(name, path);
    if (!f) return NULL;
    fclose(f);
    return load_png_srv(dev, path);
}
static int goth_v1(void) { return g_hud.g_panel && g_hud.g_potion && g_hud.g_key && g_hud.g_coin; }
static int goth_v2(void) {
    int ok = g_hud.v2_panel && g_hud.v2_key && g_hud.v2_coin;
    for (int i = 0; i < 4; i++) ok = ok && g_hud.v2_pot[i] && g_hud.v2_fx[i];
    return ok;
}

static void hud_init(ID3D11Device *dev) {
    char path[MAX_PATH], name[64];
    g_hud.tried = 1;
    g_hud.log = getenv("GT_HUDLOG") && *getenv("GT_HUDLOG") == '1';
    g_hud.on_menus = !(getenv("GT_HUDMENUS") && *getenv("GT_HUDMENUS") == '0');
    if (getenv("GT_HDHUD") && !strcmp(getenv("GT_HDHUD"), "0")) return;
    g_hud.bar  = hud_png(dev, "Classic/bar.png");
    g_hud.arc  = hud_png(dev, "Classic/bar_arc.png");
    g_hud.iron = hud_png(dev, "Classic/bar_iron.png");
    g_hud.font     = hud_png(dev, "font.png");
    g_hud.g_panel  = hud_png(dev, "Gothic V1/panel.png");
    g_hud.g_potion = hud_png(dev, "Gothic V1/potion.png");
    g_hud.g_key    = hud_png(dev, "Gothic V1/key.png");
    g_hud.g_coin   = hud_png(dev, "Gothic V1/coin.png");
    g_png_mips = 1;
    g_hud.v2_panel = hud_png(dev, "Gothic V2/panel.png");
    g_hud.v2_key   = hud_png(dev, "Gothic V2/key.png");
    g_hud.v2_coin  = hud_png(dev, "Gothic V2/coin.png");
    for (int i = 0; i < 4; i++) {
        static const char *const el[4] = { "fire", "lightning", "light", "acid" };
        snprintf(name, sizeof name, "Gothic V2/potion_%s.png", el[i]); g_hud.v2_pot[i] = hud_png(dev, name);
        snprintf(name, sizeof name, "Gothic V2/fx_%s.png", el[i]);     g_hud.v2_fx[i] = hud_png(dev, name);
    }
    g_png_mips = 0;
    LOG("[hud] art: Gothic V1 %s, Gothic V2 %s, Classic %s\n", goth_v1() ? "yes" : "no", goth_v2() ? "yes" : "no", g_hud.bar ? "yes" : "no");
    for (int i = 0; i < 96; i++) g_hud.adv[i] = 0.6f;
    long n = 0;
    uint8_t *txt = NULL;
    FILE *ff = hud_open("font.txt", path);
    if (ff) { fclose(ff); txt = invui_read_file(path, &n); }
    if (txt) {
        char *z = (char *)malloc((size_t)n + 1);
        if (z) {
            memcpy(z, txt, (size_t)n);
            z[n] = 0;
            char *s = z;
            for (int i = 0; i < 96 && *s; i++) g_hud.adv[i] = strtof(s, &s);
            free(z);
        }
        free(txt);
    }
    g_hud.ready = g_hud.font && (g_hud.bar || goth_v1() || goth_v2());
    g_hud.own = g_hud.bar != NULL;
    if (g_hud.font && !(getenv("GT_UITHEME") && *getenv("GT_UITHEME") == '0')) {
        g_tfont = g_hud.font;
        memcpy(g_tfont_adv, g_hud.adv, sizeof g_tfont_adv);
    }
    LOG("[hud] %s\n", !g_hud.ready ? "art not found, game HUD stays" : g_hud.bar ? "HD HUD on" : "HD HUD on, Gothic panels only (no bar.png: the game's HUD on other screens)");
}

/* MBDrawBlits (94490), before each visible blit: 1 = do not draw it (it belongs to a player's HUD). */
int invui_hud_hide_blit(uint32_t blit) {
    if (!g_hud.ready) return 0;
    if (g_hud.log && RD32(VA_GAME_MODE) != 0x4010u) {   /* GT_HUDLOG=1: blits low on menu screens, once each */
        static uint32_t seen[64]; static int n;
        int y = (int16_t)RD16(blit + 0xAu), x = (int16_t)RD16(blit + 8u), dup = 0;
        uint32_t key = RD32(blit + 4) ^ ((uint32_t)x << 16) ^ (uint32_t)y;
        for (int i = 0; i < n; i++) dup |= seen[i] == key;
        if (!dup && n < 64 && y >= 5000 && g_frame_id > 2000) { seen[n++] = key; LOG("[hud] menu blit %08X tex %08X x %d y %d w %u h %u f%u\n", blit, RD32(blit + 4), x, y, RD16(blit + 0x10), RD16(blit + 0x12), g_frame_id); }
    }
    for (int port = 0; port < 4; port++)
        for (size_t g = 0; g < sizeof kHudBlits / sizeof kHudBlits[0]; g++)
            for (uint32_t i = 0; i < kHudBlits[g].n; i++)
                if (RD32(kHudBlits[g].base + (uint32_t)port * kHudBlits[g].stride + i * 4u) == blit) {
                    g_hud.seen[port] = g_frame_id;
                    return g_hud.own;
                }
    return 0;
}

/* MBDrawBlits (94490), temporary blits (13BD98, same layout as a blit) and flat quads (139980, 0x24 bytes):
 * 1 = do not draw. The game draws the HUD numbers, the level text and the turbo meter through these; they are
 * found by their place on screen (the panel band, blit units: y 5590..7200) while a HUD panel is up. */
static int hud_band_active(void) {
    if (!g_hud.ready || !g_hud.own || RD32(VA_GAME_MODE) != 0x4010u) return 0;
    for (int port = 0; port < 4; port++)
        if (g_hud.seen[port] + 2 >= g_frame_id) return 1;
    return 0;
}

int invui_hud_hide_temp(uint32_t blit) {
    static int logged;
    /* Shop, Stats and level-end pages: the game's key and potion icons under the frames (temporary blits, 320 x 298
     * at y 6029, x 160 / 2040 for player 1) stuck out beside our panel (user: "a potion kinda clipped into the HUD") */
    if (RD32(VA_GAME_MODE) != 0x4010u && hud_menu_panels() && (int16_t)RD16(blit + 0xAu) >= 5900 && RD16(blit + 0x10u) <= 800)
        return 1;
    if (g_hud.log && g_hud.ready && RD32(VA_GAME_MODE) != 0x4010u) {   /* GT_HUDLOG=1: temp blits low on menu screens */
        static uint32_t seen[96]; static int n;
        int y = (int16_t)RD16(blit + 0xAu), x = (int16_t)RD16(blit + 8u), dup = 0;
        uint32_t key = RD32(blit + 4) ^ ((uint32_t)x << 16) ^ (uint32_t)y;
        for (int i = 0; i < n; i++) dup |= seen[i] == key;
        if (!dup && n < 96 && y >= 5000) { seen[n++] = key; LOG("[hud] menu temp %08X tex %08X x %d y %d w %u h %u col %08X f%u\n", blit, RD32(blit + 4), x, y, RD16(blit + 0x10), RD16(blit + 0x12), RD32(blit + 0x1C), g_frame_id); }
    }
    if (!hud_band_active()) return 0;
    int y = (int16_t)RD16(blit + 0xAu);
    if (g_hud.log && logged < 80) {
        logged++;
        LOG("[hud] temp %08X flags %08X tex %08X x %d y %d w %u h %u col %08X\n", blit, RD32(blit), RD32(blit + 4),
            (int16_t)RD16(blit + 8), y, RD16(blit + 0x10), RD16(blit + 0x12), RD32(blit + 0x1C));
    }
    return y >= 5590 && y < 7200;
}

int invui_hud_hide_quad(uint32_t q) {
    static int logged;
    if (g_hud.log && g_hud.ready && RD32(VA_GAME_MODE) != 0x4010u && g_frame_id > 3000) {   /* GT_HUDLOG=1: quads on menu screens */
        static int mn;
        if (mn < 40) { mn++; LOG("[hud] menu quad %08X: %08X %08X %08X %08X %08X %08X %08X %08X %08X f%u\n", q, RD32(q), RD32(q + 4), RD32(q + 8), RD32(q + 12),
            RD32(q + 16), RD32(q + 20), RD32(q + 24), RD32(q + 28), RD32(q + 32), g_frame_id); }
    }
    if (!hud_band_active()) return 0;
    if (g_hud.log && logged < 80) {
        logged++;
        LOG("[hud] quad %08X: %08X %08X %08X %08X %08X %08X %08X %08X %08X\n", q, RD32(q), RD32(q + 4), RD32(q + 8), RD32(q + 12),
            RD32(q + 16), RD32(q + 20), RD32(q + 24), RD32(q + 28), RD32(q + 32));
    }
    return 0;
}

static int goth_now(void);
/* MBDrawText (95B00): 1 = drop this text (a player's name on the game's HUD panel). */
int invui_hud_hide_text(uint32_t x, uint32_t y, uint32_t str) {
    if (!g_hud.ready || !g_hud.own || !str) return 0;
    char s[24], nm[24];
    read_guest_cstr(str, s, sizeof s);
    if (!s[0]) return 0;
    if (g_hud.log) {
        static uint32_t seen[600]; static int n;
        uint32_t h = (uint32_t)y * 2654435761u ^ x;
        for (const char *q = s; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
        int dup = 0;
        for (int i = 0; i < n; i++) dup |= seen[i] == h;
        if (!dup && n < 600) { seen[n++] = h; LOG("[hud] text mode %X x %d y %d [%s] f%u menu %d\n", RD32(VA_GAME_MODE), (int)x, (int)y, s, g_frame_id, g_hud.menu); }
    }
    if (RD32(VA_GAME_MODE) == 0x4010u && (int)x == -256 && (int)y >= 20 && (int)y <= 60) {
        /* the level title the game slides in at the top after a load ("Tower", "Courtyard"): kept for the centre
         * section until the next level load (fs.c: g_level_epoch) */
        extern int g_level_epoch;
        if (g_hud.lv_epoch != g_level_epoch) { g_hud.lv_epoch = g_level_epoch; g_hud.lvname[0] = 0; g_hud.lv_frame = g_hud.lv_last = g_frame_id; }
        /* only while the title is being typed in: the first text there after a load, until it has not grown for
         * 3/4 s (user: the Tower's other short lines there ended up in the box) */
        int locked = g_hud.lvname[0] && g_frame_id - g_hud.lv_last > 45;
        if (!locked && g_frame_id - g_hud.lv_frame < 60 * 30) {
            char full[40]; read_guest_cstr(str, full, sizeof full);
            if (strlen(full) <= 20 && !strpbrk(full, "!,.?") && strlen(full) >= strlen(g_hud.lvname) &&
                !strncmp(full, g_hud.lvname, strlen(g_hud.lvname))) {   /* typed in: each line starts with the last */
                if (strcmp(full, g_hud.lvname)) g_hud.lv_last = g_frame_id;
                snprintf(g_hud.lvname, sizeof g_hud.lvname, "%s", full);
            }
        }
    }
    if (RD32(VA_GAME_MODE) != 0x4010u) {
        /* Name entry: the game draws the name being typed under the frames, where the bar is now: one text per
         * character slot (x 8 + 18 * slot; '@' = the cursor, '_' = empty), or the whole name centred (x -64).
         * Kept per frame; draw_hud shows the lines as the names of the players that have none yet. */
        int ty = (int)y, tx = (int)x;
        if (ty >= 336 && ty <= 344) {
            if (g_hud.entry_frame != g_frame_id) { g_hud.entry_frame = g_frame_id; g_hud.entry_n = 0; g_hud.entry_slot = 99; }
            int slot = tx == -64 ? -1 : (tx - 8) / 18;
            if (slot < 0 || slot <= g_hud.entry_slot) {            /* a new line starts */
                if (g_hud.entry_n < 4) { g_hud.entry_typed[g_hud.entry_n] = slot >= 0; memset(g_hud.entry[g_hud.entry_n++], 0, 8); }
            }
            char *e = g_hud.entry[g_hud.entry_n - 1];
            if (slot < 0) snprintf(e, 8, "%s", s);
            else if (slot < 7 && !s[1]) { for (int i = 0; i < slot; i++) if (!e[i]) e[i] = ' '; e[slot] = s[0]; }   /* '@' kept: draw_hud shows it as the END box */
            g_hud.entry_slot = slot < 0 ? 99 : slot;
        }
        /* The game's own copy of these lines, and its gold / health digits under them (y 359), lie where the HD bar
         * is on these screens: not drawn while the bar is up (the last "_" showed beside the one panel that is left
         * now that empty panels are gone). */
        if (ty >= 336 && ty <= 362 && g_hud.on_menus) {
            for (int port = 0; port < 4; port++)
                if (g_hud.seen[port] + 2 >= g_frame_id) return 1;
        }
        if (ty >= 296 && hud_menu_panels()) {   /* the old panel's counts and "LV 99" beside our panel (prompts stay) */
            int digits = 1;
            for (const char *q = s; *q; q++) if (*q < '0' || *q > '9') digits = 0;
            if (digits || !strncmp(s, "LV", 2)) return 1;
        }
        return 0;
    }
    {   /* GITHUB #12: the game's own key and potion counts of its old panel (texts of digits only at y 327, x 26 /
         * 92 for player 1) were drawn over the level while the Gothic panels show the same numbers: dropped. The
         * Classic bar has no counts of its own, there they stay. */
        int ty = (int)y, digits = 1;
        for (const char *q = s; *q; q++) if (*q < '0' || *q > '9') digits = 0;
        if (digits && ty >= 315 && ty <= 340 && goth_now() && hud_band_active()) return 1;
    }
    {   /* Captions ("Yellow Sorceress is now a level 99 Legend!", Sumner's lines): the game types them in its bottom
         * letterbox bar, one call per line (x centred by the game, y 300..345) plus a shadow copy 2 units lower right.
         * That is where the HD bar is, so the lines are taken here and draw_hud writes them above the bar. */
        int tx = (int)x, ty = (int)y;
        if (tx >= 0 && tx < 400 && ty >= 300 && ty <= 345) {
            if (g_hud.cap_frame != g_frame_id) { g_hud.cap_frame = g_frame_id; g_hud.cap_n = 0; }
            char full[64];
            read_guest_cstr(str, full, sizeof full);
            int dup = 0;
            for (int i = 0; i < g_hud.cap_n; i++) dup |= !strcmp(g_hud.cap[i], full) && abs(g_hud.cap_y[i] - ty) <= 3;
            if (!dup && g_hud.cap_n < 3) { snprintf(g_hud.cap[g_hud.cap_n], 64, "%s", full); g_hud.cap_y[g_hud.cap_n++] = ty; }
            return 1;
        }
        /* Any other text the game writes into its HUD band while a panel is up ("LV 99" over a panel, the prompts of
         * empty slots): the HD bar shows that itself. It used to be covered by the bar; with the empty panels no
         * longer drawn, a digit of it showed beside the new panel. */
        if (ty >= 296 && hud_band_active()) return 1;
    }
    for (int port = 0; port < 4; port++) {
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        if (RD32(pl + OFF_PL_JOINED) == 0 || g_hud.seen[port] + 3 < g_frame_id) continue;
        read_guest_cstr(pl + OFF_PL_NAME, nm, sizeof nm);
        if (!strcmp(s, nm)) {
            if (g_hud.log) { static int once; if (!once++) LOG("[hud] name text x %d y %d \"%s\"\n", (int)x, (int)y, s); }
            return 1;
        }
    }
    return 0;
}

static float g_hud_xs = 1.0f;   /* glyph width factor for hud_text (labels and numbers are drawn condensed) */

static float hud_text_w(const char *s, float size) {
    float w = 0;
    size *= g_hud_xs;
    for (; *s; s++) { int m; w += g_hud.adv[letter_of((unsigned char)*s, &m) - 32] * size; }
    return w;
}

/* Proportional text from the HUD font; (vx, vy) = top of the cell row, align 0 left / 1 centre / 2 right. */
static void hud_text_raw(const char *s, float vx, float vy, float size, int align, float r, float g, float b, float a) {
    float x = vx - (align == 1 ? hud_text_w(s, size) * 0.5f : align == 2 ? hud_text_w(s, size) : 0.0f);
    for (; *s; s++) {
        int mark; unsigned char ch = letter_of((unsigned char)*s, &mark);
        int idx = ch - 32, col = idx % 16, row = idx / 16;
        float px = to_px_x(x), py = to_px_y(vy), sz = to_px_s(size);
        if (mark) { g_mark_hud = 1; draw_mark(g_hud.font, mark, ch, px, py, sz, g_hud.adv[idx] * g_hud_xs, r, g, b, a); g_mark_hud = 0; }
        push_quad_px(g_hud.font, px, py, px + sz * g_hud_xs, py + sz, col / 16.0f, row / 6.0f, (col + 1) / 16.0f, (row + 1) / 6.0f,
                     r, g, b, a, 0.f, 0.f, 0.f, 0.f);
        x += g_hud.adv[idx] * size * g_hud_xs;
    }
}

static void hud_text(const char *s, float vx, float vy, float size, int align, float r, float g, float b, float a) {
    float o = size * 0.035f;
    for (int i = 0; i < 4; i++)   /* thin dark rim, then a drop shadow, then the text */
        hud_text_raw(s, vx + (i & 1 ? o : -o), vy + (i & 2 ? o : -o), size, align, 0.04f, 0.03f, 0.02f, a * 0.55f);
    hud_text_raw(s, vx + 1.2f * o, vy + 2.4f * o, size, align, 0.f, 0.f, 0.f, a * 0.75f);
    hud_text_raw(s, vx, vy, size, align, r, g, b, a);
}

static float hud_max_health(uint32_t pl) {   /* player_max_health (66EC0) */
    double k, b; float cap;
    uint64_t kb = RD64(0x1149A8u), bb = RD64(0x114C50u); uint32_t cb = RD32(0x114C48u);
    memcpy(&k, &kb, 8); memcpy(&b, &bb, 8); memcpy(&cap, &cb, 4);
    float m = (float)(((double)RD32(pl + OFF_PL_LV) - 1.0) * k + b);
    return m > cap ? cap : m;
}

/* Where a player's panel sits (draw_hud sets these each frame): during play one player's panel goes to the far left of
 * the screen and a second player's to the far right; on menu screens, in the shop and with 3 or 4 players every panel
 * keeps its place in the bar (0). The item wheel and the tray follow through hud_panel_cx. g_hud_dx: the shift of
 * the slice being drawn. Logical units. */
static float g_hud_off[4], g_hud_dx;
/* Gothic HUD (draw_hud_gothic): where each player's corner panel is in this frame, logical units. frame = the frame
 * it was last drawn in; the item wheel and the tray ask through hud_panel_cx / hud_wheel_cy / hud_tray_y. */
static struct { uint32_t frame; float cx[4], top[4], bot[4]; int upper[4]; } g_goth;
static int goth_now(void) { return g_goth.frame && g_goth.frame + 1 >= g_frame_id; }
/* The experience a level needs (ModifyExp 67A30): up to level 60 (30 n + 1000)(n - 1), above it 0x11F8 n - 0x1B0D0. */
static uint32_t hud_exp_need(int n) { return n <= 1 ? 0 : n <= 60 ? (uint32_t)((n * 30 + 1000) * (n - 1)) : (uint32_t)(n * 0x11F8 - 0x1B0D0); }
/* A slice of a bar texture, u0..u1 in art pixels (full height), tinted. */
static void hud_slice(ID3D11ShaderResourceView *srv, float u0, float u1, float r, float g, float b, float a) {
    if (!srv || u1 <= u0) return;
    push_quad_px(srv, to_px_x(g_hud_dx + HUD_X0 + u0 * HUD_U2X), to_px_y(HUD_Y0), to_px_x(g_hud_dx + HUD_X0 + u1 * HUD_U2X), to_px_y(HUD_Y0 + HUD_H),
                 u0 / HUD_REF_W, 0.f, u1 / HUD_REF_W, 1.f, r, g, b, a, 0.f, 0.f, 0.f, 0.f);
}

/* The same slice recoloured (shader mode 6): its light and shade in the colour tint, times gain. */
static void hud_slice_tint(ID3D11ShaderResourceView *srv, float u0, float u1, const float tint[3], float gain, float grey) {
    if (!srv || u1 <= u0) return;
    push_quad_px(srv, to_px_x(g_hud_dx + HUD_X0 + u0 * HUD_U2X), to_px_y(HUD_Y0), to_px_x(g_hud_dx + HUD_X0 + u1 * HUD_U2X), to_px_y(HUD_Y0 + HUD_H),
                 u0 / HUD_REF_W, 0.f, u1 / HUD_REF_W, 1.f, tint[0], tint[1], tint[2], 1.f, 6.f, gain, grey, 0.f);
}

/* The player's colour: the game tints its own panel background with it (HUD blit group 0 #1, colour ARGB at +0x1C,
 * 0x80 = 1.0; yellow wizard 803D3D01). Normalised to its brightest channel. 0 when there is none (no panel yet). */
static int hud_player_tint(int port, float out[3]) {
    uint32_t b = RD32(0xBCD860u + (uint32_t)port * 24u + 4u);
    if (!b || b >= 0x4000000u) return 0;
    uint32_t c = RD32(b + 0x1C);
    float r = (float)((c >> 16) & 0xFF), g = (float)((c >> 8) & 0xFF), bl = (float)(c & 0xFF);
    float m = r > g ? (r > bl ? r : bl) : (g > bl ? g : bl);
    if (m < 4.0f) return 0;
    out[0] = r / m; out[1] = g / m; out[2] = bl / m;
    return 1;
}

/* Turbo arc: the lit arc grows from the middle of the top toward both ends. Each half of the path is 100 art pixels
 * of top, a corner (78 along the path, 48 in u) and a side (50 along the path, 13 in u); the fraction is taken along
 * the path. Returns the lit half-width in art pixels (0..161). */
static float hud_arc_half(float frac) {
    static const float len[3] = { 100.f, 78.f, 50.f }, du[3] = { 100.f, 48.f, 13.f };
    float d = (frac < 0 ? 0 : frac > 1 ? 1 : frac) * 228.0f, u = 0;
    for (int i = 0; i < 3; i++) {
        if (d < len[i]) return u + du[i] * d / len[i];
        d -= len[i]; u += du[i];
    }
    return HUD_ARC_UW * 0.5f;
}

static float hud_panel_cx(int port) {
    static const float kU[4] = { 2.0f, 352.0f, 902.0f, 1252.0f };
    if (!g_hud.ready || !g_hud.own) return INVUI_COL_X0 + (float)port * INVUI_COL_STRIDE + INVUI_COL_STRIDE * 0.5f;   /* the game's own panels */
    if (goth_now()) return g_goth.cx[port & 3];
    return g_hud_off[port & 3] + HUD_X0 + (kU[port & 3] + HUD_PANEL_U * 0.5f) * HUD_U2X;
}
/* The wheel's centre line: over the panel as ever; with the Gothic HUD under a top corner's panel (ports 0, 1) and
 * over a bottom corner's (ports 2, 3). r = the ring's radius with its icons. */
static float hud_wheel_cy(int port, float cy, float r) {
    if (!goth_now()) return cy;
    return g_goth.upper[port & 3] ? g_goth.bot[port & 3] + r * 1.22f + 16.0f : g_goth.top[port & 3] - r * 1.22f - 16.0f;   /* the parchment is wider than the ring */
}
static int hud_wheel_below(int port) { return goth_now() && g_goth.upper[port & 3]; }
/* The same for the tray of running power-ups: iy = the icons' top. */
static float hud_tray_y(int port, float iy, float isz) {
    if (!goth_now()) return iy;
    return g_goth.upper[port & 3] ? g_goth.bot[port & 3] + 3.0f : g_goth.top[port & 3] - isz - 3.0f;
}

static void hud_dump(void) {
    for (size_t g = 0; g < sizeof kHudBlits / sizeof kHudBlits[0]; g++)
        for (uint32_t i = 0; i < kHudBlits[g].n; i++) {
            uint32_t b = RD32(kHudBlits[g].base + i * 4u);
            if (!b) continue;
            LOG("[hud] blit g%u.%u %08X flags %08X tex %08X x %d y %d z %d w %u h %u col %08X\n", (unsigned)g, (unsigned)i, b, RD32(b),
                RD32(b + 4), (int16_t)RD16(b + 8), (int16_t)RD16(b + 0xA), (int)RD32(b + 0xC), RD16(b + 0x10), RD16(b + 0x12),
                RD32(b + 0x1C));
        }
}

/* Radar in the bar's centre section (the stone under the skull), turned like the screen: up = the way the camera
 * looks. World positions (y up, floor = x/z): players +0x44, enemies (64 slots at 0xBD4D80, stride 0x394, type +0
 * 0xFFFFFFFF = never used, +0xB4 state: 1..7 = in play, 0 = left over from an earlier level, 8 = dying) +0x34, items
 * (list [0xBD48F8], count [0xBD4ACC], stride 0xF0, +0xC4 == -1 = unused, bit 15 = locked or hidden pad (8000 / C000),
 * type [[item]] 9 = exit) +0x44. Camera = render camera 0 (0xBEB5E0): right +0x04, forward +0x24 (as the
 * floor stains in gpu_d3d11.c). Centred on the joined players; exits further away sit on the rim, pointing the way.
 * Optional: GT_RADAR=1 (launcher checkbox Radar) turns it on, GT_RADARRANGE = world units from the centre to the rim (default 40). */
static float hud_f32(uint32_t a) { uint32_t v = RD32(a); float f; memcpy(&f, &v, 4); return f; }

/* The height the joined players stand at (gpu_d3d11.c, ground mist). 0 = nobody plays. */
int hud_players_floor(float *y) {
    int n = 0; *y = 0;
    for (int port = 0; port < 4; port++) {
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        if (!RD32(pl + OFF_PL_JOINED)) continue;
        *y += hud_f32(pl + 0x48); n++;
    }
    if (n) *y /= n;
    return n > 0 && *y == *y;
}

static void hud_radar(const int active[4]) {
    static int on = -1, gen; static float range;
    if (on < 0 || gen != g_rs_gen) {
        gen = g_rs_gen;
        const char *e = getenv("GT_RADAR"); on = e && *e == '1';
        e = getenv("GT_RADARRANGE"); range = e ? (float)atof(e) : 40.0f;
        if (!(range > 1.0f)) range = 40.0f;
    }
    if (!on) return;
    float cx = 0, cz = 0; int np = 0;
    for (int port = 0; port < 4; port++) {
        if (!active[port]) continue;
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        cx += hud_f32(pl + 0x44); cz += hud_f32(pl + 0x4C); np++;
    }
    if (!np) return;
    cx /= np; cz /= np;
    float rx = hud_f32(0xBEB5E4u), rz = hud_f32(0xBEB5ECu), fx = hud_f32(0xBEB604u), fz = hud_f32(0xBEB60Cu);
    float rl = sqrtf(rx * rx + rz * rz), fl = sqrtf(fx * fx + fz * fz);
    if (!(rl > 1e-3f) || !(fl > 1e-3f)) return;
    rx /= rl; rz /= rl; fx /= fl; fz /= fl;
    const float vy_k = HUD_H / 288.0f;
    float ox = HUD_X0 + 802.0f * HUD_U2X, oy = HUD_Y0 + 176.0f * vy_k, rad = 70.0f * HUD_U2X;
    float k = rad / range;
    draw_disc(ox, oy, rad, 0.0f, 0.04f, 0.02f, 0.07f, 0.55f);                         /* darker stone */
    draw_disc(ox, oy, rad * 0.5f, 0.35f, 0.75f, 0.70f, 0.85f, 0.18f);                 /* half-range ring */
    draw_disc(ox, oy, rad, 0.8f, 0.78f, 0.78f, 0.84f, 0.75f);                         /* silver rim */
    #define RADAR_XY(wx, wz, outx, outy) do { float dx_ = (wx) - cx, dz_ = (wz) - cz; \
        outx = ox + (dx_ * rx + dz_ * rz) * k; outy = oy - (dx_ * fx + dz_ * fz) * k; } while (0)
    /* exits: gold, pinned to the rim when out of range */
    uint32_t it = RD32(0xBD48F8u); int n = (int)RD32(0xBD4ACCu);
    if (it && it < 0x4000000u && n > 0 && n < 4096) {
        float pulse = 0.75f + 0.25f * sinf((float)g_frame_id * 0.12f);
        for (int i = 0; i < n; i++, it += 0xF0) {
            if (RD16(it + 0xC4) & 0x8000) continue;                  /* unused, locked or hidden */
            uint32_t d = RD32(it);
            if (!d || d >= 0x4000000u || RD32(d) != 9) continue;
            float x, y; RADAR_XY(hud_f32(it + 0x44), hud_f32(it + 0x4C), x, y);
            float ddx = x - ox, ddy = y - oy, dl = sqrtf(ddx * ddx + ddy * ddy), lim = rad - 2.2f;
            if (dl > lim) { x = ox + ddx / dl * lim; y = oy + ddy / dl * lim; }
            draw_disc(x, y, 2.4f, 0.0f, 1.00f, 0.82f, 0.25f, pulse);
            draw_disc(x, y, 2.4f, 0.5f, 0.35f, 0.20f, 0.02f, 0.9f);
        }
    }
    {   static int lg = -1; if (lg < 0) lg = getenv("GT_RADARLOG") != NULL;   /* GT_RADARLOG=1: dump the slots */
        if (lg && g_frame_id % 300 == 0) {
            for (int i = 0; i < 64; i++) {
                uint32_t en = 0xBD4D80u + (uint32_t)i * 0x394u;
                if (!RD32(en)) continue;
                LOG("[radar] f%u slot %d w0 %X w4 %X w8 %X b4 %X b8 %X pos %.1f %.1f %.1f\n", g_frame_id, i, RD32(en), RD32(en + 4), RD32(en + 8),
                    RD32(en + 0xB4), RD32(en + 0xB8), hud_f32(en + 0x34), hud_f32(en + 0x38), hud_f32(en + 0x3C));
            }
            uint32_t q = RD32(0xBD48F8u); int m = (int)RD32(0xBD4ACCu);
            for (int i = 0; q && i < m && i < 4096; i++, q += 0xF0)
                if ((int16_t)RD16(q + 0xC4) != -1 && RD32(RD32(q)) == 9)
                    LOG("[radar] f%u exit num %04X c4 %04X\n", g_frame_id, RD16(q + 0xDC), RD16(q + 0xC4));
        }
    }
    /* enemies: small red dots, in range only */
    for (int i = 0; i < 64; i++) {
        uint32_t en = 0xBD4D80u + (uint32_t)i * 0x394u;
        uint32_t st = RD32(en + 0xB4u);
        if (RD32(en) == 0 || RD32(en) == 0xFFFFFFFFu || st < 1 || st > 7) continue;
        float x, y; RADAR_XY(hud_f32(en + 0x34), hud_f32(en + 0x3C), x, y);
        float ddx = x - ox, ddy = y - oy;
        if (ddx * ddx + ddy * ddy > (rad - 1.5f) * (rad - 1.5f)) continue;
        draw_disc(x, y, 1.3f, 0.0f, 0.95f, 0.18f, 0.12f, 0.9f);
    }
    /* players last, in their character's colour */
    for (int port = 0; port < 4; port++) {
        if (!active[port]) continue;
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        float c[3] = { 1.0f, 1.0f, 1.0f }; hud_player_tint(port, c);
        float x, y; RADAR_XY(hud_f32(pl + 0x44), hud_f32(pl + 0x4C), x, y);
        draw_disc(x, y, 2.6f, 0.0f, c[0], c[1], c[2], 1.0f);
        draw_disc(x, y, 2.6f, 0.6f, 1.0f, 1.0f, 1.0f, 0.95f);
    }
    #undef RADAR_XY
}

/* The bar's centre section (stone under the skull): in a boss fight the boss's health as a red ring; else the radar
 * (GT_RADAR=1) or the level title with the party's runestones and shards (hud_level).
 * The boss is the critter whose AI (CritterBossAI 39870, hle.c) ran in the last half second, while its state (+8)
 * is not 0 and its health (+0x4B0) above 0; the ring's full value is the most health seen for that critter. */
uint32_t g_boss_critter; double g_boss_seen;
char g_level_file[16]; int g_level_epoch;

static void hud_centre_text(const char *s, float cx, float y, float size, float maxw, float r, float g, float b) {
    float w = hud_text_w(s, size);
    if (w > maxw) size *= maxw / w;
    hud_text(s, cx, y, size, 1, r, g, b, 1.0f);
}

static int hud_boss_live(void) {
    double now = sched_now_100ns() / 1e7;
    uint32_t cr = g_boss_critter;
    if (!cr || cr >= 0x4000000u || now - g_boss_seen > 0.5 || RD32(cr + 8) == 0) return 0;
    float hp = hud_f32(cr + 0x4B0);
    return hp > 0.0f && hp <= 1e7f;
}
static int hud_boss(void) {
    static uint32_t who; static float full;
    double now = sched_now_100ns() / 1e7;
    uint32_t cr = g_boss_critter;
    if (!cr || cr >= 0x4000000u || now - g_boss_seen > 0.5 || RD32(cr + 8) == 0) return 0;
    float hp = hud_f32(cr + 0x4B0);
    if (!(hp > 0.0f) || hp > 1e7f) return 0;
    if (cr != who) { who = cr; full = 0; }
    if (hp > full) full = hp;
    float frac = hp / full;
    const float vk = HUD_H / 288.0f;
    float ox = HUD_X0 + 802.0f * HUD_U2X, oy = HUD_Y0 + 186.0f * vk, rad = 56.0f * HUD_U2X;
    hud_centre_text("BOSS", ox, HUD_Y0 + 100.0f * vk, 15.0f * HUD_K, 60.0f * HUD_U2X * 1.6f, 0.86f, 0.66f, 0.36f);
    draw_disc(ox, oy, rad, 0.0f, 0.06f, 0.01f, 0.02f, 0.60f);
    draw_disc(ox, oy, rad, 4.0f, 0.25f, 0.05f, 0.05f, 0.85f);                       /* empty track */
    float pulse = frac < 0.25f ? 0.75f + 0.25f * sinf((float)g_frame_id * 0.25f) : 1.0f;
    draw_arc(ox, oy, rad, 4.0f, frac, 0.95f * pulse, 0.12f, 0.08f, 1.0f);           /* what is left */
    char buf[8]; snprintf(buf, sizeof buf, "%d%%", (int)(frac * 100.0f + 0.5f));
    g_hud_xs = 0.78f;
    float ts = 21.0f * HUD_K;
    hud_text(buf, ox, oy - ts * 0.55f, ts, 1, 1.00f, 0.96f, 0.88f, 1.0f);
    g_hud_xs = 1.0f;
    return 1;
}

/* Level title on the players' name row, then the party's runestones and shards (the game's PlayerHasRune 85CA0 /
 * PlayerHasShard 85E20 with player -1: every active player's bits OR'd, so co-op shows what the group has). Each player
 * keeps them per character slot (+0xC) at +0xF3A (runes) / +0xF38 (shards) + slot * 0x254, plus +0x366E / +0x366C for
 * the current game. Shown in the levels and in the Tower. */
/* Centre box contents (GT_HUDTOP / GT_HUDLEFT / GT_HUDRIGHT, user choice in RECOMP SETTINGS > GAMEPLAY): a top line
 * and two numbers, as many as fit. Kills = enemies of this level that went into their dying state (slot +0xB4 from
 * 1..7 to 8); time = this level's time without pauses. */
enum { BOX_OFF, BOX_RUNES, BOX_SHARDS, BOX_KILLS, BOX_TIME, BOX_GOLD };
static int g_box_kills; static double g_box_time;
static void hud_box_track(void) {
    static uint8_t prev[64]; static int epoch = -1; static double last;
    double now = sched_now_100ns() / 1e7;
    if (epoch != g_level_epoch) { epoch = g_level_epoch; g_box_kills = 0; g_box_time = 0; memset(prev, 0, sizeof prev); last = now; }
    if (RD32(VA_GAME_MODE) == 0x4010u && !RD32(VA_PAUSED) && now - last < 0.5) g_box_time += now - last;
    last = now;
    for (int i = 0; i < 64; i++) {
        uint32_t en = 0xBD4D80u + (uint32_t)i * 0x394u;
        uint32_t t = RD32(en), st = t && t != 0xFFFFFFFFu ? RD32(en + 0xB4u) : 0;
        if (st == 8 && prev[i] >= 1 && prev[i] <= 7) g_box_kills++;
        prev[i] = (uint8_t)(st < 255 ? st : 0);
    }
}
static int box_pick(const char *key, int def) {
    const char *e = getenv(key);
    if (!e || !*e) return def;
    static const char *k[] = { "off", "runes", "shards", "kills", "time", "gold" };
    for (int i = 0; i < 6; i++) if (!strcmp(e, k[i])) return i;
    return def;
}
/* The HUD's language: the game's (GT_LANG, needs the European disc), else the one of our own pages (GT_UILANG). */
static int hud_lang(void) {
    extern const char *lang_code(void);
    const char *c = lang_code();
    return c ? (*c == 'f' ? 1 : 2) : g_det ? 0 : ui_lang();
}
static void hud_level(const int active[4]) {
    const float cx = HUD_X0 + 802.0f * HUD_U2X, maxw = 160.0f * HUD_U2X, y0 = HUD_Y0;
    static int gen = -1, top, side[2];
    if (gen != g_rs_gen) { gen = g_rs_gen; const char *e = getenv("GT_HUDTOP"); top = !(e && *e == '0');
        side[0] = box_pick("GT_HUDLEFT", BOX_RUNES); side[1] = box_pick("GT_HUDRIGHT", BOX_SHARDS); }
    char buf[16];
    if (top && g_hud.lvname[0] && g_hud.lv_epoch == g_level_epoch) {
        extern int lang_latin1(const char *, char *, int);
        static char from[40], name[80];                       /* the level's name in the game's language */
        if (strcmp(from, g_hud.lvname)) { snprintf(from, sizeof from, "%s", g_hud.lvname); if (!lang_latin1(from, name, sizeof name)) snprintf(name, sizeof name, "%s", from); }
        float sz = 22.0f * HUD_K, w = hud_text_w(name, sz);   /* GitHub #12: 30 was large and distracting */
        if (w > maxw) sz *= maxw / w;
        hud_text(name, cx, y0 + 43.0f * HUD_K - sz * 0.52f, sz, 1, 1.00f, 0.88f, 0.66f, 1.0f);
    }
    uint32_t runes = 0, shards = 0; int gold = 0;
    for (int port = 0; port < 4; port++) {
        if (!active[port]) continue;
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE, slot = RD32(pl + 0xC) * 0x254u;
        gold += (int)RD32(pl + OFF_PL_GOLD);
        if (RD32(pl + 0xC) > 15) continue;
        runes |= RD16(pl + 0xF3A + slot) | RD16(pl + 0x366E);
        shards |= RD16(pl + 0xF38 + slot) | RD16(pl + 0x366C);
    }
    static const char *const kLabs[3][6] = { { "", "RUNES", "SHARDS", "KILLS", "TIME", "GOLD" }, { "", "RUNES", "TESSONS", "TU\xC9S", "TEMPS", "OR" },
                                             { "", "RUNEN", "SCHERBEN", "BESIEGT", "ZEIT", "GOLD" } };
    const char *const *kLab = kLabs[hud_lang()];
    int n = (side[0] != BOX_OFF) + (side[1] != BOX_OFF), k = 0;
    for (int i = 0; i < 2; i++) {
        int what = side[i];
        if (what == BOX_OFF) continue;
        float x = n == 1 ? cx : cx + (k++ ? 46.0f : -46.0f) * HUD_U2X;
        switch (what) {
        case BOX_RUNES: snprintf(buf, sizeof buf, "%d", __builtin_popcount(runes)); break;
        case BOX_SHARDS: snprintf(buf, sizeof buf, "%d", __builtin_popcount(shards)); break;
        case BOX_KILLS: snprintf(buf, sizeof buf, "%d", g_box_kills); break;
        case BOX_TIME: { int t = (int)g_box_time; snprintf(buf, sizeof buf, "%d:%02d", t / 60, t % 60); break; }
        default: snprintf(buf, sizeof buf, "%d", gold); break;
        }
        g_hud_xs = 0.60f;                                     /* the GOLD / LEVEL columns' lettering */
        float lw = hud_text_w(kLab[what], 17.0f * HUD_K), lmax = 78.0f * HUD_U2X;      /* a gap between the two */
        if (n > 1 && lw > lmax) g_hud_xs *= lmax / lw;
        hud_text(kLab[what], x, y0 + 58.4f * HUD_K, 17.0f * HUD_K, 1, 0.86f, 0.66f, 0.36f, 1.0f);
        float ts = 21.0f * HUD_K; g_hud_xs = 0.78f;
        float w = hud_text_w(buf, ts), mw = (n == 1 ? 150.0f : 84.0f) * HUD_U2X;   /* only what fits in its column */
        if (w > mw) ts *= mw / w;
        hud_text(buf, x, y0 + 72.8f * HUD_K, ts, 1, 1.00f, 0.96f, 0.88f, 1.0f);
        g_hud_xs = 1.0f;
    }
}

/* =========================================================================
 * Gothic HUD: one compact panel per joined player in a fixed corner of the visible picture (port 0 top left, 1 top
 * right, 2 bottom left, 3 bottom right; a corner without a player stays empty). A red health orb at the outer edge,
 * a smaller violet turbo orb, a plate with player number, class, level, gold and experience, a plate with potions
 * and keys. Art: <hud dir>/gothic (tools/make_gothic_hud.py), drawn for a left corner and mirrored for the right;
 * texts and numbers are never mirrored. The liquid is the pixel shader's mode 7, under the panel picture.
 * Only the player panels: the centre piece (level name, runes, shards, radar, boss bar, captions) is draw_hud's and
 * stays as it is. Used only while a 3D scene runs and nobody shops; every other screen keeps the Classic panels.
 * Layout numbers are panel units (430 x 170, at 1080 lines one unit = one pixel), the same as in the art script. */
#define GOTH_W 430.0f
#define GOTH_H 170.0f
#define GOTH_PAD 8.0f   /* V2's picture is this much bigger on every side: thorns stick out (tools/make_hud_v2.py PAD) */
static struct {
    int style, liquid, low, gen; float scale, alpha;
} g_goth_cfg = { -1, 1, 1, 0, 1.0f, 1.0f };
static struct { float hp, turbo, f_pot, f_key, f_lv, f_turbo, f_hurt; int pot, key, lv, el, el_used; float last_turbo, last_hp; int init; } g_goth_pl[4];

static void goth_cfg(void) {
    if (g_goth_cfg.style >= 0 && g_goth_cfg.gen == g_rs_gen) return;
    g_goth_cfg.gen = g_rs_gen;
    const char *e = getenv("GT_HUDSTYLE"); g_goth_cfg.style = !e || !*e ? 2 : *e == 'c' || *e == '0' ? 0 : *e == 'v' && e[1] == '1' ? 1 : 2;   /* 0 "classic", 1 "v1", 2 Gothic V2 (default) */
    e = getenv("GT_HUDSCALE"); g_goth_cfg.scale = e && atoi(e) >= 50 && atoi(e) <= 200 ? (float)atoi(e) / 100.0f : 1.0f;
    e = getenv("GT_HUDALPHA"); g_goth_cfg.alpha = e && atoi(e) >= 20 && atoi(e) <= 100 ? (float)atoi(e) / 100.0f : 1.0f;
    e = getenv("GT_HUDLIQUID"); g_goth_cfg.liquid = !(e && *e == '0');
    e = getenv("GT_HUDLOW"); g_goth_cfg.low = !(e && *e == '0');
}
static int g_goth_menu;   /* draw_hud: this frame's Gothic panels are on a shop / menu screen (draw_hud_gothic places them) */
static int goth_ready(void) { return goth_v1() || goth_v2(); }

static void goth_tex(ID3D11ShaderResourceView *srv, float vx, float vy, float vw, float vh, int flip, float r, float g, float b, float a) {
    push_quad_px(srv, to_px_x(vx), to_px_y(vy), to_px_x(vx + vw), to_px_y(vy + vh), flip ? 1.f : 0.f, 0.f, flip ? 0.f : 1.f, 1.f, r, g, b, a, 0.f, 0.f, 0.f, 0.f);
}
static void goth_orb(float cx, float cy, float rad, float fill, float t, float glow, float r, float g, float b, float a) {
    push_quad_px(NULL, to_px_x(cx - rad), to_px_y(cy - rad), to_px_x(cx + rad), to_px_y(cy + rad), 0.f, 0.f, 1.f, 1.f, r, g, b, a, 7.f, fill, t, glow);
}
static void goth_glow(float cx, float cy, float rad, float r, float g, float b, float a) {
    push_quad_px(NULL, to_px_x(cx - rad), to_px_y(cy - rad), to_px_x(cx + rad), to_px_y(cy + rad), 0.f, 0.f, 1.f, 1.f, r, g, b, a, 8.f, 0.f, 0.f, 0.f);
}

/* Gothic V2: the magic around a potion (HUDs/Gothic V2/fx_*.png, added as light), frame t * fps of its 16 pictures. */
static void goth_fx(int el, float vx, float vy, float vw, float vh, float t, float fps, float a) {
    push_quad_px(g_hud.v2_fx[el], to_px_x(vx), to_px_y(vy), to_px_x(vx + vw), to_px_y(vy + vh), 0.f, 0.f, 1.f, 1.f, 1.f, 1.f, 1.f, a, 9.f, fmodf(t * fps, 16.0f), 0.f, 0.f);
}
/* The potion the player's next throw uses: 0 fire, 1 lightning, 2 light, 3 acid. The game keeps the kinds in the
 * order they were picked up and takes the last (724xx); kind 0 = "any": start_magic (67740) then takes the next of
 * the four from its own counter. */
static int goth_next_potion(uint32_t pl, int n) {
    uint32_t t = n > 0 ? RD32(pl + OFF_PL_POTIONTYPE + (uint32_t)((n > 9 ? 9 : n) - 1) * 4u) & 15u : 0;
    if (!t) t = (RD32(0x136A68u) & 3u) + 1u;
    return t > 4 ? 0 : (int)t - 1;
}

static void draw_hud_gothic(const int active[4]) {
    const int v2 = goth_v2() && (g_goth_cfg.style == 2 || !goth_v1());
    static const float kBadge[4][3] = { { 0.62f, 0.09f, 0.09f }, { 0.74f, 0.56f, 0.06f }, { 0.11f, 0.27f, 0.68f }, { 0.12f, 0.50f, 0.15f } };
    static double t_last; static float t_anim;
    struct timespec ts; timespec_get(&ts, TIME_UTC);
    double now = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
    float dt = t_last > 0 && now > t_last && now - t_last < 0.25 ? (float)(now - t_last) : 0.016f;
    t_last = now;
    if (g_goth_cfg.liquid) t_anim = fmodf(t_anim + dt, 600.0f);
    if (g_ui.scale <= 0) return;
    const float k0 = 480.0f / 1080.0f, A = g_goth_cfg.alpha;
    float k = k0 * 0.84f * g_goth_cfg.scale;   /* 100% = 361 x 143 pixels at 1080 lines (user: a little smaller) */
    const float L = (0.0f - g_ui.ox) / g_ui.scale, R = ((float)g_ui.bb_w - g_ui.ox) / g_ui.scale;
    const float T = (0.0f - g_ui.oy) / g_ui.scale, B = ((float)g_ui.bb_h - g_ui.oy) / g_ui.scale;
    const float mx = 14.0f * k0, my = 8.0f * k0;   /* close to the corner, clear of the boss bar in the middle */
    g_goth.frame = g_frame_id;
    if (g_goth_menu) {
        /* Shop and level-end screens: the game's frames end at about line 401 of 480 (measured); the panels go into
         * the band under them, player 1 bottom left, player 2 bottom right, made smaller if the band is lower than
         * the panel (at 16:9 about 87% of the 130% size), never below half the size. */
        g_hud_menu_frame = g_frame_id;
        float kfit = (B - 402.0f - 2.0f * my) / GOTH_H;
        if (kfit < k) k = kfit > k * 0.5f ? kfit : k * 0.5f;
    }
    /* Tests only: GT_HUDFAKE=1 fills the empty corners with the first player's data (layout of four panels with one
     * pad), GT_HUDCORNER=n moves every player n corners on (player 1 in a bottom corner), GT_HUDHPTEST=percent shows
     * that much health. */
    static int fake = -1, shift, hptest;
    if (fake < 0) { const char *e = getenv("GT_HUDFAKE"); fake = e && *e == '1'; e = getenv("GT_HUDCORNER"); shift = e ? atoi(e) & 3 : 0; e = getenv("GT_HUDHPTEST"); hptest = e ? atoi(e) : -1; }
    int first = -1;
    for (int port = 3; port >= 0; port--) if (active[port]) first = port;
    for (int port = 0; port < 4; port++) {
        int nth = 0;   /* menus: bottom corners, the first playing player left, the second right (ports 0 and 2 too) */
        for (int q = 0; q < port; q++) nth += active[q] != 0;
        int corner = g_goth_menu ? 2 + (nth & 1) : (port + shift) & 3;
        if (!active[port] && !(fake && first >= 0)) { g_goth_pl[port].init = 0; continue; }
        uint32_t pl = VA_PLAYERS + (uint32_t)(active[port] ? port : first) * PLAYER_STRIDE;
        int mir = corner & 1;
        float x0 = L + mx, x1 = R - mx, y0 = corner < 2 ? T + my : B - my - GOTH_H * k;
        #define GX(u)       (mir ? x1 - (u) * k : x0 + (u) * k)                       /* a point: mirrored on the right side */
        #define GT(u, a, b) (mir ? x1 - ((a) + (b) - (u)) * k : x0 + (u) * k)          /* a left edge inside the text area a..b: kept left to right */
        #define GY(v)       (y0 + (v) * k)
        g_goth.cx[port] = mir ? x1 - GOTH_W * 0.5f * k : x0 + GOTH_W * 0.5f * k;
        g_goth.top[port] = y0; g_goth.bot[port] = y0 + GOTH_H * k; g_goth.upper[port] = corner < 2;

        /* live values */
        uint32_t hb = RD32(pl + OFF_PL_HEALTH), tb = RD32(pl + OFF_PL_TURBO_SHOWN);
        float hp, turbo; memcpy(&hp, &hb, 4); memcpy(&turbo, &tb, 4);
        float hmax = hud_max_health(pl);
        if (hptest >= 0) hp = hmax * (float)hptest / 100.0f;
        int gold = (int)RD32(pl + OFF_PL_GOLD), lv = (int)RD32(pl + OFF_PL_LV);
        {   /* GT_HUDTESTITEMS=keys,potions[,kind] (test aid): sets the counts every frame, and every potion's kind (0 = any) */
            static int ti = -1, tk, tp, tt = -1; if (ti < 0) { const char *e = getenv("GT_HUDTESTITEMS"); ti = e && sscanf(e, "%d,%d,%d", &tk, &tp, &tt) >= 2; }
            if (ti) { WR32(pl + OFF_PL_KEYS, (uint32_t)tk); WR32(pl + OFF_PL_NUMPOTIONS, (uint32_t)tp); for (uint32_t i = 0; i < 9 && tt >= 0; i++) WR32(pl + OFF_PL_POTIONTYPE + i * 4u, (uint32_t)tt); }
        }
        int pot = (int)RD32(pl + OFF_PL_NUMPOTIONS), key = (int)RD32(pl + OFF_PL_KEYS);
        uint32_t xp = RD32(pl + 0x3664u), xa = hud_exp_need(lv), xb = hud_exp_need(lv + 1);
        float xfr = lv >= 99 ? 1.0f : xp <= xa || xb <= xa ? 0.0f : (float)(xp - xa) / (float)(xb - xa);
        { static int xt = -2; if (xt == -2) { const char *e = getenv("GT_HUDXPTEST"); xt = e ? atoi(e) : -1; } if (xt >= 0) xfr = (float)xt / 100.0f; }
        if (xfr > 1) xfr = 1;
        float hfr = hmax > 1 ? hp / hmax : 0; if (hfr < 0) hfr = 0; if (hfr > 1) hfr = 1;      /* health above the level's maximum: a full orb, the number exact */
        float tfr = turbo * 0.01f; if (tfr < 0) tfr = 0; if (tfr > 1) tfr = 1;
        typeof(g_goth_pl[0]) *st = &g_goth_pl[port];
        if (!st->init) { st->init = 1; st->hp = hfr; st->turbo = tfr; st->pot = pot; st->key = key; st->lv = lv; st->last_turbo = turbo; st->last_hp = hp; st->f_pot = st->f_key = st->f_lv = st->f_turbo = st->f_hurt = 0; }
        int el = goth_next_potion(pl, pot);
        { static int et = -2; if (et == -2) { const char *e = getenv("GT_HUDPOTTEST"); et = e ? atoi(e) : -1; } if (et >= 0) el = (et + port) & 3; }   /* test aid: kind shown */
        if (pot != st->pot) { st->f_pot = 1; st->el_used = pot < st->pot ? st->el : el; st->pot = pot; }   /* the flash has the colour of the potion that was thrown */
        st->el = el;
        if (key != st->key) { st->f_key = 1; st->key = key; }
        if (lv > st->lv) st->f_lv = 1;
        st->lv = lv;
        if (turbo < st->last_turbo - 8.0f) st->f_turbo = 1;                                  /* a turbo attack spent it */
        if (hp < st->last_hp - 0.5f) st->f_hurt = 1;
        st->last_turbo = turbo; st->last_hp = hp;
        float ease = dt * 7.0f; if (ease > 1) ease = 1;
        st->hp += (hfr - st->hp) * ease; st->turbo += (tfr - st->turbo) * ease;
        st->f_pot -= dt * 1.6f; st->f_key -= dt * 1.6f; st->f_lv -= dt * 0.8f; st->f_turbo -= dt * 2.5f; st->f_hurt -= dt * 3.0f;
        if (st->f_pot < 0) st->f_pot = 0; if (st->f_key < 0) st->f_key = 0; if (st->f_lv < 0) st->f_lv = 0; if (st->f_turbo < 0) st->f_turbo = 0; if (st->f_hurt < 0) st->f_hurt = 0;
        int low = g_goth_cfg.low && hmax > 1 && hp < hmax * 0.25f;                           /* a quarter of the level's maximum */
        float pulse = low ? 0.5f + 0.5f * sinf(t_anim * 6.0f) : 0.0f;

        /* 1: glow behind the health orb when low, 2-4: the liquids, 5-7: the panel picture (glass, iron, skull) */
        float hx = GX(66.0f), hy = GY(70.0f), tx = GX(140.0f), ty = GY(112.0f);
        if (low) goth_glow(hx, hy, 86.0f * k, 0.95f, 0.08f, 0.05f, A * (0.30f + 0.35f * pulse));
        if (st->turbo > 0.995f) goth_glow(tx, ty, 46.0f * k, 1.00f, 0.25f, 0.12f, A * (0.22f + 0.14f * sinf(t_anim * 2.4f)));
        goth_orb(hx, hy, 52.6f * k, st->hp, t_anim, 0.55f * pulse + 0.6f * st->f_hurt, 0.80f, 0.06f, 0.07f, A);
        /* the turbo's colour as the Classic arc: green, yellow from 40%, red when full (the game's meter levels 0.4 / 0.99) */
        float tc[3] = { 0.22f, 0.82f, 0.18f };
        {
            static const float kY[3] = { 0.96f, 0.80f, 0.10f }, kR[3] = { 0.92f, 0.10f, 0.07f };
            float a = (st->turbo - 0.36f) / 0.08f, b = (st->turbo - 0.95f) / 0.04f;
            a = a < 0 ? 0 : a > 1 ? 1 : a; b = b < 0 ? 0 : b > 1 ? 1 : b;
            for (int i = 0; i < 3; i++) { tc[i] += (kY[i] - tc[i]) * a; tc[i] += (kR[i] - tc[i]) * b; }
        }
        goth_orb(tx, ty, 27.5f * k, st->turbo, t_anim * 1.3f + 2.0f, 0.9f * st->f_turbo + (st->turbo > 0.995f ? 0.18f : 0.0f), tc[0], tc[1], tc[2], A);
        if (v2) goth_tex(g_hud.v2_panel, (mir ? x1 - GOTH_W * k : x0) - GOTH_PAD * k, y0 - GOTH_PAD * k, (GOTH_W + 2 * GOTH_PAD) * k, (GOTH_H + 2 * GOTH_PAD) * k, mir, 1.f, 1.f, 1.f, A);
        else goth_tex(g_hud.g_panel, mir ? x1 - GOTH_W * k : x0, y0, GOTH_W * k, GOTH_H * k, mir, 1.f, 1.f, 1.f, A);
        if (low) for (int e = -1; e <= 1; e += 2)                                            /* the skull's eyes light up */
            goth_glow(GX(74.0f + e * 5.2f), GY(147.4f), 5.5f * k, 1.0f, 0.15f, 0.08f, A * (0.55f + 0.45f * pulse));

        /* 8: the health number */
        char buf[24];
        snprintf(buf, sizeof buf, "%d", hp > 0 ? (int)(hp + 0.5f) : 0);
        float hs = 46.0f * k, hw = hud_text_w(buf, hs), hwmax = 86.0f * k;
        if (hw > hwmax) hs *= hwmax / hw;
        hud_text(buf, hx, hy - hs * 0.52f, hs, 1, 1.00f, 0.97f, 0.90f, A);
        g_hud_xs = 0.80f;
        hud_text("MP", tx, ty - 23.0f * k * 0.52f, 23.0f * k, 1, 1.00f, 0.97f, 0.90f, A * 0.95f);
        g_hud_xs = 1.0f;

        /* 9: the information plate: badge, class, level / gold, experience */
        const float a0 = 182.0f, a1 = 414.0f;
        float bx = GT(184.0f, a0, a1);
        draw_round_rect(bx, GY(29.5f), 27.0f * k, 17.0f * k, 3.5f * k, kBadge[port][0], kBadge[port][1], kBadge[port][2], A);   /* the player's colour, whatever the corner */
        draw_round_border(bx, GY(29.5f), 27.0f * k, 17.0f * k, 3.5f * k, 0.9f * k, 0.86f, 0.80f, 0.62f, A * 0.9f);
        snprintf(buf, sizeof buf, "P%d", port + 1);
        g_hud_xs = 0.80f;
        hud_text(buf, bx + 13.5f * k, GY(38.0f) - 22.0f * k * 0.52f, 22.0f * k, 1, 1.00f, 0.97f, 0.90f, A);
        snprintf(buf, sizeof buf, "LV %02d", lv < 0 ? 0 : lv);
        float ls = 24.0f * k, lw = hud_text_w(buf, ls) * 0.80f;
        hud_text(buf, GT(402.0f, a0, a1) - lw, GY(38.0f) - ls * 0.52f, ls, 0, 0.84f, 0.80f, 0.72f, A);
        uint32_t ct = RD32(pl + OFF_PL_ALTTYPE); if (ct > 15) ct = RD32(pl + OFF_PL_TYPE); if (ct > 15) ct = 0;
        char pname[24];                                    /* the name the player chose; the class only while there is none */
        read_guest_cstr(pl + OFF_PL_NAME, pname, sizeof pname);
        if (!pname[0]) snprintf(pname, sizeof pname, "%s", kClassNames[ct]);
        for (char *q = pname + 1; *q; q++) *q = (char)tolower((unsigned char)*q);
        float cs = 26.0f * k, cw = hud_text_w(pname, cs) * 0.80f, cmax = (402.0f - 216.0f) * k - lw - 6.0f * k;
        if (cw > cmax) { g_hud_xs = 0.80f * cmax / cw; }
        hud_text(pname, GT(216.0f, a0, a1), GY(38.0f) - cs * 0.52f, cs, 0, 0.95f, 0.91f, 0.80f, A);
        g_hud_xs = 0.80f;
        /* the game's own item pictures (SHP_GOLD / SHP_POTION / SHP_KEY of its inventory and select files); ours when one is missing */
        ID3D11ShaderResourceView *i_gold = get_icon_srv("GOLD"), *i_pot = get_icon_srv("POTION"), *i_key = get_icon_srv("KEY");
        if (v2) { i_gold = g_hud.v2_coin; i_pot = g_hud.v2_pot[st->el]; i_key = g_hud.v2_key; }
        if (!i_gold) i_gold = g_hud.g_coin;
        if (!i_pot) i_pot = g_hud.g_potion;
        if (!i_key) i_key = g_hud.g_key;
        const float gs = v2 ? 25.0f : 20.0f;   /* V2's pile of coins is wider than V1's one coin */
        goth_tex(i_gold, GT(193.0f - gs * 0.5f, a0, a1), GY(66.0f - gs * 0.5f), gs * k, gs * k, 0, 1.f, 1.f, 1.f, A);
        snprintf(buf, sizeof buf, "%d", gold < 0 ? 0 : gold);
        hud_text(buf, GT(206.0f, a0, a1), GY(66.0f) - 27.0f * k * 0.52f, 27.0f * k, 0, 1.00f, 0.97f, 0.90f, A);
        snprintf(buf, sizeof buf, "%d%%", (int)(xfr * 100.0f + 0.001f));
        float ps = 24.0f * k, pw = hud_text_w(buf, ps) * 0.80f, xr = GT(402.0f, a0, a1);
        hud_text(buf, xr - pw, GY(66.0f) - ps * 0.52f, ps, 0, 1.00f, 0.97f, 0.90f, A);
        hud_text("XP", xr - pw - 5.0f * k - hud_text_w("XP", ps) * 0.80f, GY(66.0f) - ps * 0.52f, ps, 0, 0.98f, 0.76f, 0.26f, A);
        g_hud_xs = 1.0f;
        /* 10: the experience bar: dark ground, silver edge, golden fill; lit for a moment at a new level */
        float ex = GT(186.0f, a0, a1), ey = GY(81.0f), ew = 224.0f * k, eh = 6.4f * k;
        if (st->f_lv > 0) goth_glow(ex + ew * 0.5f, ey + eh * 0.5f, ew * 0.62f, 1.0f, 0.80f, 0.25f, A * 0.55f * st->f_lv);
        draw_round_rect(ex, ey, ew, eh, eh * 0.5f, 0.03f, 0.03f, 0.04f, A * 0.95f);
        if (xfr > 0.012f) draw_round_rect(ex + 0.8f * k, ey + 0.8f * k, (ew - 1.6f * k) * xfr, eh - 1.6f * k, (eh - 1.6f * k) * 0.5f,
                                          0.98f + 0.02f * st->f_lv, 0.74f + 0.22f * st->f_lv, 0.20f + 0.5f * st->f_lv, A);
        draw_round_border(ex, ey, ew, eh, eh * 0.5f, 0.8f * k, 0.70f, 0.72f, 0.76f, A * 0.9f);
        /* 11: potions and keys: always shown, dimmed at zero, lit when the count changes */
        const float i0 = 186.0f, i1 = 340.0f;
        for (int it = 0; it < 2; it++) {
            int n = it ? key : pot; float fl = it ? st->f_key : st->f_pot;
            float tx0 = 31.0f;
            float c = (n > 0 ? 1.0f : 0.42f) + 0.9f * fl, ix = GT(it ? 264.0f : 190.0f, i0, i1), isz = (v2 ? 33.0f : 27.0f) * k * (1.0f + 0.18f * fl);
            if (v2 && !it) {
                /* V2: the flask of the potion that is thrown next, its magic alive around and inside it */
                static const float kEl[4][3] = { { 1.00f, 0.36f, 0.08f }, { 0.25f, 0.55f, 1.00f }, { 1.00f, 0.82f, 0.28f }, { 0.35f, 1.00f, 0.18f } };
                static const float kFps[4] = { 14.0f, 16.0f, 10.0f, 11.0f };
                const float *q = kEl[st->el], *u = kEl[st->el_used], t = t_anim + 1.7f * (float)port;
                const float ks = 0.85f * k;   /* the flask, cork to foot, stays inside the frame of its box, also while it flashes (user); its magic is as much smaller */
                float cx = ix + 13.0f * k, cy = GY(122.3f), sz = 40.0f * ks * (1.0f + 0.06f * fl);
                if (n > 0) {
                    goth_glow(cx, cy + 2.0f * ks, (31.0f + 3.0f * sinf(t * 2.6f)) * ks, q[0], q[1], q[2], A * (0.60f + 0.14f * sinf(t * 3.7f)));
                    /* fire and acid rise from the foot of the flask, lightning and light are around its belly */
                    float w = (st->el == 0 ? 64.0f : st->el == 3 ? 62.0f : st->el == 1 ? 54.0f : 66.0f) * ks * (1.0f + 0.35f * fl);
                    float y = st->el == 0 ? cy + 22.0f * ks - w : st->el == 3 ? cy + 20.0f * ks - w : cy + 3.0f * ks - w * 0.5f;
                    goth_fx(st->el, cx - w * 0.5f, y, w, w, t, kFps[st->el], A);
                }
                if (fl > 0) goth_glow(cx, cy, (30.0f + 14.0f * (1.0f - fl)) * k, u[0], u[1], u[2], A * 0.9f * fl);
                goth_tex(i_pot, cx - sz * 0.5f, cy - sz * 0.5f, sz, sz, 0, c, c, c, A * (n > 0 ? 1.0f : 0.75f));
                if (n > 0) {   /* the liquid: the same magic, small, over the belly of the flask */
                    float w = 24.0f * ks;
                    goth_fx(st->el, cx - w * 0.5f, cy + 14.5f * ks - w, w, w, t + 0.43f, kFps[st->el] * 0.8f, A * 0.55f);
                }
                tx0 = 33.0f;
            } else {
                if (fl > 0) goth_glow(ix + 13.5f * k, GY(122.0f), 26.0f * k, it ? 1.0f : 0.35f, it ? 0.80f : 0.70f, it ? 0.25f : 1.0f, A * 0.6f * fl);
                goth_tex(it ? i_key : i_pot, ix + (27.0f * k - isz) * 0.5f, GY(122.0f) - isz * 0.5f, isz, isz, 0, c, c, c, A * (n > 0 ? 1.0f : 0.75f));
            }
            snprintf(buf, sizeof buf, "%d", n < 0 ? 0 : n);
            g_hud_xs = 0.82f;
            hud_text(buf, ix + tx0 * k, GY(122.0f) - 34.0f * k * 0.52f, 34.0f * k, 0, 1.00f, 0.97f, 0.90f, A * (n > 0 ? 1.0f : 0.70f));
            g_hud_xs = 1.0f;
        }
        #undef GX
        #undef GT
        #undef GY
    }
}

static void draw_hud(void) {
    static const float kPanelU[4] = { 2.0f, 352.0f, 902.0f, 1252.0f };          /* ports 0..3, left to right */
    static const float kEdgeU[6] = { 0.0f, 352.0f, 702.0f, 902.0f, 1252.0f, HUD_REF_W };   /* slices: P1 P2 centre P3 P4 */
    static const int kSlicePort[5] = { 0, 1, -1, 2, 3 };
    if (!g_hud.ready) return;
    if (!g_hud.bar) {
        /* No Classic bar art: our HUD stands in only where the Gothic panels can be drawn (their style chosen, a 3D
         * scene, a joined player, nobody in the shop). The game's own HUD is hidden from the next frame on, so ours
         * starts one frame after the change: never both in one frame. */
        extern int gpu_scene_draws;
        static int empty = -1;
        if (empty < 0) { const char *e = getenv("GT_HUDEMPTY"); empty = e && *e == '1'; }
        int joined = 0, shop = 0;
        for (int port = 0; port < 4; port++) {
            uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
            if (!RD32(pl + OFF_PL_JOINED)) continue;
            joined++;
            shop |= RD32(pl + OFF_PL_SHOP_STATE) == 7;
        }
        goth_cfg();
        int want = g_goth_cfg.style && goth_ready() && gpu_scene_draws >= GT_SCENE_3D_MIN && joined && !shop && !empty && g_ui.scale > 0 &&
                   RD32(VA_GAME_MODE) == 0x4010u;
        int was = g_hud.own;
        if (g_hud.log && want != was) LOG("[hud] own %d -> %d at f%u: 3D draws %d\n", was, want, g_frame_id, gpu_scene_draws);
        g_hud.own = want;
        if (!want || !was) return;
    }
    if (g_hud.log && g_frame_id % 900 == 600) hud_dump();
    hud_box_track();
    int shown = 0, active[4], any_dim = 0;
    for (int port = 0; port < 4; port++) {
        int seen = g_hud.seen[port] + 1 >= g_frame_id;            /* the game drew this player's panel now */
        shown |= seen;
        active[port] = seen && RD32(VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE + OFF_PL_JOINED) != 0;
        any_dim |= !active[port];
    }
    if (!shown) return;                                           /* no gameplay HUD in this frame: no bar, no skull */
    {   /* character select and name entry draw the game's panel too, with the name being typed in it: the bar would
         * cover that, so it is for 3D scenes only (hub and levels: thousands of 3D draws; those screens: a few) */
        extern int gpu_scene_draws;
        if (g_hud.log && g_frame_id % 300 == 0) LOG("[hud] 3D draws %d\n", gpu_scene_draws);
        g_hud.menu = gpu_scene_draws < GT_SCENE_3D_MIN;
        if (g_hud.menu && !g_hud.on_menus) return;
    }
    /* GT_HUDTINT=0: the art's fixed colours; else a joined player's panel (stone and arc) takes the colour of the
     * character (the game's own panel tint), the ironwork drawn bright over it. GT_HUDTINTGAIN (percent, default 180). */
    static int tint_on = -1, tint_gen; static float tint_gain;
    if (tint_on < 0 || tint_gen != g_rs_gen) {
        tint_gen = g_rs_gen;
        const char *e = getenv("GT_HUDTINT"); tint_on = !(e && *e == '0');
        e = getenv("GT_HUDTINTGAIN"); tint_gain = (e ? (float)atof(e) : 180.0f) / 100.0f;
    }
    float ptint[4][3]; int tinted[4] = {0}, any_tint = 0;
    for (int port = 0; port < 4; port++) any_tint |= tinted[port] = tint_on && active[port] && hud_player_tint(port, ptint[port]);
    /* Only the panels of the players who play are drawn (one player: one panel and the centre). GT_HUDEMPTY=1 brings
     * the dimmed empty panels back. */
    static int show_empty = -1;
    if (show_empty < 0) { const char *e = getenv("GT_HUDEMPTY"); show_empty = e && *e == '1'; }
    (void)any_dim; (void)any_tint;
    int gothic = 0;
    {   /* the panels' places (see g_hud_off) */
        int n = 0, who[4], shop = 0;
        for (int port = 0; port < 4; port++) {
            g_hud_off[port] = 0;
            if (!active[port]) continue;
            who[n++] = port;
            shop |= RD32(VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE + OFF_PL_SHOP_STATE) == 7;
        }
        static int edge = -1, egen;
        if (edge < 0 || egen != g_rs_gen) { egen = g_rs_gen; const char *e = getenv("GT_HUDEDGE"); edge = !(e && *e == '0'); }   /* GT_HUDEDGE=0: always in the bar */
        goth_cfg();
        /* Gothic player panels: only where the state is certain (a 3D scene, players joined, nobody in the shop) and
         * the art is there; every other screen, and any doubt, keeps the Classic panels. */
        gothic = g_goth_cfg.style && goth_ready() && !g_hud.menu && !shop && !show_empty && n >= 1 && g_ui.scale > 0;
        /* The shop, its Stats page and the level-end pages (one or two players): the Gothic panels too, in the
         * empty strips beside the game's frames (user: the Classic panel there looked bad, the game's potion stuck
         * out beside it). Character select and name entry (no player has a class yet... they type into the panel)
         * keep the Classic panel: only screens reached from a level or the Tower. */
        g_goth_menu = 0;
        if (!gothic && g_goth_cfg.style && goth_ready() && !show_empty && n >= 1 && n <= 2 && g_ui.scale > 0 &&
            (shop || (g_hud.menu && (RD32(VA_GAME_MODE) == 0x4012u || RD32(VA_GAME_MODE) == 0x4010u))))
            gothic = g_goth_menu = 1;
        if (!gothic && edge && !g_hud.menu && !shop && !show_empty && n >= 1 && n <= 2 && g_ui.scale > 0) {
            static const int kSl[4] = { 0, 1, 3, 4 };
            const float m = 6.0f, left = (0.0f - g_ui.ox) / g_ui.scale + m, right = ((float)g_ui.bb_w - g_ui.ox) / g_ui.scale - m;
            g_hud_off[who[0]] = left - (HUD_X0 + kEdgeU[kSl[who[0]]] * HUD_U2X);
            if (n == 2) g_hud_off[who[1]] = right - (HUD_X0 + kEdgeU[kSl[who[1]] + 1] * HUD_U2X);
        }
    }
    if (!g_hud.bar && !gothic) return;   /* without the bar art there are no Classic panels to fall back on */
    /* GITHUB #12: GT_HUDCENTRE=0 hides the centre piece (level name, runes, shards) under the Gothic panels; the boss
     * ring and the radar still bring it back while they have something to show. */
    static int centre = -1, cgen, radar = -1;
    if (centre < 0 || cgen != g_rs_gen) { cgen = g_rs_gen; const char *e = getenv("GT_HUDCENTRE"); centre = !(e && *e == '0');
        e = getenv("GT_RADAR"); radar = e && *e == '1'; }
    int boss_on = !g_hud.menu && hud_boss_live();
    /* The setting applies under the Gothic panels and on the screens without a level (the shop, its Stats page and
     * the level-end pages showed the box with it hidden: user); the Classic bar in a level keeps its middle piece. */
    int any_shop = 0;
    for (int port = 0; port < 4; port++) any_shop |= active[port] && RD32(VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE + OFF_PL_SHOP_STATE) == 7;
    int no_centre = !centre && !radar && !boss_on && (gothic || g_hud.menu || any_shop || RD32(VA_GAME_MODE) != 0x4010u);
    static int hud_on = -1, hgen; if (hud_on < 0 || hgen != g_rs_gen) { hgen = g_rs_gen; const char *e = getenv("GT_HUDSHOW"); hud_on = !(e && *e == '0'); }
    if (!hud_on && !g_hud.menu) {   /* GT_HUDSHOW=0: no panels and no box during play; story captions stay */
        if (g_hud.cap_frame + 1 >= g_frame_id && g_hud.cap_n) {
            float sz = 30.0f * HUD_K, lh = sz * 1.05f, cx = HUD_X0 + HUD_REF_W * HUD_U2X * 0.5f, y = HUD_Y0 + HUD_H - lh * (float)g_hud.cap_n;
            for (int i = 0; i < g_hud.cap_n; i++, y += lh) hud_text(g_hud.cap[i], cx, y, sz, 1, 1.0f, 0.97f, 0.90f, 1.0f);
        }
        return;
    }
    for (int i = 0; i < 5; i++) {
        int port = kSlicePort[i];
        if (port >= 0 && (gothic || (!active[port] && !show_empty))) continue;   /* the centre piece (port -1) is drawn in every style */
        if (port < 0 && no_centre) continue;
        if (port < 0 && !g_hud.bar) {   /* no bar art: a plain plate behind the level name, runes, shards, radar, boss bar */
            float x = HUD_X0 + 706.0f * HUD_U2X, w = 192.0f * HUD_U2X, y = HUD_Y0 + 20.0f * HUD_K, h = HUD_H - 22.0f * HUD_K;
            draw_round_rect(x, y, w, h, 5.0f, 0.05f, 0.05f, 0.08f, 0.84f * g_goth_cfg.alpha);
            draw_round_border(x, y, w, h, 5.0f, 1.0f, 0.56f, 0.57f, 0.64f, 0.90f * g_goth_cfg.alpha);
            continue;
        }
        g_hud_dx = port >= 0 ? g_hud_off[port] : 0;
        if (port >= 0 && tinted[port]) hud_slice_tint(g_hud.bar, kEdgeU[i], kEdgeU[i + 1], ptint[port], tint_gain, 0.12f);
        else {
            float dim = (port < 0 || active[port]) ? 1.0f : 0.50f;   /* empty slots are dimmed */
            hud_slice(g_hud.bar, kEdgeU[i], kEdgeU[i + 1], dim, dim, dim, 1.0f);
        }
        if (port >= 0 && (tinted[port] || !active[port]))
            hud_slice(g_hud.iron, kEdgeU[i], kEdgeU[i + 1], 1.f, 1.f, 1.f, 1.f);   /* the frame stays bright over a tinted or dimmed panel */
    }
    g_hud_dx = 0;
    if (!g_hud.menu && !hud_boss()) { if (radar) hud_radar(active); else if (!no_centre) hud_level(active); }
    if (g_hud.cap_frame + 1 >= g_frame_id && g_hud.cap_n) {   /* captions, above the bar, in the game's line order */
        int ord[3] = {0, 1, 2};
        for (int i = 0; i < g_hud.cap_n; i++)
            for (int j = i + 1; j < g_hud.cap_n; j++)
                if (g_hud.cap_y[ord[j]] < g_hud.cap_y[ord[i]]) { int t = ord[i]; ord[i] = ord[j]; ord[j] = t; }
        float sz = 30.0f * HUD_K, lh = sz * 1.05f, cx = HUD_X0 + HUD_REF_W * HUD_U2X * 0.5f;
        float y = HUD_Y0 - 14.0f * HUD_K - lh * (float)g_hud.cap_n;
        for (int i = 0; i < g_hud.cap_n; i++, y += lh)
            hud_text(g_hud.cap[ord[i]], cx, y, sz, 1, 1.0f, 0.97f, 0.90f, 1.0f);
    }
    if (gothic) { draw_hud_gothic(active); return; }   /* the player panels of the Gothic style; below: the Classic ones */
    int entry_i = 0, entry_ok = g_hud.entry_frame + 1 >= g_frame_id, n_act = 0, act_i = 0;
    for (int port = 0; port < 4; port++) n_act += active[port];
    int entry_all = entry_ok && g_hud.entry_n == n_act;          /* one line per panel: line k is the k-th player's */
    for (int port = 0; port < 4; port++) {
        if (!active[port]) continue;
        uint32_t pl = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        float cx = g_hud_off[port] + HUD_X0 + (kPanelU[port] + HUD_PANEL_U * 0.5f) * HUD_U2X, y0 = HUD_Y0;
        char name[24], buf[16];
        read_guest_cstr(pl + OFF_PL_NAME, name, sizeof name);
        /* While a name is typed the game stores the accepted letters in the player's name already: the line it
         * draws (letter being picked, END box, empty slots) is shown, not that half name. */
        if (entry_all && g_hud.entry_typed[act_i]) snprintf(name, sizeof name, "%s", g_hud.entry[act_i]);
        else if (!name[0] && entry_ok && entry_i < g_hud.entry_n) snprintf(name, sizeof name, "%s", g_hud.entry[entry_i++]);
        act_i++;
        for (char *q = name + 1; *q; q++) *q = (char)tolower((unsigned char)*q);
        uint32_t hb = RD32(pl + OFF_PL_HEALTH); float hp; memcpy(&hp, &hb, 4);
        float mx = hud_max_health(pl);
        float a0 = kPanelU[port] + HUD_ARC_U0;
        (void)mx;                                                 /* the arc is the turbo meter, as in the arcade game */
        uint32_t tb = RD32(pl + OFF_PL_TURBO_SHOWN); float turbo; memcpy(&turbo, &tb, 4);
        float am = a0 + HUD_ARC_UW * 0.5f, ah = hud_arc_half(turbo * 0.01f);
        g_hud_dx = g_hud_off[port];
        hud_slice(g_hud.arc, am - ah, am + ah, 1.f, 1.f, 1.f, 1.f);   /* the meter keeps its own green, yellow and red in a tinted panel */
        g_hud_dx = 0;
        {   /* experience bar along the panel's foot: how far this level is toward the next (full at level 99).
             * GT_HUDXP=0 hides it; GT_HUDXPTEST=percent shows a fixed fill (tests). */
            static int xp_on = -1, xgen, xtest;
            if (xp_on < 0 || xgen != g_rs_gen) { xgen = g_rs_gen; const char *e = getenv("GT_HUDXP"); xp_on = !(e && *e == '0'); e = getenv("GT_HUDXPTEST"); xtest = e ? atoi(e) : -1; }
            if (xp_on) {
                int lv = (int)RD32(pl + OFF_PL_LV); uint32_t xp = RD32(pl + 0x3664u);
                uint32_t a = hud_exp_need(lv), b = hud_exp_need(lv + 1);
                float fr = lv >= 99 ? 1.0f : xp <= a || b <= a ? 0.0f : (float)(xp - a) / (float)(b - a);
                if (xtest >= 0) fr = (float)xtest / 100.0f;
                if (fr > 1) fr = 1;
                float bw = 236.0f * HUD_U2X, bh = 3.6f * HUD_K, bx = cx - bw * 0.5f, by = y0 + 93.6f * HUD_K;
                draw_round_rect(bx - 0.6f, by - 0.6f, bw + 1.2f, bh + 1.2f, bh * 0.5f, 0.02f, 0.02f, 0.03f, 0.85f);
                if (fr > 0.01f) draw_round_rect(bx, by, bw * fr, bh, bh * 0.5f, 0.42f, 0.72f, 1.00f, 1.0f);
            }
        }
        float ns = 34.0f * HUD_K, nmax = 86.0f * HUD_K, nw = hud_text_w(name, ns);    /* the name fits between the arc's ends */
        if (nw > nmax) ns *= nmax / nw;
        char *at = strchr(name, '@');
        if (!at) hud_text(name, cx, y0 + 43.0f * HUD_K - ns * 0.52f, ns, 1, 1.00f, 0.88f, 0.66f, 1.0f);
        else {   /* name entry: the game's '@' slot is its END box (accept the name), drawn as a small framed "END" */
            *at = 0;
            const char *post = at + 1;
            float bw = ns * 0.82f, gap = ns * 0.08f, ty = y0 + 43.0f * HUD_K - ns * 0.52f;
            float wpre = hud_text_w(name, ns), wpost = hud_text_w(post, ns), x = cx - (wpre + bw + 2 * gap + wpost) * 0.5f;
            if (name[0]) hud_text(name, x, ty, ns, 0, 1.00f, 0.88f, 0.66f, 1.0f);
            x += wpre + gap;
            float by = ty + ns * 0.12f, bh = ns * 0.78f;
            draw_round_rect(x, by, bw, bh, ns * 0.08f, 0.03f, 0.02f, 0.01f, 0.70f);
            draw_round_border(x, by, bw, bh, ns * 0.08f, ns * 0.05f, 1.00f, 0.88f, 0.66f, 1.0f);
            float es = ns * 0.36f;
            g_hud_xs = 0.70f;
            hud_text("END", x + bw * 0.5f, by + (bh - es) * 0.5f, es, 1, 1.00f, 0.96f, 0.88f, 1.0f);
            g_hud_xs = 1.0f;
            x += bw + gap;
            if (*post) hud_text(post, x, ty, ns, 0, 1.00f, 0.88f, 0.66f, 1.0f);
        }
        static const char *kLab[3] = { "GOLD", "LEVEL", "HEALTH" };
        static const float kColU[3] = { -106.0f, 0.0f, 106.0f };  /* column centres from the panel centre, art pixels */
        int val[3] = { (int)RD32(pl + OFF_PL_GOLD), (int)RD32(pl + OFF_PL_LV), (int)(hp + 0.5f) };
        for (int i = 0; i < 3; i++) {
            float x = cx + kColU[i] * HUD_U2X;
            g_hud_xs = 0.60f;                                     /* tall narrow lettering, as in the art's design */
            hud_text(kLab[i], x, y0 + 58.4f * HUD_K, 17.0f * HUD_K, 1, 0.86f, 0.66f, 0.36f, 1.0f);
            snprintf(buf, sizeof buf, i == 1 ? "%02d" : "%d", val[i] < 0 ? 0 : val[i]);
            g_hud_xs = 0.78f;
            hud_text(buf, x, y0 + 72.8f * HUD_K, 21.0f * HUD_K, 1, 1.00f, 0.96f, 0.88f, 1.0f);
            g_hud_xs = 1.0f;
        }
    }
}

/* =========================================================================
 * RECOMP SETTINGS page: every launcher setting, in game (rsettings.c saves them to settings.ini, where the launcher
 * reads them too). Opened with F1 or from the pause menu ("Recomp Settings"). Every player's pad drives it (the
 * pause menu's [1368F4] is the menu row, not the player). The first view lists the sections (Display, Graphics,
 * Gameplay, HD Textures, Controls, Cheats); A opens one, B goes back, B or START on the first view closes the page.
 * In a section: up / down pick a row, left / right or A change it. Rows marked RS_RESTART are read once at start
 * (window, renderer, players): the page says so. While the page is open no player's input reaches the game.
 * Keyboard keys and the HD pack folder are only in the launcher (they need a key capture / a folder picker).
 * ========================================================================= */
enum { RS_CHOICE, RS_PADMAP, RS_PADRESET, RS_HDTEX, RS_PRESET, RS_HDMOV, RS_GPU, RS_ACHV, RS_PADPLAYER, RS_NUM };
#define RS_RESTART 1
typedef struct { const char *label, *key, *help; int n; const char *names[16], *vals[16]; int def, flags, type, idx; } RsRow;
/* A number, in steps of 1; holding left / right runs through it (rs_hold). The default is stored as "" (as everywhere here).
 * unit: after the number ("+%": with a sign). zero: the name of the lowest value ("Off"), or NULL. def below lo: "Auto". */
#define NUMROW(lbl, key, help, lo, hi, def, unit, zero) { lbl, key, help, hi, { unit, zero }, { 0 }, def, 0, RS_NUM, lo }
typedef struct { const char *title; const RsRow *rows; int n; } RsMenu;
#ifdef _WIN32
/* DLSS can be picked: an NVIDIA RTX card is in the PC and NVIDIA's files are in <game>\nvidia (the launcher gets them) */
static int rs_dlss_can(void) {
    extern char g_gpu_names[4][96];
    extern int up_sl_installed(void);
    static int can = -1;
    if (can < 0) {
        can = 0;
        for (int k = 0; k < 4; k++) if (strstr(g_gpu_names[k], "NVIDIA") && strstr(g_gpu_names[k], "RTX")) can = 1;
        can = can && up_sl_installed();
    }
    return can;
}
#else
static int rs_dlss_can(void) { return 0; }
#endif

/* Quality: each preset sets these keys ("" = the default). The launcher has the same table (setup.cpp kPresets). */
static const char *const kRsPresetKeys[] = { "GT_FSR", "GT_SCALE", "GT_MSAA", "GT_ANISO", "GT_FX", "GT_FOG" };
#define RS_PRESET_KEYS 6
static const char *const kRsPresets[4][RS_PRESET_KEYS] = {
    { "3", "", "2", "4", "", "" }, { "", "", "", "", "", "" }, { "", "", "", "", "1", "1" },
#ifdef _WIN32
    { "4", "", "", "", "2", "1" },
#else
    { "", "", "8", "", "1", "1" },
#endif
};
static const RsRow kRsDisplay[] = {
    { "Quality", "", "Sets resolution, FSR, anti-aliasing, filtering, lighting and fog together", 5, { "Low", "Medium", "High", "Ultra", "Custom" },
      { "", "", "", "", "" }, 1, RS_RESTART, RS_PRESET },
    NUMROW("Camera zoom out", "GT_ZOOM", "See more of the level around you (in levels only)", 100, 150, 100, "%", "Off"),
    { "Fullscreen", "GT_FULLSCREEN", "Fill the screen (F11 or Alt+Enter also switch)", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "Widescreen", "GT_WIDESCREEN", "A wide picture that fills your monitor (16:9, 21:9 ultra wide, 32:9) instead of 4:3", 2, { "Off", "On" }, { "0", "" }, 1, RS_RESTART },
    { "Aspect ratio", "GT_ASPECT", "Auto follows your monitor. Pick one for a window, or to play 16:9 on an ultra wide monitor", 5, { "Auto", "16:9", "16:10", "21:9", "32:9" },
      { "", "16:9", "16:10", "43:18", "32:9" }, 0, RS_RESTART },
    { "60 fps", "GT_FPS", "60 frames a second (off: the original 30)", 2, { "Off", "On" }, { "30", "" }, 1, RS_RESTART },
    { "Monitor", "GT_MONITOR", "The monitor the game opens on", 5, { "Main", "1", "2", "3", "4" }, { "", "0", "1", "2", "3" }, 0, RS_RESTART },
    { "Resolution", "GT_SCALE", "Rendering resolution (Auto fits your screen)", 6, { "Auto", "2x", "3x", "4x", "5x", "6x" },
      { "", "2", "3", "4", "5", "6" }, 0, RS_RESTART },
#ifdef _WIN32
    { "Graphics card", "GT_GPU", "The graphics card the game runs on (Auto: the fastest one)", 5, { "Auto", "Card 1", "Card 2", "Card 3", "Card 4" },
      { "", "1", "2", "3", "4" }, 0, RS_RESTART, RS_GPU },
    { "Graphics API", "GT_PRESENT", "How the picture reaches the screen. Auto: DirectX 11, and Vulkan when frame generation or FSR 3 need it", 2,
      { "Auto", "Vulkan" }, { "", "vulkan" }, 0 },
    /* the DLSS choices are only offered on an NVIDIA RTX card with NVIDIA's files installed (rs_dlss_can) */
    { "Upscaling", "GT_FSR", "FSR 1 / NIS: faster, any card. FSR 3 or NVIDIA DLSS (RTX cards; its files come with the launcher): smoothest, instead of MSAA", 16,
      { "Off", "FSR 1 Quality", "FSR 1 Balanced", "FSR 1 Performance", "FSR 3 Native", "FSR 3 Quality", "FSR 3 Balanced", "FSR 3 Performance",
        "NIS Quality", "NIS Balanced", "NIS Performance", "NVIDIA DLAA", "DLSS Quality", "DLSS Balanced", "DLSS Performance", "DLSS Ultra Performance" },
      { "", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15" }, 0, RS_RESTART },
#else
    { "Upscaling", "GT_FSR", "Draws fewer pixels and scales up (faster; replaces Resolution). AMD FSR 1 or NVIDIA NIS, any card", 7,
      { "Off", "FSR 1 Quality", "FSR 1 Balanced", "FSR 1 Performance", "NIS Quality", "NIS Balanced", "NIS Performance" },
      { "", "1", "2", "3", "8", "9", "10" }, 0, RS_RESTART },
#endif
    { "Draw distance", "GT_DRAWDIST", "How far the world is drawn", 4, { "Normal", "Far", "Very far", "Max" },
      { "", "150", "200", "300" }, 0, RS_RESTART },
    { "Anti-aliasing", "GT_MSAA", "Smooth edges (MSAA)", 4, { "Off", "2x", "4x", "8x" }, { "1", "2", "", "8" }, 2, RS_RESTART },
    { "Texture filtering", "GT_ANISO", "Sharper textures at an angle", 5, { "Trilinear", "2x", "4x", "8x", "16x" },
      { "1", "2", "4", "8", "" }, 4, RS_RESTART },
};
static const RsRow kRsEffects[] = {
    { "Lighting", "GT_FX", "Torches light the rooms (ray traced: real shadows; path traced: light also bounces; both need an RTX or RX 6000 card)", 4,
      { "Original", "Enhanced", "Ray traced", "Path traced" }, { "", "1", "2", "3" }, 0 },
    { "Fog and light beams", "GT_FOG", "Mist, glowing air, beams of light. Living: thick mist that parts around whoever walks", 4, { "Off", "Light", "Strong", "Living" }, { "", "1", "2", "3" }, 0 },
    { "Weather", "GT_WEATHER", "Rain, storms, snow, volcanic ash: each level has its own; halls stay dry", 3, { "Off", "Subtle", "Strong" }, { "", "1", "2" }, 0 },
    { "Motion blur", "GT_BLUR", "Smears what moves fast; your hero stays sharp", 3, { "Off", "Light", "Strong" }, { "", "1", "2" }, 0 },
    { "Colour mood", "GT_MOOD", "The look of the whole picture", 5, { "Original", "Warm", "Cold", "Gothic", "Vivid" }, { "", "1", "2", "3", "4" }, 0 },
    NUMROW("Brightness", "GT_BRIGHT", "Lighter or darker picture", -50, 50, 0, "+%", NULL),
    NUMROW("Contrast", "GT_CONTRAST", "Difference between light and dark", -50, 50, 0, "+%", NULL),
    NUMROW("Colour strength", "GT_COLOR", "Paler or stronger colours", -50, 50, 0, "+%", NULL),
    { "Materials", "GT_PBR", "Wet stone, polished floors and metal catch the light of torches (needs Enhanced or Ray traced lighting)", 2,
      { "Off", "On" }, { "", "1" }, 0 },
    { "Water reflections", "GT_REFLECT", "Water, ice water and lava mirror what stands at their edge and glint under torches (needs Enhanced or Ray traced lighting)", 2,
      { "Off", "On" }, { "", "1" }, 0 },
    { "Smooth characters", "GT_SMOOTH", "Heroes and monsters get round shading instead of flat faces (needs Enhanced or Ray traced lighting)", 2,
      { "Off", "On" }, { "", "1" }, 0 },
    NUMROW("Hero light", "GT_RIM", "A cool light on the edges of heroes and monsters, so they stand out from dark floors (needs Smooth characters)", 0, 200, 100, "%", "Off"),
};
static const RsRow kRsGraphics[] = {
#if defined(_WIN32)
#ifdef _WIN32   /* NVIDIA DLSS is only offered on an RTX card with NVIDIA's files (rs_dlss_can); it starts with the game */
    { "Frame generation", "GT_FG", "Frames between the game's 60. AMD FSR 3 / NVIDIA DLSS (RTX 40+, next start): one. Recomp: one each refresh", 4,
      { "Off", "AMD FSR 3", "Recomp", "NVIDIA DLSS" }, { "", "1", "3", "4" }, 0 },
#else
    { "Frame generation", "GT_FG", "Frames between the game's 60. AMD FSR 3: one (120 Hz). Recomp: one each refresh, from the 3D scene", 3,
      { "Off", "AMD FSR 3", "Recomp" }, { "", "1", "3" }, 0 },
#endif
#ifdef _WIN32
    { "NVIDIA Reflex", "GT_REFLEX", "Less input delay on NVIDIA cards when the card cannot hold 60 fps (its files come with the launcher)", 3,
      { "Off", "On", "On + Boost" }, { "", "1", "2" }, 0, RS_RESTART },
#endif
    { "HDR", "GT_HDR", "Brighter fire and lights on a screen with Windows HDR on (not with AMD FSR 3 frame generation)", 2,
      { "Off", "On" }, { "", "1" }, 0 },
    NUMROW("HDR paper white", "GT_HDRWHITE", "How bright white is with HDR (Auto: as Windows shows SDR)", 80, 500, 0, " nits", NULL),
    { "HDR highlights", "GT_HDRHL", "How far fire, magic and lights go above white", 3, { "Off", "Medium", "Strong" }, { "0", "", "2" }, 1 },
    { "HDR peak brightness", "GT_HDRPEAK", "The brightest your screen or TV can show. Lower it if bright fire loses its colour or shape (Auto: as the screen says)", 9,
      { "Auto", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits", "3000 nits", "4000 nits" }, { "", "400", "600", "800", "1000", "1500", "2000", "3000", "4000" }, 0 },
#endif
    { "FXAA", "GT_FXAA", "Smooths edges (on top of MSAA)", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "CRT scanlines", "GT_CRT", "An old TV look", 2, { "Off", "On" }, { "", "1" }, 0 },
    NUMROW("Sharpening", "GT_SHARPEN", "Sharper picture", 0, 100, 0, "%", "Off"),
    NUMROW("Hit flash", "GT_HITFLASH", "How bright characters flash when hit", 0, 100, 35, "%", "Off"),
};
static const RsRow kRsGameplay[] = {
    { "Radar", "GT_RADAR", "A small radar in the middle of the HUD bar", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "HUD style", "GT_HUDSTYLE", "The player panels during play: Gothic corner panels with orbs, or the Classic bar", 3, { "Gothic V2", "Gothic V1", "Classic" }, { "", "v1", "classic" }, 0 },
    NUMROW("HUD size", "GT_HUDSCALE", "Size of the Gothic player panels", 70, 130, 100, "%", NULL),
    NUMROW("HUD opacity", "GT_HUDALPHA", "How solid the Gothic player panels are", 50, 100, 100, "%", NULL),
    NUMROW("Item wheel size", "GT_WHEELSIZE", "Size of the item wheel", 80, 130, 100, "%", NULL),
    { "Item wheel background", "GT_WHEELBG", "The parchment behind the item wheel (Off: only the items, less of the level is covered)", 2,
      { "On", "Off" }, { "", "0" }, 0 },
    { "HUD", "GT_HUDSHOW", "All player panels and the centre box during play (story lines still show)", 2, { "On", "Off" }, { "", "0" }, 0 },
    { "Centre box", "GT_HUDCENTRE", "The box at the bottom centre (Gothic HUD; it still shows a boss's health)", 2,
      { "On", "Off" }, { "", "0" }, 0 },
    { "Centre box: top", "GT_HUDTOP", "The level's name at the top of the centre box", 2, { "Level name", "Off" }, { "", "0" }, 0 },
    { "Centre box: left", "GT_HUDLEFT", "First number in the centre box (runes, shards: your group's)", 6,
      { "Runes", "Shards", "Kills", "Time", "Gold", "Off" }, { "", "shards", "kills", "time", "gold", "off" }, 0 },
    { "Centre box: right", "GT_HUDRIGHT", "Second number in the centre box (kills and time: this level)", 6,
      { "Shards", "Runes", "Kills", "Time", "Gold", "Off" }, { "", "runes", "kills", "time", "gold", "off" }, 0 },
    { "Animated liquid", "GT_HUDLIQUID", "The liquid in the health and turbo orbs moves", 2, { "On", "Off" }, { "", "0" }, 0 },
    { "Low health effects", "GT_HUDLOW", "Red pulse, glow and lit skull eyes when health is low", 2, { "On", "Off" }, { "", "0" }, 0 },
    { "Gore", "GT_GORE", "Blood drops from hits and kills, pools that stay on the floor", 2, { "Off", "On" }, { "", "3" }, 0 },
    { "Classic inventory", "GT_INVUI", "The original inventory and shop instead of the HD ones", 2, { "Off", "On" }, { "", "0" }, 0, RS_RESTART },
    { "Achievements", "GT_ACHV", "Unlock achievements while you play (never with cheats on)", 2, { "On", "Off" }, { "", "0" }, 0 },
    { "Achievement sound", "GT_ACHVSND", "The chime with an achievement's pop-up", 2, { "On", "Off" }, { "", "0" }, 0 },
};
static const RsRow kRsHd[] = {
    { "HD textures", "GT_HDTEX", "The HD texture pack (its folder is set in the launcher)", 2, { "Off", "On" }, { "0", "" }, 1, RS_RESTART, RS_HDTEX },
    { "HD movies", "GT_HDMOVIES", "The HD movies (their folder is set in the launcher; default: movies next to the game)", 2, { "Off", "On" }, { "0", "" }, 1, 0, RS_HDMOV },
    { "HD characters", "GT_HDMODEL", "The HD characters (their folder is set in the launcher; default: models next to the game)", 2, { "Off", "On" }, { "0", "" }, 1, RS_RESTART, RS_HDMOV },
    { "World items", "GT_ITEMS", "New 3D barrels, chests, gold, keys, power-ups and living potions (the folder Items next to the game)", 2, { "Off", "On" }, { "0", "" }, 1, RS_RESTART },
};
/* Volume mixer: dsound.c dsound_volumes reads these (rs_set tells it). */
static const RsRow kRsAudio[] = {
    { "HD audio", "GT_HDAUDIO", "The remastered sounds and music (needs the HD audio file hdaudio.pak)", 4,
      { "Off", "Music only", "Sounds only", "On" }, { "0", "music", "sounds", "" }, 3 },
    NUMROW("Dungeon echo", "GT_HDAROOM", "The space around voices, hits and magic (HD audio only)", 0, 100, 100, "%", "Off"),
    { "Announcer first", "GT_HDADUCK", "Music and effects step back a little while the announcer speaks (HD audio only)", 2,
      { "Off", "On" }, { "0", "" }, 1 },
    { "Night mode", "GT_HDANIGHT", "Less difference between quiet and loud (HD audio only)", 2, { "Off", "On" }, { "", "1" }, 0 },
    NUMROW("Master volume", "GT_VOL", "Everything", 0, 100, 100, "%", "Off"),
    NUMROW("Music", "GT_VOLMUSIC", "The music of the levels and menus, and tunes played in a level", 0, 100, 100, "%", "Off"),
    { "Fade music for tunes", "GT_MUSICFADE", "Near a tune that plays in a level (the Tower's realm entrances), the level music fades down", 2,
      { "On", "Off" }, { "", "0" }, 0 },
    NUMROW("Sound effects", "GT_VOLSFX", "Every sound but the music: the sliders below fine-tune each kind", 0, 100, 100, "%", "Off"),
    NUMROW("Announcer", "GT_VOLANN", "The announcer's voice (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Hero voices", "GT_VOLVOICE", "What the heroes say and shout (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Enemies and bosses", "GT_VOLENEMY", "Growls, cries and voices of enemies and bosses (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Weapons and hits", "GT_VOLHIT", "Swings, hits, explosions and footsteps (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Magic", "GT_VOLMAGIC", "Spells, potions, turbo attacks and boss magic (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Ambience", "GT_VOLAMB", "Wind, water, fire and the sounds of each place (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Menus and pickups", "GT_VOLUI", "Menu clicks, gold, keys and items picked up (part of Sound effects)", 0, 100, 100, "%", "Off"),
    NUMROW("Intro", "GT_VOLINTRO", "The logo and the opening movies when the game starts (part of Movies)", 0, 100, 55, "%", "Off"),
    NUMROW("Movies", "GT_VOLMOVIE", "The sound of the movies", 0, 100, 100, "%", "Off"),
};
#define PADROW(lbl, i) { lbl, "GT_PADMAP", "The button on your controller for this game button", 0, {0}, {0}, 0, 0, RS_PADMAP, i }
static const RsRow kRsControls[] = {
    { "Player", "", "Whose controller the rows below change (every player has their own buttons)", 4,
      { "Player 1", "Player 2", "Player 3", "Player 4" }, { "", "", "", "" }, 0, 0, RS_PADPLAYER },
    PADROW("Game A", 6), PADROW("Game B", 7), PADROW("Game X", 8), PADROW("Game Y", 9), PADROW("Game Black", 10),
    PADROW("Game White", 11), PADROW("Game left trigger", 12), PADROW("Game right trigger", 13), PADROW("Game START", 4),
    PADROW("Game BACK", 5), PADROW("Game d-pad up", 0), PADROW("Game d-pad down", 1), PADROW("Game d-pad left", 2),
    PADROW("Game d-pad right", 3),
    { "Live camera on the pad", "GT_CAMPAD", "Hold L3: triggers zoom, right stick moves the view. Always off while a game button is on L3", 2,
      { "On", "Off" }, { "", "0" }, 0 },
    { "Reset controller buttons", "GT_PADMAP", "This player's default buttons again (keyboard keys: in the launcher)", 0, {0}, {0}, 0, 0, RS_PADRESET },
};
static const RsRow kRsCheats[] = {
    { "God mode", "GT_GOD", "Health always full", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "Max level", "GT_MAXLEVEL", "Level 99", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "Max gold", "GT_GOLD", "99,999 gold", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "Open all Tower gates", "GT_CRYSTALS", "All crystals", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "All shards and runes", "GT_SHARDS", "Unlocks the final worlds", 2, { "Off", "On" }, { "", "7FE" }, 0 },
    { "Unlock all characters", "GT_ALLCHARS", "Secret characters on the select screen", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "Levels as for 4 players", "GT_FULLLEVELS", "Items, traps and generators of a 4 player game. Harder; achievements still unlock", 2, { "Off", "On" }, { "", "1" }, 0 },
    { "Normal item timers at bosses", "GT_BOSSTIMER", "Items last as long as elsewhere (game: 3 times shorter)", 2, { "Off", "On" }, { "", "1" }, 0 },
};
#define RS_N(a) ((int)(sizeof a / sizeof a[0]))
/* ACHIEVEMENTS (achv.c): one row per achievement, "Unlocked" / "Locked"; A shows its pop-up again. Filled by
 * rs_achv_rows. */
static RsRow g_achv_rows[ACHV_COUNT];
static char g_achv_title[32] = "ACHIEVEMENTS";
static void rs_achv_rows(void) {
    for (int i = 0; i < ACHV_COUNT; i++) {
        g_achv_rows[i].label = kAchv[i].name; g_achv_rows[i].help = kAchv[i].desc; g_achv_rows[i].key = "";
        g_achv_rows[i].type = RS_ACHV; g_achv_rows[i].idx = i;
    }
    snprintf(g_achv_title, sizeof g_achv_title, ui_t("ACHIEVEMENTS  %d / %d"), achv_unlocked_count(), ACHV_COUNT);
}
static const RsMenu kRsMenus[] = {
    { "DISPLAY", kRsDisplay, RS_N(kRsDisplay) }, { "GRAPHICS", kRsGraphics, RS_N(kRsGraphics) },
    { "EFFECTS", kRsEffects, RS_N(kRsEffects) }, { "AUDIO", kRsAudio, RS_N(kRsAudio) },
    { "GAMEPLAY", kRsGameplay, RS_N(kRsGameplay) }, { "HD TEXTURES", kRsHd, RS_N(kRsHd) },
    { "CONTROLS", kRsControls, RS_N(kRsControls) }, { "CHEATS", kRsCheats, RS_N(kRsCheats) },
    { g_achv_title, g_achv_rows, ACHV_COUNT },
};
#define RS_MENUS RS_N(kRsMenus)
#define RS_VISIBLE 9
static struct {
    int open, menu, sel, top, menu_sel, port;   /* menu -1 = the section list */
    int map_port;                               /* Controls: the player whose buttons are shown */
    float anim; uint16_t prev[4]; int prev_a[4], prev_b[4], prev_y[4];
    int restart_need, confirm;   /* a next-start row was changed (GitHub #7 item 9: Y = restart now); the question is up */
} g_rs = { .menu = -1 };

/* Restart now (GitHub #7 item 9): the same program with the same command line, folder and environment (rs_set has
 * put every changed setting there and in settings.ini), then this one ends. */
static void rs_restart(void) {
#ifdef _WIN32
    wchar_t exe[MAX_PATH], dir[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    GetCurrentDirectoryW(MAX_PATH, dir);
    wchar_t *cmd = _wcsdup(GetCommandLineW());
    SetEnvironmentVariableW(L"GT_INPUT", NULL);   /* a test route plays once, not again in the new game */
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    if (cmd && CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        LOG("[rs] restarting\n");
        ExitProcess(0);
    }
    LOG("[rs] restart failed (%lu)\n", GetLastError());
    free(cmd);
#endif
    g_rs.confirm = 0;
}

/* Controller remap (GT_PADMAP: 14 sources for the game's d-pad, START, BACK, A B X Y Black White LT RT, as the
 * launcher). Sources: XInput button bits 0..9 and 12..15, 16 = LT, 17 = RT, 18 = none. */
static const int kPadDef[14] = { 0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 9, 8, 16, 17 };
static const int kPadSrc[17] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 16, 17, 18 };
static const char *const kPadKeys[4] = { "GT_PADMAP", "GT_PADMAP2", "GT_PADMAP3", "GT_PADMAP4" };
static void rs_padmap(int player, int m[14]) {   /* a player without an own list has player 1's */
    if (player) rs_padmap(0, m); else memcpy(m, kPadDef, sizeof kPadDef);
    const char *e = rs_get(kPadKeys[player]);
    int v[14], k = 0;
    for (const char *p = e; *p && k < 14;) {
        char *end; long x = strtol(p, &end, 10);
        if (end == p || x < 0 || x > 18) return;
        v[k++] = (int)x;
        if (*end != ',') break;
        p = end + 1;
    }
    if (k == 14) memcpy(m, v, sizeof v);
}
/* One player's buttons change, the others keep theirs: who had no own list gets one when player 1's changes. The
 * launcher (setup.cpp SaveMaps) writes the same: no list = the default (player 1) or as player 1 (the others). */
static void rs_padmap_set(int player, const int m[14]) {
    int all[4][14];
    for (int p = 0; p < 4; p++) rs_padmap(p, all[p]);
    memcpy(all[player], m, sizeof all[player]);
    for (int p = 0; p < 4; p++) {
        char s[96] = ""; int o = 0;
        if (memcmp(all[p], p ? all[0] : kPadDef, sizeof all[p]))
            for (int i = 0; i < 14; i++) o += snprintf(s + o, sizeof s - (size_t)o, i ? ",%d" : "%d", all[p][i]);
        if (strcmp(rs_get(kPadKeys[p]), s)) rs_set(kPadKeys[p], s);
    }
}
/* The name of a host source in the style of the pad on `port` */
static const char *rs_src_name(int port, int src) {
    static const char *xb[19] = { "D-pad up", "D-pad down", "D-pad left", "D-pad right", "Start", "Back", "Left stick click",
        "Right stick click", "LB", "RB", "", "", "A", "B", "X", "Y", "LT", "RT", "None" };
    static const char *ps[19] = { "D-pad up", "D-pad down", "D-pad left", "D-pad right", "Options", "Share", "L3", "R3",
        "L1", "R1", "", "", "Cross", "Circle", "Square", "Triangle", "L2", "R2", "None" };
    static const char *nin[19] = { "D-pad up", "D-pad down", "D-pad left", "D-pad right", "+", "-", "Left stick click",
        "Right stick click", "L", "R", "", "", "B", "A", "Y", "X", "ZL", "ZR", "None" };
    uint8_t face[4];
    int st = pad_sdl_style((uint32_t)port, face);
    if (src < 0 || src > 18) return "?";
    if (src == 4 || src == 5) return st == PAD_STYLE_PS ? ps[src] : st == PAD_STYLE_NINTENDO ? nin[src] : xb[src];   /* Start, Back: as printed on the pad */
    return ui_t(st == PAD_STYLE_PS ? ps[src] : st == PAD_STYLE_NINTENDO ? nin[src] : xb[src]);
}

static int rs_index(const RsRow *r) {   /* the choice the current value matches (default when unset / unknown) */
    if (r->type == RS_PRESET) {
        for (int p = 0; p < 4; p++) {
            int k = 0;
            while (k < RS_PRESET_KEYS) {
                const char *have = rs_get(kRsPresetKeys[k]), *want = kRsPresets[p][k];
                if (k == 2) { if (!strcmp(have, "4")) have = ""; } else if (k == 3) { if (!strcmp(have, "16")) have = ""; } else if (!strcmp(have, "0")) have = "";
                if (strcmp(have, want)) break;
                k++;
            }
            if (k == RS_PRESET_KEYS) return p;
        }
        return 4;
    }
    const char *v = rs_get(r->key);
    if (r->type == RS_HDTEX || r->type == RS_HDMOV) return strcmp(v, "0") ? 1 : 0;
    for (int i = 0; i < r->n; i++) if (!strcmp(v, r->vals[i])) return i;
    if (!v[0]) return r->def;
    for (int i = 0; i < r->n; i++) if (isdigit((unsigned char)r->vals[i][0]) && isdigit((unsigned char)v[0]) && atoi(v) == atoi(r->vals[i])) return i;   /* "3" vs "03" */
    return r->def;
}

static int rs_num(const RsRow *r) {   /* below idx (the lowest): Auto */
    const char *v = rs_get(r->key);
    int x = v[0] ? atoi(v) : r->def;
    return x > r->n ? r->n : x < r->idx && r->def >= r->idx ? r->idx : x;
}
static void rs_num_text(const RsRow *r, char *out, size_t cap) {
    int x = rs_num(r);
    if (x < r->idx) snprintf(out, cap, "%s", ui_t("Auto"));
    else if (x == r->idx && r->names[1]) snprintf(out, cap, "%s", ui_t(r->names[1]));
    else snprintf(out, cap, r->names[0][0] == '+' && x ? "%+d%s" : "%d%s", x, r->names[0] + (r->names[0][0] == '+'));
}

static void rs_change_impl(const RsRow *r, int step);
static void rs_change(const RsRow *r, int step) {
    /* the row's own key, or for the Quality preset the keys it sets */
    const char *const *keys = r->type == RS_PRESET ? kRsPresetKeys : &r->key;
    int nk = r->type == RS_PRESET ? RS_PRESET_KEYS : (r->key && *r->key ? 1 : 0);
    char before[RS_PRESET_KEYS][256];
    for (int k = 0; k < nk; k++) snprintf(before[k], sizeof before[k], "%s", rs_get(keys[k]));
    rs_change_impl(r, step);
    if (r->flags & RS_RESTART)
        for (int k = 0; k < nk; k++) if (strcmp(before[k], rs_get(keys[k]))) g_rs.restart_need = 1;
}
static void rs_change_impl(const RsRow *r, int step) {
    if (r->type == RS_ACHV) { achv_preview(r->idx); return; }
    if (r->type == RS_PADPLAYER) { g_rs.map_port = (g_rs.map_port + step + 4) % 4; return; }
    if (r->type == RS_PADRESET) { rs_padmap_set(g_rs.map_port, kPadDef); return; }
    if (r->type == RS_PADMAP) {
        int m[14], k = 0;
        rs_padmap(g_rs.map_port, m);
        for (int i = 0; i < 17; i++) if (kPadSrc[i] == m[r->idx]) k = i;
        m[r->idx] = kPadSrc[(k + step + 17) % 17];
        rs_padmap_set(g_rs.map_port, m);
        return;
    }
    if (r->type == RS_PRESET) {
        int p = rs_index(r);
        p = p == 4 ? 1 : (p + step + 4) % 4;
        for (int k = 0; k < RS_PRESET_KEYS; k++) if (strcmp(rs_get(kRsPresetKeys[k]), kRsPresets[p][k])) rs_set(kRsPresetKeys[k], kRsPresets[p][k]);
        return;
    }
    if (r->type == RS_NUM) {   /* stops at both ends; Auto lies below the lowest value */
        extern int gpu_hdr_white(void);
        int x = rs_num(r), was = x, isauto = x < r->idx;
        if (isauto) { x = gpu_hdr_white(); if (x < r->idx) x = r->idx; }   /* from what Auto gives now: no jump */
        x += step;
        if (x > r->n) x = r->n;
        if (x < r->idx) x = r->def < r->idx && !isauto ? r->def : r->idx;
        if (x == was) return;
        char b[16]; snprintf(b, sizeof b, "%d", x);
        rs_set(r->key, x == r->def ? "" : b);
        return;
    }
    int i = (rs_index(r) + step + r->n) % r->n;
#ifdef _WIN32
    if (r->type == RS_GPU) {   /* only Auto and the cards the PC has */
        extern char g_gpu_names[4][96];
        while (i > 0 && !g_gpu_names[i - 1][0]) i = (i + step + r->n) % r->n;
    }
    if (!strcmp(r->key, "GT_FSR") && step && !rs_dlss_can())
        while (atoi(r->vals[i]) >= 11) i = (i + step + r->n) % r->n;
    if (!strcmp(r->key, "GT_FG") && step && !rs_dlss_can())
        while (atoi(r->vals[i]) == 4) i = (i + step + r->n) % r->n;
#endif
    if (r->type == RS_HDTEX) {
        char folder[512];
        rs_ini_get("launcher", "HdFolder", folder, sizeof folder);   /* "" = the default "textures" folder */
        rs_set(r->key, i ? folder : "0");
        return;
    }
    if (r->type == RS_HDMOV) {
        char folder[512];
        rs_ini_get("launcher", !strcmp(r->key, "GT_HDMODEL") ? "HdChrFolder" : "HdMovFolder", folder, sizeof folder);   /* "" = the default "models" / "movies" folder */
        rs_set(r->key, i ? folder : "0");
        return;
    }
    rs_set(r->key, r->vals[i]);
    if (!strcmp(r->key, "GT_SHARDS")) rs_set("GT_RUNES", i ? "FFFF" : "");   /* the launcher's cheat sets both */
}

int invui_rs_is_open(void) { return g_rs.open != 0; }
void invui_rs_toggle(int port) {
    g_rs.open = !g_rs.open;
    g_rs.menu = -1; g_rs.sel = g_rs.top = 0;
    g_rs.port = port >= 0 && port < 4 ? port : 0;
    g_rs.map_port = 0;
    for (int i = 0; i < 4; i++) { g_rs.prev[i] = 0xFFFF; g_rs.prev_a[i] = g_rs.prev_b[i] = g_rs.prev_y[i] = 1; }
    g_rs.confirm = 0;   /* the press that opened it does not count */
    LOG("[rs] page %s\n", g_rs.open ? "open" : "closed");
}
int invui_rs_open(void) { return g_rs.open; }

/* A number row with left or right (or a mouse button) held: dir now, 0 = let go. One step at the press (the caller's), after 0.4 s
 * 20 a second, after another second 60. The steps still to make. press: it went
 * down just now, on this row (the A that opened the section does not count). who: 0..3 the pads, 4 the mouse. */
static int rs_hold(int who, int dir, int press) {
    static struct { int dir; const RsRow *row; double t0; int done; } h[5];
#ifdef _WIN32
    LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); double now = (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
    const RsRow *r = g_rs.menu >= 0 ? &kRsMenus[g_rs.menu].rows[g_rs.sel] : NULL;
    if (!dir || !r || r->type != RS_NUM) { h[who].dir = 0; return 0; }
    if (press) { h[who].dir = dir; h[who].row = r; h[who].t0 = now; h[who].done = 0; return 0; }
    if (h[who].dir != dir || h[who].row != r) { h[who].dir = 0; return 0; }
    double t = now - h[who].t0 - 0.4;
    int want = t <= 0 ? 0 : t < 1 ? (int)(t * 20) : 20 + (int)((t - 1) * 60), n = want - h[who].done;
    h[who].done = want;
    return (n > 5 ? 5 : n) * dir;                             /* after a hitch: no leap */
}

/* buttons: bit 0..5 = d-pad up / down / left / right, START, BACK; analog[0] = A, [1] = B */
int invui_rs_input(int port, uint16_t buttons, const uint8_t *analog, int16_t lx, int16_t ly) {
    if (!g_rs.open) return 0;
    if (port < 0 || port > 3) return 1;
    uint16_t b = buttons;
    if (ly > 20000) b |= 1; if (ly < -20000) b |= 2; if (lx < -20000) b |= 4; if (lx > 20000) b |= 8;
    uint16_t edge = (uint16_t)(b & ~g_rs.prev[port]);
    int a = analog[0] > 30, bb = analog[1] > 30, a_edge = a && !g_rs.prev_a[port], b_edge = bb && !g_rs.prev_b[port];
    int yy = analog[3] > 30, y_edge = yy && !g_rs.prev_y[port];
    g_rs.prev[port] = b; g_rs.prev_a[port] = a; g_rs.prev_b[port] = bb; g_rs.prev_y[port] = yy;
    if (g_rs.confirm) {   /* "Restart the game now?" A yes, B no */
        if (a_edge) rs_restart();
        else if (b_edge || (edge & 0x10)) g_rs.confirm = 0;
        return 1;
    }
#ifdef _WIN32   /* rs_restart is Windows only: elsewhere no Y prompt and no question */
    if (y_edge && g_rs.restart_need) { g_rs.confirm = 1; g_rs.port = port; return 1; }
#else
    (void)y_edge;
#endif
    if (edge || a_edge || b_edge) g_rs.port = port;   /* prompts follow the pad in use */
    int n = g_rs.menu < 0 ? RS_MENUS : kRsMenus[g_rs.menu].n;
    if (edge & 1) g_rs.sel = (g_rs.sel + n - 1) % n;
    if (edge & 2) g_rs.sel = (g_rs.sel + 1) % n;
    if (g_rs.sel < g_rs.top) g_rs.top = g_rs.sel;
    if (g_rs.sel >= g_rs.top + RS_VISIBLE) g_rs.top = g_rs.sel - RS_VISIBLE + 1;
    if (g_rs.menu < 0) {
        if (a_edge || (edge & 8)) { g_rs.map_port = port; g_rs.menu_sel = g_rs.sel; g_rs.menu = g_rs.sel; g_rs.sel = g_rs.top = 0; }
        else if (b_edge || (edge & 0x10)) { g_rs.open = 0; LOG("[rs] page closed\n"); }
        return 1;
    }
    int step = (edge & 8) || a_edge ? 1 : (edge & 4) ? -1 : 0;
    int run = rs_hold(port, (b & 8) || a ? 1 : (b & 4) ? -1 : 0, step != 0);
    if (!step) step = run;
    if (step) rs_change(&kRsMenus[g_rs.menu].rows[g_rs.sel], step);
    if (b_edge) { g_rs.menu = -1; g_rs.sel = g_rs.menu_sel; g_rs.top = 0; }
    else if (edge & 0x10) { g_rs.open = 0; LOG("[rs] page closed\n"); }
    return 1;
}

/* The mouse in RECOMP SETTINGS (Windows): its place in the page's 640 x 480 units and its buttons. 0 = no mouse
 * (another window has the focus, or not Windows). */
static int rs_mouse(float *vx, float *vy, int *lb, int *rb) {
#ifdef _WIN32
    extern void *gpu_window(void);
    HWND w = (HWND)gpu_window();
    POINT p; RECT r;
    if (!w || GetForegroundWindow() != w || !GetCursorPos(&p) || !ScreenToClient(w, &p) || !GetClientRect(w, &r)) return 0;
    if (r.right <= 0 || r.bottom <= 0 || g_ui.scale <= 0) return 0;
    float px = (float)p.x * g_ui.bb_w / (float)r.right, py = (float)p.y * g_ui.bb_h / (float)r.bottom;   /* back buffer pixels */
    *vx = (px - g_ui.ox) / g_ui.scale; *vy = (py - g_ui.oy) / g_ui.scale;
    *lb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0; *rb = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    return 1;
#else
    (void)vx; (void)vy; (void)lb; (void)rb;
    return 0;
#endif
}

/* Mouse: moving it over a row selects the row; the left button opens a section or takes the next value, the right
 * button the value before. A click on "Back" under the list (or a right click beside the rows) goes back / closes.
 * Holding the pointer on the ^ / v zone above / below the list scrolls it. x, y, w, rh: the list's layout. */
static void rs_mouse_input(float x, float y, float w, float rh, int n, int vis, float dt) {
    static float pmx = -1, pmy = -1, hold; static int plb = 1, prb = 1;
    float mx, my; int lb, rb;
    if (!g_rs.open || !rs_mouse(&mx, &my, &lb, &rb)) { plb = prb = 1; return; }
    int moved = fabsf(mx - pmx) > 0.5f || fabsf(my - pmy) > 0.5f, l_edge = lb && !plb, r_edge = rb && !prb;
    pmx = mx; pmy = my; plb = lb; prb = rb;
    float ry0 = y + 54.0f - 4.0f, list_h = (float)vis * rh;
    int in_x = mx >= x + 12.0f && mx <= x + w - 12.0f;
    int row = in_x && my >= ry0 && my < ry0 + list_h ? (int)((my - ry0) / rh) : -1;
    if (row >= 0 && g_rs.top + row < n) {
        if (moved) g_rs.sel = g_rs.top + row;
        if (g_rs.sel != g_rs.top + row) return;
        if (g_rs.menu < 0) {
            if (l_edge) { g_rs.menu_sel = g_rs.sel; g_rs.menu = g_rs.sel; g_rs.sel = g_rs.top = 0; }
        } else {
            int run = rs_hold(4, lb ? 1 : rb ? -1 : 0, l_edge || r_edge), step = l_edge ? 1 : r_edge ? -1 : run;
            if (step) rs_change(&kRsMenus[g_rs.menu].rows[g_rs.sel], step);
        }
        return;
    }
    if (in_x && n > vis && (my < ry0 ? my > ry0 - 18.0f : my < ry0 + list_h + 14.0f)) {   /* scroll zones */
        hold += dt;
        if (hold > 0.18f) {
            hold = 0;
            if (my < ry0 && g_rs.top > 0) g_rs.sel = --g_rs.top;
            else if (my >= ry0 && g_rs.top + vis < n) { g_rs.top++; g_rs.sel = g_rs.top + vis - 1; }
        }
        return;
    }
    hold = 0;
    float by = y + 54.0f + RS_VISIBLE * rh + 22.0f;                 /* the prompt line: "Back" / "Close" */
    int on_back = mx >= x && mx <= x + w && my >= by && my <= by + 26.0f;
    if ((l_edge && on_back) || r_edge) {
        if (g_rs.menu < 0) { g_rs.open = 0; LOG("[rs] page closed\n"); }
        else { g_rs.menu = -1; g_rs.sel = g_rs.menu_sel; g_rs.top = 0; }
    }
}

/* The line about the row: one line, or two smaller ones when it would have to shrink below 80 % or be cut. */
static void draw_rs_help(const char *s, float y, float max_w, float a) {
    float need = measure_text_w(s, 12.0f);
    size_t n = strlen(s), cut = 0;
    if (need * 0.80f > max_w && n < 400) {
        float best = 1e9f;
        char l[2][400];
        for (size_t i = 1; i + 1 < n; i++) {   /* the space that makes the longer half the shortest */
            if (s[i] != ' ' || s[i + 1] == ' ' || strchr(":;?!", s[i + 1])) continue;
            snprintf(l[0], sizeof l[0], "%.*s", (int)i, s);
            float w0 = measure_text_w(l[0], 12.0f), w1 = need - w0, big = w0 > w1 ? w0 : w1;
            if (big < best) { best = big; cut = i; }
        }
        if (cut) {
            float size = best * (9.6f / 12.0f) > max_w ? 12.0f * max_w / best : 9.6f;
            snprintf(l[0], sizeof l[0], "%.*s", (int)cut, s);
            snprintf(l[1], sizeof l[1], "%s", s + cut + 1);
            for (int i = 0; i < 2; i++) draw_text(l[i], 320.0f, y - 2.0f + (float)i * 11.0f, size, 1, 0.80f, 0.78f, 0.74f, a);
            return;
        }
    }
    draw_text_fit(s, 320.0f, y, 12.0f, max_w, 1, 0.80f, 0.78f, 0.74f, a);
}

static void draw_rs_page(float dt) {
    g_rs.anim += (g_rs.open ? 1.0f : -1.0f) * dt * 6.0f;
    if (g_rs.anim < 0) g_rs.anim = 0; if (g_rs.anim > 1) g_rs.anim = 1;
    float a = g_rs.anim;
    if (a <= 0.0f) return;
    rs_achv_rows();
    int menu = g_rs.menu, sel = g_rs.sel, top = g_rs.top, port = g_rs.port;
    const RsMenu *m = menu >= 0 && menu < RS_MENUS ? &kRsMenus[menu] : NULL;
    int n = m ? m->n : RS_MENUS;
    if (sel >= n) sel = 0;
    int vis = n < RS_VISIBLE ? n : RS_VISIBLE;
    float lx = -(g_ui.ox / g_ui.scale), lw = g_ui.bb_w / g_ui.scale;   /* the whole window in logical units */
    draw_round_rect(lx, -g_ui.oy / g_ui.scale, lw, g_ui.bb_h / g_ui.scale, 0.0f, 0.0f, 0.0f, 0.0f, 0.62f * a);
    const float rh = 28.0f, w = 470.0f;
    float h = 64.0f + RS_VISIBLE * rh + 62.0f, x = 320.0f - w * 0.5f, y = 240.0f - h * 0.5f;
    rs_mouse_input(x, y, w, rh, n, vis, dt);
    menu = g_rs.menu; sel = g_rs.sel; top = g_rs.top;
    m = menu >= 0 && menu < RS_MENUS ? &kRsMenus[menu] : NULL;
    n = m ? m->n : RS_MENUS;
    if (sel >= n) sel = 0;
    vis = n < RS_VISIBLE ? n : RS_VISIBLE;
    draw_round_rect(x, y, w, h, 10.0f, 0.07f, 0.05f, 0.09f, 0.94f * a);
    draw_round_border(x, y, w, h, 10.0f, 2.0f, 0.78f, 0.78f, 0.84f, a);
    char title[64];
    snprintf(title, sizeof title, ui_t(m ? "RECOMP SETTINGS  -  %s" : "RECOMP SETTINGS"), m ? ui_t(m->title) : "");
    draw_text_fit(title, 320.0f, y + 14.0f, 21.0f, w - 30.0f, 1, 1.00f, 0.88f, 0.66f, a);
    float ry = y + 54.0f;
    for (int k = 0; k < vis; k++, ry += rh) {
        int i = top + k;
        if (i >= n) break;
        int on = i == sel;
        if (on) draw_round_rect(x + 12.0f, ry - 4.0f, w - 24.0f, rh - 2.0f, 6.0f, 0.36f, 0.16f, 0.48f, 0.85f * a);   /* menu purple */
        float tr = on ? 1.0f : 0.86f, tg = on ? 0.96f : 0.80f, tb = on ? 0.88f : 0.70f;
        if (!m) {
            draw_text(ui_t(kRsMenus[i].title), 320.0f, ry, 15.0f, 1, tr, tg, tb, a);
            continue;
        }
        const RsRow *r = &m->rows[i];
        draw_text_fit(ui_t(r->label), x + 26.0f, ry, 15.0f, w * 0.5f - 30.0f, 0, tr, tg, tb, a);
        char v[48]; const char *val = ""; int is_def = 1;
        if (r->type == RS_PADMAP) {
            int pm[14]; rs_padmap(g_rs.map_port, pm);
            val = rs_src_name(g_rs.map_port, pm[r->idx]); is_def = pm[r->idx] == kPadDef[r->idx];
        } else if (r->type == RS_PADPLAYER) {
            val = ui_t(r->names[g_rs.map_port]);
        } else if (r->type == RS_PADRESET) {
            val = on ? ui_t("Press A") : "";
        } else if (r->type == RS_ACHV) {
            is_def = !achv_unlocked(r->idx); val = ui_t(is_def ? "Locked" : "Unlocked");
        } else if (r->type == RS_NUM) {
            static char nb[24]; rs_num_text(r, nb, sizeof nb); val = nb; is_def = rs_num(r) == r->def;
        } else {
            int ci = rs_index(r); val = ui_t(r->names[ci]); is_def = ci == r->def;
#ifdef _WIN32
            if (r->type == RS_GPU && ci > 0) {   /* the card's name, as found at start ("Card 2" when there is none) */
                extern char g_gpu_names[4][96];
                if (g_gpu_names[ci - 1][0]) val = g_gpu_names[ci - 1];
            }
#endif
        }
        if (r->type == RS_PADRESET || r->type == RS_ACHV) snprintf(v, sizeof v, "%s", val);
        else snprintf(v, sizeof v, on ? "<  %s  >" : "%s", val);
        draw_text_fit(v, x + w - 26.0f, ry, 15.0f, w * 0.5f - 30.0f, 2, 1.00f, is_def ? 0.88f : 0.98f, is_def ? 0.66f : 0.40f, a);
    }
    if (n > vis) {   /* scroll marks */
        if (top > 0) draw_text("^", x + w - 14.0f, y + 50.0f, 11.0f, 1, 0.80f, 0.78f, 0.74f, a);
        if (top + vis < n) draw_text("v", x + w - 14.0f, y + 54.0f + RS_VISIBLE * rh - 14.0f, 11.0f, 1, 0.80f, 0.78f, 0.74f, a);
    }
    float hy = y + 54.0f + RS_VISIBLE * rh + 4.0f;
    if (m) {
        const RsRow *r = &m->rows[sel];
        char help[400];
        snprintf(help, sizeof help, "%s%s", ui_t(r->help), r->flags & RS_RESTART ? ui_t("  (next start)") : "");
        if (r->key && (!strcmp(r->key, "GT_HDMOVIES") || !strcmp(r->key, "GT_HDAUDIO"))) snprintf(help, sizeof help, "%s", hds_text(!strcmp(r->key, "GT_HDAUDIO")));   /* what really runs */
        if (r->key && !strcmp(r->key, "GT_HDMODEL")) snprintf(help, sizeof help, "%s", hds_text(2));
        draw_rs_help(help, hy, w - 30.0f, a);
    } else {
        draw_rs_help(ui_t("Saved for next time too. Mouse: click a row, right click goes back. Pad: L3 + R3 opens this page"), hy, w - 30.0f, a);
    }
    /* button prompts in the style of the pad in use (Xbox / PlayStation / Nintendo / keyboard) */
    static const int gb[3] = { 0, 1, 3 };
    const char *lb[3] = { ui_t(m ? (m->rows == g_achv_rows ? "Show" : "Change") : "Open"), ui_t(m ? "Back" : "Close"), ui_t("Restart now") };
#ifdef _WIN32
    int np = g_rs.restart_need ? 3 : 2;
#else
    int np = 2;
#endif
    float ps = 12.0f, pw = prompts_width(port, gb, lb, np, ps), px = 320.0f - pw * 0.5f, py = hy + 24.0f;
    for (int i = 0; i < np; i++) px = draw_prompt(port, gb[i], lb[i], px, py, ps, 1, a);
    if (g_rs.confirm) {   /* the question, over the page */
        float cw = 380.0f, ch = 120.0f, cx0 = 320.0f - cw * 0.5f, cy0 = 240.0f - ch * 0.5f;
        draw_round_rect(cx0, cy0, cw, ch, 10.0f, 0.05f, 0.03f, 0.07f, 0.97f * a);
        draw_round_border(cx0, cy0, cw, ch, 10.0f, 2.0f, 1.00f, 0.88f, 0.66f, a);
        draw_text_fit(ui_t("Restart the game now?"), 320.0f, cy0 + 14.0f, 19.0f, cw - 30.0f, 1, 1.00f, 0.88f, 0.66f, a);
        draw_text_fit(ui_t("Progress since your last save is lost:"), 320.0f, cy0 + 44.0f, 12.0f, cw - 30.0f, 1, 0.86f, 0.84f, 0.80f, a);
        draw_text_fit(ui_t("save your character in the Tower first."), 320.0f, cy0 + 60.0f, 12.0f, cw - 30.0f, 1, 0.86f, 0.84f, 0.80f, a);
        static const int cb[2] = { 0, 1 };
        const char *cl[2] = { ui_t("Restart"), ui_t("Cancel") };
        float cpw = prompts_width(port, cb, cl, 2, ps), cpx = 320.0f - cpw * 0.5f;
        for (int i = 0; i < 2; i++) cpx = draw_prompt(port, cb[i], cl[i], cpx, cy0 + 88.0f, ps, 1, a);
    }
}

/* =========================================================================
 * Achievement pop-up (achv.c): a medallion drops in at the top centre, the plate opens out of it to both sides,
 * the text fades in, and after a few seconds it all slides back up. Drawn over everything, also over RECOMP
 * SETTINGS (its ACHIEVEMENTS page shows a pop-up again).
 * ========================================================================= */
static float achv_ease_out_back(float x) {   /* 0..1, overshoots a little before it settles */
    if (x <= 0) return 0; if (x >= 1) return 1;
    const float c1 = 1.70158f, c3 = c1 + 1.0f; float y = x - 1.0f;
    return 1.0f + c3 * y * y * y + c1 * y * y;
}
static float achv_step(float t, float t0, float t1) {   /* smooth 0..1 between t0 and t1 */
    float x = (t - t0) / (t1 - t0);
    if (x <= 0) return 0; if (x >= 1) return 1;
    return x * x * (3.0f - 2.0f * x);
}
static void draw_achv_popup(void) {
    const AchvDef *d; float t, total;
    if (!achv_popup(&d, &t, &total)) return;
    const float W = 312.0f, H = 58.0f, MR = 22.0f, top = 22.0f;
    float out = achv_step(t, total - 0.45f, total);                       /* leaving */
    float drop = achv_ease_out_back(t / 0.40f);                           /* medallion comes down */
    float open = achv_step(t, 0.30f, 0.75f) * (1.0f - achv_step(t, total - 0.75f, total - 0.40f));   /* plate width */
    float txt = achv_step(t, 0.60f, 0.95f) * (1.0f - achv_step(t, total - 0.90f, total - 0.65f));
    float a = 1.0f - out;
    float y = top - (1.0f - drop) * (top + H + 12.0f) - out * (top + H + 12.0f);
    float w = 2.0f * MR + 14.0f + (W - 2.0f * MR - 14.0f) * open, x = 320.0f - w * 0.5f;
    float mx = x + MR + 7.0f, my = y + H * 0.5f;                          /* medallion centre */
    float pulse = 0.5f + 0.5f * sinf(t * 5.0f);
    float flash = 1.0f - achv_step(t, 0.30f, 1.10f);                      /* bright at the moment it lands */
    /* plate: dark body in the settings page's colours, gold rim that glows with the pulse */
    goth_glow(320.0f, my, w * 0.5f + 26.0f, 1.00f, 0.74f, 0.26f, (0.10f + 0.10f * pulse + 0.35f * flash) * a);
    draw_round_rect(x + 2.0f, y + 3.0f, w, H, H * 0.5f, 0.0f, 0.0f, 0.0f, 0.45f * a);
    draw_round_rect(x, y, w, H, H * 0.5f, 0.07f, 0.05f, 0.09f, 0.96f * a);
    draw_round_rect(x + 3.0f, y + 3.0f, w - 6.0f, H * 0.42f, H * 0.21f, 0.36f, 0.16f, 0.48f, 0.22f * a);   /* sheen */
    draw_round_border(x, y, w, H, H * 0.5f, 2.0f, 1.00f, 0.80f + 0.10f * pulse, 0.36f + 0.20f * pulse, a);
    /* medallion: glow, dark disc, gold ring, a cup made of plain shapes */
    goth_glow(mx, my, MR * (2.1f + 0.3f * pulse + 1.2f * flash), 1.00f, 0.78f, 0.30f, (0.45f + 0.20f * pulse + 0.35f * flash) * a);
    draw_disc(mx, my, MR, 0.0f, 0.16f, 0.09f, 0.20f, a);
    draw_disc(mx, my, MR, 2.5f, 1.00f, 0.84f, 0.42f, a);
    draw_disc(mx, my, MR - 4.5f, 1.0f, 0.78f, 0.56f, 0.22f, 0.8f * a);
    const float gr = 1.00f, gg = 0.84f, gb = 0.38f;
    draw_disc(mx - 8.0f, my - 4.5f, 4.5f, 1.6f, gr, gg, gb, a);                           /* handles */
    draw_disc(mx + 8.0f, my - 4.5f, 4.5f, 1.6f, gr, gg, gb, a);
    draw_round_rect(mx - 7.5f, my - 11.0f, 15.0f, 13.0f, 6.0f, gr, gg, gb, a);            /* bowl */
    draw_round_rect(mx - 7.5f, my - 11.0f, 15.0f, 5.0f, 1.5f, gr, gg, gb, a);             /* flat rim */
    draw_round_rect(mx - 1.5f, my + 1.0f, 3.0f, 7.0f, 1.0f, gr * 0.9f, gg * 0.9f, gb * 0.9f, a);   /* stem */
    draw_round_rect(mx - 6.5f, my + 7.5f, 13.0f, 3.5f, 1.5f, gr, gg, gb, a);              /* foot */
    draw_round_rect(mx - 4.5f, my - 8.5f, 2.2f, 7.0f, 1.1f, 1.0f, 1.0f, 0.92f, 0.75f * a);   /* highlight */
    for (int k = 0; k < 5; k++) {   /* sparks that fly out of the medallion as it lands */
        float life = (t - 0.32f) / 0.9f;
        if (life <= 0 || life >= 1) break;
        float ang = 0.6f + (float)k * 1.2566f + t * 0.8f, rr = MR + 34.0f * life;
        draw_disc(mx + cosf(ang) * rr, my + sinf(ang) * rr * 0.8f, 2.2f * (1.0f - life) + 0.6f, 0.0f, 1.0f, 0.92f, 0.60f, (1.0f - life) * a);
    }
    if (txt <= 0.01f) return;
    float tx = x + 2.0f * MR + 16.0f, tw = W - 2.0f * MR - 34.0f, ta = txt * a;
    draw_text_fit(ui_t("ACHIEVEMENT UNLOCKED"), tx, y + 8.0f, 9.0f, tw, 0, 1.00f, 0.80f, 0.40f, ta);
    draw_text_fit(ui_t(d->name), tx, y + 18.0f, 18.0f, tw, 0, 1.00f, 0.96f, 0.88f, ta);
    draw_text_fit(ui_t(d->desc), tx, y + 39.0f, 11.0f, tw, 0, 0.86f, 0.80f, 0.70f, ta);
}
static int achv_showing(void) { const AchvDef *d; float t, total; return achv_popup(&d, &t, &total); }

/* =========================================================================
 * Public Entry Point (called from flip_impl() in gpu_d3d11.c before Present)
 * ========================================================================= */
static int g_again;   /* invui_draw_again: the same frame once more, nothing moves on */
void invui_draw_again(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *bb_rtv, uint32_t bb_w, uint32_t bb_h,
                      float wide_k, InvuiCompileFn compile_fn) {
    g_frame_id--;          /* invui_draw counts it up again */
    g_again = 1;
    invui_draw(dev, ctx, bb_rtv, bb_w, bb_h, wide_k, 1, compile_fn);
    g_again = 0;
}

void invui_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                ID3D11RenderTargetView *bb_rtv, uint32_t bb_w, uint32_t bb_h,
                float wide_k, int overscan, InvuiCompileFn compile_fn) {
    (void)overscan;

    int ui_on = invui_enabled();   /* off (Classic inventory): only the RECOMP SETTINGS page is drawn */
    extern char g_bugrep_toast[]; extern uint64_t g_bugrep_toast_until;   /* F12 bug report (bugrep.c) */
    int toast = sched_now_100ns() < g_bugrep_toast_until;
    if (!g_again) achv_tick();
    if (achv_showing()) toast |= 2;   /* a pop-up is drawn even with everything else off */
    if ((!ui_on && !g_rs.open && g_rs.anim <= 0.0f && !toast) || !dev || !ctx || !bb_rtv || bb_w == 0 || bb_h == 0) {
        g_frame_id++;
        return;
    }
    if (!invui_init_d3d(dev, compile_fn)) {
        g_frame_id++;
        return;
    }
    /* The game's screen saver (black screen with flaming axes after ~10 min without input) runs its own loop inside
     * ScreenSaver (5A100): its idle counter [13654C] is set to 0x8CA0 at 5A1BB for the whole loop and cleared at
     * 5A267; outside it the counter stays below 0x8CA0. Nothing of ours is drawn over it (the shop panel was). */
    if (RD32(0x13654Cu) >= 0x8CA0u) {
        g_frame_id++;
        return;
    }

    /* Map 640x480 logical space centered in the native back buffer */
    float sx = (float)bb_w / INVUI_REF_W;
    float sy = (float)bb_h / INVUI_REF_H;
    g_ui.scale = (sx < sy) ? sx : sy;
    g_ui.ox    = ((float)bb_w - INVUI_REF_W * g_ui.scale) * 0.5f;
    g_ui.oy    = ((float)bb_h - INVUI_REF_H * g_ui.scale) * 0.5f;
    g_ui.bb_w  = (float)bb_w;
    g_ui.bb_h  = (float)bb_h;

    g_ui.vert_count  = 0;
    g_ui.batch_count = 0;

    /* Count joined players so 1P gets a slightly roomier layout and 2-4P stay compact */
    int n_joined = 0;
    for (int port = 0; port < 4; port++) {
        uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        if (RD32(pl_va + OFF_PL_JOINED) != 0) n_joined++;
    }
    if (n_joined == 0) n_joined = 1;

    uint32_t game_mode = RD32(VA_GAME_MODE);
    uint32_t paused    = RD32(VA_PAUSED);

    if (!g_hud.tried) hud_init(dev);
    if (ui_on) draw_hud();   /* HD HUD panels, under the item wheel */

    for (int port = 0; port < 4; port++) {
        uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        if (RD32(pl_va + OFF_PL_JOINED) == 0) continue;

        /* Full inventory panel (Tower menu / post-level): the game's own again (GitHub issue #3), not drawn here */
        (void)draw_full_panel;

        /* In-level mini inventory radial wheel */
        if (ui_on && game_mode == 0x4010u && !paused) {
            draw_mini_wheel(port, n_joined);
            draw_active_tray(port, n_joined);
        }
    }

    /* HD shop columns (do_shop state 7) */
    static uint64_t last_t;
    uint64_t now_t = sched_now_100ns();
    float dt = last_t && now_t > last_t ? (float)(now_t - last_t) / 1e7f : 0.016f;
    if (dt > 0.1f) dt = 0.1f;
    if (g_again) dt = 0;
    else last_t = now_t;
    if (ui_on) draw_shop(wide_k, dt);
    draw_rs_page(dt);
    if (toast & 1) draw_text(g_bugrep_toast, INVUI_REF_W * 0.5f, 24.0f, 11.0f, 1, 1.0f, 0.95f, 0.80f, 1.0f);
    draw_achv_popup();

    invui_flush(ctx, bb_rtv, bb_w, bb_h);
    g_frame_id++;
}

/* =========================================================================
 * Game hooks (recomp/lift.py SOURCE_PATCHES): with GT_INVUI=1 the game's own inventory drawing returns early.
 * print_n_of_m (59030) reports each port whose draw_inventory_panel ran this frame, with its fade (0..255).
 * ========================================================================= */
void invui_panel_hook(uint32_t x0, uint32_t alpha) {
    invui_notify_panel((int)(x0 / 128u), (float)alpha / 255.0f);
}

/* =========================================================================
 * Wheel controls (called from XInputGetState, hle.c fill_state): while a player's wheel is open, the right
 * stick points at an item on the current page and LB/RB (L1/R1) turn the page. Returns 1 when the wheel is
 * open, so the caller hides those inputs from the game. The d-pad still works through the game's own code.
 * ========================================================================= */
static void set_selection(uint32_t pl_va, uint32_t mi_va, int slot) {
    WR32(mi_va + 0x00u, (uint32_t)slot);
    /* label = mini_inventory_set_selection_info (613C0): first table entry whose type and flags match the slot */
    uint32_t p_va = pl_va + OFF_PL_POWERUPS + (uint32_t)slot * 0x10u;
    uint32_t type = RD32(p_va + 0x04u), flags = RD32(p_va + 0x0Cu);
    uint32_t count = RD32(VA_MINI_INV_COUNT);
    if (count == 0 || count > 128) return;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t e = VA_MINI_INV_ITEMS + i * 12u;
        uint32_t ifl = RD32(e + 4u);
        if (RD32(e) == type && (flags & ifl) == ifl) { WR32(mi_va + 0x24u, RD32(e + 8u)); return; }
    }
    WR32(mi_va + 0x24u, RD32(VA_MINI_INV_ITEMS + (count - 1u) * 12u + 8u));
}

static int prev_lb[4], prev_rb[4], prev_r3[4], wheel_was[4];   /* wheel_was: it was open at the last look */
void invui_rb_vars(void) {   /* rollback (rb.c): what the game can feel; the rest of this file only draws */
#define V(x) rb_var(&x, sizeof x)
    V(prev_lb); V(prev_rb); V(prev_r3); V(wheel_was); V(g_shop); V(g_fav); V(g_fav_n); V(g_fav_gen); V(g_level_file); V(g_level_epoch);
#undef V
}
int invui_wheel_input(int port, int16_t rx, int16_t ry, int lb, int rb, int r3) {
    if (port < 0 || port > 3) return 0;
    uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t mi_va = VA_MINI_INV_STATE + (uint32_t)port * MINI_INV_STRIDE;
    int state = (int)RD32(mi_va + 0x04u);
    int lb_edge = lb && !prev_lb[port], rb_edge = rb && !prev_rb[port], r3_edge = r3 && !prev_r3[port];
    prev_lb[port] = lb; prev_rb[port] = rb; prev_r3[port] = r3;
    { static int ls[4]; static int lg = -1; if (lg < 0) lg = getenv("GT_WHEELLOG") != NULL; if (lg && (ls[port] != state || rb_edge || lb_edge)) LOG("[wheel] P%d state %d (was %d) rb %d lb %d paused %u sel %u\n", port + 1, state, ls[port], rb_edge, lb_edge, RD32(VA_PAUSED), RD32(mi_va)); ls[port] = state; }
    int opened = (state == 1 || state == 2) && !wheel_was[port]; wheel_was[port] = state == 1 || state == 2;
    if (RD32(VA_PAUSED) || (state != 1 && state != 2)) return state != 0;   /* closing: still swallow */

    int slots[32], sel = (int)RD32(mi_va), sel_pos = 0;
    int n = wheel_order(pl_va, sel, slots, &sel_pos);
    if (sel_pos < 0) sel_pos = 0;
    if (n == 0) return 1;
    if (opened) { set_selection(pl_va, mi_va, slots[0]); return 1; }      /* the game opens on the newest item, which is on the last page */
    if (r3_edge && sel >= 0 && sel < INVUI_SLOTS) {   /* mark / unmark the selected item; it stays selected */
        uint32_t p = pl_va + OFF_PL_POWERUPS + (uint32_t)sel * 0x10u;
        fav_toggle(RD32(p + 4u), RD32(p + 0xCu));
        LOG("[wheel] P%d favourite %X:%X -> %s\n", port + 1, RD32(p + 4u), RD32(p + 0xCu), getenv("GT_WHEELFAV") ? getenv("GT_WHEELFAV") : "");
        return 1;
    }
    int pages = (n + INVUI_WHEEL_PAGE - 1) / INVUI_WHEEL_PAGE;
    int page = sel_pos / INVUI_WHEEL_PAGE;

    if (pages > 1 && (lb_edge || rb_edge)) {
        page = (page + (rb_edge ? 1 : pages - 1)) % pages;
        set_selection(pl_va, mi_va, slots[page * INVUI_WHEEL_PAGE]);
        return 1;
    }
    float fx = (float)rx / 32767.0f, fy = (float)ry / 32767.0f;
    if (fx * fx + fy * fy < 0.5f * 0.5f) return 1;                 /* dead zone: keep the selection */
    int start = page * INVUI_WHEEL_PAGE;
    int shown = n - start;
    if (shown > INVUI_WHEEL_PAGE) shown = INVUI_WHEEL_PAGE;
    /* items sit clockwise from 12 o'clock; stick up = screen up */
    double gt_atan2(double, double);                                /* musl (detmath.c): same bits on every OS (netplay) */
    float ang = (float)gt_atan2(fx, fy);                            /* 0 = up, clockwise positive */
    if (ang < 0.0f) ang += 6.283185307f;
    int k = (int)floorf(ang / (6.283185307f / (float)shown) + 0.5f) % shown;
    if (slots[start + k] != sel) set_selection(pl_va, mi_va, slots[start + k]);
    return 1;
}
