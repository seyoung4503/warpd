/*
 * mm runtime: builds watcher modes from a parsed configuration and
 * runs the full engine against warpd's platform — motion and wheel
 * ticking, buttons, snapping, hint meshes drawn through warpd's hint
 * renderer with selection-key capture, and mode timeouts.
 */

#include "runtime.h"

#include "config.h"
#include "engine.h"
#include "hintmesh.h"
#include "motion.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

uint64_t get_time_us();

struct mm_runtime {
	struct mm_config cfg;
	struct mm_parse_ctx ctx;
	struct platform *platform;
	struct mm_engine engine;
	struct mm_wmode *wmodes;
	size_t n_wmodes;

	struct mm_motion motion;
	struct mm_wheel wheel;
	double wheel_acc_x, wheel_acc_y;

	/* Hint state */
	struct mm_hintmesh mesh;
	int mesh_active;
	int alphabet[64];
	int alphabet_n;
	int typed[MM_HINT_MAX_KEYS];
	int n_typed;
	int hint_undo_key;
	char hint_next_mode[64]; /* mode to enter after selection */

	long mode_entry_ms;
	const struct mm_mode *cfg_mode; /* config mode mirroring watcher's */

	/* Recursive grid */
	int grid_active;
	double gx, gy, gw, gh;
	char grid_color[16];

	/* Position history */
	struct {
		int x, y;
	} history[64];
	size_t n_history;
	int history_index;

	double last_hint_x, last_hint_y;
	int have_last_hint;

	/* Indicator */
	int indicator_shown;
	int ind_x, ind_y;
	char ind_color[16];

	/* Live reload */
	char config_path[1024];
	long config_mtime;
	double reload_check_acc;
};

static struct mm_runtime rt;

static long file_mtime(const char *path);
static void runtime_reload(struct mm_runtime *r);

/* ------------------------------------------------------------- helpers */

static enum mm_dir dir_of(const char *s)
{
	if (!strcmp(s, "up"))
		return MM_DIR_UP;
	if (!strcmp(s, "down"))
		return MM_DIR_DOWN;
	if (!strcmp(s, "left"))
		return MM_DIR_LEFT;
	return MM_DIR_RIGHT;
}

static enum mm_button button_of(const char *s)
{
	if (!strcmp(s, "middle"))
		return MM_BTN_MIDDLE;
	if (!strcmp(s, "right"))
		return MM_BTN_RIGHT;
	return MM_BTN_LEFT;
}

/*
 * Resolves a conditional property value ("dflt | _{vk} -> value") against
 * the current key state: the last matching precondition-only branch wins.
 */
static const char *resolve_propval(const struct mm_propval *pv)
{
	const char *v = pv->dflt ? pv->dflt : (pv->n_branches ? NULL : pv->raw);

	for (size_t i = 0; i < pv->n_branches; i++) {
		const struct mm_branch *br = &pv->branches[i];
		for (size_t a = 0; a < br->combos.n; a++) {
			const struct mm_combo *c = &br->combos.v[a];
			if (c->n_sets)
				continue; /* value-on-combo: not evaluated here */
			if (mm_watcher_precondition(&rt.engine.watcher, c)) {
				v = br->value;
				break;
			}
		}
	}
	return v;
}

static const char *bag_str(const struct mm_mode *mode, const char *section,
			   const char *key)
{
	const struct mm_bag *bag = mm_mode_bag(mode, section);
	const struct mm_propval *pv = bag ? mm_bag_propval(bag, key) : NULL;
	return pv ? resolve_propval(pv) : NULL;
}

static double bag_double(const struct mm_mode *mode, const char *section,
			 const char *key, double dflt)
{
	const char *v = bag_str(mode, section, key);
	return v ? atof(v) : dflt;
}

/* ------------------------------------------------------- mode building */

static int build_command(struct mm_runtime *r, const struct mm_cmd *src,
			 struct mm_command *dst)
{
	memset(dst, 0, sizeof *dst);

