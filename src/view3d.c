/* 3D view, see view3d.h. A small software rasterizer: textured quads with a depth buffer. World coordinates are those of the picture: x to the right, y down the
 * screen (towards the camera), z up, in NES pixels. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game.h"
#include "large_view.h"
#include "player/tiles.h"
#include "rom.h"
#include "view3d.h"
#include "view3d_table.h"

const uint32_t NES_PALETTE[64] = {
    0x666666, 0x002A88, 0x1412A7, 0x3B00A4, 0x5C007E, 0x6E0040, 0x6C0600, 0x561D00, 0x333500, 0x0B4800, 0x005200, 0x004F08, 0x00404D,
    0x000000, 0x000000, 0x000000, 0xADADAD, 0x155FD9, 0x4240FF, 0x7527FE, 0xA01ACC, 0xB71E7B, 0xB53120, 0x994E00, 0x6B6D00, 0x388700,
    0x0D9300, 0x008F32, 0x007C8D, 0x000000, 0x000000, 0x000000, 0xFFFEFF, 0x64B0FF, 0x9290FF, 0xC676FF, 0xF36AFF, 0xFE6ECC, 0xFE8170,
    0xEA9E22, 0xBCBE00, 0x88D800, 0x5CE430, 0x45E082, 0x48CDDE, 0x4F4F4F, 0x000000, 0x000000, 0xFFFEFF, 0xC0DFFF, 0xD3D2FF, 0xE8C8FF,
    0xFBC2FF, 0xFEC4EA, 0xFECCC5, 0xF7D8A5, 0xE4E594, 0xCFEF96, 0xBDF4AB, 0xB3F3CC, 0xB5EBF2, 0xB8B8B8, 0x000000, 0x000000,
};

#define DISTANCE 460.0f
/* the camera: angle to the side and angle below the horizontal, in radians. The mouse changes them (view3d_drag). */
#define STREET_YAW 0.0f
#define STREET_PITCH 0.90f
#define ROOM_YAW (-0.32f) /* from the left: the near end is where the player comes from, the far end where they go (the right) */
#define ROOM_PITCH 0.20f
#define ROOM_FOLLOW 0.0011f /* indoors the camera swings with the player: radians per pixel from the middle of the screen */
#define ROOM_DEPTH 28.0f    /* indoors: from the back wall to the front of the platforms; the entities are half way */
#define WALL_HEIGHT 14.0f
#define WATER_DEPTH (-5.0f)
#define CELL 8
#define BLOCK_BASE 4096 /* R.block holds the north edge of what is raised, plus this: it can be above the picture */
#define CLEAR_LAYER 0xFF
#define CROP 8              /* the 8 pixels at each side are hidden by the game, but not in the large view */
#define NOTHING 0xFFFFFFFFu /* a texel that is not drawn */
#define SCROLL_DOWN 4       /* in a level the picture is scrolled 4 lines down: the row r of the picture shows what the collision map has at r - 4 */

typedef struct {
    float x, y, z, u, v;
} Vertex;

typedef struct {
    float sx, sy, iz, uz, vz;
} Projected;

enum {
    MODE_OPAQUE,
    MODE_SPRITE,
    MODE_SHADOW,
    MODE_TOP,  /* a sprite over everything: no test of the depth */
    MODE_FRONT /* the effects in front of the characters (F below) */
};

/* The effects that stand in front of the characters (waterfalls, vines) only change the colours of a picture. What they do to a black one, a grey one and a
 * ramp gives at each pixel the colour they add, how much of what is behind still shows, and from which line it is read (the falling water shakes). */
#define GREY 0x808080u
static struct {
    uint32_t black[256 * 240], grey[256 * 240], ramp[256 * 240];
    int8_t shift[256 * 240];
} F;

/* the owners of the sprites: of the buffer being built, and of the picture (after the OAM DMA) */
static struct Owners {
    uint8_t group[64];
    uint8_t x[16], y[16];
} building, on_screen;
static int owners_ready;

static void owners_init(void) {
    if (!owners_ready) {
        owners_ready = 1;
        memset(building.group, VIEW3D_HUD, sizeof building.group); /* unknown: flat */
        on_screen = building;
    }
}

void view3d_sprite_owner(int slot, int owner) {
    owners_init();
    building.group[slot & 63] = (uint8_t)owner;
}

void view3d_entity_at(int entity, uint8_t x, uint8_t y) {
    building.x[entity & 15] = x;
    building.y[entity & 15] = y;
}

void view3d_oam_dma(void) {
    owners_init();
    on_screen = building;
}

static struct {
    int16_t *block; /* north edge + 1 of the raised block seen at each pixel, 0 for the ground */
    uint32_t *copy; /* the picture behind the front effects */
    int block_north, hidden_from;
    uint32_t *out;
    float *depth;
    int w, h, depth_size;
    const uint32_t *palette;
    float eye[3], right[3], up[3], ahead[3]; /* the camera */
    float focal, centre_x, centre_y;
    int room; /* the last picture was seen from the side */
} R;

static int crop = CROP; /* 0 with the large view */

static float street_yaw = STREET_YAW, street_pitch = STREET_PITCH, room_yaw = ROOM_YAW, room_pitch = ROOM_PITCH;

static float clamped(float v, float low, float high) {
    return v < low ? low : v > high ? high : v;
}

void view3d_drag(int dx, int dy) {
    if (R.room) {
        room_yaw = clamped(room_yaw - (float)dx * 0.005f, -0.8f, 0.8f);
        room_pitch = clamped(room_pitch + (float)dy * 0.005f, 0.0f, 0.7f);
    } else {
        street_yaw = clamped(street_yaw - (float)dx * 0.005f, -0.8f, 0.8f);
        street_pitch = clamped(street_pitch + (float)dy * 0.005f, 0.55f, 1.4f);
    }
}

