/* Command-line replay tool (no window, no keyboard, no sound output). Runs the port from the power-on screens for a number of frames,
 * feeding it recorded inputs, and writes a trace (same format as tools/intro_states.lua) plus optional dumps for comparison with an
 * emulator (RAM, name tables, one 256x240 picture of NES palette indices per frame).
 *
 * Usage : tmnt_replay <rom.nes> <trace.txt> [frames] [dir] [step] [start_at] [ram_frames] [seed.txt] [script.txt] [pokes.txt] [upd.txt]
 *                    [pad.txt] [seedrg.txt] [rewind.txt] [--allow-unknown-rom]
 *   frames      number of frames to run (default 2800)
 *   dir         output folder for the dumps ("" : none) ; step : one picture every `step` frames
 *   start_at    presses Start for 3 frames from that frame (0 : never)
 *   ram_frames  frames whose RAM is dumped, "435,450,470-6000" (numbers or ranges)
 *   seed.txt    "frame value" : random seed seen at the end of each frame by Mesen (the seed comes from the idle loop)
 *   script.txt  "first last mask" : buttons held on logical frames first..last (Mesen frame numbers : the key read on frame L acts on L + 1)
 *   pokes.txt   "frame address value" : RAM writes at the end of a frame (cheats, forced situations)
 *   upd.txt     "frame count" : frames where the console updated the sound more than once (lost frames)
 *   pad.txt     "number mask" : controller reads of Mesen ($C4DE) ; replaces script.txt and reproduces lost frames exactly
 *   seedrg.txt  "number value" : $45 seen by the game logic at each call of RunGameMode
 *   rewind.txt  "frame snapshot" : F9 rewinds of a played game (see win_main.c)
 * Environment : WAVOUT=<file.wav> (audio of the replay, one frame of sound per NMI, 44100 Hz mono), SNDCOUNT=<file> ("logical frame updates so far"), PIXPIPE=1 (pictures on stdout, PIXFROM / PIXTO : frame window; with TMNT_VIEW3D_PIPE=1, the 3D view, 960x540), TRACE_UNBUF, REWINDMAP, SEEDOUT=<file> (writes the seeds of the port), RAMBIN=1 (one ram.bin file), NTDUMP=1 (name tables). */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif
#include "game.h"
#include "apu.h"
#include "platform.h"
#include "hitbox_view.h"
#include "large_view.h"
#include "view3d.h"
#include "view3d_table.h"
#include "lighting_game.h"
#include "cascades.h"
#include "vines.h"
#include "smoke.h"
#include "comic.h"
#include "player/scroll.h"
#include "fixes.h"
#include "enemy.h"
#include "persist.h"
#include "spawn_mask.h"
#include "crt.h"
#include "lighting.h"
#include "menu.h"
#include "options.h"
#include "ui.h"
#include "nmi.h"
#include "sound.h"
#include "stage_play.h"
#include "diag.h"

enum {
    NSNAP = 12,
    SNAP_EVERY = 600,
    MAX_INDEX = 1 << 26
};

/* ------------------------------------------------------------------------------------------------ input files */
typedef struct {
    unsigned *a, *b, *c;
    size_t n, cap;
} Triples; /* rows of three numbers */
typedef struct {
    int *val;
    size_t n;
    int def;
} IndexedInts; /* value by index, `def` where nothing was recorded */
typedef struct {
    unsigned frame, address, value;
    size_t order;
} Poke;
typedef struct {
    unsigned frame;
    int snapshot;
} Rewind;

static void die(const char *msg) {
    fprintf(stderr, "tmnt_replay: %s\n", msg);
    exit(2);
}

static void *grow(void *p, size_t bytes) {
    p = realloc(p, bytes);
    if (!p) {
        die("out of memory");
    }
    return p;
}

static FILE *open_input(const char *path, const char *what) {
    if (!path || !path[0]) {
        return NULL;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "tmnt_replay: warning: cannot open %s file %s (%s) : ignored\n", what, path, strerror(errno));
    }
    return f;
}

static unsigned parse_number(const char *s, const char *what) {
    char *end;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno || end == s || *end) {
        fprintf(stderr, "tmnt_replay: invalid %s \"%s\"\n", what, s);
        exit(2);
    }
    return (unsigned)v;
}

static void triples_add(Triples *t, unsigned a, unsigned b, unsigned c) {
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 1024;
        t->a = grow(t->a, t->cap * sizeof *t->a);
        t->b = grow(t->b, t->cap * sizeof *t->b);
        t->c = grow(t->c, t->cap * sizeof *t->c);
    }
    t->a[t->n] = a;
    t->b[t->n] = b;
    t->c[t->n] = c;
    t->n++;
}

static void load_triples(const char *path, const char *what, Triples *t) {
    FILE *f = open_input(path, what);
    unsigned a, b, c;
    while (f && fscanf(f, "%u %u %u", &a, &b, &c) == 3) {
        triples_add(t, a, b, c);
    }
    if (f) {
        fclose(f);
    }
}

static void indexed_init(IndexedInts *x, int def) {
    x->val = NULL;
    x->n = 0;
    x->def = def;
}

static void indexed_set(IndexedInts *x, long idx, int value) {
    if (idx < 0 || idx >= MAX_INDEX) {
        fprintf(stderr, "tmnt_replay: warning: index %ld out of range, line ignored\n", idx);
        return;
    }
    if ((size_t)idx >= x->n) {
        x->val = grow(x->val, ((size_t)idx + 1) * sizeof *x->val);
        for (size_t i = x->n; i <= (size_t)idx; i++) {
            x->val[i] = x->def;
        }
        x->n = (size_t)idx + 1;
    }
    x->val[idx] = value;
}

static int indexed_get(const IndexedInts *x, unsigned idx) {
    return idx < x->n ? x->val[idx] : x->def;
}

/* "index value" rows ; with min_value > 0 only the rows whose value is above it are kept, stored as value - min_value (lag file) */
static void load_indexed(const char *path, const char *what, IndexedInts *x, int min_value) {
    FILE *f = open_input(path, what);
    long idx;
    int v;
    while (f && fscanf(f, "%ld %d", &idx, &v) == 2) {
        if (min_value) {
            if (v > min_value) {
                indexed_set(x, idx, v - min_value);
            }
        } else {
            indexed_set(x, idx, v);
        }
    }
    if (f) {
        fclose(f);
    }
}

static int compare_pokes(const void *pa, const void *pb) /* by frame, then by position in the file : stable */
{
    const Poke *a = pa, *b = pb;
    if (a->frame != b->frame) {
        return a->frame < b->frame ? -1 : 1;
    }
    return a->order < b->order ? -1 : a->order > b->order;
}

/* ------------------------------------------------------------------------------------------------ the replay */
typedef struct Replay {
    Game *g;
    unsigned frames, step, start_at;
    int pixpipe; /* PIXPIPE=1 : pictures on stdout, from frame PIXFROM to PIXTO (see tools/video/) */
    unsigned pix_first, pix_last;
    const char *dir, *ram_frames;
    Triples script;
    Poke *pokes;
    size_t npokes, next_poke;
    IndexedInts seeds, seedrg, lag_extra, padlog;
    Rewind *rewinds;
    size_t nrewinds, next_rewind;
    Game *snap;
    uint32_t snap_frame[NSNAP];
    int snap_count, snap_head;
    FILE *rewind_map, *seed_out, *ram_bin;
    int ram_bin_opened, last_mode, last_scene;
    uint8_t picture[256 * 240];
} Replay;

static void load_pokes(Replay *r, const char *path) {
    Triples t = {0};
    load_triples(path, "pokes", &t);
    r->pokes = grow(NULL, (t.n ? t.n : 1) * sizeof *r->pokes);
    for (size_t i = 0; i < t.n; i++) {
        r->pokes[i] = (Poke){t.a[i], t.b[i], t.c[i], i};
    }
    r->npokes = t.n;
    qsort(r->pokes, r->npokes, sizeof *r->pokes, compare_pokes);
    free(t.a);
    free(t.b);
    free(t.c);
}

static void load_rewinds(Replay *r, const char *path) {
    FILE *f = open_input(path, "rewind");
    unsigned frame;
    int snapshot;
    size_t cap = 0;
    while (f && fscanf(f, "%u %d", &frame, &snapshot) == 2) {
        if (r->nrewinds == cap) {
            cap = cap ? cap * 2 : 64;
            r->rewinds = grow(r->rewinds, cap * sizeof *r->rewinds);
        }
        r->rewinds[r->nrewinds++] = (Rewind){frame, snapshot};
    }
    if (f) {
        fclose(f);
    }
}