	switch (src->kind) {
	case MM_CFG_TO:
		dst->kind = MM_CMD_SWITCH_MODE;
		dst->name = strdup(src->arg);
		break;
	case MM_CFG_PRESS:
		dst->kind = MM_CMD_PRESS_BUTTON;
		dst->button = button_of(src->arg);
		break;
	case MM_CFG_RELEASE:
		dst->kind = MM_CMD_RELEASE_BUTTON;
		dst->button = button_of(src->arg);
		break;
	case MM_CFG_TOGGLE:
		dst->kind = MM_CMD_TOGGLE_BUTTON;
		dst->button = button_of(src->arg);
		break;
	case MM_CFG_START_MOVE:
		dst->kind = MM_CMD_START_MOVE;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_STOP_MOVE:
		dst->kind = MM_CMD_STOP_MOVE;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_START_WHEEL:
		dst->kind = MM_CMD_START_WHEEL;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_STOP_WHEEL:
		dst->kind = MM_CMD_STOP_WHEEL;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_SNAP:
		dst->kind = MM_CMD_SNAP;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_BREAK_COMBO_PREPARATION:
		dst->kind = MM_CMD_BREAK_PREP;
		break;
	case MM_CFG_SHRINK_GRID:
		dst->kind = MM_CMD_SHRINK_GRID;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_MOVE_GRID:
		dst->kind = MM_CMD_MOVE_GRID;
		dst->dir = dir_of(src->arg);
		break;
	case MM_CFG_MOVE_TO_GRID_CENTER:
		dst->kind = MM_CMD_MOVE_TO_GRID_CENTER;
		break;
	case MM_CFG_MOVE_TO_LAST_SELECTED_HINT:
		dst->kind = MM_CMD_MOVE_TO_LAST_SELECTED_HINT;
		break;
	case MM_CFG_SET_VARIABLE:
		dst->kind = MM_CMD_SET_VARIABLE;
		dst->name = strdup(src->arg);
		break;
	case MM_CFG_UNSET_VARIABLE:
		dst->kind = MM_CMD_UNSET_VARIABLE;
		dst->name = strdup(src->arg);
		break;
	case MM_CFG_RESET_VARIABLES:
		dst->kind = MM_CMD_RESET_VARIABLES;
		break;
	case MM_CFG_SAVE_POSITION:
		dst->kind = MM_CMD_POSITION_SAVE;
		break;
	case MM_CFG_UNSAVE_POSITION:
		dst->kind = MM_CMD_POSITION_UNSAVE;
		break;
	case MM_CFG_CLEAR_POSITIONS:
		dst->kind = MM_CMD_POSITION_CLEAR;
		break;
	case MM_CFG_CYCLE_NEXT_POSITION:
		dst->kind = MM_CMD_POSITION_CYCLE;
		dst->cycle_delta = 1;
		break;
	case MM_CFG_CYCLE_PREVIOUS_POSITION:
		dst->kind = MM_CMD_POSITION_CYCLE;
		dst->cycle_delta = -1;
		break;
	case MM_CFG_MACRO: {
		char payload[1024];
		dst->kind = MM_CMD_MACRO;
		dst->name = strdup(src->arg ? src->arg : "macro");
		if (src->remap)
			snprintf(payload, sizeof payload, "%s -> %s",
				 src->remap, src->payload);
		else
			snprintf(payload, sizeof payload, "%s", src->payload);
		if (mm_parse_macro(&r->ctx, payload, &dst->macro) < 0) {
			fprintf(stderr, "mm: macro %s: %s\n", src->arg,
				r->ctx.err);
			return -1;
		}
		break;
	}
	default:
		dst->kind = MM_CMD_NOOP;
		break;
	}
	return 0;
}

static int build_wmodes(struct mm_runtime *r)
{
	r->n_wmodes = r->cfg.n_modes;
	r->wmodes = calloc(r->n_wmodes, sizeof(*r->wmodes));

	for (size_t i = 0; i < r->cfg.n_modes; i++) {
		const struct mm_mode *src = &r->cfg.modes[i];
		struct mm_wmode *dst = &r->wmodes[i];

		snprintf(dst->name, sizeof dst->name, "%s", src->name);
		if (src->mode_after_unhandled_key_press)
			snprintf(dst->after_unhandled,
				 sizeof dst->after_unhandled, "%s",
				 src->mode_after_unhandled_key_press);
		if (src->timeout.enabled != 0 && src->timeout.ms > 0 &&
		    src->timeout.mode) {
			dst->timeout_ms = src->timeout.ms;
			snprintf(dst->timeout_mode, sizeof dst->timeout_mode,
				 "%s", src->timeout.mode);
			dst->timeout_only_if_idle =
			    src->timeout.only_if_idle == 1;
		}
		dst->push_to_history = src->push_mode_to_history_stack == 1;

		for (size_t c = 0; c < src->n_cmds; c++) {
			const struct mm_cmd *cmd = &src->cmds[c];
			if (dst->n_entries >= MM_MAX_ENTRIES)
				break;
			struct mm_wentry *e = &dst->entries[dst->n_entries];

			if (mm_parse_combolist(&r->ctx, cmd->combo_str,
					       &e->combos) < 0) {
				fprintf(stderr, "mm: %s: combo '%s': %s\n",
					src->name, cmd->combo_str, r->ctx.err);
				continue;
			}
			e->cmds = calloc(1, sizeof(*e->cmds));
			e->n_cmds = 1;
			if (build_command(r, cmd, &e->cmds[0]) < 0) {
				mm_combolist_free(&e->combos);
				free(e->cmds);
				continue;
			}
			dst->n_entries++;
		}
	}
	return 0;
}

/* ------------------------------------------------------------ features */

