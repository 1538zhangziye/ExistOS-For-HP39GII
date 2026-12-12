#pragma once

#include <stdint.h>

// UI and worker exchange a copy via the VARS mailbox. No borrowed Giac
// objects or pointers to the editor survive a popup close.
enum CalcGridCommand : uint8_t { GRID_INDEX, GRID_READ, GRID_SAVE, GRID_CLEAR };
enum CalcGridError : uint8_t {
    GRID_OK, GRID_BAD_SHAPE, GRID_BAD_CELL, GRID_TOO_LONG, GRID_IO, GRID_CANCELLED
};

struct CalcGrid {
    CalcGridCommand cmd;
    bool matrix;
    uint8_t slot, rows, cols;
    CalcGridError error;
    // 0 empty, 255 incompatible, otherwise rows*8+cols or list length.
    uint8_t sizes[9];
    char cells[25][16];

    char *cell(int row, int col) { return cells[matrix ? 5*row + col : row]; }
    void name(char out[3]) const {
        out[0] = matrix ? 'M' : 'L';
        out[1] = '1' + slot;
        out[2] = 0;
    }
};
