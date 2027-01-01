/* World items: new models and animated effects for the things that lie in the levels (potions, chests, barrels, gold,
 * keys, power-ups). Part of hdmesh.c, included twice there: the guest side, then the pusher side (HDITEMS_PUSHER).
 *
 * The files have their own folder, apart from the HD textures and the HD characters: GT_ITEMS=<dir> (default "Items"
 * next to the exe), GT_ITEMS=0 = off. <dir>/items.txt says what stands for which object of the game, a line each:
 *     model <OBJECT> <name>                     <dir>/<name>.gtm + <name>_0.png in place of the object
 *     fx    <OBJECT> <sheet> <size> <y> <fps>   <dir>/<sheet>.png, 4 x 4 pictures on black, added as light, facing the
 *                                               camera, in place of the object; size and height in model units
 *     anim  <OBJECT> <name>                     like model, for an object the game has one of for every picture of a
 *                                               movement (BAROBJACTI16F07): <name>.gta moves the pieces, the number at the
 *                                               end of the object's name says which picture
 *     move  <OBJECT> <name> <fps> <y> <x> <z>   the same, but it goes round by itself, that many pictures a second, and
 *                                               always turns its front to the camera; y x z = its middle in the object
 *     burst <OBJECT> <sheet> <size> <y> <from> <to> <r> <g> <b>   for all objects of an effect of the game (a potion's magic, an
 *                                               explosion): <dir>/<sheet>.png, 8 x 8 pictures with colours multiplied by the
 *                                               alpha, once in the place of the whole effect. The pictures from..to run over
 *                                               the time the game gives it; r g b = the light it throws
 *     hide  <OBJECT>                            nothing in place of the object
 * OBJECT is a name of the bank's object table; a * at its end stands for any end. The first line that fits counts.
 * OBJECT@DG: only in the banks of the worlds D and G (levelD, levelG), for a name that is another thing elsewhere.
 *
 *     tone  <OBJECT> <0..1>                     brightness: of its new model (this line after the model's), or of the game's own
 *                                               drawing when the object has no other line
 *
 * The game draws every object through pbDrawObject. For one with a line here a BEGIN / END pair goes into the event queue
 * of hdmesh.c; between them the game's draws are only read (render state, mean light), and END draws ours with the same
 * matrix. An object the game culls gives no draws, so ours is not drawn either. Draw-only: no game state is written.
 * GT_ITEMPLAY=1 (test aid): whatever can break does so over and over. GT_ITEMLOG=1 logs every object that is drawn, once, with its blend state. */
#ifndef HDITEMS_PUSHER
unsigned gt_frame_no(void);

typedef struct Item {
    char obj[24]; int kind, anim; Mesh *m;             /* kind: 1 model, 2 fx, 3 hide, 4 an effect on top of a model, 5 burst, 6 the game's own, darker, 0 only logged */
    char pic[32]; void *tex; float size, x, y, z, fps, rgb[3], tone; struct Item *add;
    float (*mot)[12]; uint32_t nf, nb;           /* anim: a matrix (object space) per picture and piece */
    volatile LONG ready; struct Item *next;
} Item;
typedef struct { uint32_t obj, hdr; char path[32], name[17]; Item *it; int logged; } ItemRef;
#define NIR 4096
static ItemRef ir[NIR];
static Item *g_items; static int g_it_on = -1, g_it_log, g_it_cur; static char g_it_dir[MAX_PATH];
static Item *g_it_now; static uint32_t g_it_node; static int g_it_pic, g_it_slot; static void *g_glow;

/* <name>.gta: "GTA1", pictures, pieces, then 3 x 4 floats each. Without a good one the game's own pieces are drawn. */
static void item_motion(Item *i) {
    char f[MAX_PATH + 48]; uint32_t hd[3]; snprintf(f, sizeof f, "%s/%s.gta", g_it_dir, i->m->key);
    for (Item *k = g_items; k != i; k = k->next) if (k->kind == 1 && k->m == i->m && k->mot) { i->mot = k->mot; i->nf = k->nf; i->nb = k->nb; return; }
    FILE *t = fopen(f, "rb"); if (!t) return;
    if (read_all(t, hd, 12) && hd[0] == 0x31415447u && hd[1] >= 1 && hd[1] <= 256 && hd[2] == (uint32_t)i->m->nb) {
        size_t n = (size_t)hd[1] * hd[2] * 48; float (*m)[12] = malloc(n);
        if (m && read_all(t, m, n)) { i->nf = hd[1]; i->nb = hd[2]; i->mot = m; } else free(m);
    }
    fclose(t);
}

