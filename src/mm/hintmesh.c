/*
 * Hint mesh generation, ported from mousemaster's HintManager
 * (buildHintMesh, buildHints, hintKeySequence, hintKeySequenceLayout,
 * fixedSizeHintGrid, fitToAreaHintGrid, distributeTrueUniformly,
 * hintMeshCenter, selectHintKey).
 */

#include "hintmesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* mousemaster's parser defaults: layout-row-count / layout-column-count. */
#define DEFAULT_LAYOUT_ROWS 1000000
#define DEFAULT_LAYOUT_COLS 1

struct grid_geom {
	double x, y, w, h;
	int rows, cols;
};

static int mini(int a, int b)
{
	return a < b ? a : b;
}

static int maxi(int a, int b)
{
	return a > b ? a : b;
}

/*
 * If columnCount * cellWidth is 1898, spread the 1920 - 1898 = 22 pixels
 * across the cells.
 */
static void distribute_true_uniformly(int array_size, int true_count,
				      char *out)
{
	double step, position;
	int i;

	memset(out, 0, array_size);
	if (true_count <= 0)
		return;
	step = (double)array_size / true_count;
	position = 0.0;
	for (i = 0; i < true_count; i++) {
		out[(int)position] = 1;
		position += step;
	}
}

/* Integer cell sizes along one axis, summing exactly to round(extent). */
static int *cell_sizes(double extent, int count)
{
	int total = (int)lround(extent);
	int base = total / count;
	int leftover = total - base * count;
	char *dist;
	int *sizes;
	int i;

	dist = malloc(count);
	sizes = malloc(count * sizeof(int));
	if (!dist || !sizes) {
		free(dist);
		free(sizes);
		return NULL;
	}
	distribute_true_uniformly(count, leftover, dist);
	for (i = 0; i < count; i++)
		sizes[i] = base + dist[i];
	free(dist);
	return sizes;
}

/* fitToAreaHintGrid: rows x cols cells filling the area exactly. */
static void fit_grid_geom(const struct mm_hintgrid_spec *spec,
			  struct grid_geom *g)
{
	g->x = spec->x;
	g->y = spec->y;
	g->w = spec->w;
	g->h = spec->h;
	g->rows = spec->rows;
	g->cols = spec->cols;
}

/*
 * fixedSizeHintGrid: the cell count is the area divided by the cell size,
 * capped by the max counts; spare space smaller than one cell stretches
 * the cells, and the grid is centered on the area's center.
 */
static void fixed_grid_geom(const struct mm_hintgrid_spec *spec,
			    struct grid_geom *g)
{
	double cell_w = spec->cell_w;
	double cell_h = spec->cell_h;
	int max_rows = spec->rows > 0 ? spec->rows : 1000000;
	int max_cols = spec->cols > 0 ? spec->cols : 1000000;
	int rows = maxi(1, mini(max_rows, (int)(spec->h / cell_h)));
	int cols = maxi(1, mini(max_cols, (int)(spec->w / cell_w)));
	double mesh_w = cols * cell_w;
	double mesh_h = rows * cell_h;
	double spare_w = spec->w - mesh_w;
	double spare_h = spec->h - mesh_h;

	if (spare_w > 0 && (cols != max_cols || spare_w < cell_w))
		mesh_w = spec->w;
	if (spare_h > 0 && (rows != max_rows || spare_h < cell_h))
		mesh_h = spec->h;
	if (spec->h - mesh_h > 0 && spec->h - mesh_h < rows)
		mesh_h = spec->h;
	g->x = spec->x + spec->w / 2 - mesh_w / 2;
	g->y = spec->y + spec->h / 2 - mesh_h / 2;
	g->w = mesh_w;
	g->h = mesh_h;
	g->rows = rows;
	g->cols = cols;
}

/* hintKeySequenceLayout: where a cell sits in the prefix/suffix space. */
struct key_layout {
	int first, max_first, second, max_second;
	int one_one, one_two, two_one, two_two;
};

static void key_sequence_layout(int layout_row_oriented, int key_count,
				int column_index, int row_index,
				int big_column_count, int big_row_count,
				int layout_column_count, int layout_row_count,
				int begin_subgrid_index, int subgrid_count,
				int hint_count, struct key_layout *l)
{
	int three_or_four;

	if (layout_row_oriented) {
		int column_count = subgrid_count * layout_column_count;

		column_index += begin_subgrid_index * layout_column_count +
				row_index / layout_row_count *
					(big_column_count * layout_column_count);
		l->first = column_index / layout_column_count;
		l->max_first = (column_count - 1) / layout_column_count;
		l->second = column_index % layout_column_count +
			    row_index % layout_row_count * layout_column_count;
		l->max_second = layout_column_count - 1 +
				(layout_row_count - 1) * layout_column_count;
	} else {
		int row_count = subgrid_count * layout_row_count;

		row_index += begin_subgrid_index * layout_row_count +
			     column_index / layout_column_count *
				     (big_row_count * layout_row_count);
		l->first = row_index / layout_row_count;
		l->max_first = (row_count - 1) / layout_row_count;
		l->second = row_index % layout_row_count +
			    column_index % layout_column_count * layout_row_count;
		l->max_second = layout_row_count - 1 +
				(layout_column_count - 1) * layout_row_count;
	}
	l->one_one = l->max_first <= key_count - 1 &&
		     l->max_second <= key_count - 1;
	three_or_four = !l->one_one && hint_count >= 100 &&
			l->max_first <= key_count * key_count - 1 &&
			l->max_second <= key_count * key_count - 1;
	/* Length 3 if the row or column count fits one key. */
	l->one_two = three_or_four && l->max_first <= key_count - 1;
	l->two_one = three_or_four && l->max_second <= key_count - 1;
	/*
	 * No length 4 with a large alphabet: the hints would always start
	 * with the first key or two.
	 */
	l->two_two = three_or_four && key_count <= 6;
}