/* F9 pressed before this frame in the played game: go back to a snapshot (same snapshots every 600 game frames) */
static void apply_rewinds(Replay *r) {
    Game *g = r->g;
    while (r->next_rewind < r->nrewinds && r->rewinds[r->next_rewind].frame == g->frame - 1) {
        int which = r->rewinds[r->next_rewind].snapshot;
        if (which < r->snap_count) {
            int slot = (r->snap_head - 1 - which + 2 * NSNAP) % NSNAP;
            if (r->rewind_map) {
                fprintf(r->rewind_map, "R %u %u\n", r->rewinds[r->next_rewind].frame, r->snap_frame[slot]);
            }
            Rom *rom = g->rom;
            FILE *trace = g->trace;
            uint32_t frame = g->frame;
            *g = r->snap[slot];
            g->rom = rom;
            g->trace = trace;
            g->frame = frame;
        }
        r->next_rewind++;
    }
    if (M(GameMode) == 4 && (g->frame - 1) % SNAP_EVERY == SNAP_EVERY - 1) {
        if (r->rewind_map) {
            fprintf(r->rewind_map, "S %u\n", g->frame);
        }
        r->snap_frame[r->snap_head] = g->frame;
        r->snap[r->snap_head] = *g;
        r->snap_head = (r->snap_head + 1) % NSNAP;
        if (r->snap_count < NSNAP) {
            r->snap_count++;
        }
    }
}

static void apply_inputs(Replay *r) {
    Game *g = r->g;
    g->pad = (r->start_at && g->frame >= r->start_at && g->frame < r->start_at + 3) ? 0x10 : 0;
    for (size_t i = 0; i < r->script.n; i++) { /* the key read by Mesen on logical frame L acts on frame L + 1 */
        if (g->frame >= r->script.a[i] + 1 && g->frame <= r->script.b[i] + 1) {
            g->pad |= (uint8_t)r->script.c[i];
        }
    }
    if (r->padlog.n && g->frame < r->padlog.n) {
        g->pad = (uint8_t)r->padlog.val[g->frame];
    }
}

static void apply_random_seed(Replay *r) {
    Game *g = r->g;
    int logic = indexed_get(&r->seedrg, g->frame);
    int idle = indexed_get(&r->seeds, g->frame - 1);
    if (logic >= 0) {
        M(RandomSeed) = (uint8_t)logic;
    } else if (idle >= 0) {
        M(RandomSeed) = (uint8_t)idle; /* the seed comes from the idle loop */
    } else {                           /* no measured seed : the modelled random numbers (like win_main) */
        rng_idle(g);
        if (r->seed_out) {
            fprintf(r->seed_out, "%u %u\n", g->frame, M(RandomSeed)); /* SEEDOUT : seeds of the port, to impose on Mesen */
        }
    }
}

static void apply_pokes(Replay *r) {
    Game *g = r->g;
    while (r->next_poke < r->npokes && r->pokes[r->next_poke].frame <= g->frame) {
        const Poke *p = &r->pokes[r->next_poke++];
        if (p->frame == g->frame && p->address < 0x800) {
            M(p->address) = (uint8_t)p->value;
        }
    }
}

static int in_frame_list(const char *list, unsigned frame) /* "435,450,470-6000" : numbers or ranges a-b */
{
    for (const char *q = list; *q;) {
        char *e;
        unsigned a = (unsigned)strtoul(q, &e, 10), b = a;
        if (e == q) {
            break;
        }
        if (*e == '-') {
            b = (unsigned)strtoul(e + 1, &e, 10);
        }
        if (frame >= a && frame <= b) {
            return 1;
        }
        q = (*e == ',') ? e + 1 : e;
    }
    return 0;
}

static FILE *create_output(const char *dir, const char *name_fmt, unsigned frame) {
    char name[512];
    snprintf(name, sizeof name, name_fmt, dir, frame);
    FILE *f = fopen(name, "wb");
    if (!f) {
        fprintf(stderr, "tmnt_replay: warning: cannot create %s (%s)\n", name, strerror(errno));
    }
    return f;
}

/* tests only: the 3D view of the picture, 768x720, raw 0xRRGGBB words, into <dir>/v<frame>.raw. */
static void front_effects(Game *g, uint32_t *picture) {
    vines_draw(g, picture);
    cascades_draw(g, picture);
}

/* videos only: the tables of shapes of the streets, TMNT_VIEW3D_DATA, "data" by default */
static void load_view3d_tables(void) {
    static int loaded;
    if (!loaded) {
        loaded = 1;
        view3d_tables_load(getenv("TMNT_VIEW3D_DATA") ? getenv("TMNT_VIEW3D_DATA") : "data");
    }
}

/* videos only (PIXPIPE=1 with TMNT_VIEW3D_PIPE=1): the picture of the game as it shows it in 3D, atmosphere and large view on, 960x540 words 0x00RRGGBB on
 * stdout. The view unfolds again after each flat picture, as in the game. */
static void pipe_view3d(Game *g, uint8_t *picture) {
    static uint32_t shown[256 * 240], words[256 * 240], out[960 * 540];
    static int fold_step;
    static int ready;
    if (!ready) { /* the comic-book words use the font of the menu */
        ready = 1;
        comic_init("data");
    }
    load_view3d_tables();
    if (getenv("TMNT_VIEW3D_FOG")) {
        view3d_set_fog(atoi(getenv("TMNT_VIEW3D_FOG")));
    }
    opt_set(OPT_ATMOSPHERE, 1);
    large_view_set_enabled(1);
    vines_update(g); /* as the game does after each logic frame: without them there is no seaweed and no smoke */
    smoke_update(g);
    large_view_prepare(g);
    ppu_render(g, picture);
    for (int i = 0; i < 256 * 240; i++) {
        shown[i] = NES_PALETTE[picture[i] & 63];
    }
    smoke_draw(g, shown);
    lighting_game_apply(g, shown, 0);
    memcpy(words, shown, sizeof words);
    comic_draw(g, words);
    if (fold_step < 24) {
        fold_step++;
    }
    view3d_set_fold((float)fold_step / 24.0f);
    if (view3d_render(g, NES_PALETTE, shown, words, front_effects, out, 960, 540)) {
        fold_step = 0;
    }
    fwrite(out, sizeof out, 1, stdout);
}