static DWORD WINAPI items_thread(LPVOID a) {   /* all files, one after the other, while the game starts */
    (void)a; int n = 0, bad = 0;
    for (Item *i = g_items; i; i = i->next) {
        if (i->kind == 1) { if (!i->m->state) load_thread(i->m); if (i->m->state == 1 && i->anim) item_motion(i); if (i->m->state == 1 && (!i->anim || i->mot)) n++; else bad++; if (i->anim) InterlockedExchange(&i->ready, i->mot ? 1 : -1); }
        else if (i->kind == 2 || i->kind == 4 || i->kind == 5) {
            if (i->kind == 5 && !g_glow) { char g[MAX_PATH + 48]; snprintf(g, sizeof g, "%s/fx_glow.png", g_it_dir); g_glow = gpu_hdm_texture(g, "item_fx_glow"); }
            for (Item *k = g_items; k != i; k = k->next) if ((k->kind == 2 || k->kind == 4 || k->kind == 5) && !strcmp(k->pic, i->pic)) { i->tex = k->tex; break; }
            char f[MAX_PATH + 48], key[48];
            snprintf(f, sizeof f, "%s/%s.png", g_it_dir, i->pic); snprintf(key, sizeof key, "item_%s", i->pic);
            if (!i->tex) i->tex = gpu_hdm_texture(f, key);
            if (i->tex) n++; else bad++;
            InterlockedExchange(&i->ready, i->tex ? 1 : -1);
        }
    }
    LOG("[items] %d of %d objects have a new look\n", n, n + bad);
    return 0;
}

static int items_enabled(void) {
    if (g_it_on >= 0) return g_it_on;
    const char *e = getenv("GT_ITEMS");
    g_it_log = getenv("GT_ITEMLOG") != NULL;
    g_it_on = !(e && !strcmp(e, "0"));
    snprintf(g_it_dir, sizeof g_it_dir, "%s", e && *e && strcmp(e, "0") ? e : "Items");
    char f[MAX_PATH + 16], l[200]; snprintf(f, sizeof f, "%s/items.txt", g_it_dir);
    FILE *t = g_it_on ? fopen(f, "r") : NULL;
    Item **end = &g_items;
    while (t && fgets(l, sizeof l, t)) {
        char w[8], o[24], n[32]; float a = 3, x = 0, y = 0, z = 0, fps = 14, cg = 0, cb = 0;
        int k = sscanf(l, "%7s %23s %31s %f %f %f %f %f %f %f", w, o, n, &a, &y, &fps, &x, &z, &cg, &cb), kind = k >= 3 && (!strcmp(w, "model") || !strcmp(w, "anim") || !strcmp(w, "move")) ? 1 : k >= 3 && !strcmp(w, "fx") ? 2 : k >= 3 && !strcmp(w, "add") ? 4 : k >= 7 && !strcmp(w, "burst") ? 5 : k >= 2 && !strcmp(w, "hide") ? 3 : 0;
        if (k >= 3 && !strcmp(w, "tone")) {
            int hit = 0; a = (float)atof(n);
            for (Item *q2 = g_items; q2; q2 = q2->next) if (q2->kind == 1 && !strcmp(q2->obj, o)) { q2->tone = a; hit = 1; }
            if (hit) continue;
            kind = 6;
        }
        if (!kind || w[0] == '#') continue;
        Item *i = calloc(1, sizeof *i);
        i->kind = kind; i->tone = kind == 6 ? a : 1; i->anim = kind != 1 ? 0 : w[1] == 'n' ? 1 : w[2] == 'v' ? 2 : 0; if (i->anim == 2) { i->fps = a; } snprintf(i->obj, sizeof i->obj, "%s", o); i->size = a; i->x = x; i->y = y; i->z = z; i->rgb[0] = z; i->rgb[1] = cg; i->rgb[2] = cb; if (i->anim != 2) i->fps = fps; else { i->x = k >= 6 ? fps : 0; i->z = x; }
        if (kind == 1) {
            for (Item *q2 = g_items; q2; q2 = q2->next) if (q2->kind == 1 && !strcmp(q2->m->key, n)) i->m = q2->m;
            if (!i->m) { i->m = calloc(1, sizeof *i->m); snprintf(i->m->key, sizeof i->m->key, "%s", n); i->m->dir = g_it_dir; }
        } else if (kind != 3 && kind != 6) snprintf(i->pic, sizeof i->pic, "%s", n);
        *end = i; end = &i->next;
    }
    for (Item *i = g_items; i; i = i->next) for (Item *k = i->kind == 1 ? g_items : NULL; k; k = k->next) if (k->kind == 4 && !strcmp(k->obj, i->obj)) i->add = k;
    if (t) fclose(t);
    if (g_items) { HANDLE h = CreateThread(NULL, 0, items_thread, NULL, 0, NULL); if (h) CloseHandle(h); }
    if (!g_items && !g_it_log) g_it_on = 0; else g_it_on = 1;
    return g_it_on;
}

static int obj_fits(const char *pat, const char *name, const char *bank) {
    const char *w = strchr(pat, '@'); size_t n = w ? (size_t)(w - pat) : strlen(pat);
    if (w) {
        const char *l = NULL; for (const char *q = bank; q + 5 < bank + 32 && *q; q++) if (!_strnicmp(q, "level", 5)) l = q + 5;
        if (!l || !*l || !strchr(w + 1, toupper((unsigned char)*l))) return 0;
        char p[24]; snprintf(p, sizeof p, "%.*s", (int)n, pat); return obj_fits(p, name, bank);
    }
    return n && pat[n - 1] == '*' ? !_strnicmp(pat, name, n - 1) : !_stricmp(pat, name);
}

