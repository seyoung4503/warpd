/*
 * ComboWatcher core, ported from mousemaster's ComboWatcher.java.
 *
 * Faithful behaviours: per-event matching of every combo of the current
 * mode, eat verdicts from the matched move, precondition evaluation
 * against pressed/virtual keys minus what the sequence explains,
 * command ordering (SwitchMode and BreakComboPreparation last, longest
 * combo wins), second-pass matching after a mode switch with switches
 * suppressed, trailing-min combos fired on wall-clock deadlines,
 * all-wait combos driven from update(), regurgitation of keys eaten by
 * combos that died, unhandled-key pass-through contagion, and a
 * preparation that survives mode switches.
 */

#include "watcher.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------- helpers */

static void compute_precond_keys(struct mm_watcher *w);
static int watcher_key_event(struct mm_watcher *w, const struct mm_key_event *ev);

struct mm_wmode *mm_watcher_find_mode(struct mm_watcher *w, const char *name)
{
	for (size_t i = 0; i < w->n_modes; i++)
		if (!strcmp(w->modes[i].name, name))
			return &w->modes[i];
	return NULL;
}

/* Does this combo absorb events through an eating wait (+{...})? */
static int combo_wait_eats(const struct mm_combo *c)
{
	for (size_t i = 0; i < c->n_sets; i++)
		for (size_t j = 0; j < c->sets[i].n; j++) {
			const struct mm_move *m = &c->sets[i].moves[j];
			if (m->kind == MM_MOVE_WAIT && m->wait_eat &&
			    (m->scope != MM_WAIT_KEYS || m->all_except ||
			     !mm_keyset_empty(&m->ignored)))
				return 1;
		}
	return 0;
}

static int combo_is_all_wait(const struct mm_combo *c)
{
	if (!c->n_sets)
		return 0;
	for (size_t i = 0; i < c->n_sets; i++) {
		const struct mm_moveset *s = &c->sets[i];
		for (size_t j = 0; j < s->n; j++)
			if (s->moves[j].kind != MM_MOVE_WAIT)
				return 0;
	}
	return 1;
}

static int key_is_virtual(const struct mm_watcher *w, int key)
{
	return w->ctx->reg->keys[key].kind == MM_KEY_VIRTUAL;
}

/*
 * Pressed-precondition check. Candidate keys: physically pressed plus
 * pressed virtual keys, minus keys the matched sequence explains
 * (matched presses and wait-absorbed presses). A virtual key the group
 * does not name is ignored entirely (it never disturbs a combo that
 * does not mention it, and does not falsify "none").
 */
static int precondition_ok(const struct mm_watcher *w,
			   const struct mm_combo *combo,
			   const struct mm_match *match)
{
	const struct mm_precondition *pre = &combo->pre;
	struct mm_keyset cand;

	cand = w->pressed;
	mm_keyset_union(&cand, &w->virtual_pressed);

	if (match) {
		for (size_t i = 0; i < match->n_moves; i++)
			if (match->moves[i].is_press)
				cand.bits[match->moves[i].key / 64] &=
				    ~(1ULL << (match->moves[i].key % 64));
		for (int k = 0; k < MM_MAX_KEYS; k++)
			if (mm_keyset_has(&match->absorbed_pressed, k))
				cand.bits[k / 64] &= ~(1ULL << (k % 64));
	}

	if (pre->has_unpressed)
		for (int k = 0; k < MM_MAX_KEYS; k++)
			if (mm_keyset_has(&pre->unpressed, k) &&
			    mm_keyset_has(&cand, k))
				return 0;

	if (pre->n_apps_must) {
		int ok = 0;
		for (size_t i = 0; i < pre->n_apps_must; i++)
			if (w->active_app &&
			    !strcmp(w->active_app, pre->apps_must[i]))
				ok = 1;
		if (!ok)
			return 0;
	}
	for (size_t i = 0; i < pre->n_apps_must_not; i++)
		if (w->active_app &&
		    !strcmp(w->active_app, pre->apps_must_not[i]))
			return 0;

	if (!pre->n_pressed)
		return 1;

	for (size_t g = 0; g < pre->n_pressed; g++) {
		const struct mm_pressed_group *grp = &pre->pressed[g];
		struct mm_keyset uni;
		mm_keyset_clear(&uni);
		for (size_t s = 0; s < grp->n; s++)
			mm_keyset_union(&uni, &grp->sets[s]);

		int ok = 1;
		for (int k = 0; k < MM_MAX_KEYS && ok; k++) {
			if (!mm_keyset_has(&cand, k))
				continue;
			if (key_is_virtual(w, k) && !mm_keyset_has(&uni, k))
				continue; /* unnamed virtual key: ignored */
			if (grp->none || !mm_keyset_has(&uni, k))
				ok = 0;
		}
		if (ok && !grp->none)
			for (size_t s = 0; s < grp->n && ok; s++) {
				int any = 0;
				for (int k = 0; k < MM_MAX_KEYS; k++)
					if (mm_keyset_has(&grp->sets[s], k) &&
					    mm_keyset_has(&cand, k))
						any = 1;
				if (!any)
					ok = 0;
			}
		if (ok)
			return 1;
	}
	return 0;
}

