/* 3D view, see view3d.h. A small software rasterizer: textured quads with a depth buffer. World coordinates are those of the picture: x to the right, y down the
 * screen (towards the camera), z up, in NES pixels. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game.h"
#include "player/tiles.h"
#include "view3d.h"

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
#define CLEAR_LAYER 0xFF
#define CROP 8        /* the 8 pixels at each side are hidden by the game */
#define SCROLL_DOWN 4 /* in a level the picture is scrolled 4 lines down: the row r of the picture shows what the collision map has at r - 4 */

typedef struct {
    float x, y, z, u, v;
} Vertex;

typedef struct {
    float sx, sy, iz, uz, vz;
} Projected;

enum {
    MODE_OPAQUE,
    MODE_SPRITE,
    MODE_SHADOW
};

/* the owners of the sprites: of the buffer being built, and of the picture (after the OAM DMA) */
static struct Owners {
    uint8_t group[64];
    uint8_t x[16], y[16];
} building, shown;
static int owners_ready;

static void owners_init(void) {
    if (!owners_ready) {
        owners_ready = 1;
        memset(building.group, VIEW3D_HUD, sizeof building.group); /* unknown: flat */
        shown = building;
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
    shown = building;
}

static struct {
    uint32_t *out;
    float *depth;
    int w, h, depth_size;
    const uint32_t *palette;
    float eye[3], right[3], up[3], ahead[3]; /* the camera */
    float focal, centre_x, centre_y;
    int room; /* the last picture was seen from the side */
} R;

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

/* tex: a picture 256 wide of NES colour indices; the texel stays within the rectangle of the quad */
static void triangle(const Projected *a, const Projected *b, const Projected *c, const uint8_t *tex, const int rect[4], int shade, int mode) {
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
            if (iz <= R.depth[at]) {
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
            if (mode == MODE_SPRITE && tex[tv * 256 + tu] == CLEAR_LAYER) {
                continue;
            }
            R.depth[at] = iz;
            R.out[at] = shaded(R.palette[tex[tv * 256 + tu] & 63], shade);
        }
    }
}

static void quad(const Vertex v[4], const uint8_t *tex, const int rect[4], int shade, int mode) {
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
    r->cols = edges(r->left, (CELL - g->ppu.x) & (CELL - 1), CROP, 256 - CROP);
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

static void draw_scene(const Relief *r, const uint8_t *bg) {
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            float x0 = (float)r->left[i], x1 = (float)r->left[i + 1], y0 = (float)r->top[j], y1 = (float)r->top[j + 1];
            float z = r->h[j][i];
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
static void draw_room(const Relief *r, const uint8_t *bg, int rows) {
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

static void shadow(float x, float y, float z, float wide, float deep) {
    static const int none[4] = {0, 0, 0, 0};
    Vertex s[4] = {{x - wide, y - deep, z, -1, -1}, {x + wide, y - deep, z, 1, -1}, {x + wide, y + deep, z, 1, 1}, {x - wide, y + deep, z, -1, 1}};
    quad(s, NULL, none, 150, MODE_SHADOW);
}

/* The box of the pixels of a sprite plane; 0 when it is empty. */
static int sprite_box(const uint8_t *plane, int rows, int rect[4]) {
    int b[4] = {256, 240, -1, -1};
    for (int y = 0; y < rows; y++) {
        for (int x = CROP; x < 256 - CROP; x++) {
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

/* Sprites: all those of an entity stand on their lowest line. In the streets they face the camera, on the ground where the game has the entity. In a room
 * they are cut-outs half way between the back wall and the front of the platforms. The game never hides a sprite behind the scenery (where it does, the
 * pixels are not in the plane), so the relief does not either: the shadows lie on it, then the depths are cleared and the sprites only hide one another. */
static void draw_entities(const Relief *r, const uint8_t *planes, int rows, int room) {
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
            float x0 = (float)rect[0], x1 = (float)rect[2], foot = (float)rect[3], tall = (float)(rect[3] - rect[1]), mid = (x0 + x1) * 0.5f;
            float wide = fminf((x1 - x0) * 0.5f, 16.0f), half = (x1 - x0) * 0.5f;
            float at = -ROOM_DEPTH * 0.5f, low = (float)rows - foot;
            float ground = room ? 0.0f : ground_at(r, shown.x[e], shown.y[e] + SCROLL_DOWN);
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
                quad(cut, plane, rect, 256, MODE_SPRITE);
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
                quad(q, plane, rect, 256, MODE_SPRITE);
            }
        }
    }
}

void view3d_render(Game *g, const uint32_t *palette, uint32_t *out, int w, int h) {
    static uint8_t picture[256 * 240], bg[256 * 240], planes[VIEW3D_GROUPS * 256 * 240];
    static Relief relief;
    owners_init();
    memset(planes, CLEAR_LAYER, sizeof planes);
    ppu_set_layers(bg, planes, shown.group);
    ppu_render(g, picture);
    ppu_set_layers(NULL, NULL, NULL);
    int split = ppu_split_line();
    if (M(GameMode) != 4 || M(StageState) != 6) { /* not in a level (title, information screen, cut scene): shown flat */
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                out[y * w + x] = palette[picture[(y * 240 / h) * 256 + x * 256 / w] & 63];
            }
        }
        return;
    }
    /* from above the picture is all playfield; from the side the status bar is below it */
    int rows = M(SideViewFlag) && split < 239 ? split + 1 : 240, bar = (240 - rows) * w / 256, view = h - bar;
    if (R.depth_size < w * h) {
        free(R.depth);
        R.depth = malloc((size_t)w * (size_t)h * sizeof *R.depth);
        R.depth_size = R.depth ? w * h : 0;
    }
    if (!R.depth || view <= 0) {
        return;
    }
    memset(R.depth, 0, (size_t)w * (size_t)h * sizeof *R.depth);
    memset(out, 0, (size_t)w * (size_t)h * sizeof *out);
    R.out = out;
    R.w = w;
    R.h = view;
    R.palette = palette;
    R.room = M(SideViewFlag) != 0;
    build_relief(g, bg, rows, &relief);
    if (R.room) {
        float low[3] = {CROP, -ROOM_DEPTH, 0}, high[3] = {256 - CROP, 0, (float)rows};
        float swing = 128.0f * ROOM_FOLLOW, turn = clamped(((float)shown.x[0] - 128.0f) * ROOM_FOLLOW, -swing, swing);
        frame_box(low, high, room_yaw, swing, turn, room_pitch);
        draw_room(&relief, bg, rows);
    } else {
        float low[3] = {CROP, 0, WATER_DEPTH}, high[3] = {256 - CROP, (float)rows, WALL_HEIGHT};
        frame_box(low, high, street_yaw, 0.0f, 0.0f, street_pitch);
        draw_scene(&relief, bg);
    }
    draw_entities(&relief, planes, rows, R.room);
    for (int y = view; y < h; y++) { /* the status bar stays flat */
        int sy = rows + (y - view) * 256 / w;
        for (int x = 0; x < w && sy < 240; x++) {
            out[y * w + x] = palette[picture[sy * 256 + x * 256 / w] & 63];
        }
    }
    const uint8_t *hud = planes + (size_t)VIEW3D_HUD * 256 * 240; /* the health bar, flat, where the picture has it */
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t c = hud[(y * 240 / h) * 256 + x * 256 / w];
            if (c != CLEAR_LAYER) {
                out[y * w + x] = palette[c & 63];
            }
        }
    }
}
