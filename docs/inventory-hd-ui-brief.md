# Brief: HD inventory UI for the Gauntlet: Dark Legacy static recomp

## Context

- The project is a static recompilation of Gauntlet: Dark Legacy (Xbox, 2002) to Windows/Linux/Android.
  The x86 game code is lifted to C. The game's memory is a flat 32-bit guest address space.
- Host code reads guest memory with `RD32(va)`, `RD16(va)`, `RD8(va)`, `RDF32(va)` and writes with `WR32(va, v)`, etc.
  All addresses below are guest virtual addresses in the shipped `Default.xbe`.
- Renderer: `runtime/src/gpu_d3d11.c`, Direct3D 11, written in C (COBJMACROS style: `ID3D11DeviceContext_Draw(ctx, ...)`).
  On Linux and Android the same file runs on DXVK. Toolchain: llvm-mingw (clang), no Visual Studio, no C++.
- The game renders at 640x480 (4:3 safe area x 32..611, y 16..463). The runtime upscales to the window and supports
  widescreen. The back buffer is `bb_rtv`, its size is `bb_w` x `bb_h`.
- HD textures: the runtime already loads PNG replacements for game textures with WIC (`hdtex.c`).
- Game logic can be replaced per function: (a) `recomp/hle.txt` maps a guest VA to a host C function, or
  (b) `SOURCE_PATCHES` in `recomp/lift.py` does a text replace in the lifted C of one function.

## Goal

Replace the game's inventory screens with a new high-resolution UI drawn by the host renderer:

1. **Full inventory panel** (Tower menu "Inventory", and after a level exit). Today it is built from low-res 2D blits.
2. **Mini inventory** (in-level, per player): cycles through active powerups and shows a text label.

Requirements:
- Draw at native window resolution, after the game frame and before `Present` (see "Hook point").
- Read all data from guest memory. Do not change game rules or save data.
- Keep the game's open/close state machine so menus, timing and sounds stay the same.
- Up to 4 players (port 0..3), each with its own panel/quadrant.
- Pure C. Keep it in one new file (for example `runtime/src/invui.c`) plus small calls from `gpu_d3d11.c`.

What I need from you: a design and C code for `invui.c` (data reading, layout, D3D11 drawing of textured quads and
text), plus the exact hook changes.

## Hook point (existing code, gpu_d3d11.c)

`flip_impl()` presents the game surface and then calls `touch_draw()` (an existing overlay) before `Present`:

```c
    if (s) {
        if (s->k > 1)
            present_wide(s->srv, s->k, overscan);
        else if (overscan && s->w == 640 && s->h == 480)
            present_srv(s->srv, -32.f * 640 / 580, -16.f * 480 / 448, 640.f * 640 / 580, 480.f * 480 / 448);
        else
            present_srv(s->srv, 0, 0, 640, 480);
    }
    ...
    touch_draw();
    IDXGISwapChain_Present(swap, 0, 0);
```

`touch_draw()` is a template for an overlay pass: it compiles a pixel shader with `compile(src, "ps_5_0")`, uses the
full-screen triangle vertex shader `blit_vs`, sets premultiplied-alpha blending, binds `bb_rtv`, sets the viewport and
scissor to the whole back buffer, and draws 3 vertices. The new UI should add its own `invui_draw()` call next to it.
`s->k` is the widescreen factor (1 = 4:3). The 4:3 game image is centered in the back buffer.

## Data layout (from the game's PDB, offsets verified against the XBE)