int mm_watcher_precondition(const struct mm_watcher *w,
			    const struct mm_combo *combo)
{
	return precondition_ok(w, combo, NULL);
}

/* ------------------------------------------------------- eaten tracking */

static struct mm_eaten_key *eaten_find(struct mm_watcher *w, int key)
{
	for (size_t i = 0; i < w->n_eaten; i++)
		if (w->eaten[i].key == key)
			return &w->eaten[i];
	return NULL;
}

static void eaten_remove(struct mm_watcher *w, const struct mm_eaten_key *e)
{
	size_t idx = e - w->eaten;
	memmove(&w->eaten[idx], &w->eaten[idx + 1],
		(w->n_eaten - idx - 1) * sizeof(*w->eaten));
	w->n_eaten--;
}

/* ---------------------------------------------------------- run commands */

struct fired {
	const struct mm_wentry *entry;
	struct mm_match match;
};

/* Resolves a macro output keyref to the concrete key: alias bindings
 * from the match, then the macro's alias remap. -1 when unresolvable. */
static int macro_resolve_key(const struct mm_macro *macro,
			     const struct mm_match *match,
			     const struct mm_keyref *ref)
{
	int key = ref->key;

	if (ref->alias >= 0 && match) {
		for (size_t i = 0; i < match->n_alias_keys; i++)
			if (match->alias_keys[i].alias == ref->alias &&
			    match->alias_keys[i].n)
				key = match->alias_keys[i].keys[0];
		if (key < 0)
			for (size_t i = 0; i < match->n_negated; i++)
				if (match->negated[i].alias == ref->alias)
					key = match->negated[i].bound;
	}
	if (key < 0)
		return -1;

	for (size_t i = 0; i < macro->n_remaps; i++) {
		const struct mm_remap_entry *r = &macro->remaps[i];
		if (r->alias != ref->alias)
			continue;
		if (r->from_key < 0 || r->from_key == key) {
			key = r->to_key;
			break;
		}
	}
	return key;
}