static void apply_motion_cfg(struct mm_runtime *r, const struct mm_mode *mode)
{
	struct mm_motion_cfg mc = {
	    .initial_velocity =
		bag_double(mode, "mouse", "initial-velocity", 200),
	    .max_velocity = bag_double(mode, "mouse", "max-velocity", 750),
	    .acceleration = bag_double(mode, "mouse", "acceleration", 1000),
	    .deceleration = bag_double(mode, "mouse", "deceleration", 1000),
	    .curve = MM_CURVE_POLYNOMIAL,
	    .poly_exponent = 1,
	    .smooth_jump_velocity =
		bag_double(mode, "mouse", "smooth-jump-velocity", 30000),
	};
	struct mm_motion_cfg wc = {
	    .initial_velocity =
		bag_double(mode, "wheel", "initial-velocity", 1000),
	    .max_velocity = bag_double(mode, "wheel", "max-velocity", 1000),
	    .acceleration = bag_double(mode, "wheel", "acceleration", 500),
	    .deceleration = bag_double(mode, "wheel", "deceleration", 500),
	    .curve = MM_CURVE_POLYNOMIAL,
	    .poly_exponent = 1,
	};
	mm_motion_set_cfg(&r->motion, &mc);
	mm_wheel_set_cfg(&r->wheel, &wc);
}

static void feat_start_move(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;
	mm_motion_press_dir(&r->motion, dir == MM_DIR_LEFT || dir == MM_DIR_RIGHT ? 0 : 1,
			    dir == MM_DIR_RIGHT || dir == MM_DIR_DOWN);
}

static void feat_stop_move(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;
	mm_motion_release_dir(&r->motion,
			      dir == MM_DIR_LEFT || dir == MM_DIR_RIGHT ? 0 : 1,
			      dir == MM_DIR_RIGHT || dir == MM_DIR_DOWN);
}

static void feat_start_wheel(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;
	mm_wheel_press_dir(&r->wheel, dir == MM_DIR_LEFT || dir == MM_DIR_RIGHT ? 0 : 1,
			   dir == MM_DIR_RIGHT || dir == MM_DIR_DOWN);
}

static void feat_stop_wheel(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;
	mm_wheel_release_dir(&r->wheel,
			     dir == MM_DIR_LEFT || dir == MM_DIR_RIGHT ? 0 : 1,
			     dir == MM_DIR_RIGHT || dir == MM_DIR_DOWN);
}

static void feat_button(void *ud, enum mm_button btn, int pressed, int toggle)
{
	struct mm_runtime *r = ud;
	int b = btn == MM_BTN_LEFT ? 1 : btn == MM_BTN_MIDDLE ? 2 : 3;

	if (toggle)
		r->platform->mouse_click(b);
	else if (pressed)
		r->platform->mouse_down(b);
	else
		r->platform->mouse_up(b);
}

static void feat_snap(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;
	screen_t scr;
	int x, y, w, h;

	r->platform->mouse_get_position(&scr, &x, &y);
	r->platform->screen_get_dimensions(scr, &w, &h);
	switch (dir) {
	case MM_DIR_UP:
		y = 0;
		break;
	case MM_DIR_DOWN:
		y = h - 1;
		break;
	case MM_DIR_LEFT:
		x = 0;
		break;
	case MM_DIR_RIGHT:
		x = w - 1;
		break;
	}
	r->platform->mouse_move(scr, x, y);
}

/* ---------------------------------------------------------------- grid */

static void grid_hide(struct mm_runtime *r)
{
	screen_t scr;

	if (!r->grid_active)
		return;
	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->screen_clear(scr);
	r->platform->commit();
	r->grid_active = 0;
}

static void grid_draw(struct mm_runtime *r)
{
	screen_t scr;
	int t = 2;
	int x = (int)r->gx, y = (int)r->gy, w = (int)r->gw, h = (int)r->gh;

	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->screen_clear(scr);
	/* Border */
	r->platform->screen_draw_box(scr, x, y, w, t, r->grid_color);
	r->platform->screen_draw_box(scr, x, y + h - t, w, t, r->grid_color);
	r->platform->screen_draw_box(scr, x, y, t, h, r->grid_color);
	r->platform->screen_draw_box(scr, x + w - t, y, t, h, r->grid_color);
	/* 2x2 crosshair */
	r->platform->screen_draw_box(scr, x, y + h / 2 - t / 2, w, t,
				     r->grid_color);
	r->platform->screen_draw_box(scr, x + w / 2 - t / 2, y, t, h,
				     r->grid_color);
	r->platform->commit();
}

static void grid_cursor(struct mm_runtime *r)
{
	screen_t scr;

	r->platform->mouse_get_position(&scr, NULL, NULL);
	if (getenv("MM_DEBUG"))
		fprintf(stderr, "grid_cursor -> %d,%d\n",
			(int)(r->gx + r->gw / 2), (int)(r->gy + r->gh / 2));
	r->platform->mouse_move(scr, (int)(r->gx + r->gw / 2),
				(int)(r->gy + r->gh / 2));
}

