/*
 * Hint mesh tests: hint counts, label uniqueness, the label-length rules
 * of mousemaster's hintKeySequence/hintKeySequenceLayout, the
 * column-prefix property, leftover-pixel distribution, selection and
 * prefix filtering, and the shared label space of multiple sub-grids.
 */

#include "../../src/mm/hintmesh.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define ASSERT(cond)							\
	do {								\
		if (!(cond)) {						\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			       #cond);					\
			failures++;					\
		}							\
	} while (0)

#define ASSERT_NEAR(a, b) ASSERT(fabs((a) - (b)) < 1e-9)

static int alphabet[64];

static void init_alphabet(void)
{
	int i;

	for (i = 0; i < 64; i++)
		alphabet[i] = i;
}

static struct mm_hintgrid_spec fit_spec(double w, double h, int rows,
					int cols)
{
	struct mm_hintgrid_spec spec = {0};

	spec.w = w;
	spec.h = h;
	spec.rows = rows;
	spec.cols = cols;
	spec.layout_row_oriented = 1;
	return spec;
}

static int labels_unique(const struct mm_hintmesh *mesh)
{
	size_t i, j;

	for (i = 0; i < mesh->n; i++)
		for (j = i + 1; j < mesh->n; j++) {
			const struct mm_hint *a = &mesh->hints[i];
			const struct mm_hint *b = &mesh->hints[j];

			if (a->n_keys == b->n_keys &&
			    !memcmp(a->keys, b->keys,
				    a->n_keys * sizeof(int)))
				return 0;
		}
	return 1;
}

static int labels_all_length(const struct mm_hintmesh *mesh, int len)
{
	size_t i;

	for (i = 0; i < mesh->n; i++)
		if (mesh->hints[i].n_keys != len)
			return 0;
	return 1;
}

/*
 * All hints sharing a label's first prefix_len keys must form one
 * contiguous vertical band (one column, under the default layout).
 */
static int prefix_is_column_band(const struct mm_hintmesh *mesh,
				 int prefix_len)
{
	size_t i, j;

	for (i = 0; i < mesh->n; i++)
		for (j = i + 1; j < mesh->n; j++) {
			const struct mm_hint *a = &mesh->hints[i];
			const struct mm_hint *b = &mesh->hints[j];

			if (memcmp(a->keys, b->keys,
				   prefix_len * sizeof(int)))
				continue;
			if (fabs(a->cx - b->cx) > 1e-9)
				return 0;
		}
	return 1;
}

/* 26x26 fit grid, 26 keys: oneOne labels, column prefix, pixel sums. */
static void test_one_one_grid(void)
{
	struct mm_hintgrid_spec spec = fit_spec(1920, 1080, 26, 26);
	struct mm_hintmesh mesh;
	int r, c;
	double sum_w = 0, sum_h = 0;
	double min_w = 1e9, max_w = 0;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 26, &mesh) == 0);
	ASSERT(mesh.n == 676);
	ASSERT(mesh.prefix_len == 1);
	ASSERT(labels_all_length(&mesh, 2));
	ASSERT(labels_unique(&mesh));
	ASSERT(prefix_is_column_band(&mesh, 1));
	for (r = 0; r < 26; r++)
		for (c = 0; c < 26; c++) {
			const struct mm_hint *hint = &mesh.hints[r * 26 + c];

			ASSERT(hint->keys[0] == c);
			ASSERT(hint->keys[1] == r);
		}
	/* Leftover pixels: 1920 = 26*73 + 22, 1080 = 26*41 + 14. */
	for (c = 0; c < 26; c++) {
		const struct mm_hint *hint = &mesh.hints[c];

		sum_w += hint->w;
		if (hint->w < min_w)
			min_w = hint->w;
		if (hint->w > max_w)
			max_w = hint->w;
		ASSERT(hint->w == 73 || hint->w == 74);
	}
	for (r = 0; r < 26; r++) {
		const struct mm_hint *hint = &mesh.hints[r * 26];

		sum_h += hint->h;
		ASSERT(hint->h == 41 || hint->h == 42);
	}
	ASSERT_NEAR(sum_w, 1920);
	ASSERT_NEAR(sum_h, 1080);
	ASSERT(max_w - min_w <= 1);
	/* Cells tile the area: each center is offset + half the cell. */
	ASSERT_NEAR(mesh.hints[0].cx, mesh.hints[0].w / 2);
	ASSERT_NEAR(mesh.hints[25].cx, 1920 - mesh.hints[25].w / 2);
	mm_hintmesh_free(&mesh);
}