```c
#define PLAYERS        0xBB4F60u   /* struct player[4], stride 0x6140 */
#define PLAYER_STRIDE  0x6140u

struct P_POWERUP {               /* size 0x10 */
    /* +0x00 */ float timeleft;   /* 0 = slot empty */
    /* +0x04 */ int   type;       /* item_subtype: 5 weapon, 6 armor, 7 speed, 8 magic, 9 special */
    /* +0x08 */ float attributeadd;
    /* +0x0c */ int   specialflags;
};

/* struct player (size 0x6140), fields used here */
/* +0x0000 */ int   index;
/* +0x0008 */ int   type;            /* class: 0 WARRIOR 1 VALKYRIE 2 WIZARD 3 ARCHER 4 DWARF 5 KNIGHT 6 SORCERESS
                                        7 JESTER 8 MINOTAUR 9 FALCONESS 10 JACKAL 11 TIGRESS 12 OGRE 13 UNICORN
                                        14 MEDUSA 15 HYENA */
/* +0x000c */ int   alttype;         /* index into save.stuff[] */
/* +0x00e8 */ int   joined;          /* (field "state"): 0 = player not in game */
/* +0x00f4 */ P_ATTRIBUTES atts;     /* fight/armor/magic/speed floats at +0x10..+0x1c of atts */
/* +0x0130 */ P_POWERUP powerups[32];
/* +0x0330 */ uint8_t powerup_states[32];   /* 1 = ?, 2 = on, 3 = off (toggled by the mini inventory) */
/* +0x0350 */ int   npowerups;
/* +0x0be4 */ P_SAVE save;           /* save.stuff[alttype] at +0x0be4 + 0x350 + alttype * 0x254 */
/* +0x3658 */ float health;
/* +0x365c */ int   keys;
/* +0x3660 */ int   numpotions;
/* +0x3664 */ int   exp;
/* +0x3668 */ int   gold;
/* +0x366c */ uint16_t shards;
/* +0x366e */ uint16_t runes;
/* +0x60e4 */ int   potion_type[9];
/* +0x6108 */ int   lv;

struct P_SAVE_STUFF {            /* size 0x254, player + 0xF34 + alttype * 0x254 */
    /* +0x000 */ short potions;
    /* +0x002 */ short keys;
    /* +0x004 */ uint16_t shards;
    /* +0x006 */ uint16_t runes;
    /* +0x008 */ uint16_t legend_items;
    /* +0x00a */ short npowerups;
    /* +0x00c */ uint16_t rune_attempt1, rune_attempt2, legend_attempt1, legend_attempt2, boss_attempt1, boss_attempt2;
    /* +0x018 */ short garg_items[3];   /* fangs, feather, claw counts */
    /* +0x01e */ short crystals[8];     /* orange red purple cyan green yellow white black */
    /* +0x030 */ int   gold;
    /* +0x034 */ P_POWERUP powerups[32];
    /* +0x234 */ uint8_t powerup_states[32];
};

/* Per-port controller state: struct PLAYERCONTROL[4] at 0xBEADC0, stride 0x3C.
 * +0x08 = edges (buttons pressed this frame). Bits used by the mini inventory:
 *   0x10000000 previous item, 0x20000000 next item, 0x40000000 open / toggle item, 0x80000000 close. */
#define CONTROLS 0xBEADC0u
```

Other globals:

| VA | Meaning |
|---|---|
| `0xBD4D60` | game mode; `0x4010` = in a level (mini inventory only runs then) |
| `0x1343A8` | nonzero = paused |
| `0xBEB248` | frame time step (vsync ticks) used by the panel animation |
| `0x1362D0 + port*4` | full panel state: 0 opening, 1 open, 2 closing |
| `0x1362F4 + port*4` | full panel timer |
| `0x136548` | `full_screen_inventory_up` (1 while the fullscreen inventory is shown) |
| `0xBCD960 + port*0x28` | `_mini_inv_state` (below) |
| `0x123788` | `mini_inv_item[75]` table, `0x123B0C` = count (75) |

```c
struct _mini_inv_state {   /* 0xBCD960 + port * 0x28 */
    /* +0x00 */ int selection;          /* powerup slot 0..31, -1 = none */
    /* +0x04 */ int state;              /* 0 closed, 1 open, 2 opening, 3 closing */
    /* +0x08 */ int transition_counter; /* 0..0x80 */
    /* +0x0c */ int center_x[2];
    /* +0x14 */ int center_y[2];
    /* +0x1c */ int depth_z[2];
    /* +0x24 */ char *label_string;     /* guest pointer to the selected item's name */
};
struct mini_inv_item { int type; int specialflags; char *name; };   /* 12 bytes */
```

## Game logic to keep (decompiled by hand from the XBE)

### Mini inventory (in-level)

