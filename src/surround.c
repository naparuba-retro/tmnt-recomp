/* The map around the picture, see surround.h. A level map is a grid of screens (blocks); a block is a grid of cells of 32x32 pixels; a cell has 4x4 tiles of
 * 8x8 and one palette byte, laid out as a NES attribute byte. */
#include "game.h"
#include "rom.h"
#include "surround.h"

/* A byte of the data: the fixed bank, or the bank the game pages in to read it. */
static uint8_t data_byte(Game *g, int bank, uint16_t address) {
    return rom_prg(g->rom, address >= 0xC000 ? 7 : bank, address);
}

/* The cell of the map at (x, y), or -1 outside. Seen from the side a block is 256x192 (8 x 6 cells), from above 256x256 (8 x 8). */
static int cell_at(Game *g, int x, int y) {
    int side = M(SideViewFlag) != 0, tall = side ? 192 : 256, size = side ? 48 : 64;
    uint16_t map = ptr(g, 0x49), cells = (uint16_t)(M(TileDefPtrLo) | M(TileDefPtrHi) << 8);
    int w = data_byte(g, B1, map), h = data_byte(g, B1, (uint16_t)(map + 1));
    if (x < 0 || y < 0 || x / 256 >= w || y / tall >= h) {
        return -1;
    }
    int block = data_byte(g, B1, (uint16_t)(map + 2 + (y / tall) * w + x / 256));
    block = block == 0xFF ? 0 : block;
    return data_byte(g, B1, (uint16_t)(cells + block * size + ((y % tall) >> 5) * 8 + ((x & 255) >> 5)));
}

/* The tile number at (x, y) of the cell. */
static uint8_t tile_of(Game *g, int bank, int cell, int x, int y) {
    uint16_t tiles = (uint16_t)(M(TileBaseLo) | M(TileBaseHi) << 8);
    return data_byte(g, bank, (uint16_t)(tiles + cell * 16 + ((y & 31) >> 3) * 4 + ((x & 31) >> 3)));
}

/* The height of the map inside a block, for the lines of a cell: the blocks seen from the side are 192 lines tall. */
static int in_block_y(Game *g, int y) {
    return M(SideViewFlag) ? y % 192 : y;
}

void surround_colours(Game *g, int x, int y, int w, int h, uint8_t *out) {
    int bank = M(SideViewFlag) ? 3 : 4, chr = (g->ppu.ctrl >> 4) & 1 ? g->chr_bank1 : g->chr_bank0;
    uint16_t palettes = ptr(g, 0x4D);
    for (int i = 0; i < w * h; i++) {
        out[i] = SURROUND_OUTSIDE;
    }
    /* tile by tile, on the grid of the map */
    for (int ty = y & ~7; ty < y + h; ty += 8) {
        for (int tx = x & ~7; tx < x + w; tx += 8) {
            int cell = cell_at(g, tx, ty);
            if (cell < 0) {
                continue;
            }
            int cy = in_block_y(g, ty);
            uint16_t tile = (uint16_t)(tile_of(g, bank, cell, tx, cy) * 16);
            int shift = ((cy & 16) ? 4 : 0) + ((tx & 16) ? 2 : 0);
            const uint8_t *colours = &g->ppu.pal[((data_byte(g, bank, (uint16_t)(palettes + cell)) >> shift) & 3) * 4];
            for (int row = 0; row < 8; row++) {
                int oy = ty + row - y;
                if (oy < 0 || oy >= h) {
                    continue;
                }
                uint8_t lo = rom_chr(g->rom, chr, (uint16_t)(tile + row)), hi = rom_chr(g->rom, chr, (uint16_t)(tile + row + 8));
                for (int col = 0; col < 8; col++) {
                    int ox = tx + col - x;
                    if (ox < 0 || ox >= w) {
                        continue;
                    }
                    int c = ((lo >> (7 - col)) & 1) | (((hi >> (7 - col)) & 1) << 1);
                    out[oy * w + ox] = (uint8_t)((c ? colours[c] : g->ppu.pal[0]) & 0x3F);
                }
            }
        }
    }
}

uint8_t surround_class(Game *g, int x, int y) {
    int bank = M(SideViewFlag) ? 3 : 4, cell = cell_at(g, x, y);
    if (cell < 0) {
        return 0;
    }
    /* the class of a 16x16 square is that of its top left tile: the table is a list of (last tile, class) pairs */
    int cy = in_block_y(g, y);
    uint8_t tile = tile_of(g, bank, cell, x & ~15, cy & ~15);
    uint16_t table = ptr(g, 0x62);
    for (int i = 0; i < 128; i++) {
        uint8_t last = data_byte(g, bank, (uint16_t)(table + i * 2));
        if (last == 0xFF || last >= tile) {
            return data_byte(g, bank, (uint16_t)(table + i * 2 + 1)) & 0x0F;
        }
    }
    return 0;
}