/* A camera at DISTANCE from the point (x, y, z), turned by `yaw` to the right and looking down by `pitch`. */
static void aim(float x, float y, float z, float yaw, float pitch) {
    float sy = sinf(yaw), cy = cosf(yaw), sp = sinf(pitch), cp = cosf(pitch);
    R.ahead[0] = -sy * cp;
    R.ahead[1] = -cy * cp;
    R.ahead[2] = -sp;
    R.right[0] = cy;
    R.right[1] = -sy;
    R.right[2] = 0.0f;
    R.up[0] = -sy * sp;
    R.up[1] = -cy * sp;
    R.up[2] = cp;
    R.eye[0] = x - R.ahead[0] * DISTANCE;
    R.eye[1] = y - R.ahead[1] * DISTANCE;
    R.eye[2] = z - R.ahead[2] * DISTANCE;
}

static float along(const float axis[3], float x, float y, float z) {
    return axis[0] * (x - R.eye[0]) + axis[1] * (y - R.eye[1]) + axis[2] * (z - R.eye[2]);
}

static Projected project(const Vertex *p) {
    Projected q;
    q.iz = 1.0f / along(R.ahead, p->x, p->y, p->z);
    q.sx = R.centre_x + R.focal * along(R.right, p->x, p->y, p->z) * q.iz;
    q.sy = R.centre_y - R.focal * along(R.up, p->x, p->y, p->z) * q.iz;
    q.uz = p->u * q.iz;
    q.vz = p->v * q.iz;
    return q;
}

/* Sets the zoom so that the box (from low to high) is whole in the view for every angle between yaw - swing and yaw + swing: it does not change with the
 * game. Leaves the camera at (yaw + turn). */
static void frame_box(const float low[3], const float high[3], float yaw, float swing, float turn, float pitch) {
    float mid[3] = {(low[0] + high[0]) * 0.5f, (low[1] + high[1]) * 0.5f, (low[2] + high[2]) * 0.5f};
    float min_a = 1e9f, max_a = -1e9f, min_b = 1e9f, max_b = -1e9f;
    for (int side = -1; side <= 1; side += 2) {
        aim(mid[0], mid[1], mid[2], yaw + (float)side * swing, pitch);
        for (int k = 0; k < 8; k++) {
            float x = k & 1 ? high[0] : low[0], y = k & 2 ? high[1] : low[1], z = k & 4 ? high[2] : low[2];
            float depth = along(R.ahead, x, y, z), a = along(R.right, x, y, z) / depth, b = along(R.up, x, y, z) / depth;
            min_a = fminf(min_a, a);
            max_a = fmaxf(max_a, a);
            min_b = fminf(min_b, b);
            max_b = fmaxf(max_b, b);
        }
    }
    R.focal = fminf((float)R.w / (max_a - min_a), (float)R.h / (max_b - min_b));
    R.centre_x = (float)R.w * 0.5f - R.focal * (min_a + max_a) * 0.5f;
    R.centre_y = (float)R.h * 0.5f + R.focal * (min_b + max_b) * 0.5f;
    aim(mid[0], mid[1], mid[2], yaw + turn, pitch);
}

static uint32_t shaded(uint32_t c, int shade) { /* shade: 256 = unchanged */
    uint32_t rb = (((c & 0xFF00FF) * (uint32_t)shade) >> 8) & 0xFF00FF;
    uint32_t g = (((c & 0x00FF00) * (uint32_t)shade) >> 8) & 0x00FF00;
    return rb | g;
}

static void front_texel(size_t at, int x, int y, int t) {
    uint32_t add = F.black[t], grey = F.grey[t];
    if (add == 0 && grey == GREY) {
        return;
    }
    int from = y + F.shift[t] * R.w / 256;
    from = from < 0 ? 0 : from >= R.h ? R.h - 1 : from;
    uint32_t behind = R.copy[(size_t)from * (size_t)R.w + (size_t)x], c = 0;
    for (int bit = 0; bit < 24; bit += 8) {
        int a = (int)((add >> bit) & 255), v = a + (int)((behind >> bit) & 255) * ((int)((grey >> bit) & 255) - a) / 128;
        c |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << bit;
    }
    R.out[at] = c;
}

/* tex: a picture 256 wide of colours; the texel stays within the rectangle of the quad */
static void triangle(const Projected *a, const Projected *b, const Projected *c, const uint32_t *tex, const int rect[4], int shade, int mode) {
    float area = (b->sx - a->sx) * (c->sy - a->sy) - (b->sy - a->sy) * (c->sx - a->sx);
    if (fabsf(area) < 0.001f) {
        return;
    }
    float inv = 1.0f / area;
    int x0 = (int)floorf(fminf(a->sx, fminf(b->sx, c->sx))), x1 = (int)ceilf(fmaxf(a->sx, fmaxf(b->sx, c->sx)));
    int y0 = (int)floorf(fminf(a->sy, fminf(b->sy, c->sy))), y1 = (int)ceilf(fmaxf(a->sy, fmaxf(b->sy, c->sy)));
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= R.w ? R.w - 1 : x1;
    y1 = y1 >= R.h ? R.h - 1 : y1;
    for (int y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f;
        for (int x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f;
            float wa = ((b->sx - px) * (c->sy - py) - (b->sy - py) * (c->sx - px)) * inv;
            float wb = ((c->sx - px) * (a->sy - py) - (c->sy - py) * (a->sx - px)) * inv;
            float wc = 1.0f - wa - wb;
            if (wa < -0.0001f || wb < -0.0001f || wc < -0.0001f) {
                continue;
            }
            float iz = wa * a->iz + wb * b->iz + wc * c->iz;
            size_t at = (size_t)y * (size_t)R.w + (size_t)x;
            if (mode < MODE_TOP && iz <= R.depth[at]) {
                continue;
            }
            float u = (wa * a->uz + wb * b->uz + wc * c->uz) / iz, v = (wa * a->vz + wb * b->vz + wc * c->vz) / iz;
            if (mode == MODE_SHADOW) { /* a dark ellipse, u and v from -1 to 1 */
                if (u * u + v * v <= 1.0f) {
                    R.out[at] = shaded(R.out[at], shade);
                }
                continue;
            }
            int tu = (int)u, tv = (int)v;
            tu = tu < rect[0] ? rect[0] : tu >= rect[2] ? rect[2] - 1 : tu;
            tv = tv < rect[1] ? rect[1] : tv >= rect[3] ? rect[3] - 1 : tv;
            if (mode == MODE_FRONT) {
                front_texel(at, x, y, tv * 256 + tu);
                continue;
            }
            uint32_t texel = tex[tv * 256 + tu];
            if (mode != MODE_OPAQUE && texel == NOTHING) {
                continue;
            }
            if (mode == MODE_OPAQUE) {
                R.block[at] = (int16_t)R.block_north;
            } else if (mode == MODE_SPRITE && R.block[at] > R.hidden_from) {
                continue; /* behind a building that stands south of its feet */
            }
            R.depth[at] = iz;
            R.out[at] = shaded(texel, shade);
        }
    }
}