/* Selection: full label, prefix filter, unknown key, undo, centroid. */
static void test_selection(void)
{
	struct mm_hintgrid_spec spec = fit_spec(1920, 1080, 26, 26);
	struct mm_hintmesh mesh;
	size_t *surviving;
	size_t n_surviving;
	int selected;
	double cx, cy;
	int typed[4];
	size_t i;
	double want_cx = 0, want_cy = 0;
	size_t want_n = 0;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 26, &mesh) == 0);
	surviving = malloc(mesh.n * sizeof(*surviving));

	/* Empty prefix: everything survives. */
	ASSERT(mm_hintmesh_select(&mesh, NULL, 0, &selected, surviving,
				  &n_surviving, &cx, &cy) ==
	       MM_HINT_FILTERED);
	ASSERT(selected == -1);
	ASSERT(n_surviving == 676);

	/* One key narrows to a column band. */
	typed[0] = 3;
	ASSERT(mm_hintmesh_select(&mesh, typed, 1, &selected, surviving,
				  &n_surviving, &cx, &cy) ==
	       MM_HINT_FILTERED);
	ASSERT(selected == -1);
	ASSERT(n_surviving == 26);
	for (i = 0; i < mesh.n; i++) {
		if (mesh.hints[i].keys[0] != 3)
			continue;
		want_cx += mesh.hints[i].cx;
		want_cy += mesh.hints[i].cy;
		want_n++;
	}
	ASSERT(want_n == 26);
	ASSERT_NEAR(cx, want_cx / 26);
	ASSERT_NEAR(cy, want_cy / 26);
	for (i = 0; i < n_surviving; i++)
		ASSERT(mesh.hints[surviving[i]].keys[0] == 3);

	/* A full label selects exactly that hint; centroid sits on it. */
	typed[1] = 5;
	ASSERT(mm_hintmesh_select(&mesh, typed, 2, &selected, surviving,
				  &n_surviving, &cx, &cy) ==
	       MM_HINT_SELECTED);
	ASSERT(selected == 5 * 26 + 3);
	ASSERT(n_surviving == 1);
	ASSERT_NEAR(cx, mesh.hints[5 * 26 + 3].cx);
	ASSERT_NEAR(cy, mesh.hints[5 * 26 + 3].cy);

	/* A key no label continues with is a no-op. */
	typed[1] = 99;
	ASSERT(mm_hintmesh_select(&mesh, typed, 2, &selected, surviving,
				  &n_surviving, &cx, &cy) ==
	       MM_HINT_NO_MATCH);
	ASSERT(selected == -1);
	ASSERT(n_surviving == 0);

	/* Undo pops the bad key and restores the column band. */
	ASSERT(mm_hintmesh_select(&mesh, typed, 1, &selected, surviving,
				  &n_surviving, &cx, &cy) ==
	       MM_HINT_FILTERED);
	ASSERT(n_surviving == 26);

	free(surviving);
	mm_hintmesh_free(&mesh);
}

/* hintCount <= keyCount: single-key labels, shared across two grids. */
static void test_single_key_two_grids(void)
{
	struct mm_hintgrid_spec specs[2];
	struct mm_hintmesh mesh;
	size_t i;

	specs[0] = fit_spec(100, 100, 2, 2);
	specs[1] = fit_spec(100, 100, 2, 2);
	specs[1].x = 200;
	ASSERT(mm_hintmesh_build(specs, 2, alphabet, 26, &mesh) == 0);
	ASSERT(mesh.n == 8);
	ASSERT(mesh.prefix_len == -1);
	ASSERT(labels_all_length(&mesh, 1));
	for (i = 0; i < mesh.n; i++)
		ASSERT(mesh.hints[i].keys[0] == (int)i);
	mm_hintmesh_free(&mesh);
}

/*
 * 10x10 with 8 keys: not oneOne (9 > 7), >= 100 hints but neither
 * oneTwo, twoOne (both axes need two keys) nor twoTwo (8 > 6):
 * fallback to base-8 digits of the hint index, least significant first.
 */
static void test_fallback_digits(void)
{
	struct mm_hintgrid_spec spec = fit_spec(800, 800, 10, 10);
	struct mm_hintmesh mesh;
	size_t i;
	int d;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 8, &mesh) == 0);
	ASSERT(mesh.n == 100);
	ASSERT(mesh.prefix_len == -1);
	ASSERT(labels_all_length(&mesh, 3)); /* ceil(log8(100)) = 3 */
	ASSERT(labels_unique(&mesh));
	for (i = 0; i < mesh.n; i++)
		for (d = 0; d < 3; d++)
			ASSERT(mesh.hints[i].keys[d] ==
			       (int)(i / (size_t)pow(8, d) % 8));
	mm_hintmesh_free(&mesh);
}

/* 96 hints < 100 with 6 keys: threeOrFour is off, fallback again. */
static void test_fallback_under_100(void)
{
	struct mm_hintgrid_spec spec = fit_spec(800, 800, 12, 8);
	struct mm_hintmesh mesh;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 6, &mesh) == 0);
	ASSERT(mesh.n == 96);
	ASSERT(labels_all_length(&mesh, 3)); /* ceil(log6(96)) = 3 */
	ASSERT(labels_unique(&mesh));
	mm_hintmesh_free(&mesh);
}

