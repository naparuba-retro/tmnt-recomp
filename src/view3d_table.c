/* The tables of shapes of the 3D view, see view3d_table.h. */
#include <stdio.h>
#include <string.h>
#include "view3d_table.h"

static struct {
    int scale, max; /* 0: no table */
    char cells[256][16];
} tables[VIEW3D_TABLES];

static int number(const char *s) {
    int v = 0;
    for (; *s >= '0' && *s <= '9' && v < 1000; s++) {
        v = v * 10 + (*s - '0');
    }
    return v;
}

static int hex(const char *s) {
    int v = 0;
    for (; *s; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : -1;
        if (d < 0 || v > 255) {
            return -1;
        }
        v = v * 16 + d;
    }
    return v > 255 ? -1 : v;
}

static void read_line(int area, char *line) {
    char *word[7];
    int n = 0;
    for (char *w = strtok(line, " \t\r\n"); w && n < 7; w = strtok(NULL, " \t\r\n")) {
        word[n++] = w;
    }
    if (n == 2 && !strcmp(word[0], "scale")) {
        tables[area].scale = number(word[1]) > 200 ? 200 : number(word[1]);
    } else if (n == 2 && !strcmp(word[0], "max")) {
        tables[area].max = number(word[1]) > 64 ? 64 : number(word[1]);
    } else if (n == 6 && !strcmp(word[0], "cell") && hex(word[1]) >= 0) {
        char shapes[16];
        for (int row = 0; row < 4; row++) {
            if (strlen(word[2 + row]) != 4 || strspn(word[2 + row], ".WHRFTLBC") != 4) {
                return;
            }
            memcpy(shapes + row * 4, word[2 + row], 4);
        }
        memcpy(tables[area].cells[hex(word[1])], shapes, 16);
    }
}

int view3d_tables_load(const char *data_dir) {
    int files = 0;
    memset(tables, 0, sizeof tables);
    for (int area = 0; area < VIEW3D_TABLES; area++) {
        char path[1300], line[200];
        snprintf(path, sizeof path, "%s/view3d_%d.txt", data_dir, area + 1);
        FILE *f = fopen(path, "r");
        if (!f) {
            continue;
        }
        files++;
        tables[area].scale = 50;
        tables[area].max = 24;
        while (fgets(line, sizeof line, f)) {
            if (line[0] != '#') {
                read_line(area, line);
            }
        }
        fclose(f);
    }
    return files;
}

const char *view3d_table_cell(int area, uint8_t cell) {
    if (area < 0 || area >= VIEW3D_TABLES || !tables[area].cells[cell][0]) {
        return NULL;
    }
    return tables[area].cells[cell];
}

int view3d_table_scale(int area) {
    return area < 0 || area >= VIEW3D_TABLES ? 0 : tables[area].scale;
}

int view3d_table_max(int area) {
    return area < 0 || area >= VIEW3D_TABLES ? 0 : tables[area].max;
}
