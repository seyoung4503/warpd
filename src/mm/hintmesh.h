/*
 * Hint mesh generation, label assignment and prefix filtering,
 * mirroring mousemaster's HintManager (buildHintMesh / hintKeySequence /
 * selectHintKey / unselectHintKey). Pure geometry and logic: no drawing,
 * no OS calls.
 *
 * Labels are sequences of key ids taken from a caller-supplied selection
 * alphabet. With the default subgrid layout, a label is
 * (column prefix)(row suffix), so a typed prefix narrows the mesh to a
 * column band.
 */

#ifndef MM_HINTMESH_H
#define MM_HINTMESH_H

#include <stddef.h>

#define MM_HINT_MAX_KEYS 8

struct mm_hint {
	double cx, cy; /* cell center */
	double w, h;   /* cell size */
	int keys[MM_HINT_MAX_KEYS]; /* key ids from the selection alphabet */
	int n_keys;
};

struct mm_hintmesh {
	struct mm_hint *hints;
	size_t n;
	int prefix_len; /* -1 when labels have mixed prefix lengths */
};

/*
 * One grid over a source rectangle. Several specs build one mesh sharing
 * a single label space (mousemaster's all-screens multi-grid).
 *
 * cell_w/cell_h = 0 selects fit-to-area sizing: exactly rows x cols cells
 * filling the rectangle. Nonzero selects fixed sizing: the cell count is
 * the area divided by the cell size, capped by rows/cols (<= 0: uncapped),
 * and the grid is centered on the rectangle's center, stretched to fill it
 * when the spare space is smaller than one cell.
 *
 * layout_rows x layout_cols is the subgrid: the block of cells sharing a
 * label prefix. <= 0 selects the mousemaster defaults (a huge row count
 * and a single column: one prefix per column). layout_row_oriented
 * nonzero numbers subgrids across rows (the mousemaster default), zero
 * down columns. row_key_offset rotates the suffix alphabet. Only the
 * first spec's layout fields and row_key_offset are read; the layout is
 * clamped to the first grid's row/column counts, as in mousemaster.
 */
struct mm_hintgrid_spec {
	double x, y, w, h;
	int rows, cols;
	double cell_w, cell_h;
	int layout_rows, layout_cols, layout_row_oriented, row_key_offset;
};

/*
 * Builds the mesh. Leftover pixels are spread across the cells so that
 * two cells in one grid differ by at most 1px and the sizes sum exactly
 * to the (rounded) grid extent. Returns 0, or -1 on invalid input or a
 * label longer than MM_HINT_MAX_KEYS.
 */
int mm_hintmesh_build(const struct mm_hintgrid_spec *grids, size_t n_grids,
		      const int *alphabet, int alphabet_n,
		      struct mm_hintmesh *out);

#define MM_HINT_NO_MATCH 0 /* no hint starts with the prefix: no-op */
#define MM_HINT_FILTERED 1 /* mesh narrowed to the surviving hints */
#define MM_HINT_SELECTED 2 /* exactly one hint's full label was typed */

/*
 * Resolves a typed key sequence against the mesh. Stateless: the caller
 * appends a key and calls again (keeping the old sequence on
 * MM_HINT_NO_MATCH), and undo pops one key and calls again.
 *
 * selected_index receives the matched hint's index, or -1.
 * surviving (caller-allocated, mesh->n entries) receives the indices of
 * hints starting with the prefix, n_surviving their count; the scan
 * stops at an exact match, as in mousemaster.
 * centroid_x/centroid_y receive the mean center of the surviving hints
 * (mouse-follows-hint-grid-center). Every out pointer may be NULL.
 * Returns one of the MM_HINT_* results above, or -1 on invalid input.
 */
int mm_hintmesh_select(const struct mm_hintmesh *mesh, const int *typed,
		       int n_typed, int *selected_index, size_t *surviving,
		       size_t *n_surviving, double *centroid_x,
		       double *centroid_y);

void mm_hintmesh_free(struct mm_hintmesh *mesh);

#endif
