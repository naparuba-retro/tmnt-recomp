# tmnt-recomp: technical notes

The details that the [README](README.md) leaves out: what is checked and how, the display options, the CRT filter, the tests and the layout of the sources.

## Status

- European and American ROMs are both supported (the American code is read through an address translation, see `src/rom.c`).
- **Replays the reference TAS 1:1.** The port plays the tool-assisted speedrun
  [NES Teenage Mutant Ninja Turtles by DreamYao in 15:36.19](https://tasvideos.org/4543M) (TASVideos movie #4543, American ROM, levels 1 to 6) with the
  inputs recorded by BizHawk: 55 530 logical frames, and the console RAM matches the BizHawk run frame by frame, with no divergence. This comparison is
  made against memory dumps of BizHawk that are not part of this repository (the TAS itself is not distributed here, only linked).
- Also verified identical to the original: a complete game played from the title screen to the end screen (127 500 frames, European ROM), see `tests/`.
- Not everything is ported: the paths that none of these runs take still print `TODO ...` lines in the debug log instead of doing anything.
- Randomness is a model (same law as the console, different sequence): a game does not unfold exactly as the same game on the console.

### CRT filter

The CRT filter (GRAPHICS page, off by default) gives the picture the look of a tube TV: **scanlines** (a Gaussian beam on each line of the game), a **mask** of red, green and blue
phosphor dots, a little **glow** around the bright pixels, and optionally the **curved glass** of the tube with soft edges. Three sliders, from 0 to 100: *CRT scanlines*
(25 by default: how dark the gap between two lines is), *CRT mask* (70: the dots; it fades away by itself when the window is not much larger than the game's picture) and *CRT curve*
(5; 0 is a flat screen and is faster). It looks best with integer scaling and a large window or fullscreen.

It is not a GPU shader: the picture is drawn by the processor, at the size of the window, by `src/crt.c`, on several threads, and shown the way the menu is. So it works the same on Windows and Linux, needs
nothing more than the game, and costs a few milliseconds per picture (about 3.5 ms flat and 6 ms curved at 1080p, about 7 ms and 18 ms at 4K, on four cores). The ideas are those of any CRT filter (a beam per
scanline, a triad mask, a barrel distortion); the code is written for this project, it is not a port of a shader of another licence (CRT-Royale, for instance, is GPL). The proportions of the picture are
always kept, with black bars where the window has another shape. It changes only what is displayed, never the game itself. The settings are `crt`, `crt_scanlines`, `crt_mask` and `crt_curve` in `tmnt.ini`.

### Large view

In a level the game scrolls the picture 4 lines down, so the first 4 lines of the screen show the row above the map, which is not there: the PPU reads the
attribute table as if it were tiles (rows 30 and 31), and a band of random tiles appears at the top (grey blocks on the water, little boxes in a sewer). A
TV of the time hid those lines in its overscan, and the port shows them like Mesen does. The L key (or `--large`) replaces them, without cutting the
picture: with the row of the level that is really above the screen when the map has one (the game's own row drawing is run on a copy of the state to get
it, at the vertical scrolls of the buildings for instance), and with the backdrop colour (black in the sewers) when it has not (the top of the map, the
rooms seen from the side, the title screens). It changes only what is displayed: the game's memory, the replays and the validation are the same, and the
replay tool keeps the NES picture. About 98 % of the frames that have this band are of the second kind.
The same rebuild (the game's row drawing on a copy, read from the PPU scroll registers) also replaces what the video memory holds out of date: the three
first rows of the picture (the game scrolls first and draws the new row later; palettes arrive late), and the columns at the left and right edges, which the
game draws only from 8 pixels beyond the left edge: the mask of the 8 left pixels and the column of black sprites at the right, which hide them on a TV, are
not drawn in the large view.

### Sprite flicker

The NES draws at most 8 sprites per line, and the game changes at every frame which ones are kept, so that no character vanishes for good: on a crowded line,
parts of the characters blink. The port does the same, as the original does. The F key (or `--no-flicker`) draws all the sprites of a line instead. It
changes only what is displayed: the game's memory and the replays are the same, and the replay tool keeps the 8 per line. Over the reference game and the TAS,
the line limit drops sprites in about a quarter of the frames (counting the transparent parts of the sprites); the budget of 64 sprites per frame, which this
does not remove, is reached in less than 0.5 % of them.

### Hit boxes

The H key draws the boxes that the game's collision routine works with, over the picture (nothing in the game changes): green = the turtle's body,
yellow = its weapon, red = enemies and their shots, grey = an active entity that the game did not test this frame, white (thicker) = a pair that touches,
magenta = a box that wraps around the edge of the screen (the game compares such boxes in an odd way). The boxes are computed with the game's own formula
(and checked against the values the game computes each time it tests a collision, which it does every other frame) and drawn with the sprites they belong to.

The seaweed of the dam level is not an entity: it is read from the collision map of the level (one class per 16x16 tile) at a few points around the swimming
turtle. So the same display also tints the tiles of the map that hurt (orange: seaweed, -1 health block) or, in the swimming zone, kill (red: deadly seaweed),
and marks the points of the turtle where the map is read (cyan crosses): the game does not test the turtle against the scenery with a box but with such
points, so its "scenery box" is not its hit box (the green one, the box enemies hit). Seen from the side, there are points at the feet (a few pixels below
the bottom of the green box), the head and the sides; seen from above (the streets), only one point in the direction of the walk (two on each side for the
van). As the map is made of 16x16 tiles, the tinted area is a little larger than the drawing.
The same map gives the scenery: the outline of the solid parts (floors, walls, platforms, blocks) is drawn in a sober grey, and in a lighter grey the ladders
and the conveyor belts (the doors in the streets). Only the classes of the map whose meaning is known are drawn.

### Fixes

The port plays the original game. `FIXES.md` lists the corrections of the original that exist, each with its evidence and its effect on the TAS. They are off
by default; the J key (or `--fixes`) switches them on, and the window title shows when they are on.

The spawn mask (key S, `data/spawn_mask.txt`) is edited with the spawn editor, a small local web tool (`tools/spawn_editor/`, `python run.py`, needs Python 3 and Pillow, and
your own ROM in `rom/`): it draws the levels and the enemies from your ROM, so what it generates (`build/`) must never be published.

### 3D view

`src/view3d.c` draws the finished picture of the game from a tilted camera, with its own software rasterizer (textured quads and a depth buffer, no GPU). It only reads
the game: the replays and the 2D pictures are the same with it. Everything it shows comes from the user's ROM at run time.

- **Layers.** `ppu_render` writes apart the background and one plane of sprites per entity; `DrawSprites` says which entity each sprite slot belongs to. The sprites
  stand upright in the scene, at the height of the ground under their entity.
- **Streets** (top view). `data/view3d_1.txt` to `view3d_5.txt` say, for each 32x32 cell of the level's map, what its sixteen 8x8 squares are: ground, water, hole, roof,
  facade, tree, low wall, block or cliff (a wall that drops; no table uses it: the wall of the dam looks better flat, as drawn). `python tools/view3d_editor/run.py` edits them. A level without a table gets a relief taken from the
  collision map. The tables are read again each time the 3D view is switched on.
- **Relief of the characters** (`view3d_relief`, 0 to 100, 100 by default, 0 = flat cut-outs). The sprites are voxels: the front face is the sprite as it is, and along
  the edge of the silhouette each pixel goes back into a side of its own colour (of the colour just inside, for the black outline), darker towards the back (in the streets, seen from above, one dark shade: a gradient looked like a blur).
- **Around the screen.** The atmosphere is computed on the 256x240 screen only: what is around it takes the light that the screen has along its nearest edge.
- **Fog** (`view3d_fog`, 0 to 100, 100 by default). The enemies appear at the edges of the screen: a light mist thickens
  from a few pixels inside the screen to just outside it, over the background, the characters (but the turtle of the player) and the front effects, and hides what is left of the join.
- **Indoor scenes** (side view). The collision map says what each square becomes: walls, belts and sewer water come out to the front; ladders, posts, the rope, spikes
  and seaweed are cut out of the background and stood in the plane of the characters.
- **Beyond the screen.** `src/surround.c` decodes the level's map around the picture (blocks, cells, tiles, palettes), shaded to black away from the screen. Where that
  map is not what the picture shows (the arena of the Technodrome), only the screen is drawn. There are no enemies out there: the game has none.
- **Camera.** `view3d`, `view3d_tilt`, `view3d_turn` and `view3d_zoom` in `tmnt.ini` (0 to 100, 50 = the normal view). Nearer than 50, the zoom follows the turtle.

**Threads.** The triangles are queued, then filled on the threads of `parallel.c`: each has its own lines of the picture and takes the triangles in order, so the
picture is the one of a single thread. The textures, the surroundings and the clearing of the buffers are shared out by lines too.

**Cost on a Steam Deck** (1280x800 screen, so a 960x600 view; game mode, on battery): about 6 ms per 3D picture when measured flat out. In the game at its normal
pace the processor runs slower between two pictures. On the first two minutes of the reference game:

| Settings | Images per second | Work per picture |
|---|---|---|
| 2D, atmosphere and CRT | 60.0 | 5.6 ms |
| 3D | 60.0 | 8.2 ms |
| 3D and CRT | 60.0 | 11.5 ms |
| 3D and atmosphere | 59.7 | 11.6 ms |
| 3D, atmosphere and CRT | 59.5 (57.8 in the worst 10 s) | 12.8 ms |

The last line is measured over four minutes, with the fallback of the CRT filter: when the work of a frame stays over 14.5 ms, the filter of the 3D view is drawn at
half the size of the window, which stretches it (softer, without the phosphor dots), until the full size fits again. It changed three times in those four minutes.
Without the fallback: 57 to 58 images per second, 54.6 in the worst 10 s. `TMNT_FRAMELOG` notes each change.

The pictures can be written by the replay tool
(`TMNT_VIEW3D=1`, with `TMNT_VIEW3D_FX`, `TMNT_VIEW3D_CRT`, `TMNT_VIEW3D_TIME`, `TMNT_VIEW3D_CAM=tilt,turn,zoom`, `TMNT_VIEW3D_RELIEF=0..100`, `TMNT_VIEW3D_FOLD`,
`TMNT_HITBOX`).

## Tests

- `bash tools/smoke_test.sh` : tests that need no ROM (usage, refusal of a wrong ROM, help screen when the ROM is missing). They run in the CI.
- `bash tools/ref_run_check.sh` : replays the reference game in `tests/reference_game` (inputs recorded from a complete game) and compares the screens, the
  palettes, the sound and the APU writes with the fingerprints (hashes) of the original trace. Needs the European ROM as `rom/tmnt_eu.nes`.
- `bash tools/format_c.sh --check` : formatting (clang-format, style in `.clang-format`; `bash tools/format_c.sh` fixes it).

## Layout

    build.py               builds everything (MSVC on Windows, gcc + SDL2 on Linux)
    src/                   the port (C11)
      frontend.c           the game executable: ROM search, 60 frames per second loop, snapshots, cheats
      platform_win.c       window, sound and pad on Windows (GDI, waveOut, XInput)
      platform_sdl.c       the same with SDL2 (Linux)
      replay_main.c        the windowless replay tool
      rom.c                the only way the game data is read (European or American release)
      menu.c ui.c          the menu (comic-book pages) and its software renderer (stb_truetype, stb_image in third_party/)
      options.c            the list of options (editions, extras, keys...) and tmnt.ini
      crt.c                the CRT filter (scanlines, mask, glow, curvature), drawn by the processor
      view3d*.c surround.c the 3D view, its street tables and the scenery around the screen
      ppu.c apu.c nmi.c    the NES hardware and the console's frame loop
      player/ enemies/     the player, the enemies and the bosses (one file per enemy or family)
      scenes/ stage_play/  cutscenes, level play, spawns, objects
      ram_map.h            names of the RAM variables
    images/                screenshots of the menu for this file (the game's logo is blurred in them)
    tests/reference_game/  recorded inputs of the reference game and fingerprints of its original trace
    data/                  data that comes with the game: spawn_mask.txt, view3d_*.txt, fonts/ and ui/ of the menu (read from the folder next to the executable)
    tools/                 formatting and tests; spawn_editor/ and view3d_editor/ are the editors of the spawn mask and of the 3D street tables

Comments in the code give the address of the original 6502 routine each function comes from (for instance `B5 $8907` = bank 5, address `$8907`).

## Build

Windows (Visual Studio Build Tools, Python 3):

    python build.py

Linux (gcc, SDL2, Python 3):

    sudo apt-get install build-essential libsdl2-dev pkg-config
    python3 build.py

This produces `build/tmnt` (the game) and `build/tmnt_replay` (a windowless replay tool used by the tests).
`python build.py --replay-only` builds the replay tool without SDL2, `--clean` / `--rebuild` clean the build folder.

## Keys and command line

All the keys of the game (the pad keys can be changed in the menu; a key that the pad uses loses its shortcut):

| Key | Action |
|---|---|
| Arrows | d-pad |
| Z or W | B (attack) |
| X | A (jump) |
| Enter | Start |
| Tab / right Shift | Select (change weapon, leave the van) |
| Esc | the menu over the frozen game; Esc again goes back to the game |
| M / P | sound off / pause |
| F5 / F9 / F10 | restart / rewind (a snapshot every 10 s) / debug capture |
| F11 | fullscreen on / off |
| I | invincibility cheat |
| H | show / hide the hit boxes (see below) |
| J | switch the fixes on / off (see `FIXES.md`) |
| E | switch the water fixes (dam level) on / off (see `FIXES.md`) |
| C | switch the camera fix on / off: the camera catches up with the turtle (see `FIXES.md`) |
| S | switch the spawn mask on / off: the enemy spawns cut by `data/spawn_mask.txt` (the Whole Pizza edition; only the spawns to come, see `FIXES.md`) |
| R | switch the balance options on / off: more damage for Leonardo, Raphael and Michelangelo and a longer reach for Raphael (see `FIXES.md`) |
| F | remove the sprite flicker (see below) |
| L | large view: no random tiles at the top of the screen (see below) |
| V | 3D view on / off (see below); the mouse turns its camera |

Options: `--level2` ... `--level6` start directly in a level, `--state file` starts from a state saved by F10 (`tmnt_capture_N.state`) with the same version of the game (a development help), `--level2-water` starts in the water of the dam of level 2 (a development shortcut: the game plays the recorded inputs of `data/level2_water.txt`, from the title to the first frame of the swim, at once and with nothing shown, with the Whole Pizza options off, then hands the pad over; it needs the `data` folder), `--invincible`, `--hitbox` (hit boxes shown from the start), `--fixes` (the fixes of `FIXES.md` on from the start), `--water-fixes` (the water ones), `--camera-fix` (the camera one), `--balance` (the balance options on from the start), `--spawn-mask [file]` (the spawn mask on from the start; alone, it uses the `data/spawn_mask.txt` that comes with the game, in a `data` folder next to the executable like the `rom` folder; see `FIXES.md`), `--no-flicker` (no sprite flicker from the start), `--large` (large view from the start), `--no-menu` (no launcher), `--blur-logo` (the game's logo shown in the menu is blurred beyond recognition: for screenshots), `--input file` (plays the pad
from a file of `first last mask` ranges instead of the keyboard), `--dump N name` (windowless: writes `name.bmp` and `name.wav` after N frames).

## Releases

The releases page has, for each version, `tmnt-<version>-windows-x64.zip` (contains `tmnt.exe` and the `data` folder with `spawn_mask.txt`) and `tmnt-<version>-linux-x64.tar.gz` (contains the
executable `tmnt`, which needs the SDL2 library: `sudo apt-get install libsdl2-2.0-0`). Unpack, put your ROM in the `rom` folder that is already next to the
executable (see below), start it. Every other build of the CI (`tmnt-dev-<commit>-...`) is only in the Actions tab, as an artifact of the workflow run.

A release is made by tagging a commit: `git tag v1.0.0 && git push origin v1.0.0`.