static void write_view3d(Game *g, const char *dir, const uint8_t *picture) {
    load_view3d_tables();
    if (getenv("TMNT_VIEW3D_CAM")) { /* the camera of the menu: "tilt,turn,zoom" */
        int tilt = 50, turn = 50, zoom = 50;
        sscanf(getenv("TMNT_VIEW3D_CAM"), "%d,%d,%d", &tilt, &turn, &zoom);
        view3d_set_camera(tilt, turn, zoom);
    }
    if (getenv("TMNT_VIEW3D_RELIEF")) { /* the relief of the characters, 0 to 100 */
        view3d_set_relief(atoi(getenv("TMNT_VIEW3D_RELIEF")));
    }
    if (getenv("TMNT_VIEW3D_FOG")) { /* the fog around the console's screen, 0 to 100 */
        view3d_set_fog(atoi(getenv("TMNT_VIEW3D_FOG")));
    }
    if (getenv("TMNT_VIEW3D_FOLD")) { /* a step of the passage between 2D and 3D, 0 to 100 */
        view3d_set_fold((float)atoi(getenv("TMNT_VIEW3D_FOLD")) / 100.0f);
    }
    static uint32_t out[768 * 720], shown[256 * 240];
    for (int i = 0; i < 256 * 240; i++) {
        shown[i] = NES_PALETTE[picture[i] & 63];
    }
    hitbox_draw_scenery(g, shown);  /* TMNT_HITBOX=1: as in the game, the 3D view draws the boxes itself */
    if (getenv("TMNT_VIEW3D_FX")) { /* the effects that need no earlier frame */
        opt_set(OPT_ATMOSPHERE, 1);
        lighting_game_apply(g, shown, 1);
    }
    char name[512];
    snprintf(name, sizeof name, "%s/v%05u.raw", dir, g->frame);
    view3d_render(g, NES_PALETTE, shown, NULL, getenv("TMNT_VIEW3D_FX") ? front_effects : NULL, out, 768, 720);
    FILE *f = fopen(name, "wb");
    if (f) {
        fwrite(out, sizeof out, 1, f);
        fclose(f);
    }
    if (getenv("TMNT_VIEW3D_CRT")) {
        static uint32_t tube[1920 * 1080];
        CrtParams p = {opt_get(OPT_CRT_SCAN), opt_get(OPT_CRT_MASK), opt_get(OPT_CRT_CURVE), 0, 0};
        if (getenv("TMNT_VIEW3D_TIME")) { /* the cost of the filter on a full HD window, over 50 runs */
            struct timespec a, b;
            timespec_get(&a, TIME_UTC);
            for (int i = 0; i < 50; i++) {
                crt_overlay(tube, 1920, 1080, out, 768, 720, &p);
            }
            timespec_get(&b, TIME_UTC);
            fprintf(stderr, "crt_overlay 1920x1080: %.1f ms\n", ((double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6) / 50.0);
            timespec_get(&a, TIME_UTC);
            for (int i = 0; i < 50; i++) {
                view3d_render(g, NES_PALETTE, shown, NULL, NULL, out, 768, 720);
            }
            timespec_get(&b, TIME_UTC);
            fprintf(stderr, "view3d_render 768x720: %.1f ms\n", ((double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6) / 50.0);
            static uint32_t deck[960 * 600]; /* what the game draws on the 1280x800 screen of a Steam Deck */
            timespec_get(&a, TIME_UTC);
            for (int i = 0; i < 50; i++) {
                view3d_render(g, NES_PALETTE, shown, NULL, NULL, deck, 960, 600);
            }
            timespec_get(&b, TIME_UTC);
            fprintf(stderr, "view3d_render 960x600: %.1f ms\n", ((double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6) / 50.0);
        }
        crt_overlay(tube, 768, 720, out, 768, 720, &p);
        char name[512];
        snprintf(name, sizeof name, "%s/c%05u.raw", dir, g->frame);
        FILE *f = fopen(name, "wb");
        if (f) {
            fwrite(tube, sizeof *tube, 768 * 720, f);
            fclose(f);
        }
    }
}

static void dump_outputs(Replay *r) {
    Game *g = r->g;
    const char *dir = r->dir;
    if (r->ram_frames && dir && in_frame_list(r->ram_frames, g->frame)) {
        if (!r->ram_bin_opened) { /* RAMBIN=1 : a single ram.bin file (records : 4 bytes of frame number + 2048 bytes of RAM) */
            r->ram_bin_opened = 1;
            if (getenv("RAMBIN")) {
                char fn[512];
                snprintf(fn, sizeof fn, "%s/ram.bin", dir);
                r->ram_bin = fopen(fn, "wb");
                if (!r->ram_bin) {
                    fprintf(stderr, "tmnt_replay: warning: cannot create %s (%s)\n", fn, strerror(errno));
                }
            }
        }
        if (r->ram_bin) {
            uint32_t frame = g->frame;
            fwrite(&frame, 4, 1, r->ram_bin);
            fwrite(g->ram, 1, 0x800, r->ram_bin);
        } else if (!getenv("RAMBIN")) {
            FILE *f = create_output(dir, "%s/ram_%05u.bin", g->frame);
            if (f) {
                fwrite(g->ram, 1, 0x800, f);
                fclose(f);
            }
        }
    }
    if (dir && getenv("NTDUMP") && g->frame % 100 == 0) { /* the four name tables (4 KB) according to the mirroring */
        FILE *f = create_output(dir, "%s/nv_%05u.bin", g->frame);
        if (f) {
            for (int n = 0; n < 4; n++) {
                fwrite(g->ppu.vram + (g->ppu.mirror_v ? (n & 1) : (n >> 1)) * 0x400, 1, 0x400, f);
            }
            fclose(f);
        }
    }
    if (dir && getenv("NTDUMP") && M(SideViewFlag) == 1 && g->frame % 25 == 0) { /* NTDUMP : name tables 0 and 2 during the rope (see tools/lt_fuzz.lua) */
        FILE *f = create_output(dir, "%s/nt_%05u.bin", g->frame);
        if (f) {
            fwrite(g->ppu.vram, 1, 0x800, f);
            fclose(f);
        }
    }
    if (r->pixpipe && g->frame >= r->pix_first &&
        g->frame <= r->pix_last) { /* PIXPIPE=1 : records on stdout (4 bytes of frame number + 61440 palette indices) */
        uint32_t frame = g->frame;
        if (getenv("TMNT_VIEW3D_PIPE")) {
            pipe_view3d(g, r->picture);
        } else if (ppu_render(g, r->picture), fwrite(&frame, 4, 1, stdout),
                   getenv("TMNT_PIXRGB")) { /* videos only: RGB bytes, with the hit boxes of the H key drawn (needs TMNT_HITBOX=1) */
            static const uint32_t pal[64] = {
                0x666666, 0x002A88, 0x1412A7, 0x3B00A4, 0x5C007E, 0x6E0040, 0x6C0600, 0x561D00, 0x333500, 0x0B4800, 0x005200, 0x004F08, 0x00404D,
                0x000000, 0x000000, 0x000000, 0xADADAD, 0x155FD9, 0x4240FF, 0x7527FE, 0xA01ACC, 0xB71E7B, 0xB53120, 0x994E00, 0x6B6D00, 0x388700,
                0x0D9300, 0x008F32, 0x007C8D, 0x000000, 0x000000, 0x000000, 0xFFFEFF, 0x64B0FF, 0x9290FF, 0xC676FF, 0xF36AFF, 0xFE6ECC, 0xFE8170,
                0xEA9E22, 0xBCBE00, 0x88D800, 0x5CE430, 0x45E082, 0x48CDDE, 0x4F4F4F, 0x000000, 0x000000, 0xFFFEFF, 0xC0DFFF, 0xD3D2FF, 0xE8C8FF,
                0xFBC2FF, 0xFEC4EA, 0xFECCC5, 0xF7D8A5, 0xE4E594, 0xCFEF96, 0xBDF4AB, 0xB3F3CC, 0xB5EBF2, 0xB8B8B8, 0x000000, 0x000000,
            };
            static uint32_t rgb[256 * 240];
            for (int i = 0; i < 256 * 240; i++) {
                rgb[i] = pal[r->picture[i] & 63];
            }
            hitbox_draw(g, rgb);
            for (int i = 0; i < 256 * 240; i++) {
                fputc((int)((rgb[i] >> 16) & 255), stdout);
                fputc((int)((rgb[i] >> 8) & 255), stdout);
                fputc((int)(rgb[i] & 255), stdout);
            }
        } else {
            fwrite(r->picture, 1, sizeof r->picture, stdout);
        }
    }
    if (dir && r->step && g->frame % r->step == 0) {
        if (getenv("TMNT_LARGE_PIX")) { /* tests only: the pictures are drawn with the large view */
            large_view_set_enabled(1);
            large_view_prepare(g);
        }
        ppu_render(g, r->picture);
        if (getenv("TMNT_VIEW3D")) {
            write_view3d(g, dir, r->picture);
        }
        FILE *f = create_output(dir, "%s/p%05u.pix", g->frame);
        if (f) {
            fwrite(r->picture, 1, sizeof r->picture, f);
            fclose(f);
        }
    }
}

static void log_events(Replay *r) {
    Game *g = r->g;
    int mode = M(GameMode);
    if (mode != r->last_mode) {
        fprintf(g->trace, "frame=%u GameMode=%02X\n", g->frame, mode);
        r->last_mode = mode;
    }
    if (mode == 1 && M(GameSubMode) == 1) {
        int key = M(SceneState) * 16 + M(CurrentTurtle);
        if (key != r->last_scene) {
            fprintf(g->trace, "frame=%u IntroState=%d turtle=%d ent5=%02X,%02X\n", g->frame, M(SceneState), M(CurrentTurtle), M(EntSprite + 5),
                    M(EntAnimFrame + 5));
            r->last_scene = key;
        }
    }
}

/* ------------------------------------------------------------------------------------------------ audio (WAVOUT, SNDCOUNT) */
static FILE *wav_file, *snd_count_file;
static unsigned snd_updates; /* sound driver updates so far = NMIs = console frames */

static void wav_put32(FILE *f, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        fputc((int)((v >> (8 * i)) & 0xFF), f);
    }
}

static void wav_header(FILE *f, uint32_t frames) {
    uint32_t bytes = frames * SAMPLES_PER_FRAME * 2;
    fwrite("RIFF", 1, 4, f);
    wav_put32(f, 36 + bytes);
    fwrite("WAVEfmt ", 1, 8, f);
    wav_put32(f, 16);
    wav_put32(f, 1 | (1u << 16)); /* PCM, mono */
    wav_put32(f, SAMPLE_RATE);
    wav_put32(f, SAMPLE_RATE * 2);
    wav_put32(f, 2 | (16u << 16)); /* block align, bits per sample */
    fwrite("data", 1, 4, f);
    wav_put32(f, bytes);
}

static void sound_tap(Game *g) { /* one sound update = one NMI = 1/60.0988 s of audio (the video tools correct the speed) */
    snd_updates++;
    if (wav_file) {
        static int16_t pcm[SAMPLES_PER_FRAME];
        apu_mix(g, pcm, SAMPLES_PER_FRAME);
        for (int i = 0; i < SAMPLES_PER_FRAME; i++) {
            fputc(pcm[i] & 0xFF, wav_file);
            fputc((pcm[i] >> 8) & 0xFF, wav_file);
        }
    }
}

static void audio_finish(void) {
    if (wav_file) {
        fseek(wav_file, 0, SEEK_SET);
        wav_header(wav_file, snd_updates);
        fclose(wav_file);
    }
    if (snd_count_file) {
        fclose(snd_count_file);
    }
}

static int check_large;  /* TMNT_LARGE=1 */
static int check_camera; /* TMNT_CAMERA=1: counts the frames where the camera has not caught up with the turtle (player/scroll.c) */
static unsigned camera_frames[3], camera_run, camera_longest, camera_longest_end;

/* TMNT_LARGE_HUD=1: the large view is display only and must not change the status bar (the lines below the split of the sprite 0, away from the edges that it
 * does change). Counts the frames where it does (tools/large_hud_check.sh). */
static unsigned hud_frames, hud_bad_frames, hud_first_bad;

static void check_large_hud(Game *g) {
    if (g->ram[GameMode] != 4 || g->frame % 3) {
        return;
    }
    static uint8_t plain[256 * 240], large[256 * 240];
    large_view_set_enabled(0);
    large_view_prepare(g);
    ppu_render(g, plain);
    large_view_set_enabled(1);
    large_view_prepare(g);
    ppu_render(g, large);
    int split = ppu_split_line();
    large_view_set_enabled(0);
    large_view_prepare(g);
    if (split >= 239) {
        return;
    }
    hud_frames++;
    for (int y = split + 1; y < 240; y++) {
        if (memcmp(&plain[y * 256 + 8], &large[y * 256 + 8], 240)) {
            if (!hud_bad_frames++) {
                hud_first_bad = g->frame;
            }
            return;
        }
    }
}

/* TMNT_LARGE_EDGES=1: what the large view changes in the middle of the picture (the lines above the status bar, away from the first 16 lines and the 8
 * pixels of each edge) must stay small: the edges of the map rebuilt from the map differ from the video memory only where it is stale. Keeps the largest number of
 * different pixels over the frames (tools/large_edges_check.sh). */
static unsigned edges_max_diff, edges_max_frame, edges_frames, edges_max_black, edges_black_frame;

static void check_large_edges(Game *g) {
    if (g->ram[GameMode] != 4) {
        return;
    }
    static uint8_t plain[256 * 240], large[256 * 240];
    large_view_set_enabled(0);
    large_view_prepare(g);
    ppu_render(g, plain);
    large_view_set_enabled(1);
    large_view_prepare(g);
    ppu_render(g, large);
    int split = ppu_split_line();
    large_view_set_enabled(0);
    large_view_prepare(g);
    unsigned diff = 0, black = 0;
    for (int y = 16; y < (split < 240 ? split : 232); y++) {
        for (int x = 8; x < 248; x++) {
            diff += plain[y * 256 + x] != large[y * 256 + x];
            black += large[y * 256 + x] == 0x0F && plain[y * 256 + x] != 0x0F; /* black where there was none */
        }
    }
    if (black > edges_max_black) {
        edges_max_black = black;
        edges_black_frame = g->frame;
    }
    edges_frames++;
    if (diff > edges_max_diff) {
        edges_max_diff = diff;
        edges_max_frame = g->frame;
    }
}

static void large_edges_report(void) {
    fprintf(stderr,
            "large view edges: %u frames checked, at most %u pixels differ from the plain picture (frame %u), at most %u are black where the plain picture has "
            "none (frame %u)\n",
            edges_frames, edges_max_diff, edges_max_frame, edges_max_black, edges_black_frame);
}

static void large_hud_report(void) {
    fprintf(stderr, "large view and status bar: %u frames checked, %u with a status bar that the large view changes (the first: frame %u)\n", hud_frames,
            hud_bad_frames, hud_first_bad);
}

static void camera_report(void) {
    fprintf(stderr,
            "camera: %u frames with the turtle far to the left of the screen (it could scroll left), %u far to the right; longest run %u frames, ending at "
            "frame %u\n",
            camera_frames[1], camera_frames[2], camera_longest, camera_longest_end);
}

static void run_frame(Replay *r) {
    Game *g = r->g;
    if (snd_count_file) {
        fprintf(snd_count_file, "%u %u\n", g->frame, snd_updates); /* updates done before this logical frame */
    }
    apply_rewinds(r);
    apply_inputs(r);
    apply_random_seed(r);
    nmi_frame(g);
    if (getenv("TMNT_TRACE_SCROLL")) { /* tests only: the scroll of every frame, to place the pictures in the world */
        fprintf(stderr, "SCROLL f=%u camx=%02X%02X camy=%02X%02X t=%04X x=%d mirror_v=%d\n", g->frame, g->ram[CameraXHi], g->ram[CameraXLo], g->ram[CameraYHi],
                g->ram[CameraYLo], g->ppu.t, g->ppu.x, g->ppu.mirror_v);
    }
    if (getenv("TMNT_LARGE_HUD")) {
        check_large_hud(g);
    }
    if (getenv("TMNT_LARGE_EDGES")) {
        check_large_edges(g);
    }
    if (check_camera) {
        int is_far = camera_far_from_player(g);
        camera_frames[is_far]++;
        camera_run = is_far ? camera_run + 1 : 0;
        if (camera_run > camera_longest) {
            camera_longest = camera_run;
            camera_longest_end = g->frame;
        }
    }
    if (check_large) { /* tests only: rebuilds the row above the picture at every frame where it is needed and checks it (see large_view.h) */
        large_view_check(g);
    }
    for (int extra = indexed_get(&r->lag_extra, g->frame) - (int)g->frame_lag_updates; extra > 0; extra--) {
        sound_update(g); /* measured "lost" frames */
    }
    apply_pokes(r);
    hitbox_end_frame(g); /* videos only (TMNT_PIXRGB): the journal that hitbox_draw reads; it only fills while the hit box journal is on */
    dump_outputs(r);
    log_events(r);
}

#ifdef SNDDIFF
static void play_every_sound(Game *g) /* SNDALL=1 (with SNDDIFF=1) : plays each sound $00-$FF for 400 frames */
{
    for (int id = 0; id < 256; id++) {
        g->frame = (uint32_t)id * 1000 + 1;
        sound_init(g);
        sound_play(g, (uint8_t)id);
        for (int i = 0; i < 400; i++) {
            g->frame++;
            sound_update(g);
        }
    }
}
#endif

/* Tests only: TMNT_MENU_SHOT=<folder>: draws the menu pages into BMP files (no window, no ROM) and leaves. TMNT_DATA_DIR = the folder "data" of the game. The size
 * is TMNT_MENU_SIZE ("1280x720" by default). Used by tools/menu_check.sh. */
static void write_bmp24(const char *name, const Ui *ui) {
    FILE *f = fopen(name, "wb");
    if (!f) {
        return;
    }
    int w = ui->w, h = ui->h, row = (w * 3 + 3) & ~3;
    uint32_t size = (uint32_t)(54 + row * h);
    uint8_t head[54] = {'B', 'M'};
    memcpy(head + 2, &size, 4);
    head[10] = 54;
    head[14] = 40;
    memcpy(head + 18, &w, 4);
    int neg = -h;
    memcpy(head + 22, &neg, 4);
    head[26] = 1;
    head[28] = 24;
    fwrite(head, 1, 54, f);
    uint8_t *line = (uint8_t *)calloc((size_t)row, 1);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t c = ui->px[y * w + x];
            line[x * 3] = (uint8_t)(c & 255);
            line[x * 3 + 1] = (uint8_t)((c >> 8) & 255);
            line[x * 3 + 2] = (uint8_t)((c >> 16) & 255);
        }
        fwrite(line, 1, (size_t)row, f);
    }
    free(line);
    fclose(f);
}