static void quad(const Vertex v[4], const uint32_t *tex, const int rect[4], int shade, int mode) {
    Projected p[4];
    for (int i = 0; i < 4; i++) {
        p[i] = project(&v[i]);
    }
    triangle(&p[0], &p[1], &p[2], tex, rect, shade, mode);
    triangle(&p[0], &p[2], &p[3], tex, rect, shade, mode);
}

/* The blocks of the relief: 8x8 pixels of the picture, aligned on the tiles of the map (they move with the scroll, not with the screen). */
typedef struct {
    int cols, rows;        /* blocks across and down */
    int left[34], top[32]; /* the edges of the blocks, in pixels of the picture */
    float h[31][33];
} Relief;

static int edges(int *edge, int first, int from, int to) { /* from, the multiples of CELL shifted by `first`, to */
    int n = 0;
    edge[n++] = from;
    for (int at = first; at < to; at += CELL) {
        if (at > from) {
            edge[n++] = at;
        }
    }
    edge[n] = to;
    return n;
}

/* Height of the block of the picture from (x0, y0) to (x1, y1), from the collision map at its centre. Seen from the side, the class 4 is solid. From above,
 * $0C is water and 4 blocks the walk: walls, but also the water of some streets (a block of nothing but blues) and black shadows. */
static float block_height(Game *g, const uint8_t *bg, const int cam[2], int x0, int y0, int x1, int y1) {
    int py = (y0 + y1) / 2 - SCROLL_DOWN;
    uint8_t c = terrain_class_at(&M(TerrainMap), (uint8_t)cam[0], (uint8_t)(cam[0] >> 8), (uint8_t)cam[1], (uint8_t)(cam[1] >> 8),
                                 (M(VerticalLevelFlag) & 0x80) != 0, (uint8_t)((x0 + x1) / 2), (uint8_t)(py < 0 ? 0 : py));
    if (M(SideViewFlag)) {
        return c == 4 ? WALL_HEIGHT : 0.0f;
    }
    if (c == 0x0C) {
        return WATER_DEPTH;
    }
    if (c != 4) {
        return 0.0f;
    }
    int blue = 0, black = 0;
    for (int j = y0; j < y1; j++) {
        for (int i = x0; i < x1; i++) {
            int colour = bg[j * 256 + i];
            blue += colour == 0x01 || colour == 0x11 || colour == 0x12 || colour == 0x21;
            black += colour == 0x0F;
        }
    }
    int area = (x1 - x0) * (y1 - y0);
    return blue == area ? WATER_DEPTH : black == area ? 0.0f : WALL_HEIGHT;
}

/* The camera of the picture: the game's camera is ahead of what is on the screen (by up to two frames), the scroll registers of the PPU are not. */
static void picture_camera(Game *g, int cam[2]) {
    int scroll_x = (g->ppu.t & 31) * 8 + g->ppu.x;
    int x = M(CameraXHi) << 8 | M(CameraXLo);
    cam[0] = (x - (int8_t)(uint8_t)(M(CameraXLo) - scroll_x)) & 0xFFFF;
    /* down the screen the rows of the map come in pages of 240 lines, and the scroll register is an 8-bit value SCROLL_DOWN lines behind the camera */
    int y = M(CameraYHi) << 8 | M(CameraYLo);
    int scroll_y = (((g->ppu.t >> 5) & 31) * 8 + ((g->ppu.t >> 12) & 7) + SCROLL_DOWN) & 255;
    int ahead = ((y % 240 - scroll_y) % 240 + 360) % 240 - 120;
    cam[1] = (y - ahead) & 0xFFFF;
}

static void build_relief(Game *g, const uint8_t *bg, int rows, Relief *r) {
    int cam[2];
    picture_camera(g, cam);
    r->cols = edges(r->left, (CELL - g->ppu.x) & (CELL - 1), crop, 256 - crop);
    r->rows = edges(r->top, (CELL - ((g->ppu.t >> 12) & 7)) & (CELL - 1), 0, rows);
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            r->h[j][i] = block_height(g, bg, cam, r->left[i], r->top[j], r->left[i + 1], r->top[j + 1]);
        }
    }
}

static float ground_at(const Relief *r, int x, int y) {
    int i = 0, j = 0;
    while (i + 1 < r->cols && r->left[i + 1] <= x) {
        i++;
    }
    while (j + 1 < r->rows && r->top[j + 1] <= y) {
        j++;
    }
    return r->h[j][i];
}