/* What the node draws: its bank and object, looked up once per object address and checked against the bank's path (a
 * level change puts other banks at the same addresses). */
static ItemRef *item_ref(uint32_t node) {
    uint32_t ref = RD32(node + 0x6Cu), obj = RD32(node + 0x70u);
    if (!ref || !obj) return NULL;
    uint32_t hdr = bank_hdr(ref >> 16);
    if (hdr < 0x10000u || (hdr & 0x7FFFFFFFu) >= RAM_SIZE - 0x1000u || RD32(hdr + 0x40u) != 0xF00B000Du) return NULL;
    const char *bp = (const char *)g_mem + hdr + 0x20u;
    if (!_strnicmp(bp, "levels", 6) || !_strnicmp(bp, "players", 7)) return NULL;   /* most of what is drawn: no items in there */
    uint32_t h = (obj >> 4) * 0x9E3779B1u >> 20;
    ItemRef *r = &ir[h];
    for (int i = 0; i < 4; i++) {
        ItemRef *t = &ir[(h + (uint32_t)i) & (NIR - 1)];
        if (t->obj == obj && t->hdr == hdr && !memcmp(t->path, bp, 32)) return t;
        if (!t->obj || (t->obj == obj && t->hdr == hdr)) { r = t; break; }
    }
    memset(r, 0, sizeof *r);
    r->obj = obj; r->hdr = hdr; memcpy(r->path, bp, 32);
    uint32_t names = RD32(hdr + 0x5Cu), nn = RD32(hdr + 0x4Cu), tab = RD32(hdr + 0x54u), oi = (obj - tab) / 0x40u;
    for (uint32_t i = 0; i < nn && i < 2048; i++) if (RD32(names + i * 0x18u + 0x14u) == oi) { memcpy(r->name, g_mem + names + i * 0x18u, 16); break; }
    if (r->name[0]) for (Item *i = g_items; i; i = i->next) if (i->kind != 4 && obj_fits(i->obj, r->name, bp)) { r->it = i; break; }
    return r;
}

/* Test aid for GT_ITEMLIST: the name of the first object found under the tree of a level item (its record: 0xF0 bytes). */
static int name_under(uint32_t node, int deep, char out[17]) {
    for (int k = 0; node && k < 12; k++, node = RD32(node + 0x7Cu)) {
        if ((node & 3) || node < 0x10000u || node >= RAM_SIZE - 0x100u) return 0;
        uint32_t ref = RD32(node + 0x6Cu);
        if (ref >> 16 && ref >> 16 <= 0x400) { ItemRef *r = item_ref(node); if (r && r->name[0]) { memcpy(out, r->name, 17); return 1; } }
        if (deep < 4 && name_under(RD32(node + 0x78u), deep + 1, out)) return 1;
    }
    return 0;
}
uint32_t item_name(uint32_t rec, char out[17]) {   /* returns the root node of the item */
    out[0] = 0;
    for (uint32_t o = 0; o < 0xF0; o += 4) { uint32_t w = RD32(rec + o); if (w > 0x10000u && w < RAM_SIZE - 0x100u && !(w & 15) && name_under(w, 0, out)) return w; }
    return 0;
}

/* GT_ITEMHERE=x,y,z (test aid): one item of every kind of the level is put in rows around that spot, with the node tree
 * it is drawn from: every copy of the old position in the record and in its nodes becomes the new one. */