static void grid_show(struct mm_runtime *r, const struct mm_mode *mode)
{
	screen_t scr;
	int w, h;
	const char *color = bag_str(mode, "grid", "line-color");

	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->screen_get_dimensions(scr, &w, &h);
	if (getenv("MM_DEBUG"))
		fprintf(stderr, "grid_show: scr=%p %dx%d color=%s\n",
			(void *)scr, w, h, color ? color : "(null)");
	r->gx = 0;
	r->gy = 0;
	r->gw = w;
	r->gh = h;
	snprintf(r->grid_color, sizeof r->grid_color, "%s",
		 color ? color : "#FF0000");
	r->grid_active = 1;
	grid_draw(r);
	grid_cursor(r);
}

static void feat_grid_shrink(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;

	if (!r->grid_active)
		return;
	switch (dir) {
	case MM_DIR_UP:
		r->gh /= 2;
		break;
	case MM_DIR_DOWN:
		r->gy += r->gh / 2;
		r->gh /= 2;
		break;
	case MM_DIR_LEFT:
		r->gw /= 2;
		break;
	case MM_DIR_RIGHT:
		r->gx += r->gw / 2;
		r->gw /= 2;
		break;
	}
	grid_draw(r);
	grid_cursor(r);
}

static void feat_grid_move(void *ud, enum mm_dir dir)
{
	struct mm_runtime *r = ud;
	screen_t scr;
	int sw, sh;

	if (!r->grid_active)
		return;
	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->screen_get_dimensions(scr, &sw, &sh);
	switch (dir) {
	case MM_DIR_UP:
		r->gy -= r->gh;
		break;
	case MM_DIR_DOWN:
		r->gy += r->gh;
		break;
	case MM_DIR_LEFT:
		r->gx -= r->gw;
		break;
	case MM_DIR_RIGHT:
		r->gx += r->gw;
		break;
	}
	if (r->gx < 0)
		r->gx = 0;
	if (r->gy < 0)
		r->gy = 0;
	if (r->gx + r->gw > sw)
		r->gx = sw - r->gw;
	if (r->gy + r->gh > sh)
		r->gy = sh - r->gh;
	grid_draw(r);
	grid_cursor(r);
}

static void feat_grid_center(void *ud)
{
	struct mm_runtime *r = ud;

	if (r->grid_active)
		grid_cursor(r);
}

static void feat_move_to_last_hint(void *ud)
{
	struct mm_runtime *r = ud;
	screen_t scr;

	if (!r->have_last_hint)
		return;
	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->mouse_move(scr, (int)r->last_hint_x,
				(int)r->last_hint_y);
}

/* ---------------------------------------------------------- history */

static void feat_position(void *ud, enum mm_cmd_kind kind, int delta)
{
	struct mm_runtime *r = ud;
	screen_t scr;
	int x, y;

	r->platform->mouse_get_position(&scr, &x, &y);

	switch (kind) {
	case MM_CMD_POSITION_SAVE:
		for (size_t i = 0; i < r->n_history; i++)
			if (r->history[i].x == x && r->history[i].y == y)
				return;
		if (r->n_history <
		    sizeof r->history / sizeof r->history[0]) {
			r->history[r->n_history].x = x;
			r->history[r->n_history].y = y;
			r->n_history++;
		}
		break;
	case MM_CMD_POSITION_UNSAVE:
		for (size_t i = 0; i < r->n_history; i++)
			if (r->history[i].x == x && r->history[i].y == y) {
				memmove(&r->history[i], &r->history[i + 1],
					(r->n_history - i - 1) *
					    sizeof r->history[0]);
				r->n_history--;
				return;
			}
		break;
	case MM_CMD_POSITION_CLEAR:
		r->n_history = 0;
		r->history_index = 0;
		break;
	case MM_CMD_POSITION_CYCLE:
		if (!r->n_history)
			return;
		r->history_index =
		    (r->history_index + delta + (int)r->n_history) %
		    (int)r->n_history;
		r->platform->mouse_move(scr, r->history[r->history_index].x,
					r->history[r->history_index].y);
		break;
	default:
		break;
	}
}

/* --------------------------------------------------------------- hints */

/* Builds a mesh over arbitrary points with base-alphabet labels. */
static int build_point_mesh(struct mm_runtime *r, const struct ui_element *els,
			    size_t n)
{
	int len = 1;
	size_t cap = (size_t)r->alphabet_n;

	if (!n || !r->alphabet_n)
		return -1;
	while (cap < n) {
		cap *= (size_t)r->alphabet_n;
		if (++len > MM_HINT_MAX_KEYS)
			return -1;
	}

	r->mesh.hints = calloc(n, sizeof(*r->mesh.hints));
	r->mesh.n = n;
	r->mesh.prefix_len = -1;
	for (size_t i = 0; i < n; i++) {
		struct mm_hint *h = &r->mesh.hints[i];
		size_t idx = i;
		h->cx = els[i].x;
		h->cy = els[i].y;
		h->w = els[i].w > 0 ? els[i].w : 40;
		h->h = els[i].h > 0 ? els[i].h : 40;
		h->n_keys = len;
		for (int k = len - 1; k >= 0; k--) {
			h->keys[k] = r->alphabet[idx % r->alphabet_n];
			idx /= (size_t)r->alphabet_n;
		}
	}
	return 0;
}