/*
 * oneTwo: 25x6 with 6 keys (150 hints): the column fits one key
 * (maxFirst = 5), the row needs two. Length 3, prefix length 1.
 */
static void test_one_two(void)
{
	struct mm_hintgrid_spec spec = fit_spec(600, 1000, 25, 6);
	struct mm_hintmesh mesh;
	int r, c;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 6, &mesh) == 0);
	ASSERT(mesh.n == 150);
	ASSERT(mesh.prefix_len == 1);
	ASSERT(labels_all_length(&mesh, 3));
	ASSERT(labels_unique(&mesh));
	ASSERT(prefix_is_column_band(&mesh, 1));
	for (r = 0; r < 25; r++)
		for (c = 0; c < 6; c++) {
			const struct mm_hint *hint = &mesh.hints[r * 6 + c];

			ASSERT(hint->keys[0] == c);
			ASSERT(hint->keys[1] == r / 6);
			ASSERT(hint->keys[2] == r % 6);
		}
	mm_hintmesh_free(&mesh);
}

/*
 * twoOne: 6x25 with 6 keys (150 hints): the column needs two keys, the
 * row fits one (maxSecond = 5). Length 3, prefix length 2.
 */
static void test_two_one(void)
{
	struct mm_hintgrid_spec spec = fit_spec(1000, 600, 6, 25);
	struct mm_hintmesh mesh;
	int r, c;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 6, &mesh) == 0);
	ASSERT(mesh.n == 150);
	ASSERT(mesh.prefix_len == 2);
	ASSERT(labels_all_length(&mesh, 3));
	ASSERT(labels_unique(&mesh));
	ASSERT(prefix_is_column_band(&mesh, 2));
	for (r = 0; r < 6; r++)
		for (c = 0; c < 25; c++) {
			const struct mm_hint *hint = &mesh.hints[r * 25 + c];

			ASSERT(hint->keys[0] == c / 6);
			ASSERT(hint->keys[1] == c % 6);
			ASSERT(hint->keys[2] == r);
		}
	mm_hintmesh_free(&mesh);
}

/*
 * twoTwo: 36x36 with 6 keys (1296 hints): both axes need two keys and
 * keyCount <= 6. Length 4, prefix length 2.
 */
static void test_two_two(void)
{
	struct mm_hintgrid_spec spec = fit_spec(1800, 1800, 36, 36);
	struct mm_hintmesh mesh;
	int r, c;

	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 6, &mesh) == 0);
	ASSERT(mesh.n == 1296);
	ASSERT(mesh.prefix_len == 2);
	ASSERT(labels_all_length(&mesh, 4));
	ASSERT(labels_unique(&mesh));
	ASSERT(prefix_is_column_band(&mesh, 2));
	for (r = 0; r < 36; r++)
		for (c = 0; c < 36; c++) {
			const struct mm_hint *hint = &mesh.hints[r * 36 + c];

			ASSERT(hint->keys[0] == c / 6);
			ASSERT(hint->keys[1] == c % 6);
			ASSERT(hint->keys[2] == r / 6);
			ASSERT(hint->keys[3] == r % 6);
		}
	mm_hintmesh_free(&mesh);
}

/* rowKeyOffset rotates the row suffix alphabet. */
static void test_row_key_offset(void)
{
	struct mm_hintgrid_spec spec = fit_spec(1920, 1080, 26, 26);
	struct mm_hintmesh mesh;
	int r, c;

	spec.row_key_offset = 1;
	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 26, &mesh) == 0);
	for (r = 0; r < 26; r++)
		for (c = 0; c < 26; c++) {
			const struct mm_hint *hint = &mesh.hints[r * 26 + c];

			ASSERT(hint->keys[0] == c);
			ASSERT(hint->keys[1] == (r + 1) % 26);
		}
	ASSERT(labels_unique(&mesh));
	mm_hintmesh_free(&mesh);
}

/*
 * 6x5 subgrids (the shipped layout) on a 12x10 grid with 30 keys:
 * 4 subgrids, one prefix key each, row-oriented numbering. Expected
 * labels hand-computed from hintKeySequenceLayout.
 */
