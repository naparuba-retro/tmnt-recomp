"""The streets (top view) of the game, read from the ROM: the map as a grid of 32x32 cells, the picture of each cell, and the collision class of its four
16x16 squares. Also reads and writes the tables of shapes of the 3D view (port/data/view3d_N.txt), which the game reads (src/view3d_table.c).

The ROM readers are those of the spawn editor (tools/spawn_editor/lib)."""
import os
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.dirname(os.path.dirname(ROOT))
sys.path.insert(0, os.path.join(PORT, "tools", "spawn_editor", "lib"))

import extract                                     # noqa: E402
import render                                      # noqa: E402
from romdata import default_rom_dir, find_roms    # noqa: E402

PORT_DATA = os.path.join(PORT, "data")
SHAPES = ".WHRFTLBC"
DEFAULT_SCALE, DEFAULT_MAX = 50, 24


def load_rom(rom_dir=None):
    rom_dir = rom_dir or default_rom_dir(os.path.join(PORT, "tools", "spawn_editor"))
    roms = find_roms(rom_dir)
    rom = roms.get("EU") or roms.get("US")
    if rom is None:
        raise SystemExit("no ROM of the game in %s (use --rom-dir)" % rom_dir)
    return rom


def terrain_class(rom, tab, tile):
    """Collision class of a 16x16 square from its top-left tile (B7 $DEC2: pairs of (limit, value))."""
    p = rom.word(0xFCB2 + (tab["chr1"] - 0x0D) * 2, extract.B7, target=4)
    i = 0
    while i < 512:
        limit = rom.byte(p + i, 4)
        if limit == 0xFF or limit >= tile:
            break
        i += 2
    return rom.byte(p + i + 1, 4) & 0x0F


def cell_image(rom, tab, pal, cell):
    """The 32x32 picture of a cell."""
    img = render.Image.new("RGB", (32, 32))
    px = img.load()
    attr = rom.byte(tab["attr"] + cell, 4)
    for ty in range(4):
        for tx in range(4):
            tile = rom.byte(tab["cell"] + cell * 16 + ty * 4 + tx, 4)
            sub = (attr >> (2 * ((ty // 2) * 2 + (tx // 2)))) & 3
            base = tab["chr1"] * 0x1000 + tile * 16
            for r in range(8):
                lo, hi = rom.chr[base + r], rom.chr[base + r + 8]
                for c in range(8):
                    px[tx * 8 + c, ty * 8 + r] = render.rgb(pal[sub * 4 + (((lo >> (7 - c)) & 1) | (((hi >> (7 - c)) & 1) << 1))])
    return img


def streets(rom):
    """[{level (1..5), w, h (in cells), map: [[cell]], cells: [ids], tab, pal}]"""
    out = []
    for z in extract.list_zones(rom):
        if z.side:
            continue
        tab = extract.zone_tables(rom, z)
        grid = [[0] * (tab["w"] * 8) for _ in range(tab["h"] * 8)]
        for by in range(tab["h"]):
            for bx in range(tab["w"]):
                blk = rom.byte(tab["map"] + 2 + by * tab["w"] + bx, 1)
                if blk == 0xFF:
                    blk = 0
                for cy in range(8):
                    for cx in range(8):
                        grid[by * 8 + cy][bx * 8 + cx] = rom.byte(tab["blk"] + blk * 64 + cy * 8 + cx, 1)
        cells = sorted({c for row in grid for c in row})
        out.append({"level": z.level + 1, "w": tab["w"] * 8, "h": tab["h"] * 8, "map": grid, "cells": cells, "tab": tab,
                    "pal": render.zone_palette(rom, z, tab)})
    return out


def cell_collision(rom, tab, cell):
    """The classes of the four 16x16 squares of a cell: top left, top right, bottom left, bottom right."""
    return [terrain_class(rom, tab, rom.byte(tab["cell"] + cell * 16 + ty * 4 + tx, 4)) for ty in (0, 2) for tx in (0, 2)]


# ------------------------------------------------------------------------------------------------------- tables
def table_path(level, data_dir=PORT_DATA):
    return os.path.join(data_dir, "view3d_%d.txt" % level)


def load_table(level, data_dir=PORT_DATA):
    """{"scale": percent, "max": pixels, "cells": {id: 16 letters}}; an absent file is an empty table."""
    table = {"scale": DEFAULT_SCALE, "max": DEFAULT_MAX, "cells": {}}
    path = table_path(level, data_dir)
    if not os.path.exists(path):
        return table
    with open(path, encoding="utf-8") as f:
        for line in f:
            words = line.split()
            if not words or words[0].startswith("#"):
                continue
            if words[0] in ("scale", "max") and len(words) == 2 and words[1].isdigit():
                table[words[0]] = int(words[1])
            elif words[0] == "cell" and len(words) == 6:
                shapes = "".join(words[2:6])
                if len(shapes) == 16 and all(s in SHAPES for s in shapes):
                    table["cells"][int(words[1], 16)] = shapes
    return table


def clean_table(table):
    """A table as received from the editor, reduced to what the file may hold."""
    cells = {}
    for key, shapes in dict(table.get("cells", {})).items():
        cell = int(key)
        if 0 <= cell < 256 and isinstance(shapes, str) and len(shapes) == 16 and all(s in SHAPES for s in shapes):
            cells[cell] = shapes
    return {"scale": max(10, min(200, int(table.get("scale", DEFAULT_SCALE)))), "max": max(4, min(64, int(table.get("max", DEFAULT_MAX)))), "cells": cells}


def save_table(level, table, data_dir=PORT_DATA):
    lines = ["# 3D view (key V): the shapes of the streets of level %d. Written by tools/view3d_editor, read by the game." % level,
             "# cell <id> <row 0> <row 1> <row 2> <row 3>: one letter for each 8x8 square of a 32x32 cell of the map.",
             "# . ground   W water   H hole   R roof   F facade   T tree or hedge   L low wall or fence   B block   C cliff",
             "version 1",
             "# height of a building: this percentage of the height of its facade on the picture, at most `max` pixels",
             "scale %d" % table["scale"],
             "max %d" % table["max"]]
    for cell in sorted(table["cells"]):
        s = table["cells"][cell]
        lines.append("cell %02X %s %s %s %s" % (cell, s[0:4], s[4:8], s[8:12], s[12:16]))
    with open(table_path(level, data_dir), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