static void hint_hide(struct mm_runtime *r)
{
	screen_t screens[MAX_SCREENS];
	size_t n;

	if (!r->mesh_active)
		return;
	r->platform->screen_list(screens, &n);
	for (size_t i = 0; i < n; i++)
		r->platform->screen_clear(screens[i]);
	r->platform->commit();
	mm_hintmesh_free(&r->mesh);
	r->mesh_active = 0;
	r->n_typed = 0;
}

static void hint_draw(struct mm_runtime *r)
{
	static struct hint hints[MAX_HINTS];
	screen_t scr;
	size_t n = 0;

	r->platform->mouse_get_position(&scr, NULL, NULL);
	for (size_t i = 0; i < r->mesh.n && n < MAX_HINTS; i++) {
		/* Only hints surviving the typed prefix are drawn. */
		int ok = 1;
		for (int t = 0; t < r->n_typed; t++)
			if (t >= r->mesh.hints[i].n_keys ||
			    r->mesh.hints[i].keys[t] != r->typed[t])
				ok = 0;
		if (!ok)
			continue;
		struct hint *h = &hints[n++];
		h->x = (int)r->mesh.hints[i].cx;
		h->y = (int)r->mesh.hints[i].cy;
		h->w = (int)(r->mesh.hints[i].w * 0.6);
		h->h = (int)(r->mesh.hints[i].h * 0.6);
		char *p = h->label;
		for (int k = 0; k < r->mesh.hints[i].n_keys &&
				p - h->label < 14;
		     k++) {
			const char *name = mm_key_name(
			    r->ctx.reg, r->mesh.hints[i].keys[k]);
			*p++ = name ? name[0] : '?';
		}
		*p = 0;
	}
	r->platform->hint_draw(scr, hints, n);
	r->platform->commit();
}

static void hint_show(struct mm_runtime *r, const struct mm_mode *mode)
{
	const char *selection_keys =
	    bag_str(mode, "hint", "selection-keys");
	struct mm_hintgrid_spec spec;
	screen_t scr;
	int w, h;

	hint_hide(r);

	r->alphabet_n = 0;
	if (selection_keys) {
		char buf[512];
		snprintf(buf, sizeof buf, "%s", selection_keys);
		for (char *tok = strtok(buf, " \t"); tok && r->alphabet_n < 64;
		     tok = strtok(NULL, " \t")) {
			/* A token may name a key alias (hint1key = 30 keys). */
			struct mm_alias *alias =
			    mm_alias_lookup(r->ctx.aliases, tok);
			if (alias) {
				for (size_t m = 0; m < alias->n_members &&
						   r->alphabet_n < 64;
				     m++)
					r->alphabet[r->alphabet_n++] =
					    alias->members[m];
				continue;
			}
			int k = mm_key_lookup(r->ctx.reg, tok);
			if (k >= 0)
				r->alphabet[r->alphabet_n++] = k;
		}
	}
	if (!r->alphabet_n) {
		static const char *dflt[] = {"a", "b", "c", "d", "e", "f",
					     "g", "h", "i", "j", "k", "l"};
		for (size_t i = 0; i < sizeof dflt / sizeof *dflt; i++) {
			int k = mm_key_lookup(r->ctx.reg, dflt[i]);
			if (k >= 0)
				r->alphabet[r->alphabet_n++] = k;
		}
	}
	r->hint_undo_key = mm_key_lookup(r->ctx.reg, "backspace");

	/* UI hints (accessibility) and position-history hints are meshes
	 * over points; everything else is a grid over the screen. */
	const char *type = bag_str(mode, "hint", "type");
	if (type && !strncmp(type, "ui", 2)) {
		static struct ui_element els[MAX_HINTS];
		size_t n = 0;
		if (r->platform->ui_elements)
			n = r->platform->ui_elements(els, MAX_HINTS, 300);
		if (build_point_mesh(r, els, n) < 0) {
			fprintf(stderr, "mm: no ui elements for hints\n");
			return;
		}
		r->mesh_active = 1;
		r->n_typed = 0;
		hint_draw(r);
		return;
	}
	if (type && !strcmp(type, "position-history")) {
		static struct ui_element els[64];
		for (size_t i = 0; i < r->n_history; i++) {
			els[i].x = r->history[i].x;
			els[i].y = r->history[i].y;
			els[i].w = 40;
			els[i].h = 40;
		}
		if (build_point_mesh(r, els, r->n_history) < 0) {
			fprintf(stderr, "mm: empty position history\n");
			return;
		}
		r->mesh_active = 1;
		r->n_typed = 0;
		hint_draw(r);
		return;
	}

	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->screen_get_dimensions(scr, &w, &h);

	memset(&spec, 0, sizeof spec);
	spec.x = 0;
	spec.y = 0;
	spec.w = w;
	spec.h = h;
	spec.cell_w = bag_double(mode, "hint", "grid-cell-width", 73);
	spec.cell_h = bag_double(mode, "hint", "grid-cell-height", 41);
	spec.rows = 0;
	spec.cols = 0;

	if (mm_hintmesh_build(&spec, 1, r->alphabet, r->alphabet_n,
			      &r->mesh) < 0) {
		fprintf(stderr, "mm: hint mesh build failed\n");
		return;
	}
	r->mesh_active = 1;
	r->n_typed = 0;
	{
		char first[64] = "";
		for (int k = 0; r->mesh.n && k < r->mesh.hints[0].n_keys; k++) {
			const char *nm = mm_key_name(
			    r->ctx.reg, r->mesh.hints[0].keys[k]);
			strncat(first, nm ? nm : "?", 4);
		}
		printf("mm: hint mesh: %zu hints, %d-key labels, alphabet %d, "
		       "first=%s at %.0f,%.0f\n",
		       r->mesh.n, r->mesh.n ? r->mesh.hints[0].n_keys : 0,
		       r->alphabet_n, first,
		       r->mesh.n ? r->mesh.hints[0].cx : 0,
		       r->mesh.n ? r->mesh.hints[0].cy : 0);
	}
	hint_draw(r);
}

