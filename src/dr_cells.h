#ifndef DR_CELLS_H
#define DR_CELLS_H
#include "dr_mesh.h"

#ifdef _WIN32
enum { DR_CELL_COLUMNS=24, DR_CELL_ROWS=16 };
#else
/* Finer bounds keep distant terrain out of the handheld's narrow viewport. */
enum { DR_CELL_COLUMNS=72, DR_CELL_ROWS=48 };
#endif
enum { DR_CELL_MAX=DR_CELL_COLUMNS*DR_CELL_ROWS };
typedef struct dr_range { u32 First, Count; } dr_range; /* Index units. */
typedef struct dr_cell
{
    dr_v3 Min, Max;
    dr_range Range;
} dr_cell;
typedef struct dr_cells
{
    dr_cell Cells[DR_CELL_MAX];
    u32 Count;
} dr_cells;

#ifdef __cplusplus
extern "C" {
#endif

/* For a single opaque static triangle list. Reorders indices before upload.
   Failure leaves the mesh unchanged and the cell list empty. */
u32 DrCellsBuild(dr_cells *C, dr_mesh *M);
/* One call per orthographic pass. Returns the number of merged draw ranges. */
u32 DrCellsVisible(const dr_cells *C, dr_m4 VP, dr_range Out[DR_CELL_MAX]);
#ifdef __cplusplus
}
#endif
#endif