static void run_entry_commands(struct mm_watcher *w, const struct fired *f,
			       long now_ms)
{
	const char *switch_to = NULL;
	int break_prep = 0;

	for (size_t c = 0; c < f->entry->n_cmds; c++) {
		const struct mm_command *cmd = &f->entry->cmds[c];

		switch (cmd->kind) {
		case MM_CMD_SWITCH_MODE:
			if (!w->switching)
				switch_to = cmd->name;
			break;
		case MM_CMD_BREAK_PREP:
			break_prep = 1;
			break;
		case MM_CMD_SET_VARIABLE:
			for (size_t v = 0; v < w->n_vars; v++)
				if (!strcmp(w->variables[v], cmd->name))
					goto set_done;
			if (w->n_vars < MM_MAX_VARS)
				snprintf(w->variables[w->n_vars++],
					 sizeof w->variables[0], "%s",
					 cmd->name);
		set_done:
			break;
		case MM_CMD_UNSET_VARIABLE:
			for (size_t v = 0; v < w->n_vars; v++)
				if (!strcmp(w->variables[v], cmd->name)) {
					memmove(&w->variables[v],
						&w->variables[v + 1],
						(w->n_vars - v - 1) *
						    sizeof w->variables[0]);
					w->n_vars--;
					break;
				}
			break;
		case MM_CMD_RESET_VARIABLES:
			w->n_vars = 0;
			break;
		default:
			if (w->ops.run_command)
				w->ops.run_command(w->ops.ud, cmd, &f->match);
			break;
		}

		/* Macro watcher-moves: virtual keys flip state; real keys
		 * are fed back through the combo engine ("-> home"
		 * completes another combo's tap, "-> #key ~key" likewise
		 * through a remap). */
		if (cmd->kind == MM_CMD_MACRO) {
			for (size_t mv = 0; mv < cmd->macro.n; mv++) {
				const struct mm_macro_move *m =
				    &cmd->macro.moves[mv];
				int key = macro_resolve_key(&cmd->macro,
							    &f->match,
							    &m->key);
				if (key < 0)
					continue;
				if (m->kind != MM_MACRO_WATCH_PRESS &&
				    m->kind != MM_MACRO_WATCH_RELEASE &&
				    m->kind != MM_MACRO_WATCH_TAP)
					continue;
				if (key_is_virtual(w, key)) {
					if (m->kind != MM_MACRO_WATCH_RELEASE)
						mm_watcher_virtual_key(
						    w, key, 1, now_ms);
					if (m->kind != MM_MACRO_WATCH_PRESS)
						mm_watcher_virtual_key(
						    w, key, 0, now_ms);
				} else {
					struct mm_key_event ev = {now_ms, key,
								  1};
					if (m->kind != MM_MACRO_WATCH_RELEASE)
						mm_watcher_key_event(w, &ev);
					if (m->kind != MM_MACRO_WATCH_PRESS) {
						ev.pressed = 0;
						mm_watcher_key_event(w, &ev);
					}
				}
			}
		}
	}

	if (break_prep)
		mm_prep_clear(&w->prep);
	if (switch_to)
		mm_watcher_switch_mode(w, switch_to, now_ms);
}

/* ------------------------------------------------------------ processing */

struct round {
	int eat;
	int any_match;      /* any (partial or complete) match this round */
	int event_in_match; /* the new event is part of some match */
	struct fired fired[32];
	size_t n_fired;
	/* entries (by index) whose combos still match, for regurgitation */
	int entry_alive[MM_MAX_ENTRIES];
};

static void process_mode(struct mm_watcher *w, const struct mm_key_event *ev,
			 struct round *r)
{
	memset(r, 0, sizeof *r);

