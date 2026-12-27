# ANIM.PS2 — skeleton and animation format (Gauntlet: Dark Legacy, Xbox)

Parser: `gdl_anim.py` in this directory. All integers little-endian, floats IEEE 32-bit.

Evidence tags:

- **CONFIRMED** — read in the game code (`Default.xbe`) and the data agrees.
- **MEASURED** — seen in the data only (all 460 `PLAYERS/*/*/ANIM.PS2` files unless noted).
- **ASSUMPTION** / **UNKNOWN** — not determined.

Code addresses are XBE virtual addresses. Several `pdb_match.tsv` entries marked "guess" in
ANIM.OBJ / ATREE.OBJ are off; the real function starts used here are listed in section 9.

## 1. File layout

| Offset | Type | Field | Tag |
|---|---|---|---|
| 0x00 | s16 | `count` — number of tree headers ("atrees") in the file | CONFIRMED (loader 0x16000) |
| 0x02 | u16 | `version`. 0 or 8 in the data. At run time bit 15 is set and the low bits hold a slot index | CONFIRMED |
| 0x04 | u32 | offset of the directory (0x10 for version 0, 0x18 for version 8) | CONFIRMED |
| 0x08 | u32 | number of texture-mod records | MEASURED (0 when there are none) |
| 0x0C | u32 | offset of the texture-mod table, 0x58 bytes per record | CONFIRMED (relocated; indexed `i*0x58`) |
| 0x10 | u32 | version 8 only: value 8 in all files | UNKNOWN |
| 0x14 | u32 | version 8 only: one more offset, relocated by the loader | CONFIRMED offset, content UNKNOWN |

An empty file is 16 zero bytes (`count` = 0; `PLAYERS/SEL*/*/ANIM.PS2`). MEASURED, and the loader loop handles it.

Directory: `count` records of 0x24 bytes. CONFIRMED (`AtreeMatch` 0x16160 walks it with stride 0x24).

| Offset | Type | Field |
|---|---|---|
| 0x00 | char[32] | tree name, NUL-terminated. Bytes after the NUL are uninitialised junk from the exporter (MEASURED) |
| 0x20 | u32 | file offset of the tree header |

Two kinds of file use this one format (MEASURED):

- class bank `PLAYERS/<CLS>/ANIM/ANIM.PS2`: one tree (`WAR`), 26 nodes, 140 sequences, key data.
- costume `PLAYERS/<CLS>/<COLOR><NN>/ANIM.PS2`: two trees. `WAR_YEL` has 26 nodes and no
  sequences; `AXE_THROW0` is the thrown-weapon tree (1 node `GROUP`, 1 sequence `ACTIVE`).
- `SFX<COLOR>` files hold 18 to 23 effect trees and are version 8.

## 2. Tree header (0x38 bytes)

All offsets are relative to the start of this header. CONFIRMED (loader 0x16000, `AtreeInitSub` 0x15CF0).

| Offset | Type | Field |
|---|---|---|
| 0x00 | u32 | offset of the sequence table |
| 0x04 | u32 | offset of the anim header (section 5); 0 = none |
| 0x08 | u32 | offset of the object-anim list (section 8) |
| 0x0C | u32 | offset of the node table |
| 0x10 | u32 | node count |
| 0x14 | u32 | sequence count |
| 0x18 | char[32] | tree name. The loader overwrites the s16 at 0x36 with the model index, so 30 bytes are usable |

Order in the file (MEASURED): header, sequence table, node table, anim header, delta tables,
track tables, key data, object-anim list.

## 3. Node record (0x3C bytes)

CONFIRMED (`AtreeInitSub` 0x15CF0, `AtreeNodeInit` 0x15A10) unless tagged.