static void draw_scene(const Relief *r, const uint32_t *bg) {
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            float x0 = (float)r->left[i], x1 = (float)r->left[i + 1], y0 = (float)r->top[j], y1 = (float)r->top[j + 1];
            float z = r->h[j][i];
            R.block_north = z > 0.0f ? r->top[j] + BLOCK_BASE + 1 : 0;
            int rect[4] = {r->left[i], r->top[j], r->left[i + 1], r->top[j + 1]};
            Vertex top[4] = {{x0, y0, z, x0, y0}, {x1, y0, z, x1, y0}, {x1, y1, z, x1, y1}, {x0, y1, z, x0, y1}};
            quad(top, bg, rect, 256, MODE_OPAQUE);
            float south = j + 1 < r->rows ? r->h[j + 1][i] : z;
            if (z > south) {
                Vertex f[4] = {{x0, y1, z, x0, y0}, {x1, y1, z, x1, y0}, {x1, y1, south, x1, y1}, {x0, y1, south, x0, y1}};
                quad(f, bg, rect, 160, MODE_OPAQUE);
            }
            for (int side = -1; side <= 1; side += 2) {
                float other = i + side >= 0 && i + side < r->cols ? r->h[j][i + side] : z;
                if (z > other) {
                    float x = side < 0 ? x0 : x1;
                    Vertex f[4] = {{x, y0, z, x0, y0}, {x, y1, z, x1, y0}, {x, y1, other, x1, y1}, {x, y0, other, x0, y1}};
                    quad(f, bg, rect, 120, MODE_OPAQUE);
                }
            }
        }
    }
}

/* A room seen from the side: the picture is the back wall, the solid blocks come out of it towards the camera. Heights of the picture: z = rows - y. */
static void draw_room(const Relief *r, const uint32_t *bg, int rows) {
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            float x0 = (float)r->left[i], x1 = (float)r->left[i + 1], y0 = (float)r->top[j], y1 = (float)r->top[j + 1];
            float high = (float)rows - y0, low = (float)rows - y1, back = -ROOM_DEPTH;
            int solid = r->h[j][i] > 0.0f;
            int rect[4] = {r->left[i], r->top[j], r->left[i + 1], r->top[j + 1]};
            Vertex wall[4] = {{x0, back, high, x0, y0}, {x1, back, high, x1, y0}, {x1, back, low, x1, y1}, {x0, back, low, x0, y1}};
            quad(wall, bg, rect, solid ? 90 : 190, MODE_OPAQUE); /* behind a block: its shadow */
            if (!solid) {
                continue;
            }
            Vertex front[4] = {{x0, 0, high, x0, y0}, {x1, 0, high, x1, y0}, {x1, 0, low, x1, y1}, {x0, 0, low, x0, y1}};
            quad(front, bg, rect, 256, MODE_OPAQUE);
            if (j == 0 || r->h[j - 1][i] <= 0.0f) {
                Vertex f[4] = {{x0, back, high, x0, y0}, {x1, back, high, x1, y0}, {x1, 0, high, x1, y1}, {x0, 0, high, x0, y1}};
                quad(f, bg, rect, 215, MODE_OPAQUE);
            }
            if (j + 1 == r->rows || r->h[j + 1][i] <= 0.0f) {
                Vertex f[4] = {{x0, back, low, x0, y0}, {x1, back, low, x1, y0}, {x1, 0, low, x1, y1}, {x0, 0, low, x0, y1}};
                quad(f, bg, rect, 100, MODE_OPAQUE);
            }
            for (int side = -1; side <= 1; side += 2) {
                if (i + side < 0 || i + side >= r->cols || r->h[j][i + side] <= 0.0f) {
                    float x = side < 0 ? x0 : x1;
                    Vertex f[4] = {{x, back, high, x0, y0}, {x, 0, high, x1, y0}, {x, 0, low, x1, y1}, {x, back, low, x0, y1}};
                    quad(f, bg, rect, 140, MODE_OPAQUE);
                }
            }
        }
    }
}

/* The streets with a table of shapes (view3d_table.c). The relief is built from the map, column by column of 8 pixels, further up and down than the picture,
 * so that the height of a building (from its facade) does not change when it enters or leaves the screen. */
#define STREET_COLS 36
#define STREET_ROWS 96 /* 8 pixel rows: the picture and 32 more above and below */

typedef struct {
    int first, roof_end, end; /* rows: the roof from `first`, the facade from `roof_end` to `end` (any other shape: roof_end = end) */
    char shape;
    float h;
} Segment;

static struct {
    int cols, rows; /* columns (one more on each side than the picture) and rows */
    int left, top;  /* the place of the column 0 and of the row 0 on the picture */
    int shown;      /* lines of the playfield on the picture */
    Segment seg[STREET_COLS][STREET_ROWS];
    int count[STREET_COLS];
    float h[STREET_COLS][STREET_ROWS];
} S;

/* A byte of the map data: the maps are in the fixed bank, the cells of the blocks in the bank 1. Read from the ROM, whatever bank is paged. */
static uint8_t map_byte(Game *g, uint16_t address) {
    return rom_prg(g->rom, address >= 0xC000 ? 7 : B1, address);
}

/* The shape at the pixel (x, y) of the map of the street: from the table when it has the cell, from the collision map otherwise. */
static char shape_at(Game *g, int area, int x, int y) {
    uint16_t map = ptr(g, 0x49), cells = (uint16_t)(M(TileDefPtrLo) | M(TileDefPtrHi) << 8);
    int w = map_byte(g, map), h = map_byte(g, (uint16_t)(map + 1));
    if (x < 0 || y < 0 || x / 256 >= w || y / 256 >= h) {
        return '.';
    }
    int block = map_byte(g, (uint16_t)(map + 2 + (y / 256) * w + x / 256));
    block = block == 0xFF ? 0 : block;
    uint8_t cell = map_byte(g, (uint16_t)(cells + block * 64 + ((y & 255) >> 5) * 8 + ((x & 255) >> 5)));
    const char *shapes = view3d_table_cell(area, cell);
    return shapes ? shapes[((y & 31) >> 3) * 4 + ((x & 31) >> 3)] : '.';
}