/* The menu driven the way a player does: clicks, keys, and what it does to the options and to tmnt.ini. Returns 0 if all is as expected. */
static int menu_failures;

static void menu_expect(int ok, const char *what) {
    printf("%s %s\n", ok ? "OK  " : "FAIL", what);
    menu_failures += !ok;
}

static MenuAction menu_step(Ui *ui, MenuInput in) { /* a frame: drawn (so that the menu knows where its items are), then the input */
    menu_draw(ui, NULL);
    return menu_update(&in);
}

static MenuAction menu_click(Ui *ui, int kind, int arg) {
    MenuInput in = {0};
    menu_draw(ui, NULL);
    if (!menu_item_centre(kind, arg, &in.mouse_x, &in.mouse_y)) {
        menu_expect(0, "an item that should be on the page is not");
        return MENU_NONE;
    }
    in.clicked = 1;
    return menu_update(&in);
}

/* A keyboard that is not one (the codes 100 + row are the default first keys of the rows, 110 and 111 the second keys of B and Select): the names are those of
 * the defaults of the Windows layer, so that the screenshot of the controls page looks like the real one. */
static const char *test_key_name(int code) {
    static char n[16];
    static const char *const names[8] = {"X", "Z", "TAB", "ENTER", "UP", "DOWN", "LEFT", "RIGHT"};
    if (code >= 100 && code < 108) {
        return names[code - 100];
    }
    if (code == 110 || code == 111) {
        return code == 110 ? "W" : "RIGHT SHIFT";
    }
    snprintf(n, sizeof n, "KEY %d", code);
    return n;
}

static int test_key_default(int row, int slot) {
    return slot ? (row == 1 ? 110 : row == 2 ? 111 : 0) : 100 + row;
}

static const MenuKeys test_keys = {test_key_name, test_key_default};