/*
 * Returns 1 when the key was consumed by hint selection.
 * Selection keys supersede combos while a mesh is showing.
 */
static int hint_key(struct mm_runtime *r, int key, int pressed)
{
	if (!r->mesh_active)
		return 0;
	if (!pressed) {
		/* Releases of alphabet keys are eaten quietly. */
		for (int i = 0; i < r->alphabet_n; i++)
			if (r->alphabet[i] == key)
				return 1;
		return key == r->hint_undo_key;
	}

	if (key == r->hint_undo_key) {
		if (r->n_typed > 0)
			r->n_typed--;
		hint_draw(r);
		return 1;
	}

	int in_alphabet = 0;
	for (int i = 0; i < r->alphabet_n; i++)
		if (r->alphabet[i] == key)
			in_alphabet = 1;
	if (!in_alphabet)
		return 0;

	if (r->n_typed < MM_HINT_MAX_KEYS)
		r->typed[r->n_typed++] = key;

	int selected = -1;
	int rc = mm_hintmesh_select(&r->mesh, r->typed, r->n_typed, &selected,
				    NULL, NULL, NULL, NULL);
	if (rc == MM_HINT_NO_MATCH) {
		r->n_typed--;
		return 1;
	}
	if (rc == MM_HINT_SELECTED && selected >= 0) {
		screen_t scr;
		r->platform->mouse_get_position(&scr, NULL, NULL);
		r->platform->mouse_move(scr,
					(int)r->mesh.hints[selected].cx,
					(int)r->mesh.hints[selected].cy);
		r->last_hint_x = r->mesh.hints[selected].cx;
		r->last_hint_y = r->mesh.hints[selected].cy;
		r->have_last_hint = 1;
		hint_hide(r);
		if (r->hint_next_mode[0])
			mm_watcher_switch_mode(&r->engine.watcher,
					       r->hint_next_mode,
					       (long)(get_time_us() / 1000));
		return 1;
	}
	hint_draw(r);
	return 1;
}

/* -------------------------------------------------------- mode changes */

static void feat_mode_changed(void *ud, const struct mm_wmode *wmode)
{
	struct mm_runtime *r = ud;
	const struct mm_mode *mode = mm_config_mode(&r->cfg, wmode->name);

	r->cfg_mode = mode;
	r->mode_entry_ms = (long)(get_time_us() / 1000);
	if (!mode)
		return;

	apply_motion_cfg(r, mode);

	const char *hint_type = bag_str(mode, "hint", "type");
	const char *next = bag_str(mode, "hint", "mode-after-selection");
	snprintf(r->hint_next_mode, sizeof r->hint_next_mode, "%s",
		 next ? next : "idle-mode");
	if (!r->platform)
		return;
	if (hint_type && strcasecmp(hint_type, "none"))
		hint_show(r, mode);
	else
		hint_hide(r);

	const struct mm_bag *grid_bag = mm_mode_bag(mode, "grid");
	if (getenv("MM_DEBUG"))
		fprintf(stderr, "mode_changed %s: cfg_mode=%p grid_bag=%p n=%zu mesh=%d\n",
			wmode->name, (void *)mode, (void *)grid_bag,
			grid_bag ? grid_bag->n : 0, r->mesh_active);
	if (grid_bag && grid_bag->n && !r->mesh_active)
		grid_show(r, mode);
	else
		grid_hide(r);
}