static float shape_height(char shape) {
    return shape == 'W' ? WATER_DEPTH : shape == 'H' ? WATER_DEPTH - 3.0f : shape == 'T' ? 10.0f : shape == 'L' ? 6.0f : shape == 'B' ? 16.0f : 0.0f;
}

static void build_street(Game *g, const int cam[2], int rows) {
    int area = M(AreaNumber), scale = view3d_table_scale(area), highest = view3d_table_max(area);
    int first_col = (cam[0] + crop) / CELL - 1, first_row = (cam[1] - SCROLL_DOWN) / CELL - 32;
    S.cols = (cam[0] + 256 - crop + CELL - 1) / CELL + 1 - first_col;
    S.cols = S.cols > STREET_COLS ? STREET_COLS : S.cols;
    S.rows = STREET_ROWS;
    S.left = first_col * CELL - cam[0];
    S.top = first_row * CELL - cam[1] + SCROLL_DOWN;
    S.shown = rows;
    for (int i = 0; i < S.cols; i++) {
        char shape[STREET_ROWS];
        for (int j = 0; j < S.rows; j++) {
            shape[j] = shape_at(g, area, (first_col + i) * CELL, (first_row + j) * CELL);
        }
        int n = 0;
        for (int j = 0; j < S.rows; n++) {
            Segment *s = &S.seg[i][n];
            s->first = j;
            if (shape[j] == 'R' || shape[j] == 'F') { /* a building: its roof, then its facade */
                s->shape = 'R';
                while (j < S.rows && shape[j] == 'R') {
                    j++;
                }
                s->roof_end = j;
                while (j < S.rows && shape[j] == 'F') {
                    j++;
                }
                s->end = j;
                s->h = fminf((float)((j - s->roof_end) * CELL * scale) / 100.0f, (float)highest); /* 0: no facade here */
            } else {
                s->shape = shape[j];
                while (j < S.rows && shape[j] == s->shape) {
                    j++;
                }
                s->roof_end = s->end = j;
                s->h = shape_height(s->shape);
            }
        }
        S.count[i] = n;
    }
    /* a roof without a facade in its column has the height of the building beside it */
    for (int pass = 0; pass < 3; pass++) {
        for (int i = 0; i < S.cols; i++) {
            for (int k = 0; k < S.count[i]; k++) {
                Segment *s = &S.seg[i][k];
                if (s->shape != 'R' || s->h > 0.0f) {
                    continue;
                }
                for (int side = -1; side <= 1; side += 2) {
                    if (i + side < 0 || i + side >= S.cols) {
                        continue;
                    }
                    for (int m = 0; m < S.count[i + side]; m++) {
                        const Segment *o = &S.seg[i + side][m];
                        if (o->shape == 'R' && o->first < s->end && o->end > s->first) {
                            s->h = fmaxf(s->h, o->h);
                        }
                    }
                }
            }
        }
    }
    for (int i = 0; i < S.cols; i++) {
        for (int k = 0; k < S.count[i]; k++) {
            Segment *s = &S.seg[i][k];
            if (s->shape == 'R' && s->h <= 0.0f) {
                s->h = fminf(32.0f * (float)scale / 100.0f, (float)highest);
            }
            for (int j = s->first; j < s->end; j++) {
                S.h[i][j] = s->h;
            }
        }
    }
}

/* The rectangle of the picture that a face may read: the columns x0 to x1, the rows t0 to t1. */
static void texture_rect(int rect[4], float x0, float x1, float t0, float t1) {
    int a = (int)floorf(fminf(t0, t1)), b = (int)ceilf(fmaxf(t0, t1));
    a = a < 0 ? 0 : a > 239 ? 239 : a;
    b = b > 240 ? 240 : b <= a ? a + 1 : b;
    rect[0] = (int)x0;
    rect[1] = a;
    rect[2] = (int)x1;
    rect[3] = b;
}

/* A flat face at the height z over the rows g0 to g1 of the ground, with the rows t0 to t1 of the picture, cut at the edges of the playfield. */
static void flat_face(const uint32_t *bg, float x0, float x1, float g0, float g1, float z, float t0, float t1, int shade) {
    float a = fmaxf(g0, 0.0f), b = fminf(g1, (float)S.shown);
    if (b <= a) {
        return;
    }
    float ta = t0 + (a - g0) / (g1 - g0) * (t1 - t0), tb = t0 + (b - g0) / (g1 - g0) * (t1 - t0);
    int rect[4];
    texture_rect(rect, x0, x1, ta, tb);
    Vertex q[4] = {{x0, a, z, x0, ta}, {x1, a, z, x1, ta}, {x1, b, z, x1, tb}, {x0, b, z, x0, tb}};
    quad(q, bg, rect, shade, MODE_OPAQUE);
}

/* An upright face across, at the row g of the ground, from the height za down to zb. */
static void front_face(const uint32_t *bg, float x0, float x1, float g, float za, float zb, float t0, float t1, int shade) {
    int rect[4];
    texture_rect(rect, x0, x1, t0, t1);
    Vertex q[4] = {{x0, g, za, x0, t0}, {x1, g, za, x1, t0}, {x1, g, zb, x1, t1}, {x0, g, zb, x0, t1}};
    quad(q, bg, rect, shade, MODE_OPAQUE);
}

/* An upright face along the depth, at x, over the rows g0 to g1: the columns u0 to u1 of the picture run along it. */
static void side_face(const uint32_t *bg, float x, float g0, float g1, float za, float zb, float u0, float u1, float t0, float t1) {
    float a = fmaxf(g0, 0.0f), b = fminf(g1, (float)S.shown);
    if (b <= a) {
        return;
    }
    int rect[4];
    texture_rect(rect, u0, u1, t0, t1);
    Vertex q[4] = {{x, a, za, u0, t0}, {x, b, za, u1, t0}, {x, b, zb, u1, t1}, {x, a, zb, u0, t1}};
    quad(q, bg, rect, 125, MODE_OPAQUE);
}