static void item_move_in(uint32_t at, uint32_t bytes, const float *o, const float *n, int *hits) {
    for (uint32_t k = 0; k + 12 <= bytes; k += 4) {
        float v[3]; memcpy(v, g_mem + at + k, 12);
        if (fabsf(v[0] - o[0]) < 0.02f && fabsf(v[2] - o[2]) < 0.02f && fabsf(v[1] - o[1]) < 3.0f) {
            float w[3] = { n[0], n[1] + v[1] - o[1], n[2] }; memcpy(g_mem + at + k, w, 12); ++*hits;
        }
    }
}
void item_here(uint32_t first, int count) {
    const char *e = getenv("GT_ITEMHERE"); float c[3]; static char seen[96][17]; int ns = 0; uint32_t root[96];
    if (!e) return;
    if (!strncmp(e, "me", 2)) {   /* around player 0, once it has stood still for 2 s; five keys as well */
        static int done, still; static float o[3];
        memcpy(c, g_mem + 0xBB4F60u + 0x44, 12);
        still = c[0] == o[0] && c[2] == o[2] && (c[0] != 0 || c[2] != 0) ? still + 1 : 0; memcpy(o, c, 12);
        if (still < 4 || done == count) return;
        done = count; c[1] += 1.15f; c[2] -= 6; WR32(0xBB4F60u + 0x365Cu, 5);
    } else {
        static int done; if (done == count || sscanf(e, "%f,%f,%f", c, c + 1, c + 2) != 3) return;
        done = count;
    }
    for (int i = 0; i < count && ns < 96; i++) {
        uint32_t q = first + (uint32_t)i * 0xF0u; char nm[17]; int dup = 0, hits = 0;
        if ((int16_t)RD16(q + 0xC4) == -1 || !RD32(q) || (RD32(RD32(q)) != 1 && RD32(RD32(q)) != 2 && RD32(RD32(q)) != 10)) continue;
        uint32_t rt = item_name(q, nm);
        for (int k = 0; k < ns; k++) dup |= !strcmp(seen[k], nm);
        if (dup || !nm[0]) continue;
        memcpy(seen[ns], nm, 17); root[ns] = rt;
        float o[3], n[3] = { c[0] + (float)(ns % 7 - 3) * 3.6f, c[1], c[2] + (float)(ns / 7) * 4.0f }; ns++;
        memcpy(o, g_mem + q + 0x44, 12);
        for (uint32_t k = 0; k < 0xF0; k += 4) {
            uint32_t w = RD32(q + k);
            if (w > 0x10000u && w < RAM_SIZE - 0x200u && !(w & 15)) item_move_in(w, 0xC0, o, n, &hits);
        }
        item_move_in(q, 0xF0, o, n, &hits);
        LOG("[items] here: %s kind %d, %d positions, %.1f %.1f %.1f\n", nm, (int)RD32(RD32(q) + 4), hits, n[0], n[1], n[2]);
    }
    for (int i = 0; i < ns; i++) if (root[i]) WR32(root[i] + 0x60u, RD32(root[i] + 0x60u) & ~2u);   /* 2 = hidden: still inside a chest or a barrel */
}

/* The running effect a node belongs to: 0xF0 bytes a record at 0xBAF360, their number at 0xBAE838; +0x14 its root node, +0x68 the game
 * time (0xBEB258) when it ends, +0x6C how long it lasts. */
static int fx_slot(uint32_t node) {
    int cnt = (int)RD32(0xBAE838u); if (cnt < 1 || cnt > 256) return -1;
    for (int up = 0; up < 16 && node > 0x10000u && node < RAM_SIZE - 0x100u && !(node & 3); up++, node = RD32(node + 0x74u))
        for (int i = 0; i < cnt; i++) if (RD32(0xBAF374u + (uint32_t)i * 0xF0u) == node) return i;
    return -1;
}

static int item_begin(uint32_t node) {
    if (!items_enabled()) return 0;
    ItemRef *r = item_ref(node);
    Item *it = r ? r->it : NULL;
    static int play = -1; if (play < 0) play = getenv("GT_ITEMPLAY") != NULL;   /* test aid: everything that can break does so, over and over */
    int pic = 0;
    if (play && it && it->kind == 1 && !it->anim) {
        char bn[48]; snprintf(bn, sizeof bn, "break_%s", !strcmp(it->m->key, "barrel_explosive") ? "barrel_red" : !strcmp(it->m->key, "barrel_poison") ? "barrel_green" : it->m->key);
        for (Item *k = g_items; k; k = k->next) if (k->anim && k->ready == 1 && !strcmp(k->m->key, bn)) { it = k; pic = 1 + (int)(GetTickCount() / 100 % (k->nf + 8)); break; }
    }
    if (g_it_log) {   /* is the table large enough? */
        static uint32_t all; if (++all % 200000 == 0) LOG("[items] %u objects looked at, %u kept\n", all, ({ uint32_t k = 0; for (int i = 0; i < NIR; i++) k += ir[i].obj != 0; k; }));
    }
    if (it && (it->kind == 1 ? it->m->state != 1 || (it->anim && it->ready != 1) : (it->kind == 2 || it->kind == 5) && it->ready != 1)) it = NULL;
    if (it && it->kind == 5 && (g_it_slot = fx_slot(node)) < 0) it = NULL;
    if (!it && r && g_it_log && !r->logged && r->name[0]) {
        r->logged = 1;
        LOG("[items] object %.32s %s node type %02X\n", r->path, r->name, RD8(node + 0x53u));
    }
    if (!it) return 0;
    Event *e = post(EV_IBEGIN);
    if (!e) return 0;
    e->it = it;
    g_it_pic = 0;
    if (pic) g_it_pic = pic;
    else if (it->anim == 2) g_it_pic = 1 + (int)((double)GetTickCount() * it->fps / 1000.0) % (int)it->nf;
    else if (it->anim) {      /* the number at the end of the name */
        int n = (int)strlen(r->name), k = n; while (k > 0 && r->name[k - 1] >= '0' && r->name[k - 1] <= '9') k--;
        g_it_pic = k < n ? atoi(r->name + k) : 1;
    }
    g_it_cur = 1; g_it_now = it; g_it_node = node;
    return 1;
}