static void feat_tick(void *ud, double delta, long now_ms)
{
	struct mm_runtime *r = ud;
	int dx, dy;
	double wdx, wdy;

	mm_motion_update(&r->motion, delta, &dx, &dy);
	if ((dx || dy) && r->platform) {
		screen_t scr;
		int x, y;
		r->platform->mouse_get_position(&scr, &x, &y);
		r->platform->mouse_move(scr, x + dx, y + dy);
	}

	mm_wheel_update(&r->wheel, delta, &wdx, &wdy);
	if (!r->platform)
		goto builtins;
	r->wheel_acc_x += wdx;
	r->wheel_acc_y += wdy;
	while (r->wheel_acc_y >= 1) {
		r->platform->scroll(SCROLL_DOWN);
		r->wheel_acc_y -= 1;
	}
	while (r->wheel_acc_y <= -1) {
		r->platform->scroll(SCROLL_UP);
		r->wheel_acc_y += 1;
	}
	while (r->wheel_acc_x >= 1) {
		r->platform->scroll(SCROLL_RIGHT);
		r->wheel_acc_x -= 1;
	}
	while (r->wheel_acc_x <= -1) {
		r->platform->scroll(SCROLL_LEFT);
		r->wheel_acc_x += 1;
	}

	/* Live reload: poll the config file's mtime. */
	r->reload_check_acc += delta;
	if (r->platform && r->reload_check_acc >= 2.0) {
		r->reload_check_acc = 0;
		long mt = file_mtime(r->config_path);
		if (mt > 0 && mt != r->config_mtime) {
			r->config_mtime = mt;
			runtime_reload(r);
			return;
		}
	}

	/* Cursor indicator: a small box beside the pointer, colored by the
	 * current state through conditional values. Skipped while a grid
	 * or hint mesh owns the overlay. */
	if (r->cfg_mode && !r->grid_active && !r->mesh_active) {
		const char *en = bag_str(r->cfg_mode, "indicator", "enabled");
		int want = en && !strcmp(en, "true");
		if (want) {
			const char *color =
			    bag_str(r->cfg_mode, "indicator", "color");
			int size = (int)bag_double(r->cfg_mode, "indicator",
						   "size", 12);
			screen_t scr;
			int x, y;
			r->platform->mouse_get_position(&scr, &x, &y);
			if (!r->indicator_shown || x != r->ind_x ||
			    y != r->ind_y ||
			    strcmp(color ? color : "#FF0000", r->ind_color)) {
				snprintf(r->ind_color, sizeof r->ind_color,
					 "%s", color ? color : "#FF0000");
				r->platform->screen_clear(scr);
				r->platform->screen_draw_box(
				    scr, x + 8, y + 8, size, size,
				    r->ind_color);
				r->platform->commit();
				r->indicator_shown = 1;
				r->ind_x = x;
				r->ind_y = y;
			}
		} else if (r->indicator_shown) {
			screen_t scr;
			r->platform->mouse_get_position(&scr, NULL, NULL);
			r->platform->screen_clear(scr);
			r->platform->commit();
			r->indicator_shown = 0;
		}
	}

	/* Built-in virtual keys and the idle hint for mode timeouts. */
builtins:
	{
		struct mm_watcher *w = &r->engine.watcher;
		int moving = mm_motion_moving(&r->motion);
		int wheeling = mm_wheel_wheeling(&r->wheel);
		int idle = !moving && !wheeling;
		w->idle_hint = idle;
		if (!idle)
			w->not_idle_ms = now_ms;

		struct {
			const char *name;
			int on;
		} vks[] = {
		    {"ismoving", moving},
		    {"iswheeling", wheeling},
		    {"isidling", idle},
		};
		for (size_t i = 0; i < sizeof vks / sizeof *vks; i++) {
			int k = mm_key_lookup(r->ctx.reg, vks[i].name);
			if (k < 0)
				continue;
			if (vks[i].on)
				mm_keyset_add(&w->virtual_pressed, k);
			else
				w->virtual_pressed.bits[k / 64] &=
				    ~(1ULL << (k % 64));
		}
	}
}

/* ------------------------------------------------------------- reload */

static long file_mtime(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 ? (long)st.st_mtime : -1;
}

static void wmodes_free(struct mm_wmode *modes, size_t n)
{
	for (size_t i = 0; i < n; i++)
		for (size_t e = 0; e < modes[i].n_entries; e++) {
			mm_combolist_free(&modes[i].entries[e].combos);
			for (size_t c = 0; c < modes[i].entries[e].n_cmds; c++)
				mm_command_free(&modes[i].entries[e].cmds[c]);
			free(modes[i].entries[e].cmds);
		}
	free(modes);
}

/*
 * Re-reads the configuration; the running engine keeps the old one when
 * the new file fails to parse (mousemaster's reload semantics). On
 * success the whole engine object graph is rebuilt and the watcher
 * restarts in idle-mode; only the platform layer is long-lived.
 */