static void draw_street(const uint32_t *bg) {
    float low = (float)crop, high = 256.0f - (float)crop;
    for (int i = 0; i < S.cols; i++) {
        float x0 = fmaxf((float)(S.left + i * CELL), low), x1 = fminf((float)(S.left + (i + 1) * CELL), high);
        if (x1 <= x0) {
            continue;
        }
        for (int k = 0; k < S.count[i]; k++) {
            const Segment *s = &S.seg[i][k];
            float y0 = (float)(S.top + s->first * CELL), y1 = (float)(S.top + s->roof_end * CELL), y2 = (float)(S.top + s->end * CELL);
            float z = s->h, facade = y2 - y1, south = s->end < S.rows ? S.h[i][s->end] : z;
            int building = s->shape == 'R';
            if (y2 <= 0.0f || y0 >= (float)S.shown) {
                continue;
            }
            R.block_north = z > 0.0f ? (int)y0 + BLOCK_BASE + 1 : 0;
            if (!building) {
                flat_face(bg, x0, x1, y0, y2, z, y0, y2, s->shape == 'H' ? 150 : 256);
            } else if (y1 <= y0) { /* a wall without a roof: its top is the first line of the facade */
                flat_face(bg, x0, x1, y0, y2, z, y1, y1 + 1.0f, 256);
            } else { /* the roof covers the facade too: drawn out over the whole footprint */
                flat_face(bg, x0, x1, y0, y2, z, y0, y1, 256);
            }
            /* the facade, upright at the south edge */
            float t0 = building && facade > 0.0f ? y1 : y2 - CELL, t1 = y2;
            if (y2 > (float)S.shown) { /* cut by the bottom of the picture: closed by what shows of its facade, or by a dark face */
                if (z > 0.0f && building && facade > 0.0f && y1 <= (float)S.shown - 4.0f) {
                    front_face(bg, x0, x1, (float)S.shown, z, 0.0f, y1, (float)S.shown, 230);
                } else if (z > 0.0f) {
                    front_face(bg, x0, x1, (float)S.shown, z, 0.0f, (float)S.shown - 2.0f, (float)S.shown - 1.0f, 90);
                }
            } else if (z > south) {
                float part = z > 0.0f && building ? (z - south) / z : 1.0f;
                front_face(bg, x0, x1, y2, z, south, t0, t0 + (t1 - t0) * part, building && facade > 0.0f ? 230 : 165);
            }
            /* the sides, where what stands beside is lower */
            for (int side = -1; side <= 1; side += 2) {
                if (i + side < 0 || i + side >= S.cols) {
                    continue;
                }
                float x = side < 0 ? x0 : x1;
                for (int j = s->first; j < s->end; j++) {
                    float other = S.h[i + side][j], g0 = (float)(S.top + j * CELL), g1 = g0 + CELL;
                    if (z <= other) {
                        continue;
                    }
                    if (building && facade > 0.0f && z > 0.0f) { /* the floors of the facade go on round the corner */
                        side_face(bg, x, g0, g1, z, other, x0, x1, y1, y1 + facade * (z - other) / z);
                    } else {
                        side_face(bg, x, g0, g1, z, other, x0, x1, g0, g1);
                    }
                }
            }
        }
    }
}

/* The height of the ground under a sprite in a street with a table: only the water takes it down. `x` and `y` are on the picture. */
static float street_ground(float x, float y) {
    int i = ((int)x - S.left) / CELL, j = ((int)y - S.top) / CELL;
    return i < 0 || i >= S.cols || j < 0 || j >= S.rows ? 0.0f : fminf(S.h[i][j], 0.0f);
}

static void shadow(float x, float y, float z, float wide, float deep) {
    static const int none[4] = {0, 0, 0, 0};
    Vertex s[4] = {{x - wide, y - deep, z, -1, -1}, {x + wide, y - deep, z, 1, -1}, {x + wide, y + deep, z, 1, 1}, {x - wide, y + deep, z, -1, 1}};
    quad(s, NULL, none, 150, MODE_SHADOW);
}

/* The box of the pixels of a sprite plane; 0 when it is empty. */
static int sprite_box(const uint8_t *plane, int rows, int rect[4]) {
    int b[4] = {256, 240, -1, -1};
    for (int y = 0; y < rows; y++) {
        for (int x = crop; x < 256 - crop; x++) {
            if (plane[y * 256 + x] != CLEAR_LAYER) {
                b[0] = x < b[0] ? x : b[0];
                b[1] = y < b[1] ? y : b[1];
                b[2] = x > b[2] ? x : b[2];
                b[3] = y > b[3] ? y : b[3];
            }
        }
    }
    rect[0] = b[0];
    rect[1] = b[1];
    rect[2] = b[2] + 1;
    rect[3] = b[3] + 1;
    return b[2] >= 0;
}

/* The textures of the frame. Their colours are those of the finished 2D picture (with the atmosphere), so that the relief wears it. Where a sprite covers the
 * background, the background takes the colour of a nearby uncovered pixel of the same NES colour; where a sprite covers another, the hidden one keeps its
 * plain colour. */
static struct {
    uint32_t bg[256 * 240], sprite[16][256 * 240], words[256 * 240];
    uint8_t covered[256 * 240];
} T;

static uint32_t uncovered_like(const uint8_t *bg, const uint32_t *shown, int x, int y) {
    static const int dy[] = {0, -1, 1, -2, 2, -8, 8, -16, 16};
    for (int k = 0; k < (int)(sizeof dy / sizeof *dy); k++) {
        int v = y + dy[k];
        if (v < 0 || v >= 240) {
            continue;
        }
        for (int d = 0; d <= 32; d++) {
            for (int side = -1; side <= 1; side += 2) {
                int u = x + side * d;
                if (u >= 0 && u < 256 && !T.covered[v * 256 + u] && bg[v * 256 + u] == bg[y * 256 + x]) {
                    return shown[v * 256 + u];
                }
            }
        }
    }
    return R.palette[bg[y * 256 + x] & 63];
}