static int item_end(void) {
    if (!g_it_cur) return 0;
    g_it_cur = 0;
    Event *e = post(EV_IEND);
    if (!e) return 1;
    e->it = g_it_now; if (g_it_now->kind == 6) return 1; e->m = g_it_now->m; e->bone = (uint8_t)(g_it_pic > 255 ? 255 : g_it_pic); e->gait = (float)((g_it_node >> 4) * 2654435761u >> 28);   /* effects of two items are not in step */
    e->bias = RDF32(0x14ECC8u) * RDF32(0x115028u);
    e->L[0] = RDF32(0x150B10u); e->L[1] = RDF32(0x150B20u); e->L[2] = RDF32(0x150B30u);
    for (int k = 0; k < 3; k++) { e->C[k] = RDF32(0x150AD0u + k * 4); e->A[k] = RDF32(0x150B00u + k * 4); }
    for (int k = 0; k < 12; k++) e->mv[k] = RDF32(0x150B50u + k * 4);   /* the matrix sDrawGeom made for this object */
    if (g_it_now->kind == 5) {      /* the place, size and age of the whole effect */
        uint32_t s = 0xBAF360u + (uint32_t)g_it_slot * 0xF0u, nd = RD32(s + 0x14u), V = 0xB885A0u; float p[3], k, d = RDF32(s + 0x6Cu);
        if (nd < 0x10000u || nd >= RAM_SIZE - 0x100u) return 1;
        for (int i = 0; i < 3; i++) p[i] = RDF32(nd + 0x30u + i * 4);
        k = RDF32(nd + 0x40u); if (!(k > 0.01f && k < 100)) k = 1;
        uint32_t up = RD32(nd + 0x74u);      /* a potion's shield hangs on its hero: from the hero's place to the world */
        for (int n = 0; n < 16 && up > 0x10000u && up < RAM_SIZE - 0x100u && !(up & 3); n++, up = RD32(up + 0x74u)) {
            float w[3]; for (int i = 0; i < 3; i++) w[i] = p[0] * RDF32(up + i * 4) + p[1] * RDF32(up + 0x10u + i * 4) + p[2] * RDF32(up + 0x20u + i * 4) + RDF32(up + 0x30u + i * 4);
            memcpy(p, w, sizeof p);
        }
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) e->mv[r * 4 + c] = r == c ? k : 0;
            e->L[r] = RDF32(V + r * 16 + 4);      /* up, as the camera sees it: for the ground under the effect */
            e->mv[r * 4 + 3] = RDF32(V + r * 16) * p[0] + RDF32(V + r * 16 + 4) * (p[1] + g_it_now->y * k) + RDF32(V + r * 16 + 8) * p[2] + RDF32(V + r * 16 + 12);
        }
        d = d > 0.01f ? 1 - (RDF32(s + 0x68u) - RDF32(0xBEB258u)) / d : 0;
        if (g_it_log) {      /* how far each effect came before its slot went to another one or ended */
            static struct { const Item *it; float age, life; unsigned f, f0; } sl[64]; unsigned f = gt_frame_no();
            for (int i = 0; i < 64; i++) if (sl[i].it && (f > sl[i].f + 2 || (i == g_it_slot && (sl[i].it != g_it_now || d < sl[i].age - 0.05f)))) {
                LOG("[burst] f%u %s slot %d ended at age %.2f of 1 (life %.2f s, shown %u frames)\n", f, sl[i].it->obj, i, sl[i].age, sl[i].life, sl[i].f - sl[i].f0 + 1); sl[i].it = NULL; }
            if (g_it_slot >= 0 && g_it_slot < 64) { if (!sl[g_it_slot].it) { sl[g_it_slot].f0 = f; LOG("[burst] f%u %s slot %d begins, %u slots in use\n", f, g_it_now->obj, g_it_slot, RD32(0xBAE838u)); }
                sl[g_it_slot].it = g_it_now; sl[g_it_slot].age = d; sl[g_it_slot].life = RDF32(s + 0x6Cu); sl[g_it_slot].f = f; }
        }
        e->gait = d < 0 ? 0 : d > 1 ? 1 : d; e->tag = 1u << 31 | (uint32_t)g_it_slot << 20 | (gt_frame_no() & 0xFFFFFu);
    }
    if (g_it_now->anim == 2) {      /* only its place counts, not how the game turns it; the light is turned back the same way */
        const Item *it = g_it_now; float m[12], l[3], s = 0; memcpy(m, e->mv, sizeof m);
        for (int r = 0; r < 3; r++) s += m[r * 4] * m[r * 4];
        s = sqrtf(s); if (s < 1e-6f) return 1;
        for (int r = 0; r < 3; r++) {
            l[r] = (m[r * 4] * e->L[0] + m[r * 4 + 1] * e->L[1] + m[r * 4 + 2] * e->L[2]) / s;
            e->mv[r * 4 + 3] = m[r * 4] * it->x + m[r * 4 + 1] * it->y + m[r * 4 + 2] * it->z + m[r * 4 + 3];
            for (int c = 0; c < 3; c++) e->mv[r * 4 + c] = r != c ? 0 : r == 1 ? s : -s;
        }
        e->L[0] = -l[0]; e->L[1] = l[1]; e->L[2] = -l[2];
    }
    return 1;
}