static int menu_logic_tests(const char *dir, Ui *ui) {
    char ini[700];
    snprintf(ini, sizeof ini, "%s/test.ini", dir);
    remove(ini);
    menu_init(getenv("TMNT_DATA_DIR") ? getenv("TMNT_DATA_DIR") : "data", ini);
    menu_set_keys(&test_keys);
    menu_open(0);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_click(ui, MENU_ITEM_EDITION, 1);
    int all = 1;
    for (int id = OPT_FIX_CEILING; id <= OPT_NO_FLICKER; id++) {
        all &= opt_get((OptId)id);
    }
    menu_expect(all && options_edition_matches(1) && opt_get(OPT_EDITION) == 1, "a click on Whole Pizza switches its nine options on");
    menu_click(ui, MENU_ITEM_OPTION, OPT_NO_FLICKER);
    menu_expect(!opt_get(OPT_NO_FLICKER) && !options_edition_matches(1) && opt_get(OPT_EDITION) == 1, "a line switched off: the edition stays, as modified");
    { /* a click on the label of a line (not on its tick) is a click on the panel: it selects the edition, it does not switch the line */
        MenuInput on_label = {0};
        menu_draw(ui, NULL);
        menu_item_centre(MENU_ITEM_OPTION, OPT_NO_FLICKER, &on_label.mouse_x, &on_label.mouse_y);
        on_label.mouse_x += (int)(150.0f * (float)ui->w / 1280.0f);
        on_label.clicked = 1;
        menu_update(&on_label);
        menu_expect(options_edition_matches(1) && opt_get(OPT_NO_FLICKER),
                    "a click on the label of a line selects the edition (only the tick switches the line)");
    }
    menu_click(ui, MENU_ITEM_EDITION, 0);
    all = 0;
    for (int id = OPT_FIX_CEILING; id <= OPT_NO_FLICKER; id++) {
        all |= opt_get((OptId)id);
    }
    menu_expect(!all && options_edition_matches(0) && opt_get(OPT_EDITION) == 0, "a click on Original switches everything off");
    menu_flush();
    FILE *f = fopen(ini, "r");
    char text[2000] = "";
    if (f) {
        size_t n = fread(text, 1, sizeof text - 1, f);
        text[n] = 0;
        fclose(f);
    }
    menu_expect(f != NULL && !strstr(text, "smart_camera") && !strstr(text, "edition="),
                "tmnt.ini holds only what differs from the defaults (everything is default again)");
    menu_click(ui, MENU_ITEM_EDITION, 1);
    menu_flush();
    f = fopen(ini, "r");
    if (f) {
        size_t n = fread(text, 1, sizeof text - 1, f);
        text[n] = 0;
        fclose(f);
    }
    menu_expect(strstr(text, "smart_camera=1") && strstr(text, "large_view=1") && strstr(text, "edition=1"),
                "tmnt.ini now holds the nine options and the edition");
    f = fopen(ini, "a"); /* a key of another version, and a comment of the player */
    fprintf(f, "future_key=7\n; my comment\n");
    fclose(f);
    menu_click(ui, MENU_ITEM_OPTION, OPT_FIX_CAMERA);
    menu_flush();
    f = fopen(ini, "r");
    size_t n = fread(text, 1, sizeof text - 1, f);
    text[n] = 0;
    fclose(f);
    menu_expect(!strstr(text, "smart_camera") && strstr(text, "future_key=7") && strstr(text, "; my comment"),
                "a value back to its default leaves the file; unknown keys and comments stay");
    /* a new version reads an old file: missing keys are defaults, unknown ones are ignored, bad values too */
    for (int id = 0; id < OPT_COUNT; id++) {
        opt_set((OptId)id, opt_info((OptId)id)->def);
    }
    f = fopen(ini, "w");
    fprintf(f, "[whole_pizza]\nraph_reach=1\nlarge_view=banana\n[sound]\nvolume=40\n[old_section]\nfoo=bar\n");
    fclose(f);
    options_load(ini);
    menu_expect(opt_get(OPT_BAL_REACH) == 1 && opt_get(OPT_LARGE_VIEW) == 0 && opt_get(OPT_VOLUME) == 40 && opt_get(OPT_FIX_CAMERA) == 0,
                "an old tmnt.ini is read: known keys applied, bad and unknown ones ignored, the rest default");
    /* the sound page: a slider */
    menu_select_page(1);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    MenuInput in = {0};
    menu_draw(ui, NULL);
    menu_item_centre(MENU_ITEM_OPTION, OPT_VOLUME, &in.mouse_x, &in.mouse_y);
    in.clicked = 1;
    menu_update(&in);
    int v = opt_get(OPT_VOLUME);
    menu_expect(v >= 0 && v <= 100 && v != 40, "a click on the volume slider sets the volume");
    { /* drag and drop of the cursor: the value follows the mouse while the button is held, and stops when it is let go */
        int cx, cy;
        menu_draw(ui, NULL);
        menu_item_centre(MENU_ITEM_OPTION, OPT_VOLUME, &cx, &cy);
        int track = cx + 150; /* the track starts there and is 320 pixels wide (a window of 1280 x 720) */
        MenuInput press = {.mouse_x = track + 64, .mouse_y = cy, .clicked = 1, .mouse_down = 1};
        menu_update(&press);
        menu_expect(opt_get(OPT_VOLUME) == 20, "pressing on the slider at a fifth of the track sets 20");
        menu_draw(ui, NULL);
        MenuInput drag = {.mouse_x = track + 256, .mouse_y = cy + 90, .mouse_down = 1}; /* the mouse may leave the row while it drags */
        menu_update(&drag);
        menu_expect(opt_get(OPT_VOLUME) == 80, "dragging to four fifths sets 80, even when the mouse has left the row");
        menu_draw(ui, NULL);
        MenuInput let_go = {.mouse_x = track + 10, .mouse_y = cy, .mouse_down = 0};
        menu_update(&let_go);
        menu_draw(ui, NULL);
        MenuInput moves = {.mouse_x = track + 20, .mouse_y = cy, .mouse_down = 0};
        menu_update(&moves);
        menu_expect(opt_get(OPT_VOLUME) == 80, "after the button is let go the mouse no longer moves the cursor");
        v = opt_get(OPT_VOLUME);
    }
    in = (MenuInput){.mouse_x = -1, .mouse_y = -1, .left = 1};
    menu_step(ui, in);
    menu_expect(opt_get(OPT_VOLUME) == (v - 5 < 0 ? 0 : v - 5), "left on the slider lowers the volume by 5");
    /* the level, play, resume, quit */
    menu_select_page(0);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_click(ui, MENU_ITEM_LEVEL, 3);
    menu_expect(opt_get(OPT_START_LEVEL) == 3, "a click on a level chooses it");
    menu_click(ui, MENU_ITEM_QUIT, 0);
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .escape = 1}) == MENU_NONE && menu_is_open(), "Esc cancels the quit question");
    menu_click(ui, MENU_ITEM_QUIT, 0);
    menu_expect(menu_click(ui, MENU_ITEM_YES, 0) == MENU_QUIT, "Quit game, then Yes, quits");
    menu_open(0);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    int cx, cy;
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .tab_next = 1});
    menu_draw(ui, NULL);
    menu_expect(menu_item_centre(MENU_ITEM_OPTION, OPT_VOLUME, &cx, &cy), "RB goes to the next page (SOUND)");
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .tab_prev = 1});
    menu_draw(ui, NULL);
    menu_expect(menu_item_centre(MENU_ITEM_EDITION, 1, &cx, &cy), "LB goes back to the previous page (PLAY)");
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .tab_prev = 1});
    menu_draw(ui, NULL);
    menu_expect(menu_item_centre(MENU_ITEM_TAB, 3, &cx, &cy) && !menu_item_centre(MENU_ITEM_EDITION, 1, &cx, &cy),
                "LB on the first page wraps to the last (3D VIEW)");
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .back = 1});
    menu_expect(menu_is_open(), "B does not close the launcher (no game is running)");
    menu_open(1);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .back = 1}) == MENU_RESUME && !menu_is_open(),
                "B closes the menu when a game is running");
    menu_open(1);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_click(ui, MENU_ITEM_QUIT, 0);
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .back = 1}) == MENU_NONE && menu_is_open(), "B backs out of the quit question first");
    menu_open(1);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .escape = 1}) == MENU_RESUME && !menu_is_open(), "Esc resumes a running game");
    menu_open(0);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .confirm = 1}) == MENU_NEW_GAME && !menu_is_open(),
                "Enter (confirm) on PLAY starts a new game");
    menu_open(0); /* Start of a pad plays, whatever has the focus */
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .start = 1}) == MENU_NEW_GAME && !menu_is_open(), "Start of a pad starts a new game");
    menu_open(1);
    menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
    menu_expect(menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .start = 1}) == MENU_RESUME && !menu_is_open(),
                "Start of a pad resumes the game that runs");
    { /* the focus goes where the player points: from Original, right is Whole Pizza (not a tab) */
        menu_open(0);
        MenuInput hover = {0};
        menu_draw(ui, NULL);
        menu_item_centre(MENU_ITEM_EDITION, 0, &hover.mouse_x, &hover.mouse_y);
        MenuInput first = {.mouse_x = hover.mouse_x, .mouse_y = hover.mouse_y};
        menu_update(&first); /* the first mouse sample: where the cursor rests */
        first.mouse_x += 3;
        menu_update(&first); /* it moved: the focus goes to Original */
        for (int id = OPT_FIX_CEILING; id <= OPT_NO_FLICKER; id++) {
            opt_set((OptId)id, 0);
        }
        opt_set(OPT_EDITION, 0);
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .right = 1});
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .confirm = 1});
        menu_expect(opt_get(OPT_EDITION) == 1 && options_edition_matches(1), "right from Original goes to Whole Pizza (and a confirm there selects it)");
        options_apply_edition(0);
    }
    { /* inside Whole Pizza: down from the edition enters the ticks, a confirm switches the one that has the focus */
        menu_open(0);
        options_apply_edition(1);
        menu_draw(ui, NULL);
        menu_click(ui, MENU_ITEM_EDITION, 1); /* the focus is on Whole Pizza (the click also selects it) */
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .down = 1}); /* the first tick */
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .down = 1}); /* the second */
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .confirm = 1});
        menu_expect(!opt_get(OPT_FIX_WATER) && opt_get(OPT_FIX_CEILING),
                    "down from Whole Pizza enters its ticks: two downs and a confirm switch the second line off");
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .left = 1});
        menu_draw(ui, NULL);
        menu_update(&(MenuInput){.mouse_x = -1, .mouse_y = -1, .confirm = 1});
        menu_expect(opt_get(OPT_EDITION) == 0 && options_edition_matches(0), "left from a tick goes to Original (a confirm selects it)");
        options_apply_edition(0);
    }
    menu_open(0);
    menu_expect(menu_click(ui, MENU_ITEM_PLAY, 0) == MENU_NEW_GAME && !menu_is_open(), "PLAY starts a new game when none runs");
    menu_open(1);
    menu_expect(menu_click(ui, MENU_ITEM_PLAY, 0) == MENU_RESUME && !menu_is_open(), "the same button resumes the game when one runs");
    { /* only the tick of an extra answers to the mouse, not its label */
        menu_open(0);
        MenuInput x = {0};
        menu_draw(ui, NULL);
        menu_item_centre(MENU_ITEM_OPTION, OPT_INVINCIBLE, &x.mouse_x, &x.mouse_y);
        int before = opt_get(OPT_INVINCIBLE);
        MenuInput label = x;
        label.mouse_x -= (int)(120.0f * (float)ui->w / 1280.0f);
        label.clicked = 1;
        menu_update(&label);
        menu_expect(opt_get(OPT_INVINCIBLE) == before, "a click on the label of Invincible does nothing");
        x.clicked = 1;
        menu_update(&x);
        menu_expect(opt_get(OPT_INVINCIBLE) != before, "a click on its tick switches it");
        opt_set(OPT_INVINCIBLE, 0);
    }
    { /* the controls page: choosing a key */
        menu_select_page(3);
        menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1});
        menu_click(ui, MENU_ITEM_KEY, 2); /* the first box of the row B */
        menu_expect(menu_capturing() == 2, "a click on a key box waits for a key");
        menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .escape = 1});
        menu_expect(menu_capturing() < 0 && menu_is_open() && opt_get((OptId)(OPT_KEY_FIRST + 2)) == 0,
                    "Esc gives up: nothing changed and the menu stays open");
        menu_click(ui, MENU_ITEM_KEY, 2);
        menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .key = 65});
        menu_expect(menu_capturing() < 0 && opt_get((OptId)(OPT_KEY_FIRST + 2)) == 65, "the next key is the new key of the box");
        menu_click(ui, MENU_ITEM_KEY, 0); /* the first box of the row A, whose default is 100 */
        menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .key = 65});
        menu_expect(opt_get((OptId)(OPT_KEY_FIRST + 0)) == 65 && opt_get((OptId)(OPT_KEY_FIRST + 2)) == -1, "a key that another box has is taken from it");
        menu_click(ui, MENU_ITEM_KEY, 0);
        menu_step(ui, (MenuInput){.mouse_x = -1, .mouse_y = -1, .key = 100});
        menu_expect(opt_get((OptId)(OPT_KEY_FIRST + 0)) == 0, "choosing the default key of a box stores nothing");
        menu_flush();
        FILE *kf = fopen(ini, "r");
        char kt[2000] = "";
        if (kf) {
            size_t kn = fread(kt, 1, sizeof kt - 1, kf);
            kt[kn] = 0;
            fclose(kf);
        }
        menu_expect(strstr(kt, "key_b_1=-1") && !strstr(kt, "key_a_1"), "tmnt.ini holds the changed keys only");
        menu_click(ui, MENU_ITEM_RESET, 0);
        int back = 1;
        for (int i = 0; i < 16; i++) {
            back &= opt_get((OptId)(OPT_KEY_FIRST + i)) == 0;
        }
        menu_expect(back, "RESET KEYS gives every default key back");
    }
    remove(ini);
    return menu_failures ? 1 : 0;
}