static void build_textures(const uint8_t *picture, const uint8_t *bg, const uint8_t *planes, const uint32_t *shown, int rows) {
    memset(T.covered, 0, sizeof T.covered);
    for (int e = 0; e < VIEW3D_GROUPS; e++) {
        const uint8_t *plane = planes + (size_t)e * 256 * 240;
        for (int p = 0; p < 256 * 240; p++) {
            T.covered[p] |= plane[p] != CLEAR_LAYER;
        }
    }
    for (int y = 0; y < 240; y++) {
        for (int x = 0; x < 256; x++) {
            int p = y * 256 + x;
            T.bg[p] = !T.covered[p] ? shown[p] : uncovered_like(bg, shown, x, y);
        }
    }
    for (int e = 0; e < 16; e++) {
        const uint8_t *plane = planes + (size_t)e * 256 * 240;
        for (int p = 0; p < rows * 256; p++) {
            T.sprite[e][p] = plane[p] == CLEAR_LAYER ? NOTHING : plane[p] == picture[p] ? shown[p] : R.palette[plane[p] & 63];
        }
    }
}

/* The words of the blows (comic.c), alone: half way up in a room, just above the walls in the streets. */
static void draw_words(const uint32_t *shown, const uint32_t *words, int rows, int room) {
    int any = 0;
    for (int p = 0; p < rows * 256; p++) {
        T.words[p] = words[p] != shown[p] ? words[p] : NOTHING;
        any |= words[p] != shown[p];
    }
    if (!any) {
        return;
    }
    int rect[4] = {crop, 0, 256 - crop, rows};
    float x0 = (float)crop, x1 = 256.0f - (float)crop, h = (float)rows, at = -ROOM_DEPTH * 0.5f, z = WALL_HEIGHT;
    Vertex inside[4] = {{x0, at, h, x0, 0}, {x1, at, h, x1, 0}, {x1, at, 0, x1, h}, {x0, at, 0, x0, h}};
    Vertex above[4] = {{x0, 0, z, x0, 0}, {x1, 0, z, x1, 0}, {x1, h, z, x1, h}, {x0, h, z, x0, h}};
    quad(room ? inside : above, T.words, rect, 256, MODE_TOP);
}

/* Sprites: all those of an entity stand on their lowest line. In the streets they face the camera, on the ground where the game has the entity. In a room
 * they are cut-outs half way between the back wall and the front of the platforms. The game never hides a sprite behind the scenery (where it does, the
 * pixels are not in the plane), so the relief does not either: the shadows lie on it, then the depths are cleared and the sprites only hide one another. */
static void draw_entities(const Relief *r, const uint8_t *planes, int rows, int room, int table) {
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            memset(R.depth, 0, (size_t)R.w * (size_t)R.h * sizeof *R.depth);
        }
        for (int e = 0; e < 16; e++) {
            const uint8_t *plane = planes + (size_t)e * 256 * 240;
            int rect[4];
            if (!sprite_box(plane, rows, rect)) {
                continue;
            }
            /* seen from the side the sprites are over everything; from above a building that starts south of the feet hides them */
            R.hidden_from = room ? INT16_MAX : rect[3] - 4 + BLOCK_BASE;
            float x0 = (float)rect[0], x1 = (float)rect[2], foot = (float)rect[3], tall = (float)(rect[3] - rect[1]), mid = (x0 + x1) * 0.5f;
            float wide = fminf((x1 - x0) * 0.5f, 16.0f), half = (x1 - x0) * 0.5f;
            float at = -ROOM_DEPTH * 0.5f, low = (float)rows - foot;
            float ground = room    ? 0.0f
                           : table ? street_ground((float)on_screen.x[e], (float)(on_screen.y[e] + SCROLL_DOWN))
                                   : ground_at(r, on_screen.x[e], on_screen.y[e] + SCROLL_DOWN);
            if (pass == 0 && !room) {
                shadow(mid, foot, ground + 0.3f, wide, wide * 0.4f);
            } else if (pass == 0) {
                for (int j = 0; j < r->rows; j++) { /* its shadow on the first platform under its feet */
                    if (r->top[j + 1] > rect[3] - 6 && r->top[j] < rect[3] + 24 && ground_at(r, (int)mid, r->top[j]) > 0.0f &&
                        (j == 0 || ground_at(r, (int)mid, r->top[j - 1]) <= 0.0f)) {
                        shadow(mid, at, (float)rows - (float)r->top[j] + 0.3f, wide, ROOM_DEPTH * 0.3f);
                        break;
                    }
                }
            } else if (room) {
                Vertex cut[4] = {
                    {x0, at, low + tall, x0, (float)rect[1]}, {x1, at, low + tall, x1, (float)rect[1]}, {x1, at, low, x1, foot}, {x0, at, low, x0, foot}};
                quad(cut, T.sprite[e], rect, 256, MODE_SPRITE);
            } else {
                Vertex q[4]; /* up and across in the plane of the screen: the sprite keeps its proportions */
                for (int i = 0; i < 4; i++) {
                    float across = i == 1 || i == 2 ? half : -half, height = i < 2 ? tall : 0.0f;
                    q[i].x = mid + R.right[0] * across + R.up[0] * height;
                    q[i].y = foot + R.right[1] * across + R.up[1] * height;
                    q[i].z = ground + R.up[2] * height;
                    q[i].u = i == 1 || i == 2 ? x1 : x0;
                    q[i].v = i < 2 ? (float)rect[1] : foot;
                }
                quad(q, T.sprite[e], rect, 256, MODE_SPRITE);
            }
        }
    }
}