| Offset | Type | Field |
|---|---|---|
| 0x00 | char[32] | node name. For type 4 the bytes 0x14..0x1F are particle-system parameters (passed to `InitPsysData`) |
| 0x20 | float[3] | bind translation x, y, z: the node's position relative to its parent |
| 0x2C | s16 | type: 0 none, 1 key-framed transform, 2 object animation, 3 texture mod, 4 particle system |
| 0x2E | u8 | flags. Bit 0 = dummy: no model object is looked up, an empty transform node is created |
| 0x2F | u8 | 0 in all files (MEASURED) |
| 0x30 | u32 | flags OR-ed into the scene node (`MBTreeSetFlags`). Meaning of the bits UNKNOWN |
| 0x34 | u32 | data offset. Type 1: offset of this node's track table from the anim header. Type 2: from the object-anim list. Types 3, 4: from the sequence table |
| 0x38 | s32 | parent node index, -1 for the root. Parents come before children (the code logs an error otherwise) |

There is no bind rotation and no bind scale in the file. The bind pose is "all rotations zero". CONFIRMED
(a node with no channels in a sequence gets the identity matrix plus the bind translation, `DoAnimation` 0x14640).

A node named `DUMMY` is flagged hidden (`MBTreeSetFlags(obj, 1)`). CONFIRMED.

## 4. Sequence record (0x30 bytes)

| Offset | Type | Field | Tag |
|---|---|---|---|
| 0x00 | char[32] | sequence name (`READY`, `WALK1`, ...) | CONFIRMED (`AtreeFindSeq` 0x167E0, strcmp) |
| 0x20 | s16 | `num_frames`. Frames run 0 .. num_frames-1. 0 = sequence with no playback (`INIT`) | CONFIRMED |
| 0x22 | s16 | `rate`. Seconds per frame = (1/30) * (rate/30) * instance speed. So 30 = 30 fps, 45 = 20 fps, 15 = 60 fps. `rate` <= 0 keeps the instance speed | CONFIRMED (`InitAnim` 0x14A80, `CalcAnimInfo` 0x148C0) |
| 0x24 | s16 | loop: non-zero restarts the sequence at its end | CONFIRMED |
| 0x26 | u8 | bit 0: apply `AnimFixPos` when the sequence starts. 0 in all player files | CONFIRMED code, MEASURED 0 |
| 0x27 | u8 | 0 | MEASURED |
| 0x28 | s16 | number of texture mods run with this sequence | CONFIRMED (`DoSeqTexMods` 0x16A10) |
| 0x2A | u8 | bit 0: texture-mod frame counted from the end | CONFIRMED |
| 0x2B | u8 | 0 | MEASURED |
| 0x2C | s32 | index of the first texture-mod record, -1 = none. The loader turns it into a pointer | CONFIRMED |

Playback (CONFIRMED, `CalcAnimInfo`): `frame = (now - start) / seconds_per_frame`, a float. It is clamped
to `num_frames - 1`; at the end the sequence loops or stops. Keys are interpolated at fractional frames.

## 5. Anim header (0x1C bytes) and delta tables

At `tree + tree[0x04]`. Offsets are relative to the anim header. CONFIRMED (`SetupAnimHeader` 0x14D00, `AnimateTree` 0x14B90).

