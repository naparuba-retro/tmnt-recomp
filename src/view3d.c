/* 3D view, see view3d.h. A small software rasterizer: textured quads with a depth buffer. World coordinates are those of the picture: x to the right, y down the
 * screen (towards the camera), z up, in NES pixels. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game.h"
#include "hitbox_view.h"
#include "parallel.h"
#include "large_view.h"
#include "player/tiles.h"
#include "rom.h"
#include "surround.h"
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

/* The background and what is cut out of it go past the picture, with the map around it (surround.c), fading to black. */
#define WIDE_X 128
#define WIDE_Y 96
#define WIDE_W (256 + 2 * WIDE_X)
#define WIDE_H (240 + 2 * WIDE_Y)
#define WIDE_AT(x, y) (((y) + WIDE_Y) * WIDE_W + (x) + WIDE_X)
#define FADE_FROM 8   /* pixels past the picture that keep their colour */
#define FADE_SPAN 88  /* then they fade to black over this */
#define MAP_MATCH 90  /* the map is only shown around the picture when it gives this share (%) of the picture itself */
#define EDGE_SIDES 16 /* pixels at the sides of the screen taken from the map */
#define EDGE_BOTTOM 12

typedef struct {
    float x, y, z, u, v;
} Vertex;

typedef struct {
    float sx, sy, iz, uz, vz;
} Projected;