#else

static void item_pb_draw(int topo, const KVertex *v, uint32_t nv) {
    HP *h = &hp[NPL]; (void)topo;
    if (!nv) return;
    if (!h->have[0]) { memcpy(h->snap[0], g_kreg, sizeof h->snap[0]); h->have[0] = 1; h->tmpl = v[0]; }
    for (uint32_t i = 0; i < nv; i++) for (int k = 0; k < 4; k++) h->col[0][k] += v[i].a[3][k];
    h->cnt[0] += (int)nv; it_nv += nv; h->pend = 1;
}

/* An animated light: two pictures of the sheet, one fading into the next, on a card that faces the camera. */
static void item_fx(const Event *e, const Item *it) {
    HP *h = &hp[NPL];
    LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    const float *M = e->mv; float c[3], s = 0;
    for (int i = 0; i < 3; i++) { c[i] = M[i * 4] * it->x + M[i * 4 + 1] * it->y + M[i * 4 + 2] * it->z + M[i * 4 + 3]; s += M[i * 4] * M[i * 4]; }
    s = sqrtf(s) * it->size * 0.5f;
    double sec = (double)t.QuadPart / (double)f.QuadPart;
    float fr = (float)fmod(sec * it->fps + e->gait, 16.0), a = h->cnt[0] ? h->col[0][3] / h->cnt[0] : 1;
    int k0 = (int)fr & 15, k1 = (k0 + 1) & 15; float w = fr - (float)(int)fr;
    uint32_t *K = h->snap[0];
    K[K_BLEND_EN >> 2] = 1; K[K_BLEND_SFACTOR >> 2] = 1; K[K_BLEND_DFACTOR >> 2] = 1; K[K_BLEND_EQUATION >> 2] = 0x8006;
    K[K_ALPHA_TEST_EN >> 2] = 0; K[K_DEPTH_MASK >> 2] = 0; K[K_FOG_ENABLE >> 2] = 0;
    static const uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int p = 0; p < 2; p++) {
        KVertex q4[4]; int k = p ? k1 : k0; float g = (p ? w : 1 - w) * (a > 1 ? 1 : a) * 0.6f;
        for (int i = 0; i < 4; i++) {
            float x = i == 1 || i == 2 ? 1.0f : -1.0f, y = i >= 2 ? 1.0f : -1.0f;
            KVertex *o = &q4[i]; *o = h->tmpl;
            o->a[0][0] = c[0] + x * s; o->a[0][1] = c[1] + y * s; o->a[0][2] = -(c[2] - e->bias); o->a[0][3] = 1;
            o->a[3][0] = o->a[3][1] = o->a[3][2] = g; o->a[3][3] = 1;
            o->a[9][0] = ((float)(k & 3) + 0.5f + x * 0.49f) * 0.25f; o->a[9][1] = ((float)(k >> 2) + 0.5f - y * 0.49f) * 0.25f; o->a[9][2] = 0; o->a[9][3] = 1;
        }
        gpu_hdm_draw(K, it->tex, NULL, NULL, q4, 4, idx, 6);
    }
}

/* A whole effect of the game as one picture film: two pictures, one fading into the next, facing the camera and drawn nearer to it
 * at the same size on the screen, so that the ground does not cut it; and a soft light, which also lights the room. */
