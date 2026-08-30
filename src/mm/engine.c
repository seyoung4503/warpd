#include "engine.h"
#include "runtime.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

uint64_t get_time_us();

#define REPEAT_DELAY_MS 500
#define REPEAT_INTERVAL_MS 25
#define TICK_MS 10

/* mousemaster key names -> warpd platform key names where they differ. */
static const struct {
	const char *mm;
	const char *warpd;
} name_map[] = {
	{"leftwin", "leftmeta"},   {"rightwin", "rightmeta"},
	{"leftctrl", "leftcontrol"}, {"rightctrl", "rightcontrol"},
	{"del", "delete"},         {"enter", "\r"},
	{"tab", "\t"},             {"numpadmultiply", "kpmultiply"},
	{"numpadadd", "kpplus"},   {"numpadsubtract", "kpminus"},
	{"numpaddecimal", "kpdecimal"}, {"numpaddivide", "kpdivide"},
};

static const char *warpd_name(const char *mm_name)
{
	static char buf[32];

	for (size_t i = 0; i < sizeof name_map / sizeof *name_map; i++)
		if (!strcmp(name_map[i].mm, mm_name))
			return name_map[i].warpd;
	if (!strncmp(mm_name, "numpad", 6) && mm_name[6] >= '0' &&
	    mm_name[6] <= '9' && !mm_name[7]) {
		snprintf(buf, sizeof buf, "kp%c", mm_name[6]);
		return buf;
	}
	return mm_name;
}

/*
 * Modifier keys pass through the grab natively (the tap never eats
 * flagsChanged events — eating them desyncs the system modifier state
 * and breaks IME language switching), so the engine must never
 * re-inject or repeat them.
 */
static int is_modifier_key(const struct mm_engine *e, int key)
{
	static const char *const names[] = {
	    "leftshift", "rightshift", "leftctrl", "rightctrl",
	    "leftalt",   "rightalt",   "leftwin",  "rightwin",
	};
	const char *name = mm_key_name(e->ctx->reg, key);

	if (!name)
		return 0;
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		if (!strcmp(name, names[i]))
			return 1;
	return 0;
}

static void build_key_map(struct mm_engine *e)
{
	const struct mm_keyreg *reg = e->ctx->reg;

	memset(e->code_of, 0, sizeof e->code_of);
	for (int i = 0; i < 256; i++)
		e->key_of[i] = -1;

	for (size_t k = 0; k < reg->n; k++) {
		int shifted = 0;
		if (reg->keys[k].kind == MM_KEY_VIRTUAL)
			continue;
		uint8_t code = e->platform->input_lookup_code(
		    warpd_name(reg->keys[k].name), &shifted);
		if (!code || shifted)
			continue;
		e->code_of[k] = code;
		if (e->key_of[code] < 0)
			e->key_of[code] = (int)k;
	}
}

/* ------------------------------------------------------------- commands */

struct engine_ud {
	struct mm_engine *e;
};

static void engine_send_key(void *ud, int key, int pressed)
{
	struct mm_engine *e = ((struct engine_ud *)ud)->e;
	uint8_t code = e->code_of[key];

	/* Modifiers are never suppressed by the tap, so a regurgitation
	 * of one must not inject a synthetic duplicate. */
	if (is_modifier_key(e, key))
		return;

	if (code && e->platform && e->platform->send_key)
		e->platform->send_key(code, pressed);

	/* Re-injected holds need synthetic auto-repeat: the grab eats the
	 * OS repeats and CGEventPost keys do not repeat on their own. */
	if (pressed) {
		e->repeat_code = code;
		e->repeat_started = 0;
	} else if (e->repeat_code == code) {
		e->repeat_code = -1;
	}
}

static void engine_run_command(void *ud, const struct mm_command *cmd,
			       const struct mm_match *match)
{
	struct mm_engine *e = ((struct engine_ud *)ud)->e;
	struct mm_features *f = &e->features;

	switch (cmd->kind) {
	case MM_CMD_START_MOVE:
		if (f->start_move)
			f->start_move(f->ud, cmd->dir);
		break;
	case MM_CMD_STOP_MOVE:
		if (f->stop_move)
			f->stop_move(f->ud, cmd->dir);
		break;
	case MM_CMD_START_WHEEL:
		if (f->start_wheel)
			f->start_wheel(f->ud, cmd->dir);
		break;
	case MM_CMD_STOP_WHEEL:
		if (f->stop_wheel)
			f->stop_wheel(f->ud, cmd->dir);
		break;
	case MM_CMD_PRESS_BUTTON:
		if (f->button)
			f->button(f->ud, cmd->button, 1, 0);
		break;
	case MM_CMD_RELEASE_BUTTON:
		if (f->button)
			f->button(f->ud, cmd->button, 0, 0);
		break;
	case MM_CMD_TOGGLE_BUTTON:
		if (f->button)
			f->button(f->ud, cmd->button, 1, 1);
		break;
	case MM_CMD_SNAP:
		if (f->snap)
			f->snap(f->ud, cmd->dir);
		break;
	case MM_CMD_SHRINK_GRID:
		if (f->grid_shrink)
			f->grid_shrink(f->ud, cmd->dir);
		break;
	case MM_CMD_MOVE_GRID:
		if (f->grid_move)
			f->grid_move(f->ud, cmd->dir);
		break;
	case MM_CMD_MOVE_TO_GRID_CENTER:
		if (f->grid_center)
			f->grid_center(f->ud);
		break;
	case MM_CMD_MOVE_TO_LAST_SELECTED_HINT:
		if (f->move_to_last_hint)
			f->move_to_last_hint(f->ud);
		break;
	case MM_CMD_POSITION_SAVE:
	case MM_CMD_POSITION_UNSAVE:
	case MM_CMD_POSITION_CLEAR:
	case MM_CMD_POSITION_CYCLE:
		if (f->position)
			f->position(f->ud, cmd->kind, cmd->cycle_delta);
		break;
	case MM_CMD_MACRO:
		mm_engine_run_macro(e, &cmd->macro, match);
		break;
	default:
		break;
	}
}