static int menu_shots(const char *dir) {
    const char *data = getenv("TMNT_DATA_DIR") ? getenv("TMNT_DATA_DIR") : "data";
    int w = 1280, h = 720;
    if (getenv("TMNT_MENU_SIZE")) {
        sscanf(getenv("TMNT_MENU_SIZE"), "%dx%d", &w, &h);
    }
    menu_init(data, NULL);
    menu_set_keys(&test_keys);
    if (getenv("TMNT_MENU_TITLE")) { /* a title screen as raw 0x00RRGGBB words (256 x 240), to look at the logo that the menu cuts out of it */
        static uint32_t title[256 * 240];
        FILE *tf = fopen(getenv("TMNT_MENU_TITLE"), "rb");
        if (tf) {
            size_t got = fread(title, sizeof title[0], 256 * 240, tf);
            fclose(tf);
            if (got == 256 * 240) {
                menu_set_logo_blur(getenv("TMNT_MENU_BLUR") != NULL);
                menu_set_logo_picture(title);
            }
        }
    }
    if (getenv("TMNT_MENU_EDITION")) { /* to look at the page with an edition chosen (and one line changed with TMNT_MENU_MODIFIED) */
        options_apply_edition(atoi(getenv("TMNT_MENU_EDITION")));
        if (getenv("TMNT_MENU_MODIFIED")) {
            opt_set_user(OPT_NO_FLICKER, 0);
        }
    }
    if (getenv(
            "TMNT_LIGHT_RAW")) { /* the lighting of lighting.c on a picture given as raw 0x00RRGGBB words (256 x 240): light_A.bmp ... light_D.bmp, 3 times the size */
        static uint32_t base[256 * 240];
        FILE *lf = fopen(getenv("TMNT_LIGHT_RAW"), "rb");
        if (lf) {
            size_t got = fread(base, sizeof base[0], 256 * 240, lf);
            fclose(lf);
            if (got == 256 * 240) {
                float tx = 128.0f, ty = 96.0f, sx = 0.0f, sy = 0.0f;
                int cnt = 0;
                for (int y = 0; y < 192; y++) { /* the turtle: the pixels of its green */
                    for (int x = 0; x < 256; x++) {
                        uint32_t c = base[y * 256 + x];
                        if (((c >> 8) & 255) > 170 && ((c >> 16) & 255) < 140 && (c & 255) < 120) {
                            sx += (float)x;
                            sy += (float)y;
                            cnt++;
                        }
                    }
                }
                if (cnt > 20) {
                    tx = sx / (float)cnt;
                    ty = sy / (float)cnt;
                }
                /* A: the ambient chosen; B: with the violet glows; C: glows, noise and a grade; D: C with more bloom and stronger glows */
                static const LightParams presets[4] = {
                    {{0.16f, 0.22f, 0.32f},
                     0.9f,
                     0.6f,
                     {0.02f, 0.05f, 0.09f},
                     0.30f,
                     {1.0f, 1.0f, 1.0f},
                     1.0f,
                     0.0f,
                     0.0f,
                     1.0f,
                     1.0f,
                     0.0f,
                     0,
                     0.0f,
                     0.45f,
                     0.04f,
                     192},
                    {{0.16f, 0.22f, 0.32f},
                     0.9f,
                     0.6f,
                     {0.02f, 0.05f, 0.09f},
                     0.30f,
                     {1.0f, 1.0f, 1.0f},
                     1.0f,
                     0.0f,
                     0.3f,
                     1.0f,
                     1.0f,
                     0.0f,
                     0,
                     0.0f,
                     0.45f,
                     0.04f,
                     192},
                    {{0.16f, 0.22f, 0.32f},
                     0.9f,
                     0.6f,
                     {0.02f, 0.05f, 0.09f},
                     0.30f,
                     {1.0f, 0.95f, 0.85f},
                     1.15f,
                     0.04f,
                     0.3f,
                     1.0f,
                     1.0f,
                     0.0f,
                     0,
                     0.0f,
                     0.45f,
                     0.04f,
                     192},
                    {{0.16f, 0.22f, 0.32f},
                     0.9f,
                     0.35f,
                     {0.02f, 0.05f, 0.09f},
                     0.30f,
                     {1.0f, 0.95f, 0.85f},
                     1.15f,
                     0.04f,
                     0.5f,
                     1.0f,
                     1.0f,
                     0.0f,
                     0,
                     0.0f,
                     0.45f,
                     0.04f,
                     192},
                };
                static const float light_rgb[4][5] = {
                    {78, 1.15f, 1.0f, 0.93f, 0.78f}, {78, 1.15f, 1.0f, 0.93f, 0.78f}, {78, 1.15f, 1.0f, 0.93f, 0.78f}, {78, 1.15f, 1.0f, 0.93f, 0.78f}};
                for (int v = 0; v < 4; v++) {
                    static uint32_t pic[256 * 240];
                    memcpy(pic, base, sizeof pic);
                    LightSource ls = {tx, ty, light_rgb[v][0], light_rgb[v][1], light_rgb[v][2], light_rgb[v][3], light_rgb[v][4]};
                    clock_t t0 = clock();
                    lighting_apply(pic, 256, 240, &ls, 1, &presets[v], 30, NULL);
                    printf("light %c: %.2f ms (turtle at %.0f,%.0f)%c", 'A' + v, (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC, tx, ty, 10);
                    Ui lu = {0};
                    ui_resize(&lu, 768, 720);
                    for (int y = 0; y < 720; y++) {
                        for (int x = 0; x < 768; x++) {
                            lu.px[y * 768 + x] = pic[(y / 3) * 256 + x / 3];
                        }
                    }
                    char ln[600];
                    snprintf(ln, sizeof ln, "%s/light_%c.bmp", dir, 'A' + v);
                    write_bmp24(ln, &lu);
                }
            }
        }
    }
    if (getenv("TMNT_CRT_RAW")) { /* the CRT look on a picture given as raw 0x00RRGGBB words (256 x 240), to look at it: crt_flat.bmp and crt_curved.bmp */
        static uint32_t pic[256 * 240];
        FILE *cf = fopen(getenv("TMNT_CRT_RAW"), "rb");
        if (cf) {
            size_t got = fread(pic, sizeof pic[0], 256 * 240, cf);
            fclose(cf);
            if (got == 256 * 240) {
                Ui cu = {0};
                ui_resize(&cu, w, h);
                for (int curved = 0; curved < 3; curved++) {
                    CrtParams cp = {70, 40, curved == 1 ? 40 : 0, 0, curved == 2};
                    crt_render(cu.px, w, h, pic, &cp);
                    clock_t t0 = clock();
                    for (int rep = 0; rep < 20; rep++) {
                        crt_render(cu.px, w, h, pic, &cp);
                    }
                    printf("crt %s %dx%d: %.1f ms per picture\n", curved ? "curved" : "flat", w, h, (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC / 20.0);
                    char cn[600];
                    snprintf(cn, sizeof cn, "%s/crt_%s.bmp", dir, curved == 2 ? "plain" : curved ? "curved" : "flat");
                    write_bmp24(cn, &cu);
                }
            }
        }
    }
    if (getenv("TMNT_MENU_TIME")) { /* how long one picture of the menu takes at this size */
        Ui tu = {0};
        ui_resize(&tu, w, h);
        menu_open(0);
        menu_draw(&tu, NULL);
        clock_t t0 = clock();
        for (int rep = 0; rep < 10; rep++) {
            menu_draw(&tu, NULL);
        }
        printf("menu %dx%d: %.1f ms per picture\n", w, h, (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC / 10.0);
        { /* the parts of a picture */
            UiFont *f = ui_font_load("port/data/fonts/KOMIKAHB.ttf");
            UiQuad full = ui_quad_rect(0, 0, (float)w, (float)h), panel = ui_quad_rect((float)w * 0.1f, (float)h * 0.1f, (float)w * 0.5f, (float)h * 0.4f);
            clock_t c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_fill_rect(&tu, 0, 0, w, h, 0x34509E, 255);
            }
            printf("  fill_rect opaque, whole picture: %.1f ms%c", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC, 10);
            c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_fill_rect(&tu, 0, 0, w, h, 0x34509E, 128);
            }
            printf("  fill_rect half transparent: %.1f ms%c", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC, 10);
            c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_halftone_quad(&tu, &full, 0x34509E, 14.0f, 0.0f, 1.0f, 255);
            }
            printf("  halftone, whole picture: %.1f ms\n", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC);
            c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_fill_quad(&tu, &panel, 0xFFF3D6, 255);
            }
            printf("  fill of a panel (40%% of the picture): %.1f ms\n", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC);
            c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_stroke_quad(&tu, &panel, 6.0f, 0x101018);
            }
            printf("  outline of a panel: %.1f ms\n", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC);
            c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_text(&tu, f, 30.0f, 50, 100, 0x101018, "CEILING SLIDE WATER CURRENT HITBOX FIXES");
            }
            printf("  one line of text: %.2f ms\n", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC);
            c0 = clock();
            for (int rep = 0; rep < 10; rep++) {
                ui_text_outlined(&tu, f, 30.0f, 50, 100, 0xFFFFFF, 0x101018, 2.0f, "QUIT GAME");
            }
            printf("  one outlined title: %.2f ms\n", (double)(clock() - c0) * 100.0 / CLOCKS_PER_SEC);
        }
    }
    static uint32_t picture[256 * 240];
    for (int i = 0; i < 256 * 240; i++) { /* a stand-in for the game's picture */
        picture[i] = (uint32_t)(((i % 256) / 4) << 16 | ((i / 256) / 3) << 8 | 0x60);
    }
    Ui ui = {0};
    ui_resize(&ui, w, h);
    static const char *const names[] = {"play", "sound", "graphics", "controls", "view3d"};
    for (int p = 0; p < 5; p++) {
        menu_open(p == 0 ? 0 : 1);
        menu_select_page(p);
        MenuInput none = {0};
        none.mouse_x = none.mouse_y = -1;
        menu_draw(&ui, p == 0 ? NULL : picture); /* a first frame records where the items are */
        menu_update(&none);
        if (p == 0 && getenv("TMNT_MENU_HOVER_OPT")) { /* the mouse over the tick of an option */
            MenuInput hover = {0};
            if (menu_item_centre(MENU_ITEM_OPTION, atoi(getenv("TMNT_MENU_HOVER_OPT")), &hover.mouse_x, &hover.mouse_y)) {
                menu_update(&hover);
            }
        }
        if (p == 0 && getenv("TMNT_MENU_HOVER_ED")) { /* the mouse over an edition (the focus outline must be under its title) */
            MenuInput hover = {0};
            if (menu_item_centre(MENU_ITEM_EDITION, atoi(getenv("TMNT_MENU_HOVER_ED")), &hover.mouse_x, &hover.mouse_y)) {
                menu_update(&hover);
            }
        }
        menu_draw(&ui, p == 0 ? NULL : picture);
        char name[600];
        snprintf(name, sizeof name, "%s/menu_%s.bmp", dir, names[p]);
        write_bmp24(name, &ui);
    }
    menu_draw_rom_missing(&ui, "C:\\Games\\TMNT\\rom");
    {
        char name[600];
        snprintf(name, sizeof name, "%s/menu_rom_missing.bmp", dir);
        write_bmp24(name, &ui);
    }
    return getenv("TMNT_MENU_EDITION") ? 0 : menu_logic_tests(dir, &ui);
}