	for (size_t e = 0; e < w->mode->n_entries; e++) {
		struct mm_wentry *entry = &w->mode->entries[e];

		for (size_t a = 0; a < entry->combos.n; a++) {
			const struct mm_combo *combo = &entry->combos.v[a];
			struct mm_match match;

			if (combo_is_all_wait(combo))
				continue;

			mm_prep_match(&w->prep, w->ctx, combo, &w->default_dur,
				      &match);

			/* A fired entry stays blocked from re-running only
			 * while its combo still matches completely; once
			 * the preparation moves on it can fire again. */
			if (w->entry_blocked[e] &&
			    (!match.matched || !match.complete))
				w->entry_blocked[e] = 0;

			if (!match.matched)
				continue;
			if (!precondition_ok(w, combo, &match))
				continue;

			r->any_match = 1;
			r->entry_alive[e] = 1;

			/* Does the new event belong to this match? */
			int last_idx = (int)w->prep.n - 1;
			int event_matched =
			    match.last_key_move_event_index == last_idx;
			int event_absorbed = match.last_event_absorbed;
			if (event_matched || event_absorbed)
				r->event_in_match = 1;
			if (event_absorbed && combo_wait_eats(combo))
				r->eat = 1;

			if (event_matched && match.n_moves) {
				const struct mm_resolved_move *lm =
				    &match.moves[match.n_moves - 1];
				if (lm->key == ev->key &&
				    lm->is_press == ev->pressed && lm->eat)
					r->eat = 1;
				/* Releases of eaten presses are eaten. */
				if (!ev->pressed && lm->key == ev->key) {
					struct mm_eaten_key *ek =
					    eaten_find(w, ev->key);
					if (ek && !ek->regurgitated)
						r->eat = 1;
				}
			}

			if (match.complete && !w->entry_blocked[e]) {
				long trailing_min = 0;
				if (match.n_moves) {
					const struct mm_resolved_move *lm =
					    &match.moves[match.n_moves - 1];
					if (lm->duration.min_ms > 0)
						trailing_min =
						    lm->duration.min_ms;
				}
				if (trailing_min > 0) {
					if (w->n_waiting <
					    sizeof w->waiting /
						sizeof w->waiting[0]) {
						struct mm_waiting *wt =
						    &w->waiting[w->n_waiting++];
						wt->entry = entry;
						wt->combo = combo;
						wt->match = match;
						wt->deadline_ms =
						    ev->time_ms + trailing_min;
					}
				} else if (r->n_fired < sizeof r->fired /
							    sizeof r->fired[0]) {
					r->fired[r->n_fired].entry = entry;
					r->fired[r->n_fired].match = match;
					r->n_fired++;
					w->entry_blocked[e] = 1;
				}
			}
			break; /* first matching alternative wins */
		}
	}
}

static void fire_all(struct mm_watcher *w, struct round *r, long now_ms)
{
	/* Longest combo has the last word (sorted ascending by moves). */
	for (size_t i = 1; i < r->n_fired; i++)
		for (size_t j = i; j > 0; j--)
			if (r->fired[j].match.n_moves <
			    r->fired[j - 1].match.n_moves) {
				struct fired tmp = r->fired[j];
				r->fired[j] = r->fired[j - 1];
				r->fired[j - 1] = tmp;
			}

	for (size_t i = 0; i < r->n_fired; i++) {
		run_entry_commands(w, &r->fired[i], now_ms);

		/* Keys consumed by a completed combo never regurgitate. */
		for (size_t mv = 0; mv < r->fired[i].match.n_moves; mv++) {
			struct mm_eaten_key *ek =
			    eaten_find(w, r->fired[i].match.moves[mv].key);
			if (ek)
				ek->completed = 1;
		}
	}
}

static void regurgitate_dead(struct mm_watcher *w, const struct round *r)
{
	for (size_t i = 0; i < w->n_eaten;) {
		struct mm_eaten_key *ek = &w->eaten[i];
		int alive = 0;

		if (ek->completed || ek->regurgitated) {
			i++;
			continue;
		}
		for (size_t j = 0; j < ek->n_eaters; j++) {
			size_t idx = ek->eaters[j] - w->mode->entries;
			if (idx < w->mode->n_entries && r->entry_alive[idx])
				alive = 1;
		}
		if (alive) {
			i++;
			continue;
		}
		/* All eating combos died: replay the press to the OS. */
		if (w->ops.send_key)
			w->ops.send_key(w->ops.ud, ek->key, 1);
		ek->regurgitated = 1;
		if (!mm_keyset_has(&w->pressed, ek->key)) {
			if (w->ops.send_key)
				w->ops.send_key(w->ops.ud, ek->key, 0);
			eaten_remove(w, ek);
			continue;
		}
		i++;
	}
}

