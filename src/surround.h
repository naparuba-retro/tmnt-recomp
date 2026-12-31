/* The map around the picture, for the 3D view: the tiles and the collision classes of the level data, read from the ROM and from the pointers the game
 * set for the level (nothing is written). Map coordinates are those of the game's camera: the pixel (x, y) of the picture is at (camera x + x,
 * camera y + y - 4) in the levels. */
#ifndef SURROUND_H
#define SURROUND_H
#include <stdint.h>

typedef struct Game Game;

#define SURROUND_OUTSIDE 0xFF /* no map there */

/* The NES colour index of the w x h pixels of the map from (x, y), SURROUND_OUTSIDE where the level has no map. */
void surround_colours(Game *g, int x, int y, int w, int h, uint8_t *out);

/* The collision class of the map at (x, y), as the game records it in its collision map when it draws the tile: 0 outside the map. */
uint8_t surround_class(Game *g, int x, int y);

#endif