int main(int argc, char **argv) {
    if (getenv("TMNT_MENU_SHOT")) {
        return menu_shots(getenv("TMNT_MENU_SHOT"));
    }
    if (getenv("WATCHDOG")) {
        diag_start_watchdog((int)parse_number(getenv("WATCHDOG"), "WATCHDOG"));
    }
    if (argc > 1 && !strcmp(argv[argc - 1], "--allow-unknown-rom")) {
        rom_allow_unknown(1);
        argc--;
    } /* must be the last argument */
    if (argc == 3 && !strcmp(argv[2], "--routes")) { /* lists the routines of the ROM dispatch tables that the port does not know */
        Game *g = calloc(1, sizeof *g);
        if (!g) {
            die("out of memory");
        }
        g->rom = rom_load(argv[1]);
        if (!g->rom) {
            fprintf(stderr, "ROM error: %s\n", rom_error());
            return 1;
        }
        enemy_routes_report(g, stdout);
        object_routes_report(g, stdout);
        printf("(nothing listed above = every routine of the ROM dispatch tables has a C function)\n");
        return 0;
    }
    if (argc < 3) {
        fprintf(stderr,
                "usage: %s rom.nes trace.txt [frames] [dir] [step] [start_at] [ram_frames] [seed.txt] [script.txt] [pokes.txt] [upd.txt] [pad.txt] "
                "[seedrg.txt] [rewind.txt] [--allow-unknown-rom]\n",
                argv[0]);
        return 2;
    }
    Game *g = calloc(1, sizeof *g);
    Replay *r = calloc(1, sizeof *r);
    if (!g || !r) {
        die("out of memory");
    }
    r->g = g;
    g->rom = rom_load(argv[1]);
    if (!g->rom) {
        fprintf(stderr, "ROM error: %s\n", rom_error());
        return 1;
    }
    g->trace = fopen(argv[2], "w");
    if (!g->trace) {
        fprintf(stderr, "tmnt_replay: cannot create trace file %s (%s)\n", argv[2], strerror(errno));
        return 1;
    }
    if (getenv("TRACE_UNBUF")) {
        setvbuf(g->trace, NULL, _IONBF, 0); /* to see where the port hangs */
    }

    r->frames = argc > 3 ? parse_number(argv[3], "frame count") : 2800;
    r->dir = argc > 4 && argv[4][0] ? argv[4] : NULL;
    r->step = argc > 5 ? parse_number(argv[5], "picture step") : 1;
    r->start_at = argc > 6 ? parse_number(argv[6], "Start frame") : 0;
    r->ram_frames = argc > 7 && argv[7][0] ? argv[7] : NULL;
    indexed_init(&r->seeds, -1);
    indexed_init(&r->seedrg, -1);
    indexed_init(&r->lag_extra, 0);
    indexed_init(&r->padlog, 0);
    if (argc > 8) {
        load_indexed(argv[8], "seed", &r->seeds, 0);
    }
    if (argc > 9) {
        load_triples(argv[9], "script", &r->script);
    }
    if (argc > 10) {
        load_pokes(r, argv[10]);
    }
    if (argc > 11) {
        load_indexed(argv[11], "update", &r->lag_extra, 1); /* count 2 -> one extra sound update */
    }
    if (argc > 12) {
        load_indexed(argv[12], "pad", &r->padlog, 0);
    }
    if (argc > 13) {
        load_indexed(argv[13], "seedrg", &r->seedrg, 0);
    }
    if (argc > 14) {
        load_rewinds(r, argv[14]);
    }
    r->snap = calloc(NSNAP, sizeof *r->snap);
    if (!r->snap) {
        die("out of memory");
    }
    r->rewind_map = getenv("REWINDMAP") ? fopen(getenv("REWINDMAP"), "w")
                                        : NULL; /* "S frame" at each snapshot, "R frame snapshot-frame" at each rewind : for tools/linearise_partie.py */
    r->seed_out = getenv("SEEDOUT") ? fopen(getenv("SEEDOUT"), "w") : NULL;
    r->last_mode = r->last_scene = -1;

    if (getenv("PIXPIPE")) {
        const char *from = getenv("PIXFROM"), *to = getenv("PIXTO");
        r->pixpipe = 1;
        r->pix_first = from ? (unsigned)strtoul(from, NULL, 10) : 1;
        r->pix_last = to ? (unsigned)strtoul(to, NULL, 10) : 0xFFFFFFFFu;
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY); /* the pictures are binary */
#endif
    }
    if (getenv("WAVOUT") || getenv("SNDCOUNT")) { /* audio of the replay : one frame of sound per NMI */
        if (getenv("WAVOUT")) {
            wav_file = fopen(getenv("WAVOUT"), "wb");
            if (!wav_file) {
                fprintf(stderr, "tmnt_replay: cannot create %s (%s)\n", getenv("WAVOUT"), strerror(errno));
                return 1;
            }
            wav_header(wav_file, 0); /* sizes patched at the end */
        }
        if (getenv("SNDCOUNT")) {
            snd_count_file = fopen(getenv("SNDCOUNT"), "w");
        }
        g->sound_tap = sound_tap;
    }
    game_init(g);
    if (getenv("TMNT_RENDER_STATE")) { /* tests only: draws the picture of a saved state (F10 of the game), with the large view if TMNT_LARGE_PIX is set, into
                                        * <dir>/state.pix, and leaves */
        FILE *sf = fopen(getenv("TMNT_RENDER_STATE"), "rb");
        if (!sf) {
            fprintf(stderr, "tmnt_replay: cannot read the state %s\n", getenv("TMNT_RENDER_STATE"));
            return 1;
        }
        Rom *rom = g->rom;
        FILE *trace = g->trace;
        void (*tap)(struct Game *) = g->sound_tap;
        size_t n = fread(g, sizeof *g, 1, sf);
        fclose(sf);
        g->rom = rom;
        g->trace = trace;
        g->sound_tap = tap;
        if (n != 1) {
            fprintf(stderr, "tmnt_replay: the state is too short\n");
            return 1;
        }
        if (getenv("TMNT_NO_FLICKER")) {
            ppu_set_sprite_limit(64);
        }
        if (getenv(
                "TMNT_STATE_FRAMES")) { /* tests only: goes on from the state with the buttons TMNT_STATE_PAD held, and draws every picture, with and without the large
                                            * view, into <dir>/p<frame>.pix and <dir>/l<frame>.pix, and the scroll of each one into <dir>/scroll.txt */
            int frames = atoi(getenv("TMNT_STATE_FRAMES")), pad = getenv("TMNT_STATE_PAD") ? atoi(getenv("TMNT_STATE_PAD")) : 0;
            static uint8_t plain[256 * 240], large[256 * 240];
            char name[512];
            snprintf(name, sizeof name, "%s/scroll.txt", r->dir ? r->dir : ".");
            FILE *sc = fopen(name, "w");
            for (int i = 0; i < frames; i++) {
                g->pad = (uint8_t)pad;
                g->frame++;
                rng_idle(g);
                nmi_frame(g);
                large_view_set_enabled(0);
                large_view_prepare(g);
                ppu_render(g, plain);
                large_view_set_enabled(1);
                large_view_prepare(g);
                ppu_render(g, large);
                large_view_set_enabled(0);
                large_view_prepare(g);
                if (getenv("TMNT_VIEW3D")) {
                    write_view3d(g, r->dir ? r->dir : ".", plain);
                }
                if (sc) {
                    fprintf(sc, "%u %d %d %d %d %d\n", g->frame, g->ram[CameraXHi] << 8 | g->ram[CameraXLo], g->ram[CameraYHi] << 8 | g->ram[CameraYLo],
                            g->ppu.t, g->ppu.x, g->ppu.mirror_v);
                }
                for (int k = 0; k < 2; k++) {
                    snprintf(name, sizeof name, "%s/%c%05u.pix", r->dir ? r->dir : ".", k ? 'l' : 'p', g->frame);
                    FILE *out = fopen(name, "wb");
                    if (out) {
                        fwrite(k ? large : plain, 1, sizeof plain, out);
                        fclose(out);
                    }
                }
            }
            if (sc) {
                fclose(sc);
            }
            return 0;
        }
        static uint8_t picture[256 * 240];
        if (getenv("TMNT_LARGE_PIX")) {
            large_view_set_enabled(1);
            large_view_prepare(g);
        }
        ppu_render(g, picture);
        char name[512];
        snprintf(name, sizeof name, "%s/state.pix", r->dir ? r->dir : ".");
        FILE *out = fopen(name, "wb");
        if (out) {
            fwrite(picture, 1, sizeof picture, out);
            fclose(out);
        }
        return 0;
    }