/* ------------------------------------------------------------------ API */

void mm_watcher_init(struct mm_watcher *w, struct mm_parse_ctx *ctx,
		     struct mm_wmode *modes, size_t n_modes,
		     const struct mm_duration *default_dur,
		     const struct mm_watcher_ops *ops)
{
	memset(w, 0, sizeof *w);
	w->ctx = ctx;
	w->modes = modes;
	w->n_modes = n_modes;
	w->default_dur = *default_dur;
	w->ops = *ops;
	w->mode = &modes[0];
	w->idle_hint = 1;
	compute_precond_keys(w);
}

static void compute_precond_keys(struct mm_watcher *w)
{
	mm_keyset_clear(&w->precond_keys);
	for (size_t e = 0; e < w->mode->n_entries; e++)
		for (size_t a = 0; a < w->mode->entries[e].combos.n; a++) {
			const struct mm_precondition *pre =
			    &w->mode->entries[e].combos.v[a].pre;
			if (pre->has_unpressed)
				mm_keyset_union(&w->precond_keys,
						&pre->unpressed);
			for (size_t g = 0; g < pre->n_pressed; g++)
				for (size_t s = 0; s < pre->pressed[g].n; s++)
					mm_keyset_union(
					    &w->precond_keys,
					    &pre->pressed[g].sets[s]);
		}
}

void mm_watcher_switch_mode(struct mm_watcher *w, const char *name,
			    long now_ms)
{
	struct mm_wmode *mode;

	if (!strcmp(name, "previous-mode-from-history-stack")) {
		mode = w->n_history ? w->history[--w->n_history] : NULL;
		if (!mode)
			mode = mm_watcher_find_mode(w, "idle-mode");
		if (!mode)
			return;
	} else {
		mode = mm_watcher_find_mode(w, name);
		if (!mode) {
			fprintf(stderr, "mm: unknown mode %s\n", name);
			return;
		}
		/* Already on the stack: this is a return, pop down to and
		 * including it. Otherwise push the current mode if asked. */
		int on_stack = -1;
		for (size_t i = 0; i < w->n_history; i++)
			if (w->history[i] == mode)
				on_stack = (int)i;
		if (on_stack >= 0)
			w->n_history = (size_t)on_stack;
		else if (w->mode && w->mode->push_to_history &&
			 w->n_history <
			     sizeof w->history / sizeof w->history[0])
			w->history[w->n_history++] = w->mode;
	}

	printf("mm: Switching to %s\n", mode->name);
	w->mode = mode;
	compute_precond_keys(w);
	w->mode_entry_ms = now_ms;
	w->n_waiting = 0;
	memset(w->entry_blocked, 0, sizeof w->entry_blocked);
	/* The combo preparation survives a mode change. */
	if (w->ops.mode_changed)
		w->ops.mode_changed(w->ops.ud, mode);
}

void mm_watcher_note_consumed(struct mm_watcher *w, int key, int pressed)
{
	if (pressed) {
		mm_keyset_add(&w->pressed, key);
	} else {
		w->pressed.bits[key / 64] &= ~(1ULL << (key % 64));
		struct mm_eaten_key *ek = eaten_find(w, key);
		if (ek)
			eaten_remove(w, ek);
	}
}

void mm_watcher_virtual_key(struct mm_watcher *w, int key, int pressed,
			    long now_ms)
{
	struct mm_key_event ev = {now_ms, key, pressed};

	if (pressed)
		mm_keyset_add(&w->virtual_pressed, key);
	else
		w->virtual_pressed.bits[key / 64] &= ~(1ULL << (key % 64));
	mm_prep_push(&w->prep, &ev);
}