| Offset | Type | Field |
|---|---|---|
| 0x00 | u32 | offset of the rotation delta table (256 floats, radians); 0 = none |
| 0x04 | u32 | offset of the translation delta table (256 floats); 0 = none |
| 0x08 | u32 | offset of the scale delta table (256 floats); 0 = none |
| 0x0C | u32 | offset of the key data base |
| 0x10 | u32 | offset of the first track table (MEASURED: equals node 0's `0x34` value) |
| 0x14 | u32 | sequence count (copy) |
| 0x18 | u32 | node count (copy) |

Table size 256 is implied by the u8 index. One set of tables serves the whole tree.

## 6. Tracks

Each type-1 node has a track table at `anim_header + node[0x34]`: one 8-byte entry per sequence. CONFIRMED (`DoAnimation` 0x14640).

| Offset | Type | Field |
|---|---|---|
| 0x00 | u16 | channel flags |
| 0x02 | u16 | `ncomp` = number of stored components = popcount(flags & 0x777) (MEASURED equal in every track) |
| 0x04 | u32 | offset of the track's key data from the key data base |

Flags (CONFIRMED, masks at 0x1170C8 and tests in `GetAnimAngXYZVal` 0x150A0):

| Bits | Meaning |
|---|---|
| 0x001, 0x002, 0x004 | pitch, yaw, roll stored (rotation about X, Y, Z) |
| 0x010, 0x020, 0x040 | x, y, z translation offset stored |
| 0x100, 0x200, 0x400 | x, y, z scale stored |
| 0x2000 | compressed: keys after the first are u8 delta indices |
| 0x4000 | constant: one key, no bitmask (wins over 0x2000) |
| 0x8000 | rotation built by `CreatePYRMatrix`; clear = `CreateRYPMatrix`. Never set in the player files (MEASURED) |

`flags & 0xFFF == 0` means the node is not animated in that sequence: identity rotation, bind translation.
A missing component defaults to 0 (angles, translation) or 1 (scale).

Key data of one track, 4-byte aligned (CONFIRMED by code, and every byte of key data is covered with no overlap, MEASURED):

1. Constant track: `ncomp` floats. End.
2. `u32[(num_frames + 31) >> 5]` key bitmask. Bit `f` set = a key at frame `f`. The game never tests bit 0:
   the first key is frame 0 by definition (bit 0 is set in every track, MEASURED).
3. First key: `ncomp` floats, in the order pitch, yaw, roll, x, y, z, sx, sy, sz (stored components only).
4. Every later key, in frame order:
   - uncompressed: `ncomp` floats;
   - compressed: `ncomp` bytes. Component value = previous key's value + `table[byte]` (float32 add),
     with the rotation table for angles, the translation table for x/y/z, the scale table for scale.

Sampling at float frame `f` (CONFIRMED, `GetAnimAngXYZVal`):

- `f == 0`: the first key, as stored.
- `cur` = last key with frame < `f`, `next` = the key after it. Past the last key: the last key.
- If `next.frame - f > 0.125`: `t = (f - cur.frame) / (next.frame - cur.frame)`.
  Translation and scale: linear. Each angle: `d = next - cur`; if `-pi/2 < d < pi/2` then `cur + d*t`,
  else the angle stays at `cur` (no interpolation over a jump of 90 degrees or more).
- Otherwise the result is `next` (snaps within 1/8 frame of a key).
- Angles are then wrapped: `> pi` subtract 2*pi, `<= -pi` add 2*pi.

`gdl_anim.Track.sample` was compared with the emulated game function (Unicorn, real file data): 775,274 samples
over the WAR, JES, WIZ banks and `SOR/SFXBLU` (uncompressed and scale tracks), fresh state and forward playback.
99.95% bit-identical, largest difference 1.9e-9 (x87 rounding).

Not modelled: the game's backward-stepping path (frame decreasing without a restart) and the cross-fade between
two sequences (`InterpPYR` 0x15750, shortest-arc blend from the saved pose). Mirror flag (instance byte 0x13 bit 0):
negates yaw, roll, x translation and x scale (CONFIRMED, 0x14570).

## 7. Transform convention

CONFIRMED by code and by emulating the game's matrix functions against `gdl_anim` (difference < 1e-5, the game's sin/cos are polynomials).

- 4x4 matrices, row-major, **row vectors**: `v' = v * M`, translation in row 3 (floats 12..14) (`MulVecMat4` 0x9F250).
- Angles are **radians**, stored as (pitch, yaw, roll) = about (X, Y, Z).
- Elementary matrices (upper 3x3, rows), `c = cos a`, `s = sin a`:
  - `P(a) = [1,0,0] [0,c,-s] [0,s,c]`
  - `Y(a) = [c,0,-s] [0,1,0] [s,0,c]`
  - `R(a) = [c,-s,0] [s,c,0] [0,0,1]`