enum {
    MODE_OPAQUE,
    MODE_SPRITE,
    MODE_SIDE,   /* a side of a voxel: the colour of one texel (tex), darker as u goes from 0 (the front) to 1 (the back) */
    MODE_CUTOUT, /* a part of the background brought forward: its own colour is not drawn */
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

/* The textures of the frame. Their colours are those of the finished 2D picture (with the atmosphere), so that the relief wears it. Where a sprite covers the
 * background, the background takes the colour of a nearby uncovered pixel of the same NES colour; where a sprite covers another, the hidden one keeps its
 * plain colour. */
static struct {
    uint32_t bg[WIDE_W * WIDE_H], sprite[16][256 * 240], words[256 * 240], thin[WIDE_W * WIDE_H];
    uint8_t covered[256 * 240];
    uint8_t map[WIDE_W * WIDE_H]; /* the NES colours of the background: the picture, and the map around it */
} T;

/* The part of the picture coordinates that the scenery covers: past the picture when the map is there, the picture without its hidden edges otherwise. */
static struct {
    int x0, x1, y0, y1;
    int y_screen; /* the lines of the playfield on the screen */
    int wide;
    int cam[2];
} V;

static int crop = CROP; /* 0 with the large view */

static float clamped(float v, float low, float high) {
    return v < low ? low : v > high ? high : v;
}

static int set_tilt = 50, set_turn = 50, set_zoom = 50; /* the menu */
static float drag_yaw[2], drag_pitch[2];                /* what the mouse adds: 0 = the streets, 1 = the rooms */

static float fold = 1.0f;  /* 0 = like the 2D picture, 1 = the 3D view */
static float depth = 1.0f; /* what is left of the depth of the rooms and of the heights of the streets while the view unfolds */

void view3d_set_fold(float value) {
    value = clamped(value, 0.0f, 1.0f);
    fold = value * value * (3.0f - 2.0f * value); /* starts and ends softly */
    depth = 0.04f + 0.96f * fold;                 /* never quite flat: what stands on the ground must stay in front of it */
}

static float camera_yaw(int room) {
    return fold * clamped((room ? ROOM_YAW : STREET_YAW) + (float)(set_turn - 50) * 0.008f + drag_yaw[room], -0.8f, 0.8f);
}

static float camera_pitch(int room) {
    if (room) {
        return fold * clamped(ROOM_PITCH + (float)(set_tilt - 50) * 0.006f + drag_pitch[1], 0.0f, 0.7f);
    }
    float pitch = clamped(STREET_PITCH + (float)(set_tilt - 50) * 0.007f + drag_pitch[0], 0.55f, 1.4f), down = 1.5708f; /* the 2D streets are seen from above */
    return down + (pitch - down) * fold;
}

void view3d_drag(int dx, int dy) {
    int room = R.room != 0;
    drag_yaw[room] = clamped(drag_yaw[room] - (float)dx * 0.005f, -1.2f, 1.2f);
    drag_pitch[room] = clamped(drag_pitch[room] + (float)dy * 0.005f, -0.8f, 0.8f);
}

void view3d_set_camera(int tilt, int turn, int zoom) {
    if (tilt != set_tilt || turn != set_turn) {
        memset(drag_yaw, 0, sizeof drag_yaw);
        memset(drag_pitch, 0, sizeof drag_pitch);
    }
    set_tilt = tilt;
    set_turn = turn;
    set_zoom = zoom;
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
    float y = R.room ? p->y * depth : p->y, z = R.room ? p->z : p->z * depth;
    q.iz = 1.0f / along(R.ahead, p->x, y, z);
    q.sx = R.centre_x + R.focal * along(R.right, p->x, y, z) * q.iz;
    q.sy = R.centre_y - R.focal * along(R.up, p->x, y, z) * q.iz;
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
            float x = k & 1 ? high[0] : low[0], y = (k & 2 ? high[1] : low[1]) * (R.room ? depth : 1.0f),
                  z = (k & 4 ? high[2] : low[2]) * (R.room ? 1.0f : depth);
            float away = along(R.ahead, x, y, z), a = along(R.right, x, y, z) / away, b = along(R.up, x, y, z) / away;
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

/* The zoom of the menu, after frame_box. Nearer than the whole picture, what stands at `at` (the turtle) keeps its place on the screen. */
static void zoom_camera(const float at[3]) {
    float zoom = set_zoom < 50 ? 0.6f + 0.4f * (float)set_zoom / 50.0f : 1.0f + 0.6f * (float)(set_zoom - 50) / 50.0f;
    zoom = 1.0f + (zoom - 1.0f) * fold;
    float x = (float)R.w * 0.5f, y = (float)R.h * 0.5f;
    if (zoom > 1.0f) {
        Vertex v = {at[0], at[1], at[2], 0, 0};
        Projected p = project(&v);
        x = clamped(p.sx, 0.0f, (float)R.w);
        y = clamped(p.sy, 0.0f, (float)R.h);
    }
    R.focal *= zoom;
    R.centre_x = x + (R.centre_x - x) * zoom;
    R.centre_y = y + (R.centre_y - y) * zoom;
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

/* The triangles are queued, then filled together on several threads (parallel.c): each thread has its own lines of the picture and fills them in the order of the
 * queue, so the picture is the one of a single thread. Whatever reads or clears the picture or the depths between two triangles calls flush() first. */
typedef struct {
    Projected a, b, c;
    const uint32_t *tex; /* a picture `stride` wide of colours; the texel stays within the rectangle of the quad */
    int stride, rect[4], shade, mode;
    int block_north, hidden_from; /* R.block_north and R.hidden_from as they were when it was queued */
    int x0, x1, y0, y1;           /* the box of the triangle in the picture */
    float inv;
} Triangle;

#define SIDE_FADE 0.6f /* how much darker the back of a voxel is than its front */
#define QUEUE 8192     /* more than a picture needs: the threads are woken once per pass, not each time the queue is full */
#define LANES 64       /* line y belongs to the lane y % LANES: the threads share the lanes, so each has lines all over the picture */
static Triangle queue[QUEUE];
static int queued;

/* The pixels of the line y that are in the triangle. */
static void fill_line(const Triangle *t, int y) {
    const Projected *a = &t->a, *b = &t->b, *c = &t->c;
    const uint32_t *tex = t->tex;
    const int *rect = t->rect;
    int x0 = t->x0, x1 = t->x1, stride = t->stride, shade = t->shade, mode = t->mode;
    float inv = t->inv;
    float py = (float)y + 0.5f;
    /* how the weights of a and b change from a pixel to the next: they give the part of the line that the triangle covers */
    float first = (float)x0 + 0.5f, slope[3] = {(b->sy - c->sy) * inv, (c->sy - a->sy) * inv, (a->sy - b->sy) * inv};
    float start[3];
    start[0] = ((b->sx - first) * (c->sy - py) - (b->sy - py) * (c->sx - first)) * inv;
    start[1] = ((c->sx - first) * (a->sy - py) - (c->sy - py) * (a->sx - first)) * inv;
    start[2] = 1.0f - start[0] - start[1];
    float low = 0.0f, high = (float)(x1 - x0);
    for (int i = 0; i < 3; i++) { /* a little wide: the test of each pixel below decides */
        if (slope[i] > 1e-7f) {
            low = fmaxf(low, fminf((-0.001f - start[i]) / slope[i], high + 2.0f));
        } else if (slope[i] < -1e-7f) {
            high = fminf(high, fmaxf((-0.001f - start[i]) / slope[i], -2.0f));
        }
    }
    int from = x0 + (int)low - 1, to = x0 + (int)high + 2;
    from = from < x0 ? x0 : from;
    to = to > x1 ? x1 : to;
    for (int x = from; x <= to; x++) {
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
        if (mode == MODE_SIDE) {
            if (R.block[at] <= t->hidden_from) {
                R.depth[at] = iz;
                R.out[at] = shaded(*tex, shade - (int)(u * (float)shade * SIDE_FADE));
            }
            continue;
        }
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
        uint32_t texel = tex[tv * stride + tu];
        if (mode != MODE_OPAQUE && texel == NOTHING) {
            continue;
        }
        if (mode == MODE_OPAQUE) {
            R.block[at] = (int16_t)t->block_north;
        } else if (mode == MODE_SPRITE && R.block[at] > t->hidden_from) {
            continue; /* behind a building that stands south of its feet */
        }
        R.depth[at] = iz;
        R.out[at] = shaded(texel, shade);
    }
}

static void fill_lanes(int first, int last) {
    for (int i = 0; i < queued; i++) {
        const Triangle *t = &queue[i];
        for (int y = t->y0; y <= t->y1; y++) {
            int lane = y % LANES;
            if (lane >= first && lane < last) {
                fill_line(t, y);
            }
        }
    }
}

static void flush(void) {
    if (queued) {
        parallel_rows(fill_lanes, LANES);
        queued = 0;
    }
}

static void triangle(const Projected *a, const Projected *b, const Projected *c, const uint32_t *tex, int stride, const int rect[4], int shade, int mode) {
    float area = (b->sx - a->sx) * (c->sy - a->sy) - (b->sy - a->sy) * (c->sx - a->sx);
    if (fabsf(area) < 0.001f) {
        return;
    }
    int x0 = (int)floorf(fminf(a->sx, fminf(b->sx, c->sx))), x1 = (int)ceilf(fmaxf(a->sx, fmaxf(b->sx, c->sx)));
    int y0 = (int)floorf(fminf(a->sy, fminf(b->sy, c->sy))), y1 = (int)ceilf(fmaxf(a->sy, fmaxf(b->sy, c->sy)));
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= R.w ? R.w - 1 : x1;
    y1 = y1 >= R.h ? R.h - 1 : y1;
    if (x0 > x1 || y0 > y1) {
        return;
    }
    if (queued == QUEUE) {
        flush();
    }
    Triangle *t = &queue[queued++];
    *t = (Triangle){*a, *b, *c, tex, stride, {rect[0], rect[1], rect[2], rect[3]}, shade, mode, R.block_north, R.hidden_from, x0, x1, y0, y1, 1.0f / area};
}

/* The coordinates u, v and the rectangle are those of the picture, also for the wide textures. */
static void quad(const Vertex v[4], const uint32_t *tex, const int rect[4], int shade, int mode) {
    int wide = tex == T.bg || tex == T.thin, dx = wide ? WIDE_X : 0, dy = wide ? WIDE_Y : 0, stride = wide ? WIDE_W : 256;
    int inside[4] = {rect[0] + dx, rect[1] + dy, rect[2] + dx, rect[3] + dy};
    Projected p[4];
    for (int i = 0; i < 4; i++) {
        Vertex moved = v[i];
        moved.u += (float)dx;
        moved.v += (float)dy;
        p[i] = project(&moved);
    }
    triangle(&p[0], &p[1], &p[2], tex, stride, inside, shade, mode);
    triangle(&p[0], &p[2], &p[3], tex, stride, inside, shade, mode);
}

/* The blocks of the relief: 8x8 pixels of the picture, aligned on the tiles of the map (they move with the scroll, not with the screen). */
typedef struct {
    int cols, rows;        /* blocks across and down */
    int left[68], top[60]; /* the edges of the blocks, in pixels of the picture */
    float h[58][66];
    uint8_t kind[58][66]; /* rooms: what stands in the plane of the characters (THIN_*), 0 for the rest */
} Relief;

/* The things of a room that are not walls but that the characters touch. They stand in the plane of the characters, cut out of the background. */
enum {
    THIN_NONE,
    THIN_LADDER,
    THIN_POST,
    THIN_ROPE,
    THIN_HAZARD,
    THIN_KINDS
};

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

/* The class of the collision map at the pixel (x, y) of the picture. */
static uint8_t class_at(Game *g, const int cam[2], int x, int y) {
    int py = y - SCROLL_DOWN, vertical = (M(VerticalLevelFlag) & 0x80) != 0;
    /* up the buildings the game only reads the walls in its first half screen: two screens further gives the same map with everything in it */
    int cx = vertical ? cam[0] + 0x200 : cam[0];
    return terrain_class_at(&M(TerrainMap), (uint8_t)cx, (uint8_t)(cx >> 8), (uint8_t)cam[1], (uint8_t)(cam[1] >> 8), vertical, (uint8_t)x,
                            (uint8_t)(py < 0 ? 0 : py));
}

/* The pixels of a block that have one of the blues of the water, and the black ones, in a picture `stride` wide that starts at `pixels`. */
static void count_colours(const uint8_t *pixels, int stride, int x0, int y0, int x1, int y1, int *blue, int *black) {
    *blue = *black = 0;
    for (int j = y0; j < y1; j++) {
        for (int i = x0; i < x1; i++) {
            int colour = pixels[j * stride + i];
            *blue += colour == 0x01 || colour == 0x02 || colour == 0x11 || colour == 0x12 || colour == 0x21;
            *black += colour == 0x0F;
        }
    }
}

/* Height of the block of the picture from (x0, y0) to (x1, y1) in a street without a table, from the collision map at its centre: $0C is water and 4 blocks
 * the walk: walls, but also the water of some streets (a block of nothing but blues) and black shadows. */
static float block_height(Game *g, const uint8_t *bg, const int cam[2], int x0, int y0, int x1, int y1) {
    uint8_t c = class_at(g, cam, (x0 + x1) / 2, (y0 + y1) / 2);
    if (c == 0x0C) {
        return WATER_DEPTH;
    }
    if (c != 4) {
        return 0.0f;
    }
    int blue, black, area = (x1 - x0) * (y1 - y0);
    count_colours(bg, 256, x0, y0, x1, y1, &blue, &black);
    return blue == area ? WATER_DEPTH : black == area ? 0.0f : WALL_HEIGHT;
}

/* A block of a room. Solid ones come out of the wall: walls (4), what blocks ($0C), the conveyor belts ($0C, $0D) and the water of the sewers (2, when it is
 * blue: elsewhere it is the void). The others that matter stand half way: ladders (9, $0A, the door at their top $0B), posts (7), ropes (8), spikes and
 * seaweed that hurt (1), the things under the water ($0F). */
static void room_block(Game *g, const int cam[2], Relief *r, int i, int j) {
    int x0 = r->left[i], y0 = r->top[j], x1 = r->left[i + 1], y1 = r->top[j + 1], solid = 0, blue, black, mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
    int on_screen_block = mx >= 0 && mx < 256 && my >= 0 && my < V.y_screen;
    /* on the screen the game's own collision map (what was broken or laid during the game is in it), elsewhere the level's */
    uint8_t c = on_screen_block ? class_at(g, cam, mx, my) : V.wide ? surround_class(g, cam[0] + mx, cam[1] - SCROLL_DOWN + my) : 0;
    uint8_t kind = THIN_NONE;
    if (c == 4 || c == 0x0C || c == 0x0D) {
        solid = 1;
    } else if (c == 2) {
        count_colours(&T.map[WIDE_AT(0, 0)], WIDE_W, x0, y0, x1, y1, &blue, &black);
        solid = blue * 2 >= (x1 - x0) * (y1 - y0);
    } else if (c == 9 || c == 0x0A || c == 0x0B) {
        kind = THIN_LADDER;
    } else if (c == 7) {
        kind = THIN_POST;
    } else if (c == 8) {
        kind = THIN_ROPE;
    } else if (c == 1 || c == 0x0F) {
        kind = THIN_HAZARD;
    }
    r->h[j][i] = solid ? WALL_HEIGHT : 0.0f;
    r->kind[j][i] = kind;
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

/* The rooms have the relief of all that the scenery covers, the streets without a table that of the screen. */
static void build_relief(Game *g, const uint8_t *bg, int rows, Relief *r) {
    int cam[2], first_x = (CELL - g->ppu.x) & (CELL - 1), first_y = (CELL - ((g->ppu.t >> 12) & 7)) & (CELL - 1);
    int room = M(SideViewFlag) != 0;
    picture_camera(g, cam);
    r->cols = edges(r->left, room ? first_x - WIDE_X : first_x, room ? V.x0 : crop, room ? V.x1 : 256 - crop);
    r->rows = edges(r->top, room ? first_y - WIDE_Y : first_y, room ? V.y0 : 0, room ? V.y1 : rows);
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            if (room) {
                room_block(g, cam, r, i, j);
            } else {
                r->h[j][i] = block_height(g, bg, cam, r->left[i], r->top[j], r->left[i + 1], r->top[j + 1]);
                r->kind[j][i] = THIN_NONE;
            }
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
            /* behind what stands out: its shadow; under a platform, the shadow it casts on the wall, lit from above */
            int under = j > 0 && r->h[j - 1][i] > 0.0f ? 120 : j > 1 && r->h[j - 2][i] > 0.0f ? 155 : 190;
            quad(wall, bg, rect, solid || r->kind[j][i] ? 90 : under, MODE_OPAQUE);
            if (r->kind[j][i]) {
                float mid = back * 0.5f - 0.5f; /* just behind the characters */
                Vertex cut[4] = {{x0, mid, high, x0, y0}, {x1, mid, high, x1, y0}, {x1, mid, low, x1, y1}, {x0, mid, low, x0, y1}};
                quad(cut, T.thin, rect, 256, MODE_CUTOUT);
            }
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
#define STREET_COLS 72
#define STREET_ROWS 96 /* 8 pixel rows: the picture and 32 more above and below */

typedef struct {
    int first, roof_end, end; /* rows: the roof from `first`, the facade from `roof_end` to `end` (any other shape: roof_end = end) */
    char shape;
    float base, h; /* the ground of the column there (cliffs take it down), and the height over it */
} Segment;

static struct {
    int cols, rows; /* columns (one more on each side than the picture) and rows */
    int left, top;  /* the place of the column 0 and of the row 0 on the picture */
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

static int cells_below(int pixel) { /* pixel / CELL, rounded down */
    return (pixel >= 0 ? pixel : pixel - CELL + 1) / CELL;
}

static void build_street(Game *g, const int cam[2]) {
    int area = M(AreaNumber), scale = view3d_table_scale(area), highest = view3d_table_max(area);
    int first_col = cells_below(cam[0] + V.x0) - 1, first_row = cells_below(cam[1] - SCROLL_DOWN) - 32;
    S.cols = cells_below(cam[0] + V.x1 + CELL - 1) + 1 - first_col;
    S.cols = S.cols > STREET_COLS ? STREET_COLS : S.cols;
    S.rows = STREET_ROWS;
    S.left = first_col * CELL - cam[0];
    S.top = first_row * CELL - cam[1] + SCROLL_DOWN;
    for (int i = 0; i < S.cols; i++) {
        char shape[STREET_ROWS];
        for (int j = 0; j < S.rows; j++) {
            shape[j] = shape_at(g, area, (first_col + i) * CELL, (first_row + j) * CELL);
        }
        int n = 0;
        float base = 0.0f;
        for (int j = 0; j < S.rows; n++) {
            Segment *s = &S.seg[i][n];
            s->first = j;
            s->base = base;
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
                if (s->shape == 'C') { /* a wall that goes down: the ground is lower from there on */
                    s->h = -fminf((float)((s->end - s->first) * CELL), (float)highest);
                    base += s->h;
                }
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
                S.h[i][j] = s->base + s->h;
            }
        }
    }
}

/* The rectangle of the picture that a face may read: the columns x0 to x1, the rows t0 to t1. */
static void texture_rect(int rect[4], float x0, float x1, float t0, float t1) {
    int a = (int)floorf(fminf(t0, t1)), b = (int)ceilf(fmaxf(t0, t1));
    a = a < -WIDE_Y ? -WIDE_Y : a > 239 + WIDE_Y ? 239 + WIDE_Y : a;
    b = b > 240 + WIDE_Y ? 240 + WIDE_Y : b <= a ? a + 1 : b;
    rect[0] = (int)x0;
    rect[1] = a;
    rect[2] = (int)x1;
    rect[3] = b;
}

/* A flat face at the height z over the rows g0 to g1 of the ground, with the rows t0 to t1 of the picture, cut at the edges of the scenery. */
static void flat_face(const uint32_t *bg, float x0, float x1, float g0, float g1, float z, float t0, float t1, int shade) {
    float a = fmaxf(g0, (float)V.y0), b = fminf(g1, (float)V.y1);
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
    float a = fmaxf(g0, (float)V.y0), b = fminf(g1, (float)V.y1);
    if (b <= a) {
        return;
    }
    int rect[4];
    texture_rect(rect, u0, u1, t0, t1);
    Vertex q[4] = {{x, a, za, u0, t0}, {x, b, za, u1, t0}, {x, b, zb, u1, t1}, {x, a, zb, u0, t1}};
    quad(q, bg, rect, 125, MODE_OPAQUE);
}

static void draw_street(const uint32_t *bg) {
    float low = (float)V.x0, high = (float)V.x1, bottom = (float)V.y1;
    for (int i = 0; i < S.cols; i++) {
        float x0 = fmaxf((float)(S.left + i * CELL), low), x1 = fminf((float)(S.left + (i + 1) * CELL), high);
        if (x1 <= x0) {
            continue;
        }
        for (int k = 0; k < S.count[i]; k++) {
            const Segment *s = &S.seg[i][k];
            float y0 = (float)(S.top + s->first * CELL), y1 = (float)(S.top + s->roof_end * CELL), y2 = (float)(S.top + s->end * CELL);
            float z = s->base + s->h, facade = y2 - y1, south = s->end < S.rows ? S.h[i][s->end] : z;
            int building = s->shape == 'R', cliff = s->shape == 'C';
            int over_cliff = k + 1 < S.count[i] && S.seg[i][k + 1].shape == 'C'; /* the cliff draws the wall between them */
            if (y2 <= (float)V.y0 || y0 >= bottom) {
                continue;
            }
            R.block_north = !cliff && s->h > 0.0f ? (int)y0 + BLOCK_BASE + 1 : 0;
            if (cliff) { /* the ground below goes on to the foot of the wall, and the wall goes up to the ground north of it */
                flat_face(bg, x0, x1, y0, y2, z, y2, y2 + CELL, 256);
                front_face(bg, x0, x1, y0, s->base, z, y0, y2, 240);
            } else if (!building) {
                flat_face(bg, x0, x1, y0, y2, z, y0, y2, s->shape == 'H' ? 150 : 256);
            } else if (y1 <= y0) { /* a wall without a roof: its top is the first line of the facade */
                flat_face(bg, x0, x1, y0, y2, z, y1, y1 + 1.0f, 256);
            } else { /* the roof covers the facade too: drawn out over the whole footprint */
                flat_face(bg, x0, x1, y0, y2, z, y0, y1, 256);
            }
            /* the facade, upright at the south edge */
            float t0 = building && facade > 0.0f ? y1 : y2 - CELL, t1 = y2;
            if (y2 > bottom) { /* cut by the edge of the scenery: closed by what shows of its facade, or by a dark face */
                if (!cliff && s->h > 0.0f && building && facade > 0.0f && y1 <= bottom - 4.0f) {
                    front_face(bg, x0, x1, bottom, z, s->base, y1, bottom, 230);
                } else if (!cliff && s->h > 0.0f) {
                    front_face(bg, x0, x1, bottom, z, s->base, bottom - 2.0f, bottom - 1.0f, 90);
                }
            } else if (z > south && !over_cliff) {
                float part = !cliff && s->h > 0.0f && building ? fminf((z - south) / s->h, 1.0f) : 1.0f;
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
                    if (building && facade > 0.0f && s->h > 0.0f) { /* the floors of the facade go on round the corner */
                        side_face(bg, x, g0, g1, z, other, x0, x1, y1, y1 + facade * fminf((z - other) / s->h, 1.0f));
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
/* What build_textures gives to the threads that go through the lines of the planes. */
static struct {
    const uint8_t *picture, *planes;
    const uint32_t *shown;
    int rows;
    uint16_t from[16][240], to[16][240]; /* for each entity, the first pixel of each line that it has and the one after the last (nothing: from >= to) */
} Lines;

/* The rectangle of the sprites of an entity, from what build_textures noted on each line. */
static int sprite_box(int e, int rows, int rect[4]) {
    int b[4] = {256, 240, -1, -1};
    for (int y = 0; y < rows; y++) {
        int from = Lines.from[e][y], to = Lines.to[e][y];
        if (from < to) {
            b[0] = from < b[0] ? from : b[0];
            b[1] = y < b[1] ? y : b[1];
            b[2] = to - 1 > b[2] ? to - 1 : b[2];
            b[3] = y;
        }
    }
    rect[0] = b[0];
    rect[1] = b[1];
    rect[2] = b[2] + 1;
    rect[3] = b[3] + 1;
    return b[2] >= 0;
}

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

/* The background of the frame: the picture, and around it the map of the level, fading to black. `rows` is the height of the playfield on the screen. */
/* What build_background gives to the threads that fill the wide textures. */
static struct {
    const uint8_t *bg, *around;
    const uint32_t *shown, *tint;
    int rows, left, right, top, bottom;
} B;

/* The lines [first, last) of the wide textures, from -WIDE_Y: the screen itself, and around it the map with its shade. */
/* The fog. The console shows 256x240 pixels of its level, the view more than that: towards the edges of the console's screen everything goes into a fog. The
 * enemies come out of it instead of appearing at once, and the join between the screen (with its atmosphere) and the scenery around it is hidden. */
#define FOG_SIDE 28                 /* pixels inside the sides of the screen where the fog begins */
#define FOG_ROOM_HEIGHT 12          /* inside its top and bottom in a room, which is not high */
#define FOG_STREET_HEIGHT 24        /* and in the streets */
#define FOG_BEYOND 8                /* pixels outside the screen where it is at its thickest */
#define FOG_MOST 140                /* what it hides there, in 256ths, at the setting 100 */
#define FOG_ROOM_COLOUR 0x2C3550u   /* a dim mist indoors */
#define FOG_STREET_COLOUR 0x66728Cu /* and a paler one under the open sky */
static struct {
    uint16_t x[WIDE_W], y[WIDE_H]; /* what the fog hides, in 256ths, by column and by line of the wide picture */
    uint8_t wisp[32][32];          /* the lighter and darker patches that drift in it, one value every 16 pixels */
    int on, drift_x, drift_y;
    uint32_t colour;
} Fog;
static int fog_percent = 100;

void view3d_set_fog(int percent) {
    fog_percent = percent;
}

/* `inside`: pixels from the nearest edge of the screen (negative outside); the fog begins `from` pixels inside. */
static uint16_t fog_ramp(int inside, int from) {
    float t = clamped((float)(from - inside) / (float)(from + FOG_BEYOND), 0.0f, 1.0f);
    return (uint16_t)((float)(FOG_MOST * fog_percent) / 100.0f * fold * t * t * (3.0f - 2.0f * t));
}

static void fog_prepare(const Game *g, int rows) {
    int height = g->ram[SideViewFlag] ? FOG_ROOM_HEIGHT : FOG_STREET_HEIGHT;
    for (int i = 0; i < WIDE_W; i++) {
        int x = i - WIDE_X;
        Fog.x[i] = fog_ramp(x < 255 - x ? x : 255 - x, FOG_SIDE);
    }
    for (int j = 0; j < WIDE_H; j++) {
        int y = j - WIDE_Y;
        Fog.y[j] = fog_ramp(y < rows - 1 - y ? y : rows - 1 - y, height);
    }
    for (int j = 0; j < 32; j++) {
        for (int i = 0; i < 32; i++) {
            uint32_t n = (uint32_t)(i + 1) * 374761393u + (uint32_t)(j + 1) * 668265263u;
            n = (n ^ (n >> 13)) * 1274126177u;
            Fog.wisp[j][i] = (uint8_t)(n >> 24);
        }
    }
    Fog.on = V.wide && fog_percent > 0 && fold > 0.0f; /* a screen that is not of the map (arenas of bosses) has nothing around it to hide */
    Fog.drift_x = V.cam[0] + (int)(g->frame / 4);
    Fog.drift_y = V.cam[1] * 2;
    Fog.colour = g->ram[SideViewFlag] ? FOG_ROOM_COLOUR : FOG_STREET_COLOUR;
}

static int fog_at(int x, int y) {
    int a = Fog.x[x + WIDE_X], b = Fog.y[y + WIDE_Y];
    return a + b - a * b / 256;
}

/* The colour c of the pixel (x, y) of the screen, or of around it, seen through the fog. */
static uint32_t fogged(uint32_t c, int x, int y) {
    int a = Fog.on ? fog_at(x, y) : 0;
    if (a == 0) {
        return c;
    }
    int u = x + Fog.drift_x, v = y * 2 + Fog.drift_y, i = (u >> 4) & 31, j = (v >> 4) & 31, fu = u & 15, fv = v & 15;
    int top = Fog.wisp[j][i] * (16 - fu) + Fog.wisp[j][(i + 1) & 31] * fu;
    int low = Fog.wisp[(j + 1) & 31][i] * (16 - fu) + Fog.wisp[(j + 1) & 31][(i + 1) & 31] * fu;
    int light = 160 + (top * (16 - fv) + low * fv) / 256 * 3 / 4; /* in 256ths */
    uint32_t out = 0;
    for (int bit = 0; bit < 24; bit += 8) {
        int f = (int)((Fog.colour >> bit) & 255) * light / 256;
        out |= (uint32_t)(((int)((c >> bit) & 255) * (256 - a) + f * a) / 256) << bit;
    }
    return out;
}

/* The characters go into the fog too, but the turtle of the player (entity 0). */
static void fog_sprite_lines(int first, int last) {
    for (int y = first; y < last; y++) {
        for (int e = 1; e < 16; e++) {
            for (int p = y * 256, x = 0; x < 256; x++, p++) {
                if (T.sprite[e][p] != NOTHING) {
                    T.sprite[e][p] = fogged(T.sprite[e][p], x, y);
                }
            }
        }
    }
}

/* The atmosphere is computed on the screen only: what is around it takes the light that the screen has along its edge, or the join shows. Gains in 256ths,
 * one for each line of the left and right edges and for each column of the top and bottom ones. */
#define EDGE_SAMPLE 12 /* pixels inside the edge that give its light */
#define EDGE_SMOOTH 8  /* and how far along the edge it is averaged */
static struct {
    uint16_t side[2][240], end[2][256];
} Light;

static int brightness(uint32_t c) {
    return (int)(((c >> 16) & 255) * 2 + ((c >> 8) & 255) * 5 + (c & 255));
}

/* One edge: `count` places along it, `step` pixels apart from each other, the samples going inwards by `in`. */
static void edge_light(uint16_t *gain, int count, int first, int last, int start, int step, int in, const uint8_t *bg, const uint32_t *shown,
                       const uint32_t *tint) {
    int lit[256] = {0}, plain[256] = {0};
    for (int i = first; i < last; i++) {
        for (int k = 0, p = start + i * step; k < EDGE_SAMPLE; k++, p += in) {
            if (!T.covered[p]) {
                lit[i] += brightness(shown[p]);
                plain[i] += brightness(tint[bg[p] & 63]);
            }
        }
    }
    for (int i = 0; i < count; i++) {
        int at = i < first ? first : i >= last ? last - 1 : i;
        long a = 0, b = 0;
        for (int j = at - EDGE_SMOOTH; j <= at + EDGE_SMOOTH; j++) {
            if (j >= first && j < last) {
                a += lit[j];
                b += plain[j];
            }
        }
        long g = b > 4000 ? a * 256 / b : 256; /* too dark to tell */
        gain[i] = (uint16_t)(g < 64 ? 64 : g > 448 ? 448 : g);
    }
}

/* The colour c of around the screen, at (x, y), in the light of the nearest edge. */
static uint32_t lit_like_the_edge(uint32_t c, int x, int y, int left, int right, int top, int bottom) {
    int cx = x < left ? left : x >= right ? right - 1 : x, cy = y < top ? top : y >= bottom ? bottom - 1 : y;
    int beside = x < left ? left - x : x >= right ? x - right + 1 : 0, beyond = y < top ? top - y : y >= bottom ? y - bottom + 1 : 0;
    if (beside + beyond == 0) {
        return c;
    }
    int gain = (Light.side[x >= right][cy] * beside + Light.end[y >= bottom][cx] * beyond) / (beside + beyond);
    uint32_t out = 0;
    for (int bit = 0; bit < 24; bit += 8) {
        int v = (int)((c >> bit) & 255) * gain / 256;
        out |= (uint32_t)(v > 255 ? 255 : v) << bit;
    }
    return out;
}

static void background_lines(int first, int last) {
    const uint8_t *bg = B.bg, *around = B.around;
    const uint32_t *shown = B.shown, *tint = B.tint;
    int rows = B.rows, left = B.left, right = B.right, top = B.top, bottom = B.bottom;
    for (int y = first - WIDE_Y; y < last - WIDE_Y; y++) {
        int dy = y < 0 ? -y : y >= rows ? y - rows + 1 : 0;
        for (int x = -WIDE_X; x < 256 + WIDE_X; x++) {
            int at = WIDE_AT(x, y);
            if (x >= left && x < right && y >= top && y < bottom) {
                int p = y * 256 + x;
                T.map[at] = bg[p];
                T.bg[at] = fogged(!T.covered[p] ? shown[p] : uncovered_like(bg, shown, x, y), x, y);
                continue;
            }
            int dx = x < 0 ? -x : x >= 256 ? x - 255 : 0, d = dx > dy ? dx : dy;
            int shade = d <= FADE_FROM ? 256 : d >= FADE_FROM + FADE_SPAN ? 0 : 256 - (d - FADE_FROM) * 256 / FADE_SPAN;
            uint8_t c = V.wide ? around[at] : SURROUND_OUTSIDE;
            T.map[at] = c;
            T.bg[at] = c == SURROUND_OUTSIDE ? 0 : shaded(fogged(lit_like_the_edge(tint[c & 63], x, y, left, right, top, bottom), x, y), shade);
        }
    }
}

static void build_background(Game *g, const uint8_t *bg, const uint32_t *shown, int rows) {
    static uint8_t around[WIDE_W * WIDE_H];
    picture_camera(g, V.cam);
    surround_colours(g, V.cam[0] - WIDE_X, V.cam[1] - SCROLL_DOWN - WIDE_Y, WIDE_W, WIDE_H, around);
    /* is the picture one of this map? (the arenas of some bosses are not) */
    int same = 0, total = 0;
    for (int y = 16; y < rows - 8; y += 2) {
        for (int x = 8; x < 248; x += 2) {
            total++;
            same += around[WIDE_AT(x, y)] == bg[y * 256 + x];
        }
    }
    V.wide = total > 0 && same * 100 >= total * MAP_MATCH;
    V.y_screen = rows;
    V.x0 = V.wide ? -WIDE_X : crop;
    V.x1 = V.wide ? 256 + WIDE_X : 256 - crop;
    V.y0 = V.wide ? -WIDE_Y : 0;
    V.y1 = V.wide ? rows + WIDE_Y : rows;
    /* The screen itself. At its edges the console shows what a TV hid (half drawn columns, lines above and below the map): the map takes their place. */
    int left = V.wide ? EDGE_SIDES : crop, right = 256 - left, top = V.wide ? SCROLL_DOWN : 0, bottom = V.wide ? rows - EDGE_BOTTOM : 240;
    /* around it the colours have no atmosphere: each takes what it has become on the screen, on the whole */
    uint32_t tint[64];
    uint32_t sum[64][3] = {{0}}, count[64] = {0};
    for (int y = top; y < bottom; y++) {
        for (int x = left; x < right; x++) {
            int p = y * 256 + x;
            if (!T.covered[p]) {
                int c = bg[p] & 63;
                sum[c][0] += (shown[p] >> 16) & 255;
                sum[c][1] += (shown[p] >> 8) & 255;
                sum[c][2] += shown[p] & 255;
                count[c]++;
            }
        }
    }
    for (int c = 0; c < 64; c++) {
        tint[c] = count[c] ? (sum[c][0] / count[c]) << 16 | (sum[c][1] / count[c]) << 8 | sum[c][2] / count[c] : R.palette[c];
    }
    B.bg = bg;
    B.shown = shown;
    B.around = around;
    B.tint = tint;
    B.rows = rows;
    B.left = left;
    B.right = right;
    B.top = top;
    B.bottom = bottom;
    edge_light(Light.side[0], 240, top, bottom, left, 256, 1, bg, shown, tint);
    edge_light(Light.side[1], 240, top, bottom, right - 1, 256, -1, bg, shown, tint);
    edge_light(Light.end[0], 256, left, right, top * 256, 1, 256, bg, shown, tint);
    edge_light(Light.end[1], 256, left, right, (bottom - 1) * 256, 1, -256, bg, shown, tint);
    fog_prepare(g, rows);
    parallel_rows(background_lines, 240 + 2 * WIDE_Y);
}

static void texture_lines(int first, int last) {
    for (int y = first; y < last; y++) {
        for (int e = 0; e < VIEW3D_GROUPS; e++) {
            const uint8_t *plane = Lines.planes + (size_t)e * 256 * 240 + (size_t)y * 256;
            for (int x = 0; x < 256; x++) {
                T.covered[y * 256 + x] |= plane[x] != CLEAR_LAYER;
            }
        }
        if (y >= Lines.rows) {
            continue;
        }
        for (int e = 0; e < 16; e++) {
            const uint8_t *plane = Lines.planes + (size_t)e * 256 * 240;
            int from = 256, to = 0;
            for (int p = y * 256, x = 0; x < 256; x++, p++) {
                T.sprite[e][p] = plane[p] == CLEAR_LAYER ? NOTHING : plane[p] == Lines.picture[p] ? Lines.shown[p] : R.palette[plane[p] & 63];
                if (plane[p] != CLEAR_LAYER && x >= crop && x < 256 - crop) {
                    from = x < from ? x : from;
                    to = x + 1;
                }
            }
            Lines.from[e][y] = (uint16_t)from;
            Lines.to[e][y] = (uint16_t)to;
        }
    }
}

static void build_textures(const uint8_t *picture, const uint8_t *planes, const uint32_t *shown, int rows) {
    memset(T.covered, 0, sizeof T.covered);
    Lines.picture = picture;
    Lines.planes = planes;
    Lines.shown = shown;
    Lines.rows = rows;
    parallel_rows(texture_lines, 240);
}

/* Adds the colours of the block (i, j) to count. */
static void add_colours(const Relief *r, int i, int j, int count[64]) {
    for (int y = r->top[j]; y < r->top[j + 1]; y++) {
        for (int x = r->left[i]; x < r->left[i + 1]; x++) {
            count[T.map[WIDE_AT(x, y)] & 63]++;
        }
    }
}

/* The background colour of the spikes and the plants: the one their blocks share the most with the empty blocks beside them. */
static int hazard_background(const Relief *r) {
    int inside[64] = {0}, beside[64] = {0}, key = 0x0F, best = 0;
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            int near = (i > 0 && r->kind[j][i - 1] == THIN_HAZARD) || (i + 1 < r->cols && r->kind[j][i + 1] == THIN_HAZARD) ||
                       (j > 0 && r->kind[j - 1][i] == THIN_HAZARD) || (j + 1 < r->rows && r->kind[j + 1][i] == THIN_HAZARD);
            if (r->kind[j][i] == THIN_HAZARD) {
                add_colours(r, i, j, inside);
            } else if (near && r->kind[j][i] == THIN_NONE && r->h[j][i] <= 0.0f) {
                add_colours(r, i, j, beside);
            }
        }
    }
    for (int c = 0; c < 64; c++) {
        int shared = inside[c] < beside[c] ? inside[c] : beside[c];
        if (shared > best) {
            best = shared;
            key = c;
        }
    }
    return key;
}

/* The cut-outs of a room: the blocks of the things that stand half way, without their background colour. It is black behind the ladders and ropes, black or
 * the sky around the posts. */
static void build_thin(const Relief *r) {
    int key = hazard_background(r);
    for (int j = 0; j < r->rows; j++) {
        for (int i = 0; i < r->cols; i++) {
            uint8_t kind = r->kind[j][i];
            for (int y = r->top[j]; kind && y < r->top[j + 1]; y++) {
                for (int x = r->left[i]; x < r->left[i + 1]; x++) {
                    int p = WIDE_AT(x, y), c = T.map[p];
                    int clear = c == SURROUND_OUTSIDE || (kind == THIN_HAZARD ? c == key : c == 0x0F || (kind == THIN_POST && c == 0x21));
                    T.thin[p] = clear ? NOTHING : T.bg[p];
                }
            }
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

/* Where the sprites of each entity were put, for what is drawn around them (the hit boxes). */
static struct {
    int drawn;
    float mid, foot, ground;
} stand[16];

static void clear_depth(int first, int last) {
    memset(R.depth + (size_t)first * (size_t)R.w, 0, (size_t)(last - first) * (size_t)R.w * sizeof *R.depth);
}

/* The lines [first, last) of the picture and of what goes with it, before the first triangle. */
static void clear_lines(int first, int last) {
    size_t at = (size_t)first * (size_t)R.w, n = (size_t)(last - first) * (size_t)R.w;
    clear_depth(first, last);
    memset(R.out + at, 0, n * sizeof *R.out);
    memset(R.block + at, 0, n * sizeof *R.block);
}

/* The relief of the characters: voxels. The sprite is stretched back, away from the viewer: its pixels stay on the front face, and along the edge of the
 * silhouette each one goes back into a side of its own colour, darker according to the way the side faces. */
#define VOXEL_DEPTH 8.0f /* the depth at the setting 100, in pixels of the game */
static float voxel_depth = VOXEL_DEPTH;

void view3d_set_relief(int percent) {
    voxel_depth = VOXEL_DEPTH * (float)percent / 100.0f;
}

/* The colour of the pixel (x, y) of the sprites of the entity e, NOTHING outside their rectangle. */
static uint32_t sprite_pixel(int e, const int rect[4], int x, int y) {
    return x < rect[0] || x >= rect[2] || y < rect[1] || y >= rect[3] ? NOTHING : T.sprite[e][y * 256 + x];
}

/* The side of a pixel of the black outline would be a black slab: it takes the colour just inside the outline, when there is one. Moves (x, y) to the pixel
 * that gives the colour and returns it. */
static uint32_t side_pixel(int e, const int rect[4], int *x, int *y, int dx, int dy) {
    uint32_t c = sprite_pixel(e, rect, *x, *y);
    for (int k = 1; (c & 0xE0E0E0) == 0 && k <= 2; k++) {
        uint32_t inside = sprite_pixel(e, rect, *x - dx * k, *y - dy * k);
        if (inside == NOTHING) {
            break;
        }
        if (inside & 0xE0E0E0) {
            *x -= dx * k;
            *y -= dy * k;
            return inside;
        }
    }
    return c;
}

/* The quad of the sprites of the entity e, and the sides of its voxels behind it. */
static void sprite_quad(const Vertex v[4], int e, const int rect[4]) {
    static const struct {
        int dx, dy, shade; /* the neighbour that the side looks at */
    } side[4] = {{-1, 0, 120}, {1, 0, 120}, {0, -1, 105}, {0, 1, 85}};
    quad(v, T.sprite[e], rect, 256, MODE_SPRITE);
    /* from above, in the streets, the whole depth shows over the character: half of it is enough */
    float deep = R.room ? voxel_depth : voxel_depth * 0.5f;
    if (deep <= 0.0f) {
        return;
    }
    /* a pixel of the sprite in the world: one step to the right, one step down */
    float wide = (float)(rect[2] - rect[0]), tall = (float)(rect[3] - rect[1]);
    float right[3] = {(v[1].x - v[0].x) / wide, (v[1].y - v[0].y) / wide, (v[1].z - v[0].z) / wide};
    float down[3] = {(v[3].x - v[0].x) / tall, (v[3].y - v[0].y) / tall, (v[3].z - v[0].z) / tall};
    for (int s = 0; s < 4; s++) {
        int across = side[s].dx != 0; /* a left or right side: it goes down the column */
        int lines = across ? rect[2] - rect[0] : rect[3] - rect[1], length = across ? rect[3] - rect[1] : rect[2] - rect[0];
        for (int line = 0; line < lines; line++) {
            int from = 0, sample_x = 0, sample_y = 0;
            uint32_t run = NOTHING; /* the colour of the pixels in a row that share this side: they make one face */
            for (int i = 0; i <= length; i++) {
                int x = rect[0] + (across ? line : i), y = rect[1] + (across ? i : line);
                uint32_t c = NOTHING;
                if (i < length && sprite_pixel(e, rect, x, y) != NOTHING && sprite_pixel(e, rect, x + side[s].dx, y + side[s].dy) == NOTHING) {
                    c = side_pixel(e, rect, &x, &y, side[s].dx, side[s].dy); /* (elsewhere the side is hidden: the sprite goes on there) */
                }
                if (c == run) {
                    continue;
                }
                if (run != NOTHING) {
                    float edge = (float)(line + (side[s].dx > 0 || side[s].dy > 0)); /* the side of the pixels where the face is */
                    float u[2] = {across ? edge : (float)from, across ? edge : (float)i};
                    float w[2] = {across ? (float)from : edge, across ? (float)i : edge};
                    Vertex f[4];
                    for (int k = 0; k < 4; k++) { /* along the edge of the front, then back */
                        int end = k == 1 || k == 2, back = k >= 2;
                        f[k].x = v[0].x + right[0] * u[end] + down[0] * w[end];
                        f[k].y = v[0].y + right[1] * u[end] + down[1] * w[end] - (back ? deep : 0.0f);
                        f[k].z = v[0].z + right[2] * u[end] + down[2] * w[end];
                        /* indoors darker towards the back; from above that looked like a blur: one dark shade */
                        f[k].u = !R.room ? 0.6f : back ? 1.0f : 0.0f;
                        f[k].v = 0.0f;
                    }
                    quad(f, &T.sprite[e][sample_y * 256 + sample_x], rect, side[s].shade, MODE_SIDE);
                }
                run = c;
                from = i;
                sample_x = x;
                sample_y = y;
            }
        }
    }
}

/* Sprites: all those of an entity stand on their lowest line. In the streets they face the camera, on the ground where the game has the entity. In a room
 * they are cut-outs half way between the back wall and the front of the platforms. The game never hides a sprite behind the scenery (where it does, the
 * pixels are not in the plane), so the relief does not either: the shadows lie on it, then the depths are cleared and the sprites only hide one another. */
static void draw_entities(const Relief *r, const uint8_t *planes, int rows, int room, int table) {
    memset(stand, 0, sizeof stand);
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            flush();
            parallel_rows(clear_depth, R.h);
        }
        for (int e = 0; e < 16; e++) {
            int rect[4];
            if (!sprite_box(e, rows, rect)) {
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
            stand[e].drawn = 1;
            stand[e].mid = mid;
            stand[e].foot = foot;
            stand[e].ground = ground;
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
                sprite_quad(cut, e, rect);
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
                sprite_quad(q, e, rect);
            }
        }
    }
}

/* A line over the picture, from a to b in the world. */
static void line(const float a[3], const float b[3], uint32_t colour, int thick) {
    Vertex va = {a[0], a[1], a[2], 0, 0}, vb = {b[0], b[1], b[2], 0, 0};
    Projected p = project(&va), q = project(&vb);
    float dx = q.sx - p.sx, dy = q.sy - p.sy;
    int steps = (int)fmaxf(fabsf(dx), fabsf(dy)) + 1;
    steps = steps > 4 * (R.w + R.h) ? 4 * (R.w + R.h) : steps;
    for (int i = 0; i <= steps; i++) {
        int x = (int)(p.sx + dx * (float)i / (float)steps), y = (int)(p.sy + dy * (float)i / (float)steps);
        for (int v = y; v < y + thick; v++) {
            for (int u = x; u < x + thick; u++) {
                if (u >= 0 && u < R.w && v >= 0 && v < R.h) {
                    R.out[(size_t)v * (size_t)R.w + (size_t)u] = colour;
                }
            }
        }
    }
}

/* The place in the world of the pixel (x, y) of the picture, for the sprites of the entity e: in a room the plane of the characters, in a street the upright
 * sprite of the entity, or the ground when it has no sprite. */
static void place(float at[3], int e, float x, float y, int rows, int room) {
    if (room) {
        at[0] = x;
        at[1] = -ROOM_DEPTH * 0.5f;
        at[2] = (float)rows - y;
    } else if (e >= 0 && stand[e].drawn) {
        float across = x - stand[e].mid, height = stand[e].foot - y;
        at[0] = stand[e].mid + R.right[0] * across + R.up[0] * height;
        at[1] = stand[e].foot + R.right[1] * across + R.up[1] * height;
        at[2] = stand[e].ground + R.up[2] * height;
    } else {
        at[0] = x;
        at[1] = y;
        at[2] = 0.5f;
    }
}

/* The boxes and probes of the H key, in the scene. */
static void draw_hitboxes(Game *g, int rows, int room) {
    HitboxShown boxes[HITBOX_ENTITIES];
    uint8_t points[HITBOX_PROBES][2];
    int thick = R.w / 384 > 0 ? R.w / 384 : 1, n = hitbox_probes(g, points);
    hitbox_shown(g, boxes);
    for (int i = 0; i < n; i++) {
        for (int across = 0; across < 2; across++) {
            float a[3], b[3], x = (float)points[i][0], y = (float)points[i][1] + 0.5f;
            place(a, 0, across ? x - 1.5f : x, across ? y : y - 1.5f, rows, room);
            place(b, 0, across ? x + 1.5f : x, across ? y : y + 1.5f, rows, room);
            line(a, b, HITBOX_PROBE_COLOUR, thick);
        }
    }
    for (int e = 0; e < HITBOX_ENTITIES; e++) {
        const HitboxShown *bx = &boxes[e];
        if (!bx->active) {
            continue;
        }
        /* a box that wraps around 256 goes on past the edge */
        float l = (float)bx->l, r = (float)bx->r + (bx->l > bx->r ? 256.0f : 0.0f);
        float t = (float)bx->t, b = (float)bx->b + (bx->t > bx->b ? 256.0f : 0.0f);
        float corner[4][3];
        place(corner[0], e, l, t, rows, room);
        place(corner[1], e, r, t, rows, room);
        place(corner[2], e, r, b, rows, room);
        place(corner[3], e, l, b, rows, room);
        for (int i = 0; i < 4; i++) {
            line(corner[i], corner[(i + 1) % 4], bx->colour, bx->touching ? 2 * thick : thick);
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
        int a = Fog.on ? fog_at(p % 256, p / 256) : 0; /* what stands in the fog shows as little as what is behind it */
        uint32_t black = 0, grey = 0;
        for (int bit = 0; a && bit < 24; bit += 8) {
            black |= (uint32_t)((int)((F.black[p] >> bit) & 255) * (256 - a) / 256) << bit;
            grey |= (uint32_t)(((int)((F.grey[p] >> bit) & 255) * (256 - a) + (int)((GREY >> bit) & 255) * a) / 256) << bit;
        }
        if (a) {
            F.black[p] = black;
            F.grey[p] = grey;
        }
    }
    return any;
}

/* In the plane of the characters, just in front of them: they go behind it as in the 2D picture. */
static void draw_front(int rows) {
    int rect[4] = {crop, 0, 256 - crop, rows};
    float x0 = (float)crop, x1 = 256.0f - (float)crop, h = (float)rows, at = -ROOM_DEPTH * 0.5f + 0.5f;
    Vertex q[4] = {{x0, at, h, x0, 0}, {x1, at, h, x1, 0}, {x1, at, 0, x1, h}, {x0, at, 0, x0, h}};
    flush();
    memcpy(R.copy, R.out, (size_t)R.w * (size_t)R.h * sizeof *R.copy);
    quad(q, NULL, rect, 256, MODE_FRONT);
}

/* Over the view, the parts that stay flat: the status bar below it and the health bar where the picture has it. `hud` is the plane of the health bar. */
static void draw_flat_parts(const uint32_t *shown, const uint8_t *hud, int rows, int view, int h) {
    int w = R.w;
    uint8_t any[240]; /* the lines of the picture with a piece of the health bar */
    for (int sy = 0; sy < 240; sy++) {
        any[sy] = 0;
        for (int sx = 0; sx < 256; sx++) {
            any[sy] |= hud[sy * 256 + sx] != CLEAR_LAYER;
        }
    }
    for (int y = 0; y < h; y++) {
        int bar = y >= view ? rows + (y - view) * 256 / w : 240, sy = y * 240 / h;
        int flat = bar < 240, health = any[sy];
        if (!flat && !health) {
            continue;
        }
        uint32_t *line = R.out + (size_t)y * (size_t)w;
        for (int x = 0, sx = 0, rest = 0; x < w; x++) { /* sx = x * 256 / w */
            if (health && hud[sy * 256 + sx] != CLEAR_LAYER) {
                line[x] = shown[sy * 256 + sx];
            } else if (flat) {
                line[x] = shown[bar * 256 + sx];
            }
            for (rest += 256; rest >= w; rest -= w) {
                sx++;
            }
        }
    }
}

int view3d_render(Game *g, const uint32_t *palette, const uint32_t *shown, const uint32_t *words, ViewFront front, uint32_t *out, int w, int h) {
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
    if (M(GameMode) != 4 || M(StageState) != 6 || M(PauseFlag) || (M(SideViewFlag) && split >= 239)) {
        /* not in a level (title, information screen), or a side view without the status bar (messages, cut scenes): shown flat */
        int wide = w, high = w * 240 / 256; /* with its proportions, as the 2D view has it */
        if (high > h) {
            high = h;
            wide = h * 256 / 240;
        }
        memset(out, 0, (size_t)w * (size_t)h * sizeof *out);
        for (int y = 0; y < high; y++) {
            for (int x = 0; x < wide; x++) {
                int p = (y * 240 / high) * 256 + x * 256 / wide;
                out[(y + (h - high) / 2) * w + x + (w - wide) / 2] = words ? words[p] : shown[p];
            }
        }
        return 1;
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
        return 0;
    }
    R.block_north = 0;
    R.out = out;
    R.w = w;
    R.h = h;
    parallel_rows(clear_lines, h);
    R.h = view;
    R.room = M(SideViewFlag) != 0;
    build_textures(picture, planes, shown, rows);
    build_background(g, bg, shown, rows);
    if (Fog.on) {
        parallel_rows(fog_sprite_lines, rows);
    }
    int table = !R.room && view3d_table_scale(M(AreaNumber)) > 0;
    if (!table) {
        build_relief(g, bg, rows, &relief);
    }
    if (R.room) {
        float low[3] = {(float)crop, -ROOM_DEPTH, 0}, high[3] = {256.0f - (float)crop, 0, (float)rows};
        float swing = 128.0f * ROOM_FOLLOW * fold,
              turn = fold * clamped(((float)on_screen.x[0] - 128.0f) * ROOM_FOLLOW, -128.0f * ROOM_FOLLOW, 128.0f * ROOM_FOLLOW);
        frame_box(low, high, camera_yaw(1), swing, turn, camera_pitch(1));
        float turtle[3] = {(float)on_screen.x[0], -ROOM_DEPTH * 0.5f, (float)(rows - on_screen.y[0] - SCROLL_DOWN)};
        zoom_camera(turtle);
        build_thin(&relief);
        draw_room(&relief, T.bg, rows);
    } else {
        float top = table ? (float)view3d_table_max(M(AreaNumber)) : WALL_HEIGHT;
        float low[3] = {(float)crop, 0, WATER_DEPTH}, high[3] = {256.0f - (float)crop, (float)rows, top};
        frame_box(low, high, camera_yaw(0), 0.0f, 0.0f, camera_pitch(0));
        float turtle[3] = {(float)on_screen.x[0], (float)(on_screen.y[0] + SCROLL_DOWN), 0.0f};
        zoom_camera(turtle);
        if (table) {
            build_street(g, V.cam);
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
    flush();
    if (hitbox_enabled()) {
        draw_hitboxes(g, rows, R.room);
    }
    draw_flat_parts(shown, planes + (size_t)VIEW3D_HUD * 256 * 240, rows, view, h);
    return 0;
}