/* Marks every platform code a combo move could consume. */
static void compute_eat_mask(struct mm_engine *e, const struct mm_wmode *mode)
{
	const struct mm_keyreg *reg = e->ctx->reg;

	memset(e->eat_mask, 0, sizeof e->eat_mask);

	for (size_t en = 0; en < mode->n_entries; en++)
		for (size_t a = 0; a < mode->entries[en].combos.n; a++) {
			const struct mm_combo *c =
			    &mode->entries[en].combos.v[a];
			for (size_t s = 0; s < c->n_sets; s++)
				for (size_t m = 0; m < c->sets[s].n; m++) {
					const struct mm_move *mv =
					    &c->sets[s].moves[m];
					const struct mm_keyset *set = NULL;
					int invert = 0;

					if (mv->kind == MM_MOVE_WAIT) {
						if (!mv->wait_eat)
							continue;
						if (mv->scope != MM_WAIT_KEYS) {
							invert = 1;
						} else {
							set = &mv->ignored;
							invert = mv->all_except;
						}
					} else {
						set = &mv->key.keys;
						invert = mv->key.negated;
					}

					if (invert) {
						memset(e->eat_mask, 1,
						       sizeof e->eat_mask);
						return;
					}
					for (size_t k = 0; k < reg->n; k++)
						if (mm_keyset_has(set, (int)k) &&
						    e->code_of[k])
							e->eat_mask
							    [e->code_of[k]] = 1;
				}
		}
}

static void apply_input_policy(struct mm_engine *e, const struct mm_wmode *mode)
{
	if (!e->platform)
		return;

	if (!strcmp(mode->name, "idle-mode") &&
	    e->platform->input_set_eat_mask) {
		compute_eat_mask(e, mode);
		e->platform->input_ungrab_keyboard();
		e->platform->input_set_eat_mask(e->eat_mask);
		e->grabbing = 0;
	} else {
		if (e->platform->input_set_eat_mask)
			e->platform->input_set_eat_mask(NULL);
		e->platform->input_grab_keyboard();
		e->grabbing = 1;
	}
}

static void engine_mode_changed(void *ud, const struct mm_wmode *mode)
{
	struct mm_engine *e = ((struct engine_ud *)ud)->e;

	apply_input_policy(e, mode);
	if (e->features.mode_changed)
		e->features.mode_changed(e->features.ud, mode);
}

/* -------------------------------------------------------------- macros */

/* Resolves an alias-backed output move to the concrete matched key. */
static int resolve_output_key(const struct mm_engine *e,
			      const struct mm_macro *macro,
			      const struct mm_match *match,
			      const struct mm_keyref *ref, int nth,
			      int *out_key)
{
	int key = ref->key;

	if (ref->alias >= 0 && match) {
		for (size_t i = 0; i < match->n_alias_keys; i++)
			if (match->alias_keys[i].alias == ref->alias &&
			    match->alias_keys[i].n) {
				size_t idx = nth;
				if (idx >= match->alias_keys[i].n)
					idx = match->alias_keys[i].n - 1;
				key = match->alias_keys[i].keys[idx];
			}
		if (key < 0)
			for (size_t i = 0; i < match->n_negated; i++)
				if (match->negated[i].alias == ref->alias)
					key = match->negated[i].bound;
	}
	if (key < 0)
		return -1;

	/* Alias remap: broadcast, positional, or per-key. */
	for (size_t i = 0; i < macro->n_remaps; i++) {
		const struct mm_remap_entry *r = &macro->remaps[i];
		if (r->alias != ref->alias)
			continue;
		if (r->from_key < 0 || r->from_key == key) {
			key = r->to_key;
			break;
		}
	}

	*out_key = key;
	return 0;
}

