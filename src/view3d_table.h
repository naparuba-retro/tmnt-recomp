/* The tables of shapes of the 3D view (data/view3d_N.txt, written by tools/view3d_editor): for each 32x32 cell of the map of a street, what each of its 16
 * squares of 8x8 pixels is. Display only, outside `Game`. */
#ifndef VIEW3D_TABLE_H
#define VIEW3D_TABLE_H
#include <stdint.h>

#define VIEW3D_TABLES 5 /* the streets of the levels 1 to 5 (the level 6 has none) */

/* Reads data_dir/view3d_1.txt to view3d_5.txt, forgetting what was read before. Returns the number of files read. */
int view3d_tables_load(const char *data_dir);

/* The 16 letters of a cell (row by row), or NULL when the table of the area has nothing for it. `area` is 0 to 4. */
const char *view3d_table_cell(int area, uint8_t cell);

/* The height of a building: a percentage of the height of its facade on the picture, and at most so many pixels. 0 for both when the area has no table. */
int view3d_table_scale(int area);
int view3d_table_max(int area);

#endif