static void test_subgrid_layout(void)
{
	struct mm_hintgrid_spec spec = fit_spec(1000, 1200, 12, 10);
	struct mm_hintmesh mesh;
	const struct mm_hint *hint;

	spec.layout_rows = 6;
	spec.layout_cols = 5;
	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 30, &mesh) == 0);
	ASSERT(mesh.n == 120);
	ASSERT(mesh.prefix_len == 1);
	ASSERT(labels_all_length(&mesh, 2));
	ASSERT(labels_unique(&mesh));
	/* (row 0, col 0): subgrid 0, cell 0. */
	hint = &mesh.hints[0];
	ASSERT(hint->keys[0] == 0 && hint->keys[1] == 0);
	/* (row 0, col 7): subgrid 1, cell 2. */
	hint = &mesh.hints[7];
	ASSERT(hint->keys[0] == 1 && hint->keys[1] == 2);
	/* (row 7, col 3): subgrid 2 (second subgrid row), cell 3 + 1*5. */
	hint = &mesh.hints[7 * 10 + 3];
	ASSERT(hint->keys[0] == 2 && hint->keys[1] == 8);
	/* (row 11, col 9): subgrid 3, last cell. */
	hint = &mesh.hints[11 * 10 + 9];
	ASSERT(hint->keys[0] == 3 && hint->keys[1] == 29);
	mm_hintmesh_free(&mesh);
}

/*
 * Two 5x5 sub-grids share one label space: the second grid's columns
 * continue the first's prefixes (beginSubgridIndex accumulation).
 */
static void test_two_subgrids_shared_labels(void)
{
	struct mm_hintgrid_spec specs[2];
	struct mm_hintmesh mesh;
	int r, c;

	specs[0] = fit_spec(500, 500, 5, 5);
	specs[1] = fit_spec(500, 500, 5, 5);
	specs[1].x = 1000;
	ASSERT(mm_hintmesh_build(specs, 2, alphabet, 26, &mesh) == 0);
	ASSERT(mesh.n == 50);
	ASSERT(mesh.prefix_len == 1);
	ASSERT(labels_all_length(&mesh, 2));
	ASSERT(labels_unique(&mesh));
	for (r = 0; r < 5; r++)
		for (c = 0; c < 5; c++) {
			const struct mm_hint *a = &mesh.hints[r * 5 + c];
			const struct mm_hint *b = &mesh.hints[25 + r * 5 + c];

			ASSERT(a->keys[0] == c);
			ASSERT(a->keys[1] == r);
			ASSERT(b->keys[0] == 5 + c);
			ASSERT(b->keys[1] == r);
		}
	mm_hintmesh_free(&mesh);
}

/*
 * Fixed cell sizing: 73x36 cells on a 1920x1080 area give 26x30 cells
 * (spare space smaller than a cell stretches the grid to fill the
 * area), and the pixel distribution still sums exactly.
 */
static void test_fixed_cell_size(void)
{
	struct mm_hintgrid_spec spec = {0};
	struct mm_hintmesh mesh;
	double sum_w = 0, sum_h = 0;
	int r, c;

	spec.w = 1920;
	spec.h = 1080;
	spec.rows = 200;
	spec.cols = 200;
	spec.cell_w = 73;
	spec.cell_h = 36;
	spec.layout_row_oriented = 1;
	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 26, &mesh) == 0);
	ASSERT(mesh.n == 30 * 26);
	/* 780 hints, 26 keys: column fits one key, row needs two. */
	ASSERT(mesh.prefix_len == 1);
	ASSERT(labels_all_length(&mesh, 3));
	ASSERT(labels_unique(&mesh));
	for (c = 0; c < 26; c++) {
		sum_w += mesh.hints[c].w;
		ASSERT(mesh.hints[c].w == 73 || mesh.hints[c].w == 74);
	}
	for (r = 0; r < 30; r++)
		sum_h += mesh.hints[r * 26].h;
	ASSERT_NEAR(sum_w, 1920);
	ASSERT_NEAR(sum_h, 1080);
	ASSERT_NEAR(mesh.hints[0].cx, mesh.hints[0].w / 2);
	mm_hintmesh_free(&mesh);
}

static void test_invalid_input(void)
{
	struct mm_hintgrid_spec spec = fit_spec(100, 100, 2, 2);
	struct mm_hintmesh mesh;

	ASSERT(mm_hintmesh_build(NULL, 1, alphabet, 26, &mesh) == -1);
	ASSERT(mm_hintmesh_build(&spec, 0, alphabet, 26, &mesh) == -1);
	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 1, &mesh) == -1);
	spec.rows = 0;
	ASSERT(mm_hintmesh_build(&spec, 1, alphabet, 26, &mesh) == -1);
	ASSERT(mm_hintmesh_select(NULL, NULL, 0, NULL, NULL, NULL, NULL,
				  NULL) == -1);
}

int main(void)
{
	init_alphabet();
	test_one_one_grid();
	test_selection();
	test_single_key_two_grids();
	test_fallback_digits();
	test_fallback_under_100();
	test_one_two();
	test_two_one();
	test_two_two();
	test_row_key_offset();
	test_subgrid_layout();
	test_two_subgrids_shared_labels();
	test_fixed_cell_size();
	test_invalid_input();

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("all hintmesh tests passed\n");
	return 0;
}