/*
 * hintKeySequence. prefix_mask accumulates the observed prefix lengths
 * (bit n = length n). Returns the label length, or -1 if it would not fit.
 */
static int hint_key_sequence(const int *keys, int key_count,
			     int row_key_offset, int hint_count,
			     int begin_subgrid_index, int subgrid_count,
			     int hint_index, int row_index, int column_index,
			     int row_count, int column_count,
			     int layout_row_count, int layout_column_count,
			     int layout_row_oriented, int *out_keys,
			     unsigned *prefix_mask)
{
	int big_column_count =
		(int)ceil((double)column_count / layout_column_count);
	int big_row_count = (int)ceil((double)row_count / layout_row_count);
	struct key_layout l;
	int second;
	int hint_length;
	int i;

	if (hint_count <= key_count) {
		out_keys[0] = keys[hint_index];
		return 1;
	}
	/*
	 * The label is (column prefix)(row suffix), so hints in one column
	 * share a prefix; with subgrids, a keyboard-shaped block of keys
	 * maps to a screen block.
	 */
	key_sequence_layout(layout_row_oriented, key_count, column_index,
			    row_index, big_column_count, big_row_count,
			    layout_column_count, layout_row_count,
			    begin_subgrid_index, subgrid_count, hint_count,
			    &l);
	/*
	 * The Java applies "% keyCount" before every branch, which folds a
	 * two-key suffix (oneTwo/twoTwo) onto its first keyCount values and
	 * duplicates labels; those branches need the rotation wrapped in
	 * keyCount^2 space instead.
	 */
	second = (l.second + row_key_offset) % key_count;
	if (l.one_one) {
		*prefix_mask |= 1u << 1;
		out_keys[0] = keys[l.first];
		out_keys[1] = keys[second];
		return 2;
	}
	if (l.one_two) {
		second = (l.second + row_key_offset) % (key_count * key_count);
		*prefix_mask |= 1u << 1;
		out_keys[0] = keys[l.first];
		out_keys[1] = keys[second / key_count];
		out_keys[2] = keys[second % key_count];
		return 3;
	}
	if (l.two_one) {
		*prefix_mask |= 1u << 2;
		out_keys[0] = keys[l.first / key_count];
		out_keys[1] = keys[l.first % key_count];
		out_keys[2] = keys[second];
		return 3;
	}
	if (l.two_two) { /* e.g. 6^4 = 1296 hints */
		second = (l.second + row_key_offset) % (key_count * key_count);
		*prefix_mask |= 1u << 2;
		out_keys[0] = keys[l.first / key_count];
		out_keys[1] = keys[l.first % key_count];
		out_keys[2] = keys[second / key_count];
		out_keys[3] = keys[second % key_count];
		return 4;
	}
	/*
	 * Give up on (column prefix)(row suffix); minimize the label
	 * length instead: base-keyCount digits of the hint index,
	 * least significant first.
	 */
	hint_length = maxi(1, (int)ceil(log(hint_count) / log(key_count)));
	if (hint_length > MM_HINT_MAX_KEYS)
		return -1;
	for (i = 0; i < hint_length; i++)
		out_keys[i] = keys[(int)fmod(hint_index / pow(key_count, i),
					     key_count)];
	return hint_length;
}

int mm_hintmesh_build(const struct mm_hintgrid_spec *grids, size_t n_grids,
		      const int *alphabet, int alphabet_n,
		      struct mm_hintmesh *out)
{
	struct grid_geom *geoms;
	struct mm_hint *hints;
	int layout_rows, layout_cols, layout_row_oriented, row_key_offset;
	int hint_count = 0;
	int subgrid_count = 0;
	int hint_index = 0;
	int begin_subgrid_index = 0;
	unsigned prefix_mask = 0;
	size_t g;

	if (!grids || !n_grids || !alphabet || alphabet_n < 2 || !out)
		return -1;
	geoms = malloc(n_grids * sizeof(*geoms));
	if (!geoms)
		return -1;
	for (g = 0; g < n_grids; g++) {
		const struct mm_hintgrid_spec *spec = &grids[g];

		if (spec->cell_w > 0 && spec->cell_h > 0) {
			fixed_grid_geom(spec, &geoms[g]);
		} else {
			if (spec->rows <= 0 || spec->cols <= 0) {
				free(geoms);
				return -1;
			}
			fit_grid_geom(spec, &geoms[g]);
		}
		hint_count += geoms[g].rows * geoms[g].cols;
	}