```c
/* 0x61440 mini_inventory_find_next_selectable_item(port), 0x614B0 = same, backwards.
 * Starts after the current selection, wraps at 32, returns the first slot with timeleft != 0, or -1. */

/* 0x613C0 mini_inventory_set_selection_info(port, slot): label = name of the first mini_inv_item where
 * item.type == powerups[slot].type && (powerups[slot].specialflags & item.specialflags) == item.specialflags;
 * if none matches, label = items[count].name. */

/* 0x615B0 mini_inventory_update(port), called once per frame per player from player update (0x69578) */
void mini_inventory_update(int port) {
    player *p = PLAYERS + port * 0x6140;
    _mini_inv_state *m = 0xBCD960 + port * 0x28;
    uint32_t edges = controls[port].edges;
    int changed = 0;
    if (game_mode != 0x4010 || paused) return;
    if (m->state == 1) {                                  /* open */
        if (p->powerups[m->selection].timeleft == 0 || (edges & 0x10000000)) {
            AudioCursorH(); changed = 1;
            int s = find_previous_selectable(port);
            if (s == -1) { m->state = 3; m->transition_counter = 0; } else m->selection = s;
        }
        if (edges & 0x20000000) {
            AudioCursorH(); changed = 1;
            int s = find_next_selectable(port);
            m->selection = s;
            if (s == -1) { m->state = 3; m->transition_counter = 0; }
        }
        if (edges & 0x40000000) {                       /* toggle the selected powerup on/off */
            AudioCursorSelect();
            uint8_t *st = &p->powerup_states[m->selection];
            *st = (*st == 2) ? 3 : 2;
        }
        if ((int)edges < 0 && m->state == 1) { AudioCursorV(); m->state = 3; changed = 1; m->transition_counter = 0; }
    } else if ((edges & 0x40000000)) {
        AudioCursorV();
        if (m->state == 0) {
            if (m->selection == -1) {
                int s = find_previous_selectable(port);
                if (s >= 0) { m->selection = s; set_selection_info(port, s); }
            }
            if (m->selection >= 0) { m->state = 2; changed = 1; m->transition_counter = 0; }
        }
    }
    switch (m->state) {
    case 1: mini_inventory_draw_label(port); break;
    case 2: /* opening */
        if (m->transition_counter >= 0x80) m->state = 1;
        else m->transition_counter = min(m->transition_counter + vsync_ticks * 4, 0x80);
        break;
    case 3: /* closing */
        if (m->transition_counter >= 0x80) m->state = 0;
        else m->transition_counter = min(m->transition_counter + vsync_ticks * 4, 0x80);
        break;
    }   /* vsync_ticks = [0xBEB238], 60 Hz vsyncs elapsed this frame */
    if (changed) set_selection_info(port, m->selection);
}

/* 0x61530 mini_inventory_draw_label(port): if label != NULL, draws it at
 * (center_x[0] + 12, center_y[1] - transition_counter + 0x67) with scale 0.45, white:
 * DrawGlowText if powerup_states[sel] == 2 (on), else DrawText. */
```

The 3D powerup model shown above the label is `mini_inv_model` (loaded by `mini_inventory_reset` 0x61390,
`MBOX_LoadModelFixed`, handle at `0xBCD954`).

### Full inventory panel

```c
/* 0x59890 init_inventory_panel(port): state = 0, timer = 0, clears blit handles.
 * 0x598C0 end_inventory_panel(port):  state = 2, timer = 0.
 * 0x59420 draw_inventory_panel(port) -> returns 1 when the closing animation finished (or player not joined).
 * Called from do_shop (Tower "Inventory" entry, 0x8198D / 0x819E3) and from the fullscreen loop (0x59941). */
int draw_inventory_panel(int port) {
    player *p = PLAYERS + port * 0x6140;
    int x0 = port * 128;                        /* per-player column, 640-wide screen */
    if (!p->joined) return 1;
    if (first frame) create blits:
        panel pieces[0..11]   (table 0x120708, struct _inv_pieces below)
        legend items[0..11]   (table 0x120B88; blank "_empty" if !PlayerHasLegendItem(player, i))
        boss shards[0..8]     (table 0x120930; none if !PlayerHasShard(player, i))
    animate_panel_piece() on every blit (slide/fade with the timer).
    stuff = &p->save.stuff[p->alttype];
    print_n_of_m(1, stuff->garg_items[0], 12, x0, alpha);   /* fangs   */
    print_n_of_m(2, stuff->garg_items[1], 20, x0, alpha);   /* feather */
    print_n_of_m(3, stuff->garg_items[2], 28, x0, alpha);   /* claw    */
    for (i = 0; i < 8; i++)
        print_n_of_m(4 + i, stuff->crystals[i], crystal_max[i], x0, alpha);  /* max = 15,100,125,150,175,200,225,250 */
    state machine: state 0: timer += dt; timer >= 120 -> state 1.
                   state 2: timer += dt; timer >= 15 -> return 1.
    if (state != 2) draw "Continue" glow text at x0 + 40, y 280 (scale 0.5).
    draw title "Inv" at x = -64 - x0, y 8 (scale 0.45).
}

struct _inv_pieces { char *name; int xp, yp, maxdigits; float scale; int dx, dy, wd, ht; };
```

Panel pieces (texture name, x, y in the 640x480 column, digits, scale, text dx, dy):

