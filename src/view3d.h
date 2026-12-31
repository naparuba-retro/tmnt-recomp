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

/* Draws the game's current picture into out (w x h, 0xRRGGBB). `palette` gives the colour of the 64 NES indices. */
void view3d_render(Game *g, const uint32_t *palette, uint32_t *out, int w, int h);

#endif