int mm_watcher_key_event(struct mm_watcher *w, const struct mm_key_event *ev)
{
	struct round r;
	static int depth;

	/* Macro outputs feed back into the engine; a configuration can
	 * form a cycle, so cap the reentrancy depth instead of spinning. */
	if (depth > 8) {
		fprintf(stderr,
			"mm: macro feedback loop detected on key %s, "
			"dropping event\n",
			mm_key_name(w->ctx->reg, ev->key));
		return 0;
	}
	depth++;

	int eat = watcher_key_event(w, ev);
	depth--;
	return eat;
}

static int watcher_key_event(struct mm_watcher *w,
			     const struct mm_key_event *ev)
{
	struct round r;

	w->last_event_ms = ev->time_ms;
	w->n_waiting = 0; /* a new event re-decides waiting combos */

	/* Unhandled contagion: while an unhandled key is held, subsequent
	 * presses skip the engine entirely. */
	if (ev->pressed && !mm_keyset_empty(&w->unhandled_pressed)) {
		mm_keyset_add(&w->pressed, ev->key);
		mm_keyset_add(&w->unhandled_pressed, ev->key);
		return 0;
	}
	if (!ev->pressed && mm_keyset_has(&w->unhandled_pressed, ev->key)) {
		w->unhandled_pressed.bits[ev->key / 64] &=
		    ~(1ULL << (ev->key % 64));
		w->pressed.bits[ev->key / 64] &= ~(1ULL << (ev->key % 64));
		return 0;
	}

	if (ev->pressed)
		mm_keyset_add(&w->pressed, ev->key);
	else
		w->pressed.bits[ev->key / 64] &= ~(1ULL << (ev->key % 64));

	mm_prep_push(&w->prep, ev);
	process_mode(w, ev, &r);

	const struct mm_wmode *before = w->mode;
	fire_all(w, &r, ev->time_ms);

	/* Second pass in the new mode, mode switches suppressed. */
	if (w->mode != before) {
		struct round r2;
		w->switching = 1;
		process_mode(w, ev, &r2);
		fire_all(w, &r2, ev->time_ms);
		w->switching = 0;
		if (r2.eat)
			r.eat = 1;
		if (r2.any_match)
			r.any_match = 1;
		if (r2.event_in_match)
			r.event_in_match = 1;
	}

	/* Track eaten presses for regurgitation. */
	if (ev->pressed && r.eat) {
		if (w->n_eaten < MM_MAX_EVENTS) {
			struct mm_eaten_key *ek = &w->eaten[w->n_eaten++];
			memset(ek, 0, sizeof *ek);
			ek->key = ev->key;
			for (size_t e = 0; e < w->mode->n_entries &&
					   ek->n_eaters < 16;
			     e++)
				if (r.entry_alive[e])
					ek->eaters[ek->n_eaters++] =
					    &w->mode->entries[e];
			/* The key that completed a combo this round was
			 * consumed by it: it never regurgitates. */
			for (size_t i = 0; i < r.n_fired; i++)
				for (size_t mv = 0;
				     mv < r.fired[i].match.n_moves; mv++)
					if (r.fired[i].match.moves[mv].key ==
					    ev->key)
						ek->completed = 1;
		}
	}

	if (!ev->pressed) {
		struct mm_eaten_key *ek = eaten_find(w, ev->key);
		if (ek) {
			int alive = 0;
			for (size_t j = 0; j < ek->n_eaters; j++) {
				size_t idx =
				    ek->eaters[j] - w->mode->entries;
				if (idx < w->mode->n_entries &&
				    r.entry_alive[idx])
					alive = 1;
			}
			if (ek->regurgitated) {
				/* Press already replayed: pass the release. */
				eaten_remove(w, ek);
			} else if (ek->completed || alive) {
				eaten_remove(w, ek);
				r.eat = 1;
			} else {
				/* Every eating combo died: replay press and
				 * release to the OS (alsoRelease). */
				if (w->ops.send_key) {
					w->ops.send_key(w->ops.ud, ev->key, 1);
					w->ops.send_key(w->ops.ud, ev->key, 0);
				}
				eaten_remove(w, ek);
				r.eat = 1; /* the original release is consumed
					      by the replay */
			}
		}
	}

	regurgitate_dead(w, &r);

	/* Nothing matched: the preparation is not a prefix of anything —
	 * unless the key only serves a precondition (e.g. the held
	 * modifier of "_{leftalt} +c"), which passes through quietly and
	 * keeps the preparation intact. */
	if (!r.event_in_match &&
	    !mm_keyset_has(&w->precond_keys, ev->key)) {
		mm_prep_clear(&w->prep);
		if (ev->pressed && !r.eat) {
			mm_keyset_add(&w->unhandled_pressed, ev->key);
			if (w->mode->after_unhandled[0])
				mm_watcher_switch_mode(
				    w, w->mode->after_unhandled, ev->time_ms);
		}
	}

	return r.eat;
}