static void runtime_reload(struct mm_runtime *r)
{
	char err[256];
	struct mm_config fresh;
	struct mm_duration default_dur = {0, -1};

	if (mm_config_parse_file(r->config_path, &fresh, err, sizeof err) <
	    0) {
		fprintf(stderr, "mm: reload failed, keeping old config: %s\n",
			err);
		return;
	}

	hint_hide(r);
	grid_hide(r);
	wmodes_free(r->wmodes, r->n_wmodes);
	mm_config_free(&r->cfg);
	r->cfg = fresh;
	if (r->cfg.default_move_duration.min_ms >= 0)
		default_dur = r->cfg.default_move_duration;
	build_wmodes(r);

	struct mm_watcher_ops ops = r->engine.watcher.ops;
	mm_watcher_init(&r->engine.watcher, &r->ctx, r->wmodes, r->n_wmodes,
			&default_dur, &ops);
	for (size_t i = 0; i < r->cfg.n_initially_pressed; i++)
		mm_keyset_add(&r->engine.watcher.virtual_pressed,
			      r->cfg.initially_pressed[i]);
	if (mm_watcher_find_mode(&r->engine.watcher, "idle-mode"))
		mm_watcher_switch_mode(&r->engine.watcher, "idle-mode",
				       (long)(get_time_us() / 1000));
	printf("mm: configuration reloaded (%zu modes)\n", r->n_wmodes);
}

/* ------------------------------------------------------------------ run */

int mm_runtime_load(struct platform *platform, const char *config_path)
{
	char err[256];
	struct mm_duration default_dur = {0, -1};

	memset(&rt, 0, sizeof rt);
	rt.platform = platform;
	snprintf(rt.config_path, sizeof rt.config_path, "%s", config_path);
	rt.config_mtime = file_mtime(config_path);

	if (mm_config_parse_file(config_path, &rt.cfg, err, sizeof err) < 0) {
		fprintf(stderr, "mm: %s: %s\n", config_path, err);
		return -1;
	}
	rt.ctx.reg = &rt.cfg.reg;
	rt.ctx.aliases = &rt.cfg.aliases;
	if (rt.cfg.default_move_duration.min_ms >= 0)
		default_dur = rt.cfg.default_move_duration;

	if (build_wmodes(&rt) < 0)
		return -1;

	{
		struct mm_motion_cfg mc = {200, 750, 1000, 1000,
					   MM_CURVE_POLYNOMIAL, 1, 30000};
		mm_motion_init(&rt.motion, &mc);
		mm_wheel_init(&rt.wheel, &mc);
	}

	struct mm_features features = {
	    .ud = &rt,
	    .start_move = feat_start_move,
	    .stop_move = feat_stop_move,
	    .start_wheel = feat_start_wheel,
	    .stop_wheel = feat_stop_wheel,
	    .button = feat_button,
	    .snap = feat_snap,
	    .grid_shrink = feat_grid_shrink,
	    .grid_move = feat_grid_move,
	    .grid_center = feat_grid_center,
	    .move_to_last_hint = feat_move_to_last_hint,
	    .position = feat_position,
	    .tick = feat_tick,
	    .mode_changed = feat_mode_changed,
	};

	mm_engine_init(&rt.engine, platform, &rt.ctx, rt.wmodes, rt.n_wmodes,
		       &default_dur, &features);

	/* Initially pressed virtual keys, and ismacos always. */
	for (size_t i = 0; i < rt.cfg.n_initially_pressed; i++)
		mm_keyset_add(&rt.engine.watcher.virtual_pressed,
			      rt.cfg.initially_pressed[i]);
	{
		int k = mm_key_lookup(rt.ctx.reg, "ismacos");
		if (k >= 0)
			mm_keyset_add(&rt.engine.watcher.virtual_pressed, k);
	}

	/* Start in idle-mode. */
	if (mm_watcher_find_mode(&rt.engine.watcher, "idle-mode"))
		mm_watcher_switch_mode(&rt.engine.watcher, "idle-mode",
				       (long)(get_time_us() / 1000));
	else
		feat_mode_changed(&rt, rt.engine.watcher.mode);

	printf("mm: loaded %zu modes from %s\n", rt.n_wmodes, config_path);
	return 0;
}

int mm_runtime_run(struct platform *platform, const char *config_path)
{
	if (mm_runtime_load(platform, config_path) < 0)
		return -1;
	/* warpd's hint renderer needs one-time colors/font setup. */
	if (platform->init_hint)
		platform->init_hint("#1c1c1eff", "#a1aba7ff", 4, "Arial");
	mm_engine_run(&rt.engine);
	return 0;
}

/* Test access: the loaded watcher and its modes. */
struct mm_watcher *mm_runtime_watcher(void)
{
	return &rt.engine.watcher;
}

/* Test access: one engine tick without a platform. */
void mm_runtime_test_tick(double delta_seconds, long now_ms)
{
	feat_tick(&rt, delta_seconds, now_ms);
}

/* Hook used by the engine loop: hint selection supersedes combos. */
int mm_runtime_hint_key(int key, int pressed)
{
	return hint_key(&rt, key, pressed);
}