- `CreateRYPMatrix` 0x9F660 (flag 0x8000 clear, all player data): `M = P * Y * R` — pitch is applied to the vector first, then yaw, then roll.
- `CreatePYRMatrix` 0x9F560 (flag 0x8000 set): `M = R * Y * P`.
- Local matrix: rows 0..2 = `scale[i] * M.row[i]`, row 3 = bind translation + animated xyz (`DoAnimation`, `MulMat4Scale` 0x9ED00).
  Scale is kept beside the matrix and applied only when a scale channel exists.
- `world(node) = local(node) * world(parent)` (0xA8D60, `MulMat4` 0x9ECD0).
- Applied to a point, `P` and `R` turn clockwise seen from the +axis (standard right-hand rotation by `-a`), `Y` turns counter-clockwise (by `+a`).
- Axes (MEASURED on WAR): Y up, the character's left side is -X, knees bend toward +Z. That is a left-handed
  frame with +Z forward. ASSUMPTION for "forward": taken from the knee direction only.

## 8. How the pieces bind

**Costume to class bank.** CONFIRMED (`load_player_model_sub` 0x64F50, `load_player` 0x65A10):

- The game loads the model `players/<cls>/<color><level/10>0` with that directory's `anim` file, and the class bank `players/<cls>/anim` + `anim`.
- The player's tree is built from the **bank**: `AtreeListInit(bank_file, "WAR", ..., prefix "WAR_YEL")`. Nodes, bind
  translations, parents and tracks all come from the bank's node table. Tracks bind to nodes by position: node `i`
  owns the track table at its own `0x34` offset. No name matching between files takes place.
- The costume's own `WAR_YEL` node table is not used by `load_player`. Its use elsewhere: UNKNOWN. It matches the bank
  node for node (same count, same parents, bind translations within 0.001; four dummy names differ:
  `UNNAMED`/`L1ROOT`, `ROOT_LHIP`/`ROOT_LHIP_2`, `CHEST_L_ARM`/`CHEST_L_ARM_2`, `CHEST_R_ARM`/`CHEST_R_ARM_2`) (MEASURED, WAR).
- The costume file's other trees (`AXE_THROW0`) are found by name by `InitPlayerMissiles` 0x2C960.

**Node to model object.** CONFIRMED (`AtreeInitSub`), names MEASURED against `WAR/YEL00/OBJECTS.PS2`:

- For a node without the dummy flag: object name = `(prefix + node_name)` cut to 15 characters, prefix = `"<CLS>_<COLOR>"`
  (`WAR_YEL` + `CHEST_SE` = `WAR_YELCHEST_SE`). If the model has no such object, the tree's own name is the prefix (`WAR` + node name).
- The match is by name only. The node record holds no object index.
- WAR: 16 mesh nodes, all 16 objects exist (`L_HIP L_KNEE L_ANKLE R_HIP R_KNEE R_ANKLE CHEST_SE L_SHOULD L_ELBO L_WRIST R_SHOULD R_ELBO R_WRIST HEAD TUNIC_FU DUMMY`). The other 10 nodes are dummies.
- `WEAP_HOLD`, `S4_WAR`, `SHADOWL1` are not skeleton nodes. How they attach: UNKNOWN (not traced). `AXE_THROW0GROUP` belongs to the `AXE_THROW0` tree.

**Skinning.** The animation system writes one matrix per node into that node's model object and nothing else (CONFIRMED,
`AnimateNode` 0x16AC0). ANIM.PS2 holds no weights or vertex data (MEASURED: every byte is accounted for by the tables above).
So player animation is a rigid per-object hierarchy. Vertex blending inside the renderer was not examined: ASSUMPTION none.