void mm_watcher_update(struct mm_watcher *w, long now_ms)
{
	/* Trailing-min combos whose deadline passed: re-verify against the
	 * preparation first — a break-combo-preparation or a newer event
	 * may have invalidated the match since it was queued. */
	for (size_t i = 0; i < w->n_waiting;) {
		if (now_ms >= w->waiting[i].deadline_ms) {
			struct fired f;
			struct mm_match now_match;
			f.entry = w->waiting[i].entry;
			f.match = w->waiting[i].match;
			mm_prep_match(&w->prep, w->ctx, w->waiting[i].combo,
				      &w->default_dur, &now_match);
			int still_valid =
			    now_match.matched && now_match.complete &&
			    precondition_ok(w, w->waiting[i].combo,
					    &now_match);
			memmove(&w->waiting[i], &w->waiting[i + 1],
				(w->n_waiting - i - 1) * sizeof(*w->waiting));
			w->n_waiting--;
			if (still_valid)
				run_entry_commands(w, &f, now_ms);
		} else {
			i++;
		}
	}

	/* Mode timeout. */
	if (w->mode->timeout_ms > 0 &&
	    (!w->mode->timeout_only_if_idle || w->idle_hint)) {
		long begin = w->mode_entry_ms;
		if (w->last_event_ms > begin)
			begin = w->last_event_ms;
		if (w->mode->timeout_only_if_idle && w->not_idle_ms > begin)
			begin = w->not_idle_ms;
		if (now_ms - begin >= w->mode->timeout_ms) {
			mm_watcher_switch_mode(w, w->mode->timeout_mode,
					       now_ms);
			return;
		}
	}

	/* All-wait combos (e.g. "to.same-mode=wait-1000"). */
	for (size_t e = 0; e < w->mode->n_entries; e++) {
		struct mm_wentry *entry = &w->mode->entries[e];
		if (w->entry_blocked[e])
			continue;
		for (size_t a = 0; a < entry->combos.n; a++) {
			const struct mm_combo *combo = &entry->combos.v[a];
			if (!combo_is_all_wait(combo))
				continue;
			long min = 0, max = -1;
			for (size_t s = 0; s < combo->n_sets; s++)
				for (size_t m = 0; m < combo->sets[s].n; m++) {
					const struct mm_duration *d =
					    &combo->sets[s].moves[m].duration;
					if (d->min_ms > 0)
						min += d->min_ms;
					if (d->max_ms >= 0)
						max = d->max_ms;
				}
			long begin = w->mode_entry_ms > w->last_event_ms
					 ? w->mode_entry_ms
					 : w->last_event_ms;
			if (now_ms < begin + min)
				continue;
			if (max >= 0 && now_ms > begin + max)
				continue;
			if (!precondition_ok(w, combo, NULL))
				continue;
			struct fired f;
			f.entry = entry;
			memset(&f.match, 0, sizeof f.match);
			f.match.matched = 1;
			f.match.complete = 1;
			w->entry_blocked[e] = 1;
			run_entry_commands(w, &f, now_ms);
			break;
		}
	}
}