static void item_burst(const Event *e, const Item *it) {
    static uint32_t last[64]; static unsigned at;
    if (!e->tag) return;
    for (int i = 0; i < 64; i++) if (last[i] == e->tag) return;      /* once a frame, whichever of its objects comes first */
    last[at++ % 64] = e->tag;
    HP *h = &hp[NPL]; const float *M = e->mv; uint32_t *K = h->snap[0];
    float s = M[0] * it->size, z = M[11] - e->bias, near_ = s * 0.8f; if (near_ > z * 0.35f) near_ = z * 0.35f;
    float q = z > 1 ? (z - near_) / z : 1, c[3] = { M[3] * q, M[7] * q, z * q }; s *= q;
    float fr = it->fps + (it->x - it->fps) * e->gait; int k0 = (int)fr, k1 = k0 + 1; float w = fr - (float)k0; if (k0 > 63) k0 = 63; if (k1 > (int)it->x) k1 = (int)it->x;
    K[K_BLEND_EN >> 2] = 1; K[K_BLEND_SFACTOR >> 2] = 1; K[K_BLEND_EQUATION >> 2] = 0x8006;
    K[K_ALPHA_TEST_EN >> 2] = 0; K[K_DEPTH_MASK >> 2] = 0; K[K_FOG_ENABLE >> 2] = 0;
    /* one stage: picture x vertex colour (x 2), alpha of the picture x alpha of the vertex; many effects of the game have no use for the alpha */
    K[K_COMB_CONTROL >> 2] = (K[K_COMB_CONTROL >> 2] & ~0xFFu) | 1; K[K_COMB_COLOR_ICW >> 2] = 0x08040000; K[K_COMB_COLOR_OCW >> 2] = 0x100C0;
    K[K_COMB_ALPHA_ICW >> 2] = 0x18140000; K[K_COMB_ALPHA_OCW >> 2] = 0xC0; K[K_COMB_SPECFOG_CW0 >> 2] = 0x0C; K[K_COMB_SPECFOG_CW1 >> 2] = 0x1C80; K[K_SHADER_STAGE_PROG >> 2] = 1;
    /* Round a hero (potions and their shields): the picture lies on the ground in front of the hero's feet and stands up behind the
     * hero, so the hero is never under it. Rows of the picture, each as deep as the ground there; the ground from the camera's matrix. */
    int round_hero = !strncmp(it->obj, "MP_", 3) || !strncmp(it->obj, "MS_", 3);
    enum { ROWS = 24 };
    static uint32_t idx[ROWS * 6]; if (!idx[1]) for (uint32_t r = 0; r < ROWS; r++) { uint32_t b = r * 2, *w6 = idx + r * 6; w6[0] = b; w6[1] = b + 1; w6[2] = b + 3; w6[3] = b; w6[4] = b + 3; w6[5] = b + 2; }
    float g0[3] = { M[3], M[7], M[11] }, nrm[3] = { e->L[0], e->L[1], e->L[2] }, ng = nrm[0] * g0[0] + nrm[1] * g0[1] + nrm[2] * g0[2];
    if (round_hero) { s = M[0] * it->size; c[0] = g0[0]; c[1] = g0[1] + 0.08f * s; c[2] = z; K[K_DEPTH_TEST_EN >> 2] = 1; }      /* the middle of the ring is .08 under the middle of the picture (make_burst.py) */
    static const int order[3] = { 2, 0, 1 };      /* the added light first: the renderer lays the blood on the floor before it (gore_on_draw) */
    for (int o3 = 0; o3 < 3; o3++) {
        int p = order[o3], rows = round_hero ? ROWS : 1;
        KVertex qv[(ROWS + 1) * 2]; int k = p == 1 ? k1 : k0; float g = (p == 0 ? 1 - w : w), gl = 0, lum = !strncmp(it->obj, "MP_ACID", 7) ? 0.70f : !strncmp(it->obj, "MP_LIGHT", 8) ? 0.46f : !strncmp(it->obj, "MP_", 3) ? 0.34f : round_hero ? 0.62f : 0.68f;
        if (p == 2) { gl = e->gait < 0.04f ? e->gait / 0.04f : (1 - e->gait) * (1 - e->gait); gl *= round_hero ? 0.35f : gl * 0.6f;      /* gone before the smoke is: it glittered on the floor like grain */ if (!g_glow || gl < 0.01f || it->rgb[0] + it->rgb[1] + it->rgb[2] <= 0) continue; }
        K[K_BLEND_DFACTOR >> 2] = p == 2 ? 1 : 0x303;
        float t = p == 2 ? (s * 0.8f > 7 ? 7 : s * 0.8f) : s;
        for (int i = 0; i < (rows + 1) * 2; i++) {
            float x = i & 1 ? 1.0f : -1.0f, y = (float)(i >> 1) / (float)rows * 2 - 1, f = 1;
            KVertex *o = &qv[i]; *o = h->tmpl;
            float P[3] = { c[0] + x * t, c[1] + y * t, c[2] };
            if (round_hero) {
                float nd = nrm[0] * g0[0] + nrm[1] * P[1] + nrm[2] * g0[2], far_ = 1 + 1.2f / z;
                f = nd * ng > 1e-6f ? ng / nd : far_; if (f > far_ || f <= 0) f = far_;
                f -= 0.35f / z; if (f < 0.2f) f = 0.2f;
            }
            o->a[0][0] = P[0] * f; o->a[0][1] = P[1] * f; o->a[0][2] = -P[2] * f; o->a[0][3] = 1;
            for (int j = 0; j < 3; j++) o->a[3][j] = p == 2 ? it->rgb[j] * gl * 0.5f : 0.5f * g * lum;
            o->a[3][3] = p == 2 ? 1 : g;
            o->a[9][0] = p == 2 ? 0.5f + x * 0.5f : ((float)(k & 7) + 0.5f + x * 0.495f) * 0.125f; o->a[9][1] = p == 2 ? 0.5f - y * 0.5f : ((float)(k >> 3) + 0.5f - y * 0.495f) * 0.125f; o->a[9][2] = 0; o->a[9][3] = 1;
        }
        gpu_hdm_draw(K, p == 2 ? g_glow : it->tex, NULL, NULL, qv, (uint32_t)(rows + 1) * 2, idx, (uint32_t)rows * 6);
    }
}

int g_item_draw;      /* 1 while a world item is drawn (gore_on_draw) */

