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
#include "rt.h"   /* RD8/RD16/RD32/RDF32 (guest memory), LOG */
#include "invui.h"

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
#define OFF_PL_HEALTH             0x3658u
#define OFF_PL_KEYS               0x365Cu
#define OFF_PL_NUMPOTIONS         0x3660u
#define OFF_PL_GOLD               0x3668u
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

static void lookup_powerup_name(int type, int flags, char *out, size_t cap) {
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
    "  if (mode == 0) {\n"
    "    float4 t = tex0.SampleLevel(smp0, i.uv, 0.0);\n"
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
static ID3D11ShaderResourceView *srv_from_rgba(ID3D11Device *dev, const void *px, UINT w, UINT h) {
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
    ID3D11Texture2D *tex = NULL;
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
                D3D11_TEXTURE2D_DESC td;
                memset(&td, 0, sizeof(td));
                td.Width = w;
                td.Height = h;
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_IMMUTABLE;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

                D3D11_SUBRESOURCE_DATA sd;
                sd.pSysMem = pixels;
                sd.SysMemPitch = (UINT)stride;
                sd.SysMemSlicePitch = 0;

                if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, &sd, &tex))) {
                    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv);
                }
            }
        }
    }

    if (pixels) free(pixels);
    if (tex)   ID3D11Texture2D_Release(tex);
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