#ifdef SNDDIFF
    if (getenv("SNDALL")) {
        play_every_sound(g);
        fclose(g->trace);
        return 0;
    }
#endif
    if (getenv("TMNT_LARGE_HUD")) {
        atexit(large_hud_report);
    }
    if (getenv("TMNT_LARGE_EDGES")) {
        atexit(large_edges_report);
    }
    if (getenv("TMNT_CAMERA")) {
        check_camera = 1;
        atexit(camera_report);
    }
    if (getenv("TMNT_LARGE")) {
        check_large = 1;
        atexit(large_view_report);
    }
    if (getenv("TMNT_NO_FLICKER")) { /* tests only: all the sprites of a line, as the F key */
        ppu_set_sprite_limit(64);
    }
    if (getenv("TMNT_CAMERA_FIX")) { /* tests only: the camera fix on (tools/camera_check.sh) */
        fix_set_camera(1);
    }
    if (getenv("TMNT_BALANCE")) { /* tests only: the balance options on (tools/balance_check.sh) */
        fix_set_balance(1);
    }
    unsigned late_from =
        getenv("TMNT_FIX_FROM") ? (unsigned)atoi(getenv("TMNT_FIX_FROM")) : 0; /* videos only: the two flags below are switched on at this frame */
    if (getenv("TMNT_WATER_FIXES") && !late_from) {                            /* tests only: the fixes of the water level on */
        fix_set_water(1);
    }
    if (getenv("TMNT_CEILING_FIX") && !late_from) { /* tests and videos only: PIZZA-001 alone */
        fix_set(FIX_CEILING_SLIDE, 1);
    }
    if (getenv("TMNT_FIXES")) { /* tests only: the fixes of FIXES.md on (they are off otherwise, and then the replays are the original's) */
        fix_set_all(1);
    }
    if (getenv("TMNT_SPAWN_MASK")) { /* tests only: the spawn mask file (tools/spawn_mask_check.sh) */
        spawn_mask_load(getenv("TMNT_SPAWN_MASK"), g->rom, 0);
        spawn_mask_set_enabled(1);
    }
    if (getenv("TMNT_STAY_DEAD")) { /* tests only: the enemies stay dead (tools/stay_dead_check.sh) */
        persist_set_enabled(1);
        atexit(persist_report);
    }
    if (getenv("TMNT_HITBOX")) { /* fills the hit box journal (tests: the game must not change, and the formula must match the game's boxes) */
        hitbox_set_enabled(1);
    }
    unsigned start_frame = 1;
    if (getenv(
            "TMNT_LOAD_STATE")) { /* videos only: starts from a state saved by F10 (tmnt_capture_N.state) ; the pad and the pokes go on from the next frame */
        FILE *sf = fopen(getenv("TMNT_LOAD_STATE"), "rb");
        Game *saved = calloc(1, sizeof *saved);
        if (sf && saved && fread(saved, sizeof *saved, 1, sf) == 1) {
            Rom *rom = g->rom;
            FILE *tr = g->trace;
            void (*tap)(struct Game *) = g->sound_tap;
            *g = *saved;
            g->rom = rom;
            g->trace = tr;
            g->sound_tap = tap;
            start_frame = g->frame + 1;
            while (r->next_poke < r->npokes && r->pokes[r->next_poke].frame < start_frame) {
                r->next_poke++;
            }
        } else {
            fprintf(stderr, "tmnt_replay: cannot read the state %s\n", getenv("TMNT_LOAD_STATE"));
            return 1;
        }
        if (sf) {
            fclose(sf);
        }
        free(saved);
    }
    for (g->frame = start_frame; g->frame <= r->frames && !g->left_attract; g->frame++) {
        if (late_from && g->frame == late_from) {
            if (getenv("TMNT_WATER_FIXES")) {
                fix_set_water(1);
            }
            if (getenv("TMNT_CEILING_FIX")) {
                fix_set(FIX_CEILING_SLIDE, 1);
            }
        }
        run_frame(r);
    }
    if (hitbox_enabled()) {
        fprintf(stderr, "hitbox: %u boxes read from the game, %u differ from the formula\n", hitbox_checked(), hitbox_mismatches());
    }
    audio_finish();
    fclose(g->trace);
    return 0;
}