| # | name | x | y | digits | scale | dx | dy |
|---|---|---|---|---|---|---|---|
| 1 | fangs | 56 | 116 | 1 | 0.5 | 30 | 2 |
| 2 | feather | 56 | 140 | 1 | 0.5 | 30 | 2 |
| 3 | claw | 56 | 164 | 1 | 0.5 | 30 | 2 |
| 4..7 | orange/red/purple/cyan_crystle | 6 | 200/216/232/248 | 2 | 0.35 | 28 | 2 |
| 8..11 | green/yellow/white/black_crystle | 64 | 200/216/232/248 | 2 | 0.35 | 28 | 2 |

Boss shards (texture, x, y): litch_piece 0,86; dragon_piece 0,124; chimera_piece 0,167; plague_piece 22,131;
dryder_piece 0,106; genie_piece 25,72; yetti_piece 0,148; wraith_piece 0,63.

Legend items (texture, x, y): scimitar 96,32; ice_ax 76,32; lamp 94,58; billows 77,56; soul_savior 98,82;
book 54,32; fire_scroll 56,80; lantern 77,81; javilin 54,56 (slots 6 and 8 are unused).

## Mini inventory item names (table 0x123788: type, specialflags, name)

- type 9 (special): Levitation 0x1, XRay 0x2, Invisible 0x4, StopTime 0x8, FireBreath 0x10, AcidBreath 0x20,
  LightningBreath 0x40, Phoenix 0x80, Growth 0x100, EnemyShrink 0x200, Pojo 0x400, BossHorns 0x1000,
  BossMask 0x2000, BossGauntR 0x4000, BossGauntL 0x8000, Speed 0x10000, Heath 0x20000, Dummy 0x40000,
  Turbo 0x80000, Mikey 0x100000, HandOfDeath 0x200000, HealthVamp 0x400000
- type 6 (armor): Fire Shield 0x1, Elec Shield 0x2, Resist Light 0x4, Gas Mask 0x8, Resist Magic 0x10,
  Immune Fire 0x100, Immune Elec 0x200, Immune Light 0x400, Immune Acid 0x800, Immune Magic 0x1000,
  Immune Gas 0x2000, Invulnerable 0x10000, Reflective Armor 0x20000, Knockback Armor 0x40000, AntiDeath 0x80000,
  Gold Invuln 0x100000, Fire Armor 0x200000, Elec Armor 0x400000, Armor Protect 0x800000, Armor Reflect 0x1000000
- type 5 (weapon): KnockBack 0x10, KnockDown 0x20, BlownAway 0x40, Stun 0x80, KnockOver 0x100, Magic 0x200,
  Explode 0x400, PoisonGas 0x800, DeathStun 0x1000, Spike 0x2000, Grabbed 0x4000, Thrown 0x8000,
  Whirlwind 0x10000, Arrow 0x20000, FireBall 0x40000, 3Way Shot 0x80000, Super Shot 0x100000,
  Weapon Reflect 0x200000, 5Way Shot 0x400000, Weapon Heal 0x800000, No Hit 0x1000000, Weapon Turbo 0x2000000,
  Weapon Sticky 0x4000000 / 0x8000000, Hammer 0x10000000, RapidFire 0x20000000, Weapon Low 0x40000000
- fallbacks (flags 0): 5 Weapon, 7 Speed, 8 Magic, 9 Special, 6 Armor, 0 Cheat

## Suggested approach (open for your design)

1. Keep the game's state machines (they drive menus and sounds). Stop the game's own low-res drawing by making
   `disp_piece` (0x59140), `animate_panel_piece` (0x591F0), `print_n_of_m` (0x59030) and
   `mini_inventory_draw_label` (0x61530) draw nothing when the HD UI is on (HLE overrides or a runtime flag).
2. `invui_draw()` runs in `flip_impl` before `Present`. For each joined player: if `0x1362D0[port]` shows the panel
   or `_mini_inv_state.state != 0`, draw the HD version from the data above. Use the timer / transition_counter
   for the slide and fade so the timing matches the game.
3. Map the 640x480 layout to the back buffer with the same transform as `present_srv` / `present_wide`, but
   draw at full resolution. Icons: HD PNGs (one per texture name) loaded through WIC like `hdtex.c`.
   Text: a baked bitmap font atlas (PNG + glyph table) or signed-distance-field font; no external font library.
4. Settings: env var `GT_INVUI=1` (the launcher passes env vars).

Please give: the file layout, the D3D11 resources needed (shaders as C strings, one dynamic vertex buffer of
textured quads), the full `invui.c`, and the exact edits to `gpu_d3d11.c` and the HLE list.