static ID3D11ShaderResourceView *game_icon_srv(const char *shp) {   /* shp: "FIRE_SHIELD" etc. */
    static int tried;
    if (!tried) {
        tried = 1;
        g_inv_ob = invui_read_file("game/INVENTORY/objects.ps2", &g_inv_obn);
        g_inv_tx = invui_read_file("game/INVENTORY/textures.ps2", &g_inv_txn);
        LOG("[invui] game item icons: %s\n", (g_inv_ob && g_inv_tx) ? "loaded" : "not found (badges)");
    }
    if (!g_inv_ob || !g_inv_tx) return NULL;
    char want[40];
    snprintf(want, sizeof(want), "SHP_%s", shp);
    size_t wl = strlen(want);
    for (long o = 0xE0; o + 0x24 <= g_inv_obn; o++) {
        if (memcmp(g_inv_ob + o, want, wl + 1) != 0) continue;
        uint32_t idx = g_inv_ob[o + 0x1E] | (g_inv_ob[o + 0x1F] << 8);
        long d = 0xE0 + (long)idx * 0x40;
        if (d + 0x10 > g_inv_obn) return NULL;
        uint8_t fmt = g_inv_ob[d];
        uint32_t off = g_inv_ob[d + 0xC] | (g_inv_ob[d + 0xD] << 8) | (g_inv_ob[d + 0xE] << 16) | ((uint32_t)g_inv_ob[d + 0xF] << 24);
        uint32_t rgba[1024];
        if (fmt == 0x42 && (long)off + 2048 <= g_inv_txn) {
            const uint8_t *pal = g_inv_tx + off, *px = pal + 1024;
            for (int i = 0; i < 1024; i++) {
                const uint8_t *c = pal + csm1(px[i]) * 4;
                uint32_t a = c[3] >= 0x80 ? 255u : c[3] * 2u;
                rgba[i] = c[0] | (c[1] << 8) | (c[2] << 16) | (a << 24);
            }
        } else if (fmt == 0x30 && (long)off + 1536 <= g_inv_txn) {
            const uint8_t *pal = g_inv_tx + off, *px = pal + 512;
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
    if (!e->srv && !strncmp(name, "SHP_", 4)) e->srv = game_icon_srv(name + 4);   /* HD PNG wins; else the game's icon */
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

/* =========================================================================
 * Text Drawing (align: 0=left, 1=center, 2=right)
 * ========================================================================= */
static float measure_text_w(const char *s, float size_v) {
    if (!s) return 0.0f;
    return (float)strlen(s) * (size_v * 0.78f);
}

static void draw_text_raw(const char *s, float vx, float vy, float size_v, int align,
                          float r, float g, float b, float a) {
    if (!s || !s[0] || !g_ui.font_srv || a <= 0.002f) return;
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
        unsigned char ch = (unsigned char)s[i];
        if (ch < 32 || ch > 126) ch = '?';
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

static void draw_text(const char *s, float vx, float vy, float size_v, int align,
                      float r, float g, float b, float a) {
    float sh = size_v * 0.11f;
    draw_text_raw(s, vx + sh, vy + sh, size_v, align, 0.0f, 0.0f, 0.0f, a * 0.75f);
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
    int active_count = 0;
    int sel_pos = -1;
    for (int i = 0; i < INVUI_SLOTS; i++) {
        uint32_t p_va = pl_va + OFF_PL_POWERUPS + (uint32_t)i * 0x10u;
        float tl = RDF32(p_va + 0x00u);
        if (tl != 0.0f) {
            if (i == sel) sel_pos = active_count;
            active_slots[active_count++] = i;
        }
    }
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
    float cy      = (single ? INVUI_WHEEL_CY_1P     : INVUI_WHEEL_CY_MP)     + INVUI_WHEEL_SLIDE_Y * (1.0f - anim);
    float cx      = INVUI_COL_X0 + (float)port * INVUI_COL_STRIDE + INVUI_COL_STRIDE * 0.5f;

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
    float rim_r = 0.86f * 0.80f + kPortColor[port][0] * 0.20f;
    float rim_g = 0.82f * 0.80f + kPortColor[port][1] * 0.20f;
    float rim_b = 0.68f * 0.80f + kPortColor[port][2] * 0.20f;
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
            draw_disc(ix, iy, sock_r, 0.0f, 0.14f, 0.16f, 0.22f, anim * 0.94f);
            draw_disc(ix, iy, sock_r, 1.6f, 1.00f, 0.88f, 0.42f, anim);
        } else {
            draw_disc(ix, iy, sock_r, 0.0f, 0.08f, 0.10f, 0.14f, anim * 0.88f);
            if (is_on) {
                draw_disc(ix, iy, sock_r, 1.0f, 0.44f, 0.88f, 0.56f, anim * 0.85f);
            } else {
                draw_disc(ix, iy, sock_r, 0.9f, 0.42f, 0.44f, 0.50f, anim * 0.55f);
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
    if (!sel_name[0]) {
        lookup_powerup_name(sel_type, sel_flags, sel_name, sizeof(sel_name));
    }

    /* Dark frosted center hub fill */
    draw_disc(cx, cy, inner_r - 0.8f, 0.0f, 0.05f, 0.06f, 0.09f, anim * 0.90f);

    float name_sz = single ? INVUI_FONT_SMALL : INVUI_FONT_TINY;
    float stat_sz = single ? INVUI_FONT_TINY  : (INVUI_FONT_TINY * 0.90f);

    /* Selected item name (top half of hub, wrapped to 2 lines) */
    draw_text_wrapped2(sel_name, cx, cy - inner_r * 0.62f, name_sz, inner_r * 1.72f,
                       0.98f, 0.95f, 0.86f, anim);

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
    draw_text(time_buf, cx, pill_y + pill_h + 2.2f, stat_sz, 1, 0.78f, 0.84f, 0.94f, anim * 0.95f);

    /* Control hints above the wheel (below it is the HUD panel):
     *   row A: [L1]  page dots (or "3/7" on a single page)  [R1]   - L1/R1 turn the page (dim with one page)
     *   row B: d-pad with the up arm lit + "Toggle On/Off"
     * The right stick picks the item (d-pad left/right are off while the wheel is open, hle.c fill_state). */
    float fs_hint = single ? INVUI_FONT_SMALL : INVUI_FONT_TINY * 0.85f;
    float row_a = cy - outer_rad - 7.5f;
    float row_b = row_a - (single ? 13.0f : 10.0f);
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
    const char *sel_txt = "Select", *tog = "Toggle On/Off";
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
    float cx = INVUI_COL_X0 + (float)port * INVUI_COL_STRIDE + INVUI_COL_STRIDE * 0.5f;
    float x0 = cx - (float)shown * step * 0.5f + 1.5f;
    float iy = INVUI_TRAY_BOTTOM_Y - isz;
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
 * Public Entry Point (called from flip_impl() in gpu_d3d11.c before Present)
 * ========================================================================= */
void invui_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                ID3D11RenderTargetView *bb_rtv, uint32_t bb_w, uint32_t bb_h,
                float wide_k, int overscan, InvuiCompileFn compile_fn) {
    (void)wide_k;
    (void)overscan;

    if (!invui_enabled() || !dev || !ctx || !bb_rtv || bb_w == 0 || bb_h == 0) {
        g_frame_id++;
        return;
    }
    if (!invui_init_d3d(dev, compile_fn)) {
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

    for (int port = 0; port < 4; port++) {
        uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
        if (RD32(pl_va + OFF_PL_JOINED) == 0) continue;

        /* Full inventory panel (Tower menu / post-level): the game's own again (GitHub issue #3), not drawn here */
        (void)draw_full_panel;

        /* In-level mini inventory radial wheel */
        if (game_mode == 0x4010u && !paused) {
            draw_mini_wheel(port, n_joined);
            draw_active_tray(port, n_joined);
        }
    }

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

int invui_wheel_input(int port, int16_t rx, int16_t ry, int lb, int rb) {
    static int prev_lb[4], prev_rb[4];
    if (port < 0 || port > 3) return 0;
    uint32_t pl_va = VA_PLAYERS + (uint32_t)port * PLAYER_STRIDE;
    uint32_t mi_va = VA_MINI_INV_STATE + (uint32_t)port * MINI_INV_STRIDE;
    int state = (int)RD32(mi_va + 0x04u);
    int lb_edge = lb && !prev_lb[port], rb_edge = rb && !prev_rb[port];
    prev_lb[port] = lb; prev_rb[port] = rb;
    if (RD32(VA_PAUSED) || (state != 1 && state != 2)) return state != 0;   /* closing: still swallow */

    int slots[32], n = 0, sel = (int)RD32(mi_va), sel_pos = 0;
    for (int i = 0; i < INVUI_SLOTS; i++) {
        if (RDF32(pl_va + OFF_PL_POWERUPS + (uint32_t)i * 0x10u) != 0.0f) {
            if (i == sel) sel_pos = n;
            slots[n++] = i;
        }
    }
    if (n == 0) return 1;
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
    float ang = atan2f(fx, fy);                                     /* 0 = up, clockwise positive */
    if (ang < 0.0f) ang += 6.283185307f;
    int k = (int)floorf(ang / (6.283185307f / (float)shown) + 0.5f) % shown;
    if (slots[start + k] != sel) set_selection(pl_va, mi_va, slots[start + k]);
    return 1;
}