static int probe_front(Game *g, ViewFront front, int rows) {
    for (int p = 0; p < 256 * 240; p++) {
        F.black[p] = 0;
        F.grey[p] = GREY;
        F.ramp[p] = (uint32_t)(32 + (p / 256) % 64);
    }
    front(g, F.black);
    front(g, F.grey);
    front(g, F.ramp);
    int any = 0;
    for (int p = 0; p < rows * 256; p++) {
        F.shift[p] = 0;
        if (F.black[p] == 0 && F.grey[p] == GREY) {
            continue;
        }
        any = 1;
        float gain = (float)((int)(F.grey[p] & 255) - (int)(F.black[p] & 255)) / 128.0f;
        if (gain > 0.2f) {
            long d = lroundf((float)((int)(F.ramp[p] & 255) - (int)(F.black[p] & 255)) / gain) - (32 + (p / 256) % 64);
            F.shift[p] = d >= -3 && d <= 3 ? (int8_t)d : 0;
        }
    }
    return any;
}

/* In the plane of the characters, just in front of them: they go behind it as in the 2D picture. */
static void draw_front(int rows) {
    int rect[4] = {crop, 0, 256 - crop, rows};
    float x0 = (float)crop, x1 = 256.0f - (float)crop, h = (float)rows, at = -ROOM_DEPTH * 0.5f + 0.5f;
    Vertex q[4] = {{x0, at, h, x0, 0}, {x1, at, h, x1, 0}, {x1, at, 0, x1, h}, {x0, at, 0, x0, h}};
    memcpy(R.copy, R.out, (size_t)R.w * (size_t)R.h * sizeof *R.copy);
    quad(q, NULL, rect, 256, MODE_FRONT);
}

void view3d_render(Game *g, const uint32_t *palette, const uint32_t *shown, const uint32_t *words, ViewFront front, uint32_t *out, int w, int h) {
    static uint8_t picture[256 * 240], bg[256 * 240], planes[VIEW3D_GROUPS * 256 * 240];
    static Relief relief;
    owners_init();
    memset(planes, CLEAR_LAYER, sizeof planes);
    ppu_set_layers(bg, planes, on_screen.group);
    ppu_render(g, picture);
    ppu_set_layers(NULL, NULL, NULL);
    int split = ppu_split_line();
    static uint32_t plain[256 * 240];
    R.palette = palette;
    crop = large_view_enabled() ? 0 : CROP;
    if (!shown) { /* no atmosphere: the colours of the picture */
        for (int p = 0; p < 256 * 240; p++) {
            plain[p] = palette[picture[p] & 63];
        }
        shown = plain;
    }
    if (M(GameMode) != 4 || M(StageState) != 6 || M(PauseFlag)) { /* not in a level (title, information screen, cut scene): shown flat */
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int p = (y * 240 / h) * 256 + x * 256 / w;
                out[y * w + x] = words ? words[p] : shown[p];
            }
        }
        return;
    }
    /* from above the picture is all playfield; from the side the status bar is below it */
    int rows = M(SideViewFlag) && split < 239 ? split + 1 : 240, bar = (240 - rows) * w / 256, view = h - bar;
    if (R.depth_size < w * h) {
        free(R.depth);
        free(R.block);
        free(R.copy);
        R.depth = malloc((size_t)w * (size_t)h * sizeof *R.depth);
        R.block = malloc((size_t)w * (size_t)h * sizeof *R.block);
        R.copy = malloc((size_t)w * (size_t)h * sizeof *R.copy);
        R.depth_size = R.depth && R.block && R.copy ? w * h : 0;
    }
    if (R.depth_size < w * h || view <= 0) {
        return;
    }
    memset(R.depth, 0, (size_t)w * (size_t)h * sizeof *R.depth);
    memset(out, 0, (size_t)w * (size_t)h * sizeof *out);
    memset(R.block, 0, (size_t)w * (size_t)h * sizeof *R.block);
    R.block_north = 0;
    R.out = out;
    R.w = w;
    R.h = view;
    R.room = M(SideViewFlag) != 0;
    build_textures(picture, bg, planes, shown, rows);
    int table = !R.room && view3d_table_scale(M(AreaNumber)) > 0;
    if (!table) {
        build_relief(g, bg, rows, &relief);
    }
    if (R.room) {
        float low[3] = {(float)crop, -ROOM_DEPTH, 0}, high[3] = {256.0f - (float)crop, 0, (float)rows};
        float swing = 128.0f * ROOM_FOLLOW, turn = clamped(((float)on_screen.x[0] - 128.0f) * ROOM_FOLLOW, -swing, swing);
        frame_box(low, high, room_yaw, swing, turn, room_pitch);
        draw_room(&relief, T.bg, rows);
    } else {
        float top = table ? (float)view3d_table_max(M(AreaNumber)) : WALL_HEIGHT;
        float low[3] = {(float)crop, 0, WATER_DEPTH}, high[3] = {256.0f - (float)crop, (float)rows, top};
        frame_box(low, high, street_yaw, 0.0f, 0.0f, street_pitch);
        if (table) {
            int cam[2];
            picture_camera(g, cam);
            build_street(g, cam, rows);
            draw_street(T.bg);
        } else {
            draw_scene(&relief, T.bg);
        }
    }
    draw_entities(&relief, planes, rows, R.room, table);
    if (R.room && front && probe_front(g, front, rows)) {
        draw_front(rows);
    }
    if (words) {
        draw_words(shown, words, rows, R.room);
    }
    for (int y = view; y < h; y++) { /* the status bar stays flat */
        int sy = rows + (y - view) * 256 / w;
        for (int x = 0; x < w && sy < 240; x++) {
            out[y * w + x] = shown[sy * 256 + x * 256 / w];
        }
    }
    const uint8_t *hud = planes + (size_t)VIEW3D_HUD * 256 * 240; /* the health bar, flat, where the picture has it */
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int p = (y * 240 / h) * 256 + x * 256 / w;
            if (hud[p] != CLEAR_LAYER) {
                out[y * w + x] = shown[p];
            }
        }
    }
}
