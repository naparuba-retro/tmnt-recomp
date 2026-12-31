/* 3D view (key V): display only. The picture of the game is shown from a tilted camera: the background lies on the ground, the parts of the map that block the
 * walk are raised, and the sprites, their pixels unchanged, stand upright. Everything comes from the user's ROM at run time; the game state is not touched. */
#ifndef VIEW3D_H
#define VIEW3D_H
#include <stdint.h>

typedef struct Game Game;

/* Whose sprite is in each slot of the sprite buffer. DrawSprites (nmi.c) says it as it fills the buffer, and the OAM DMA makes it the one of the picture, so
 * it follows the sprites exactly. It is kept outside `Game`: nothing of the game reads it. 0 to 15: an entity. */
#define VIEW3D_HUD 16  /* health bar: drawn flat over the view */
#define VIEW3D_MASK 17 /* the black sprites that hide the right edge of the picture: not drawn */
#define VIEW3D_GROUPS 18
void view3d_sprite_owner(int slot, int owner);
void view3d_entity_at(int entity, uint8_t x, uint8_t y); /* where the entity was when its sprites were built */
void view3d_oam_dma(void);

extern const uint32_t NES_PALETTE[64]; /* the colour of the 64 NES indices */

/* The mouse dragged by (dx, dy) pixels over the view turns the camera (the streets and the rooms have each their own). */
void view3d_drag(int dx, int dy);

/* The camera of the menu: each from 0 to 100, 50 = the normal view. A change of tilt or turn forgets what the mouse has done. */
void view3d_set_camera(int tilt, int turn, int zoom);

/* How deep the characters are, 0 to 100: their pixels stretch back like voxels. 0 = flat cut-outs, 100 = the deepest (the default). */
void view3d_set_relief(int percent);
/* How thick the fog is around the screen of the console, 0 to 100 (0: none). */
void view3d_set_fog(int percent);

/* How far the view has unfolded, for the passage between 2D and 3D: 0 = seen straight on and without depth, like the 2D picture, 1 = the 3D view (the
 * default). */
void view3d_set_fold(float fold);

typedef void (*ViewFront)(Game *g, uint32_t *picture);

/* Draws the game's current picture into out (w x h, 0xRRGGBB). `palette` gives the colour of the 64 NES indices. `shown` is the finished 2D picture
 * (256x240, with the atmosphere), whose colours the relief takes, or NULL for the plain colours; `words` is the same with the words of the blows on it, or
 * NULL. `front` draws the effects that stand in front of the characters (they must not be in `shown`), or NULL. With the large view (key L) the view is as wide as the whole picture. 1 = the picture is one that is shown flat (title, pause, messages). */
int view3d_render(Game *g, const uint32_t *palette, const uint32_t *shown, const uint32_t *words, ViewFront front, uint32_t *out, int w, int h);

#endif