static void item_pb_draws(Event *e) {
    HP *h = &hp[NPL];
    if (e->it->kind == 6) return;      /* drawn already (hdm_pb_tone) */
    if (g_it_log) {
        static Item *seen[256]; static int ns; int k = 0;
        while (k < ns && seen[k] != e->it) k++;
        if (k == ns && ns < 256 && h->have[0]) {
            const uint32_t *K = h->snap[0]; seen[ns++] = e->it;
            LOG("[items] drawn %s: %u vertices, blend %u %X %X alpha test %u depth write %u combiners %u, colour %.2f %.2f %.2f %.2f, at %.1f %.1f %.1f\n", e->it->obj, it_nv, K[K_BLEND_EN >> 2], K[K_BLEND_SFACTOR >> 2],
                K[K_BLEND_DFACTOR >> 2], K[K_ALPHA_TEST_EN >> 2], K[K_DEPTH_MASK >> 2], K[K_COMB_CONTROL >> 2] & 255, h->col[0][0] / h->cnt[0], h->col[0][1] / h->cnt[0], h->col[0][2] / h->cnt[0], h->col[0][3] / h->cnt[0], e->mv[3], e->mv[7], e->mv[11]);
        }
    }
    if (!h->have[0] || e->it->kind == 3) { hp_reset(h); return; }   /* culled */
    if (e->it->kind == 2) { item_fx(e, e->it); hp_reset(h); return; }
    if (e->it->kind == 5) { item_burst(e, e->it); hp_reset(h); return; }
    memcpy(h->L[0], e->L, 12); memcpy(h->A[0], e->A, 12); memcpy(h->C[0], e->C, 12); h->lit[0] = 1;
    h->bias = e->bias;
    if (h->snap[0][K_BLEND_EN >> 2] && h->snap[0][K_BLEND_DFACTOR >> 2] == 1) {   /* the game adds its crystals as light: ours are solid */
        uint32_t *K = h->snap[0]; K[K_BLEND_SFACTOR >> 2] = 0x302; K[K_BLEND_DFACTOR >> 2] = 0x303; K[K_DEPTH_MASK >> 2] = 1; h->col[0][3] = (float)h->cnt[0];
    }
    memcpy(blk[PN][0], e->mv, sizeof e->mv);
    if (e->it->mot) {      /* every piece where it is in this picture; the light turned back into the piece's own axes */
        uint32_t f = e->bone < 1 ? 0 : e->bone - 1u; if (f >= e->it->nf) f = e->it->nf - 1;
        for (uint32_t b = 0; b < e->it->nb; b++) {
            const float *g = e->it->mot[f * e->it->nb + b], *v = e->mv; float *o = blk[PN][b];
            for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) o[r * 4 + c] = v[r * 4] * g[c] + v[r * 4 + 1] * g[4 + c] + v[r * 4 + 2] * g[8 + c] + (c == 3 ? v[r * 4 + 3] : 0);
            for (int c = 0; c < 3; c++) h->L[b][c] = g[c] * e->L[0] + g[4 + c] * e->L[1] + g[8 + c] * e->L[2];
            memcpy(h->A[b], e->A, 12); memcpy(h->C[b], e->C, 12); h->lit[b] = 1;
            memcpy(h->col[b], h->col[0], sizeof h->col[b]); h->cnt[b] = h->cnt[0];
        }
    }
    /* GT_ITEMSHOW=1 (test aid): every model and effect of the list, in rows in front of the gold chest */
    static int show = -1; if (show < 0) show = getenv("GT_ITEMSHOW") != NULL;
    const Item *add = e->it->add && e->it->add->ready == 1 ? e->it->add : NULL; static HP keep; Event s = *e;
    if (add || show > 0) keep = *h;
    e->pl = NPL; e->blk = PN; e->gait = 0;
    if (!show || strncmp(e->it->m->key, "chest_gold", 10) || strstr(e->it->m->key, "_lid")) {
        flush(e);
        if (add) { *h = keep; item_fx(&s, add); hp_reset(h); }
        return;
    }
    int n = 0;
    flush(e);
    for (Item *i = g_items; i; i = i->next) {
        int dup = i->kind >= 3 || (i->kind == 1 && i->m->state != 1) || (i->kind == 2 && i->ready != 1);
        for (Item *k = g_items; k != i && !dup; k = k->next) dup = k->kind == i->kind && (i->kind == 1 ? k->m == i->m : !strcmp(k->pic, i->pic));
        if (dup) continue;
        Event o = s; float x = (float)(n % 9 - 4) * 3.1f, z = 4.6f + (float)(n / 9) * 3.6f, y = -0.6f; n++;
        for (int r = 0; r < 3; r++) o.mv[r * 4 + 3] += s.mv[r * 4] * x + s.mv[r * 4 + 1] * y + s.mv[r * 4 + 2] * z;
        *h = keep; o.it = i; o.m = i->m;
        if (i->kind == 2) { item_fx(&o, i); continue; }
        memcpy(blk[PN][0], o.mv, sizeof o.mv);
        flush(&o);
    }
    hp_reset(h);
}

static void item_pb_end(Event *e) {
    g_item_draw = e->it->kind != 5;
    item_pb_draws(e);
    g_item_draw = 0;
}
#endif