	/* The first grid's layout, clamped to its size, applies to all. */
	layout_rows = mini(geoms[0].rows, grids[0].layout_rows > 0 ?
					  grids[0].layout_rows :
					  DEFAULT_LAYOUT_ROWS);
	layout_cols = mini(geoms[0].cols, grids[0].layout_cols > 0 ?
					  grids[0].layout_cols :
					  DEFAULT_LAYOUT_COLS);
	layout_row_oriented = grids[0].layout_row_oriented;
	row_key_offset = grids[0].row_key_offset;
	for (g = 0; g < n_grids; g++)
		subgrid_count +=
			(int)ceil((double)geoms[g].rows / layout_rows) *
			(int)ceil((double)geoms[g].cols / layout_cols);

	hints = malloc(hint_count * sizeof(*hints));
	if (!hints) {
		free(geoms);
		return -1;
	}
	for (g = 0; g < n_grids; g++) {
		const struct grid_geom *geom = &geoms[g];
		int *col_w = cell_sizes(geom->w, geom->cols);
		int *row_h = cell_sizes(geom->h, geom->rows);
		double row_offset = 0;
		int row, col;

		if (!col_w || !row_h) {
			free(col_w);
			free(row_h);
			free(hints);
			free(geoms);
			return -1;
		}
		for (row = 0; row < geom->rows; row++) {
			double col_offset = 0;

			for (col = 0; col < geom->cols; col++) {
				struct mm_hint *hint = &hints[hint_index];

				hint->n_keys = hint_key_sequence(
					alphabet, alphabet_n, row_key_offset,
					hint_count, begin_subgrid_index,
					subgrid_count, hint_index, row, col,
					geom->rows, geom->cols, layout_rows,
					layout_cols, layout_row_oriented,
					hint->keys, &prefix_mask);
				if (hint->n_keys < 0) {
					free(col_w);
					free(row_h);
					free(hints);
					free(geoms);
					return -1;
				}
				hint->w = col_w[col];
				hint->h = row_h[row];
				hint->cx = geom->x + col_offset +
					   col_w[col] / 2.0;
				hint->cy = geom->y + row_offset +
					   row_h[row] / 2.0;
				hint_index++;
				col_offset += col_w[col];
			}
			row_offset += row_h[row];
		}
		begin_subgrid_index +=
			(int)ceil((double)geom->rows / layout_rows) *
			(int)ceil((double)geom->cols / layout_cols);
		free(col_w);
		free(row_h);
	}
	free(geoms);

	out->hints = hints;
	out->n = hint_count;
	/* A single observed prefix length, as in HintMeshBuilder, else -1. */
	if (prefix_mask && !(prefix_mask & (prefix_mask - 1))) {
		int len = 0;

		while (!(prefix_mask & (1u << len)))
			len++;
		out->prefix_len = len;
	} else {
		out->prefix_len = -1;
	}
	return 0;
}

static int hint_starts_with(const struct mm_hint *hint, const int *typed,
			    int n_typed)
{
	int i;

	if (hint->n_keys < n_typed)
		return 0;
	for (i = 0; i < n_typed; i++)
		if (hint->keys[i] != typed[i])
			return 0;
	return 1;
}

int mm_hintmesh_select(const struct mm_hintmesh *mesh, const int *typed,
		       int n_typed, int *selected_index, size_t *surviving,
		       size_t *n_surviving, double *centroid_x,
		       double *centroid_y)
{
	size_t count = 0;
	double sum_x = 0;
	double sum_y = 0;
	int exact = -1;
	size_t i;

	if (!mesh || n_typed < 0 || (n_typed > 0 && !typed))
		return -1;
	/*
	 * One scan, mirroring both selectHintKey's match search and
	 * hintMeshCenter: it stops at an exact match, so the centroid of
	 * a full label is that hint's center.
	 */
	for (i = 0; i < mesh->n; i++) {
		const struct mm_hint *hint = &mesh->hints[i];

		if (!hint_starts_with(hint, typed, n_typed))
			continue;
		if (surviving)
			surviving[count] = i;
		count++;
		sum_x += hint->cx;
		sum_y += hint->cy;
		if (hint->n_keys == n_typed) {
			exact = (int)i;
			break;
		}
	}
	if (selected_index)
		*selected_index = exact;
	if (n_surviving)
		*n_surviving = count;
	if (centroid_x)
		*centroid_x = sum_x / (count == 0 ? mesh->n : count);
	if (centroid_y)
		*centroid_y = sum_y / (count == 0 ? mesh->n : count);
	if (!count)
		return MM_HINT_NO_MATCH;
	return exact >= 0 ? MM_HINT_SELECTED : MM_HINT_FILTERED;
}

void mm_hintmesh_free(struct mm_hintmesh *mesh)
{
	if (!mesh)
		return;
	free(mesh->hints);
	mesh->hints = NULL;
	mesh->n = 0;
}