**Events.** ANIM.PS2 has no event data (MEASURED, same byte accounting). The game finds sequences by name: `InitActions` 0x123A0
walks a name list in the executable (0x116B98: `READY`, `IDLE1`, ..., `STRAFE_WLKF1`, ...) and stores (sequence index, frame count)
per action. Attack and sound timing therefore live in game code. Where exactly: UNKNOWN.

**Object-anim list** (tree `0x08`): `u32 offset_of_entries (8), u32 count`, then `count` entries of 0x28 bytes:
`char[32]` object name, `s32` object index filled in at load (CONFIRMED, `InitOAnimList` 0x1A700). Empty in the class banks.

**Texture-mod records** (0x58 bytes): layout UNKNOWN beyond s16 at 0x4C and s32 at 0x50, whose product is the loop length in frames.

## 9. Real function starts

| VA | Function | Note |
|---|---|---|
| 0x14570 | per-node evaluate: `GetAnimAngXYZVal`, cross-fade, mirror | tsv "AnimSeqType" (guess) |
| 0x14640 | `DoAnimation(animdata, info, matrix, scale_out, bind_pos)` | tsv has 0x14690 |
| 0x147F0 | set a fixed frame (frame-interp entry) | unnamed |
| 0x148C0 | `CalcAnimInfo` (time to frame, end/loop) | moved, correct |
| 0x15CF0 | `AtreeInitSub(header, atree, prefix, mbflags, fatal)` | tsv has 0x15D40 |
| 0x15FE0 | `AtreeInit` | tsv has 0x16030 |
| 0x16000 | file loader / relocation (`SetupAtreeList`) | tsv has 0x16070 |
| 0x16AC0 | `AnimateNode` | tsv has 0x16AD0 |
| 0x16BF0 | `DoAnimateTree` | tsv has 0x16C00 |
| 0xA8D60 | push node matrix (`local * parent`) | tsv "MBNodeSetVis" (guess) |

## 10. Verification (WAR)

All 460 files parse (1,275 trees; 8 files are empty); every sequence of every tree samples at first, middle and last frame.

Forward kinematics, bank nodes, frame 0 (model space, units as stored):

| Node | READY x, y, z | WALK1 x, y, z |
|---|---|---|
| ROOT_PELVIS | -0.061, 2.617, -0.004 | -0.061, 2.594, -0.004 |
| L_HIP / R_HIP | -0.455, 2.760, 0.244 / 0.347, 2.746, -0.301 | -0.526, 2.736, 0.021 / 0.450, 2.701, -0.020 |
| L_KNEE / R_KNEE | -0.584, 1.682, 0.963 / 0.836, 1.533, -0.253 | -0.566, 1.699, 0.807 / 0.573, 1.474, -0.460 |
| L_ANKLE / R_ANKLE | -0.842, 0.433, 0.807 / 0.452, 0.408, -0.725 | -0.641, 0.417, 0.794 / 0.550, 0.613, -1.405 |
| L_SHOULD / R_SHOULD | -0.296, 4.215, 0.680 / 0.546, 4.212, -0.117 | -0.761, 4.255, 0.239 / 0.391, 4.243, 0.480 |
| L_WRIST / R_WRIST | -0.622, 3.072, 1.447 / 1.268, 2.950, -0.135 | -0.999, 2.829, -0.542 / 0.949, 2.818, 0.663 |
| HEAD | 0.195, 4.702, 0.348 | -0.150, 4.668, 0.455 |

Head joint is the highest node (4.70), ankle joints the lowest animated ones (0.41 to 0.43; the foot mesh hangs below its joint).
READY is a turned fighting stance (pelvis yaw 0.565 rad), so left and right match in height, not in x/z. With all rotations zero
the skeleton is symmetric: hips at x = -0.528 / 0.441, shoulders -0.617 / 0.558, ankles -0.483 / 0.394, head at y = 4.722.