void mm_engine_run_macro(struct mm_engine *e, const struct mm_macro *macro,
			 const struct mm_match *match)
{
	for (size_t i = 0; i < macro->n; i++) {
		const struct mm_macro_move *mv = &macro->moves[i];
		int key;

		switch (mv->kind) {
		case MM_MACRO_OS_PRESS:
		case MM_MACRO_OS_RELEASE:
			if (resolve_output_key(e, macro, match, &mv->key, 0,
					       &key) < 0)
				break;
			if (e->code_of[key] && e->platform &&
			    e->platform->send_key)
				e->platform->send_key(
				    e->code_of[key],
				    mv->kind == MM_MACRO_OS_PRESS);
			break;
		case MM_MACRO_TEXT:
			if (e->platform && e->platform->type_text)
				e->platform->type_text(mv->text);
			break;
		case MM_MACRO_WAIT:
			/* Coarse: macros run on the logic thread. */
			{
				struct timespec ts = {
				    mv->wait_ms / 1000,
				    (mv->wait_ms % 1000) * 1000000L};
				nanosleep(&ts, NULL);
			}
			break;
		case MM_MACRO_WATCH_PRESS:
		case MM_MACRO_WATCH_RELEASE:
		case MM_MACRO_WATCH_TAP:
			/* Virtual keys are handled inside the watcher. */
			break;
		}
	}
}

/* ------------------------------------------------------------------ API */

static struct engine_ud g_ud;

int mm_engine_init(struct mm_engine *e, struct platform *platform,
		   struct mm_parse_ctx *ctx, struct mm_wmode *modes,
		   size_t n_modes, const struct mm_duration *default_dur,
		   const struct mm_features *features)
{
	struct mm_watcher_ops ops;

	memset(e, 0, sizeof *e);
	e->platform = platform;
	e->ctx = ctx;
	e->repeat_code = -1;
	if (features)
		e->features = *features;

	g_ud.e = e;
	ops.ud = &g_ud;
	ops.run_command = engine_run_command;
	ops.send_key = engine_send_key;
	ops.mode_changed = engine_mode_changed;

	mm_watcher_init(&e->watcher, ctx, modes, n_modes, default_dur, &ops);
	if (platform)
		build_key_map(e);
	return 0;
}

int mm_engine_event(struct mm_engine *e, int mm_key, int pressed, long now_ms)
{
	struct mm_key_event ev = {now_ms, mm_key, pressed};
	return mm_watcher_key_event(&e->watcher, &ev);
}

void mm_engine_tick(struct mm_engine *e, long now_ms)
{
	mm_watcher_update(&e->watcher, now_ms);

	if (e->repeat_code >= 0 && e->platform && e->platform->send_key) {
		if (!e->repeat_started) {
			e->repeat_next_ms = now_ms + REPEAT_DELAY_MS;
			e->repeat_started = 1;
		} else if (now_ms >= e->repeat_next_ms) {
			e->platform->send_key((uint8_t)e->repeat_code, 1);
			e->repeat_next_ms = now_ms + REPEAT_INTERVAL_MS;
		}
	}

	if (e->features.tick)
		e->features.tick(e->features.ud, TICK_MS / 1000.0, now_ms);
}

void mm_engine_run(struct mm_engine *e)
{
	long last_ms = get_time_us() / 1000;

	e->running = 1;
	apply_input_policy(e, e->watcher.mode);

	while (e->running) {
		struct input_event *ev =
		    e->platform->input_next_event(TICK_MS);
		long now_ms = get_time_us() / 1000;

		if (ev) {
			int key = e->key_of[ev->code];
			if (getenv("MM_DEBUG"))
				fprintf(stderr, "ev code=%d key=%s pressed=%d grab=%d mask=%d\n",
					ev->code,
					key >= 0 ? mm_key_name(e->ctx->reg, key) : "?",
					ev->pressed, e->grabbing,
					e->eat_mask[ev->code]);
			if (key >= 0) {
				int eat;
				/* Hint selection supersedes combos, but the
				 * watcher's key state must stay in sync. */
				if (mm_runtime_hint_key(key, ev->pressed)) {
					mm_watcher_note_consumed(
					    &e->watcher, key, ev->pressed);
					mm_engine_tick(e, now_ms);
					continue;
				}
				/* Was this event suppressed at the tap?
				 * Grab mode eats everything; selective
				 * mode eats only masked codes. Events
				 * that flowed through natively must not
				 * be re-injected. */
				int suppressed = e->grabbing ||
						 e->eat_mask[ev->code];
				eat = mm_engine_event(e, key, ev->pressed,
						      now_ms);
				/* Modifiers already passed through the
				 * tap; re-injecting would double them. */
				if (suppressed && !eat &&
				    !is_modifier_key(e, key) &&
				    e->platform->send_key)
					e->platform->send_key(ev->code,
							      ev->pressed);
			} else if (e->grabbing && e->platform->send_key) {
				/* Unmapped keys pass straight through. */
				e->platform->send_key(ev->code, ev->pressed);
			}
		}

		mm_engine_tick(e, now_ms);
		(void)last_ms;
		last_ms = now_ms;
	}

	e->platform->input_ungrab_keyboard();
}
