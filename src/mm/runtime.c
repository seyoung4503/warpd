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
};

static struct mm_runtime rt;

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

static double bag_double(const struct mm_mode *mode, const char *section,
			 const char *key, double dflt)
{
	const struct mm_bag *bag = mm_mode_bag(mode, section);
	const char *v = bag ? mm_bag_value(bag, key) : NULL;
	return v ? atof(v) : dflt;
}

static const char *bag_str(const struct mm_mode *mode, const char *section,
			   const char *key)
{
	const struct mm_bag *bag = mm_mode_bag(mode, section);
	return bag ? mm_bag_value(bag, key) : NULL;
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
		if (src->timeout.enabled == 1 && src->timeout.ms > 0 &&
		    src->timeout.mode) {
			dst->timeout_ms = src->timeout.ms;
			snprintf(dst->timeout_mode, sizeof dst->timeout_mode,
				 "%s", src->timeout.mode);
			dst->timeout_only_if_idle =
			    src->timeout.only_if_idle == 1;
		}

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

/* --------------------------------------------------------------- hints */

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

	r->platform->mouse_get_position(&scr, NULL, NULL);
	r->platform->screen_get_dimensions(scr, &w, &h);

	memset(&spec, 0, sizeof spec);
	spec.x = 0;
	spec.y = 0;
	spec.w = w;
	spec.h = h;
	spec.cell_w = bag_double(NULL, "", "", 0); /* fixed sizing below */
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
}

static void feat_tick(void *ud, double delta)
{
	struct mm_runtime *r = ud;
	int dx, dy;
	double wdx, wdy;

	mm_motion_update(&r->motion, delta, &dx, &dy);
	if (dx || dy) {
		screen_t scr;
		int x, y;
		r->platform->mouse_get_position(&scr, &x, &y);
		r->platform->mouse_move(scr, x + dx, y + dy);
	}

	mm_wheel_update(&r->wheel, delta, &wdx, &wdy);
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

	/* Mode timeout. */
	const struct mm_wmode *wm = r->engine.watcher.mode;
	if (wm && wm->timeout_ms > 0) {
		long now = (long)(get_time_us() / 1000);
		long begin = r->mode_entry_ms > r->engine.watcher.last_event_ms
				 ? r->mode_entry_ms
				 : r->engine.watcher.last_event_ms;
		int idle_ok = !wm->timeout_only_if_idle ||
			      !mm_motion_moving(&r->motion);
		if (idle_ok && now - begin >= wm->timeout_ms)
			mm_watcher_switch_mode(&r->engine.watcher,
					       wm->timeout_mode, now);
	}
}

/* ------------------------------------------------------------------ run */

int mm_runtime_load(struct platform *platform, const char *config_path)
{
	char err[256];
	struct mm_duration default_dur = {0, -1};

	memset(&rt, 0, sizeof rt);
	rt.platform = platform;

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
	    .tick = feat_tick,
	    .mode_changed = feat_mode_changed,
	};

	mm_engine_init(&rt.engine, platform, &rt.ctx, rt.wmodes, rt.n_wmodes,
		       &default_dur, &features);

	/* Initially pressed virtual keys. */
	for (size_t i = 0; i < rt.cfg.n_initially_pressed; i++)
		mm_keyset_add(&rt.engine.watcher.virtual_pressed,
			      rt.cfg.initially_pressed[i]);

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
	mm_engine_run(&rt.engine);
	return 0;
}

/* Test access: the loaded watcher and its modes. */
struct mm_watcher *mm_runtime_watcher(void)
{
	return &rt.engine.watcher;
}

/* Hook used by the engine loop: hint selection supersedes combos. */
int mm_runtime_hint_key(int key, int pressed)
{
	return hint_key(&rt, key, pressed);
}
