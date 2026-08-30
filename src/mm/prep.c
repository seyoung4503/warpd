/*
 * Backtracking suffix matcher over the combo preparation buffer.
 * Faithful port of mousemaster's ComboPreparation.java: the matched
 * events are always a suffix of the buffer, the longest match (most
 * move sets, then most events, both greedy) wins, taps occupy two
 * event slots, and alias/negation bindings are kept consistent with
 * save/restore on backtrack.
 */

#include "prep.h"

#include <string.h>

#define MAX_SET_MOVES 64

/* Tap move states (Java: UNUSED / PRESS_MATCHED / FULLY_MATCHED). */
enum { UNUSED, PRESS_MATCHED, FULLY_MATCHED };

/* ------------------------------------------------------------- bindings */

struct binds {
	int alias_bound[MM_MAX_BINDINGS];     /* alias id -> key or -1 */
	int neg_alias_bound[MM_MAX_BINDINGS]; /* negated alias id -> key or -1 */
	struct {
		int name_key;
		int bound;
	} neg_lit[MM_MAX_BINDINGS]; /* negated literal-key names */
	size_t n_neg_lit;
};

static void binds_init(struct binds *b)
{
	for (int i = 0; i < MM_MAX_BINDINGS; i++) {
		b->alias_bound[i] = -1;
		b->neg_alias_bound[i] = -1;
	}
	b->n_neg_lit = 0;
}

static int neg_lit_lookup(const struct binds *b, int name_key)
{
	for (size_t i = 0; i < b->n_neg_lit; i++)
		if (b->neg_lit[i].name_key == name_key)
			return b->neg_lit[i].bound;
	return -1;
}

static void bind_move(struct binds *b, const struct mm_move *m, int key)
{
	if (m->key.negated) {
		if (m->key.alias >= 0) {
			b->neg_alias_bound[m->key.alias] = key;
		} else if (neg_lit_lookup(b, m->key.key) < 0 &&
			   b->n_neg_lit < MM_MAX_BINDINGS) {
			b->neg_lit[b->n_neg_lit].name_key = m->key.key;
			b->neg_lit[b->n_neg_lit].bound = key;
			b->n_neg_lit++;
		}
	} else if (m->key.alias >= 0 && !m->expanded) {
		b->alias_bound[m->key.alias] = key;
	}
}

/* Expanded-alias bindings, collected in temporal (press) order. */
struct expanded {
	struct mm_alias_keys v[MM_MAX_BINDINGS];
	size_t n;
};

static void expanded_add(struct expanded *e, int alias, int key)
{
	struct mm_alias_keys *slot = NULL;
	for (size_t i = 0; i < e->n; i++)
		if (e->v[i].alias == alias)
			slot = &e->v[i];
	if (!slot) {
		if (e->n >= MM_MAX_BINDINGS)
			return;
		slot = &e->v[e->n++];
		slot->alias = alias;
		slot->n = 0;
	}
	if (slot->n < MM_MAX_ALIAS_KEYS)
		slot->keys[slot->n++] = key;
}

/* ------------------------------------------------------------ move views */

/* Java's KeyMoveSet view over a parsed mm_moveset. */
struct msview {
	const struct mm_move *req[MAX_SET_MOVES];
	int n_req;
	const struct mm_move *opt[MAX_SET_MOVES];
	int n_opt;
	const struct mm_move *wait; /* at most one per set */
	int at_least_one;
	int is_wait_set; /* WaitMoveSet: only a wait move */
};

static void msview_build(const struct mm_moveset *set, struct msview *v)
{
	memset(v, 0, sizeof *v);
	v->at_least_one = set->at_least_one;

	for (size_t i = 0; i < set->n; i++) {
		const struct mm_move *m = &set->moves[i];
		if (m->kind == MM_MOVE_WAIT)
			v->wait = m;
		else if (m->optional)
			v->opt[v->n_opt++] = m;
		else
			v->req[v->n_req++] = m;
	}
	v->is_wait_set = v->wait && !v->n_req && !v->n_opt;
}

static int move_slots(const struct mm_move *m)
{
	return m->kind == MM_MOVE_TAP ? 2 : 1;
}

static int view_min_moves(const struct msview *v)
{
	int n = 0;
	for (int i = 0; i < v->n_req; i++)
		n += move_slots(v->req[i]);
	/* {*alias+}: at least one optional must match. */
	if (v->at_least_one && v->n_opt) {
		int mn = 2;
		for (int i = 0; i < v->n_opt; i++)
			if (move_slots(v->opt[i]) < mn)
				mn = move_slots(v->opt[i]);
		n += mn;
	}
	return n;
}

static int view_max_moves(const struct msview *v)
{
	int n = 0;
	for (int i = 0; i < v->n_req; i++)
		n += move_slots(v->req[i]);
	for (int i = 0; i < v->n_opt; i++)
		n += move_slots(v->opt[i]);
	return n;
}

/* A wait can absorb events unless it is a plain "wait" (empty Only set). */
static int wait_can_absorb(const struct mm_move *w)
{
	if (!w)
		return 0;
	if (w->scope != MM_WAIT_KEYS)
		return 1;
	return w->all_except || !mm_keyset_empty(&w->ignored);
}

static int view_can_absorb(const struct msview *v)
{
	return wait_can_absorb(v->wait);
}

static int wait_matches_event(const struct mm_move *w,
			      const struct mm_key_event *ev)
{
	switch (w->scope) {
	case MM_WAIT_PRESSES:
		return ev->pressed;
	case MM_WAIT_RELEASES:
		return !ev->pressed;
	case MM_WAIT_KEYS:
	default: {
		int in = mm_keyset_has(&w->ignored, ev->key);
		return w->all_except ? !in : in;
	}
	}
}

/* ------------------------------------------------------------- durations */

struct matcher {
	const struct mm_prep *prep;
	const struct mm_combo *combo;
	size_t k; /* prefix length of move sets being tried */
	struct mm_duration default_dur;

	struct binds binds;
	struct expanded expanded;
	struct mm_resolved_move matched[MM_MAX_MATCHED];
	size_t n_matched;
	int last_event_absorbed;
	int last_key_move_event_index;
	struct mm_keyset absorbed_pressed;
	int allow_partial_last;
	int has_following_movesets;
	int has_dangling_tap_press;
};

static struct mm_duration eff_dur(const struct matcher *m,
				  const struct mm_duration *d)
{
	if (d->min_ms < 0 && d->max_ms < 0)
		return m->default_dur;
	struct mm_duration r = *d;
	if (r.min_ms < 0)
		r.min_ms = 0;
	return r;
}

static int dur_satisfied(const struct mm_duration *d, long prev_ms, long cur_ms)
{
	long gap = cur_ms - prev_ms;
	if (d->min_ms >= 0 && gap < d->min_ms)
		return 0;
	if (d->max_ms >= 0 && gap > d->max_ms)
		return 0;
	return 1;
}

/* --------------------------------------------------------- move matching */

static int move_matches_event(const struct matcher *m, const struct binds *b,
			      const struct mm_move *mv,
			      const struct mm_key_event *ev)
{
	(void)m;
	int is_press = mv->kind == MM_MOVE_PRESS;
	if (ev->pressed != is_press)
		return 0;

	if (mv->key.negated) {
		int bound = mv->key.alias >= 0
				? b->neg_alias_bound[mv->key.alias]
				: neg_lit_lookup(b, mv->key.key);
		if (bound >= 0)
			return ev->key == bound;
		return !mm_keyset_has(&mv->key.keys, ev->key);
	}
	if (mv->key.alias >= 0 && !mv->expanded) {
		int bound = b->alias_bound[mv->key.alias];
		if (bound >= 0)
			return ev->key == bound;
		return mm_keyset_has(&mv->key.keys, ev->key);
	}
	return mm_keyset_has(&mv->key.keys, ev->key);
}

static int tap_matches_key(const struct binds *b, const struct mm_move *tap,
			   int key)
{
	if (tap->key.alias >= 0 && !tap->expanded) {
		int bound = b->alias_bound[tap->key.alias];
		if (bound >= 0)
			return key == bound;
	}
	return mm_keyset_has(&tap->key.keys, key);
}

static struct mm_resolved_move resolved(const struct matcher *m,
					const struct mm_move *mv, int key,
					int is_press)
{
	struct mm_resolved_move r;
	r.key = key;
	r.is_press = is_press;
	r.eat = is_press ? (mv->kind == MM_MOVE_TAP ? 1 : mv->eat) : 0;
	r.duration = eff_dur(m, &mv->duration);
	return r;
}

static int any_move_could_match(const struct matcher *m, const struct binds *b,
				const struct msview *v,
				const struct mm_key_event *ev)
{
	for (int i = 0; i < v->n_req + v->n_opt; i++) {
		const struct mm_move *mv =
		    i < v->n_req ? v->req[i] : v->opt[i - v->n_req];
		if (mv->kind == MM_MOVE_TAP) {
			if (mm_keyset_has(&mv->key.keys, ev->key))
				return 1;
		} else if (move_matches_event(m, b, mv, ev)) {
			return 1;
		}
	}
	return 0;
}

/* -------------------------------------------- assignEventsWithIgnoredKeys */

struct assign_state {
	const struct mm_move *moves[MAX_SET_MOVES];
	int n_moves;
	int required_count;
	int move_states[MAX_SET_MOVES];
	int matched_keys[MAX_SET_MOVES];
	struct mm_resolved_move assigned[MM_MAX_EVENTS];
	int assigned_valid[MM_MAX_EVENTS];
	int event_ignored[MM_MAX_EVENTS];
	const struct mm_move *wait;
	int allow_leading_ignored;
	int allow_trailing_ignored;
	int allow_dangling_taps;
};

static int assign_events(struct matcher *m, struct assign_state *st,
			 int event_begin, int offset, int count,
			 int region_begin,
			 const struct mm_resolved_move *prev_last)
{
	if (offset == count) {
		for (int i = 0; i < st->required_count; i++)
			if (st->move_states[i] != FULLY_MATCHED)
				return 0;
		if (!st->allow_dangling_taps)
			for (int i = st->required_count; i < st->n_moves; i++)
				if (st->moves[i]->kind == MM_MOVE_TAP &&
				    st->move_states[i] == PRESS_MATCHED)
					return 0;
		if (st->required_count > 0 && count > 0) {
			if (!st->allow_leading_ignored && st->event_ignored[0])
				return 0;
			if (!st->allow_trailing_ignored &&
			    st->event_ignored[count - 1])
				return 0;
		}
		return 1;
	}

	int gi = event_begin + offset;
	const struct mm_key_event *ev = &m->prep->events[gi];

	/* Duration between consecutive events. */
	if (gi > region_begin && offset > 0) {
		const struct mm_key_event *pev = &m->prep->events[gi - 1];
		if (st->event_ignored[offset - 1]) {
			if (st->wait) {
				struct mm_duration d =
				    eff_dur(m, &st->wait->duration);
				if (!dur_satisfied(&d, pev->time_ms, ev->time_ms))
					return 0;
			}
		} else {
			const struct mm_resolved_move *pm =
			    &st->assigned[offset - 1];
			if (!dur_satisfied(&pm->duration, pev->time_ms,
					   ev->time_ms))
				return 0;
		}
	} else if (gi > region_begin && offset == 0) {
		const struct mm_key_event *pev = &m->prep->events[gi - 1];
		if (prev_last &&
		    !dur_satisfied(&prev_last->duration, pev->time_ms,
				   ev->time_ms))
			return 0;
	}

	for (int mi = 0; mi < st->n_moves; mi++) {
		const struct mm_move *mv = st->moves[mi];

		if (mv->kind == MM_MOVE_TAP) {
			if (st->move_states[mi] == UNUSED && ev->pressed &&
			    tap_matches_key(&m->binds, mv, ev->key)) {
				struct binds saved = m->binds;
				st->move_states[mi] = PRESS_MATCHED;
				st->matched_keys[mi] = ev->key;
				st->event_ignored[offset] = 0;
				bind_move(&m->binds, mv, ev->key);
				st->assigned[offset] = resolved(m, mv, ev->key, 1);
				st->assigned_valid[offset] = 1;
				if (assign_events(m, st, event_begin, offset + 1,
						  count, region_begin, prev_last))
					return 1;
				st->move_states[mi] = UNUSED;
				st->matched_keys[mi] = -1;
				m->binds = saved;
			}
			if (st->move_states[mi] == PRESS_MATCHED &&
			    !ev->pressed && ev->key == st->matched_keys[mi]) {
				st->move_states[mi] = FULLY_MATCHED;
				st->event_ignored[offset] = 0;
				st->assigned[offset] = resolved(m, mv, ev->key, 0);
				st->assigned_valid[offset] = 1;
				if (assign_events(m, st, event_begin, offset + 1,
						  count, region_begin, prev_last))
					return 1;
				st->move_states[mi] = PRESS_MATCHED;
			}
		} else {
			if (st->move_states[mi] != UNUSED)
				continue;
			if (move_matches_event(m, &m->binds, mv, ev)) {
				struct binds saved = m->binds;
				st->move_states[mi] = FULLY_MATCHED;
				st->matched_keys[mi] = ev->key;
				st->event_ignored[offset] = 0;
				bind_move(&m->binds, mv, ev->key);
				st->assigned[offset] = resolved(
				    m, mv, ev->key, mv->kind == MM_MOVE_PRESS);
				st->assigned_valid[offset] = 1;
				if (assign_events(m, st, event_begin, offset + 1,
						  count, region_begin, prev_last))
					return 1;
				st->move_states[mi] = UNUSED;
				st->matched_keys[mi] = -1;
				m->binds = saved;
			}
		}
	}

	if (st->wait && wait_matches_event(st->wait, ev)) {
		st->event_ignored[offset] = 1;
		st->assigned_valid[offset] = 0;
		if (assign_events(m, st, event_begin, offset + 1, count,
				  region_begin, prev_last))
			return 1;
	}

	return 0;
}

static void collect_expanded(struct matcher *m, const struct assign_state *st,
			     int count, int include_press_matched)
{
	int collected[MAX_SET_MOVES] = {0};

	for (int e = 0; e < count; e++) {
		if (!st->assigned_valid[e])
			continue;
		int key = st->assigned[e].key;
		for (int mi = 0; mi < st->n_moves; mi++) {
			if (collected[mi] || st->matched_keys[mi] != key)
				continue;
			if (st->move_states[mi] != FULLY_MATCHED &&
			    !(include_press_matched &&
			      st->move_states[mi] == PRESS_MATCHED))
				continue;
			if (st->moves[mi]->expanded &&
			    st->moves[mi]->key.alias >= 0)
				expanded_add(&m->expanded,
					     st->moves[mi]->key.alias, key);
			collected[mi] = 1;
			break;
		}
	}
}

static void assign_state_init(struct assign_state *st)
{
	memset(st, 0, sizeof *st);
	for (int i = 0; i < MAX_SET_MOVES; i++)
		st->matched_keys[i] = -1;
}

/* Appends the non-ignored assigned moves to a caller buffer. */
static void collect_assigned(const struct assign_state *st, int count,
			     struct mm_resolved_move *out, size_t *n_out)
{
	for (int i = 0; i < count; i++)
		if (!st->event_ignored[i] && st->assigned_valid[i])
			out[(*n_out)++] = st->assigned[i];
}

/* ------------------------------------------------------ moveset matching */

struct set_result {
	struct mm_resolved_move moves[MM_MAX_EVENTS];
	size_t n;
	int last_event_absorbed;
	struct mm_keyset absorbed_pressed;
};

/* Bipartite match of a fixed move list against the events. */
static int try_bipartite(struct matcher *m, int event_begin, int count,
			 const struct mm_move *const *moves, int n_moves,
			 int region_begin,
			 const struct mm_resolved_move *prev_last,
			 struct set_result *res)
{
	struct assign_state st;
	struct binds saved = m->binds;

	assign_state_init(&st);
	memcpy(st.moves, moves, n_moves * sizeof(*moves));
	st.n_moves = n_moves;
	st.required_count = n_moves;
	st.wait = NULL;
	st.allow_leading_ignored = 1;
	st.allow_trailing_ignored = 1;
	st.allow_dangling_taps = 0;

	if (assign_events(m, &st, event_begin, 0, count, region_begin,
			  prev_last)) {
		res->n = 0;
		collect_assigned(&st, count, res->moves, &res->n);
		collect_expanded(m, &st, count, 0);
		return 1;
	}
	m->binds = saved;
	return 0;
}

static int try_optional_subsets(struct matcher *m, int event_begin, int count,
				const struct mm_move *const *optional,
				int n_optional, int remaining_slots,
				int opt_index,
				const struct mm_move **chosen, int n_chosen,
				int region_begin,
				const struct mm_resolved_move *prev_last,
				struct set_result *res)
{
	if (remaining_slots == 0)
		return try_bipartite(m, event_begin, count, chosen, n_chosen,
				     region_begin, prev_last, res);
	if (opt_index >= n_optional)
		return 0;

	int available = 0;
	for (int i = opt_index; i < n_optional; i++)
		available += move_slots(optional[i]);
	if (available < remaining_slots)
		return 0;

	int slots = move_slots(optional[opt_index]);
	if (slots <= remaining_slots) {
		chosen[n_chosen] = optional[opt_index];
		if (try_optional_subsets(m, event_begin, count, optional,
					 n_optional, remaining_slots - slots,
					 opt_index + 1, chosen, n_chosen + 1,
					 region_begin, prev_last, res))
			return 1;
	}
	return try_optional_subsets(m, event_begin, count, optional, n_optional,
				    remaining_slots, opt_index + 1, chosen,
				    n_chosen, region_begin, prev_last, res);
}

static int try_with_ignored(struct matcher *m, int event_begin, int count,
			    const struct msview *v, int minimum_required,
			    int region_begin,
			    const struct mm_resolved_move *prev_last,
			    int allow_leading, int allow_trailing,
			    struct set_result *res)
{
	struct assign_state st;
	struct binds saved = m->binds;

	assign_state_init(&st);
	for (int i = 0; i < v->n_req; i++)
		st.moves[st.n_moves++] = v->req[i];
	for (int i = 0; i < v->n_opt; i++)
		st.moves[st.n_moves++] = v->opt[i];
	st.required_count = minimum_required;
	st.wait = v->wait;
	st.allow_leading_ignored = allow_leading;
	st.allow_trailing_ignored = allow_trailing;
	st.allow_dangling_taps = 0;

	if (!assign_events(m, &st, event_begin, 0, count, region_begin,
			   prev_last)) {
		m->binds = saved;
		return 0;
	}

	if (v->at_least_one && minimum_required == v->n_req) {
		int any = 0;
		for (int i = v->n_req; i < st.n_moves; i++)
			if (st.move_states[i] != UNUSED)
				any = 1;
		if (!any) {
			m->binds = saved;
			return 0;
		}
	}

	collect_expanded(m, &st, count, 0);
	res->n = 0;
	collect_assigned(&st, count, res->moves, &res->n);

	int last_index = (int)m->prep->n - 1;
	for (int i = 0; i < count; i++) {
		if (!st.event_ignored[i])
			continue;
		int gi = event_begin + i;
		if (gi == last_index)
			res->last_event_absorbed = 1;
		if (m->prep->events[gi].pressed)
			mm_keyset_add(&res->absorbed_pressed,
				      m->prep->events[gi].key);
	}
	return 1;
}

static int try_tap_press_partial(struct matcher *m, int event_begin, int count,
				 const struct msview *v, int required_count,
				 int region_begin,
				 const struct mm_resolved_move *prev_last,
				 struct set_result *res)
{
	struct assign_state st;
	struct binds saved = m->binds;

	assign_state_init(&st);
	for (int i = 0; i < v->n_req; i++)
		st.moves[st.n_moves++] = v->req[i];
	for (int i = 0; i < v->n_opt; i++)
		st.moves[st.n_moves++] = v->opt[i];
	st.required_count = required_count;
	st.wait = NULL;
	st.allow_leading_ignored = 1;
	st.allow_trailing_ignored = 1;
	st.allow_dangling_taps = 1;

	if (assign_events(m, &st, event_begin, 0, count, region_begin,
			  prev_last)) {
		res->n = 0;
		for (int i = 0; i < count; i++)
			if (st.assigned_valid[i])
				res->moves[res->n++] = st.assigned[i];
		collect_expanded(m, &st, count, 1);
		return 1;
	}
	m->binds = saved;
	return 0;
}

/*
 * Java tryMatchMoveSetEvents: match `count` events against one KeyMoveSet.
 * Sets *dangling when the match ends on a tap press awaiting release.
 */
static int try_match_moveset(struct matcher *m, int event_begin, int count,
			     const struct msview *v, int region_begin,
			     const struct mm_resolved_move *prev_last,
			     int allow_trailing, struct set_result *res,
			     int *dangling)
{
	int min_moves = view_min_moves(v);
	int max_moves = view_max_moves(v);
	int can_absorb = view_can_absorb(v);
	int required_slots = 0;
	for (int i = 0; i < v->n_req; i++)
		required_slots += move_slots(v->req[i]);

	memset(res, 0, sizeof *res);
	*dangling = 0;

	if (count == 0)
		return min_moves == 0;

	int optional_slots = count - required_slots;
	if (optional_slots < 0) {
		/* Partial matching: pick `count` slots from all moves. */
		const struct mm_move *all[MAX_SET_MOVES];
		int n_all = 0;
		for (int i = 0; i < v->n_req; i++)
			all[n_all++] = v->req[i];
		for (int i = 0; i < v->n_opt; i++)
			all[n_all++] = v->opt[i];

		const struct mm_move *chosen[MAX_SET_MOVES];
		if (try_optional_subsets(m, event_begin, count, all, n_all,
					 count, 0, chosen, 0, region_begin,
					 prev_last, res))
			return 1;
		if (try_tap_press_partial(m, event_begin, count, v, 0,
					  region_begin, prev_last, res)) {
			*dangling = 1;
			return 1;
		}
		if (can_absorb)
			return try_with_ignored(m, event_begin, count, v, 0,
						region_begin, prev_last, 1,
						allow_trailing, res);
		return 0;
	}
	if (optional_slots > max_moves - required_slots) {
		if (can_absorb)
			return try_with_ignored(m, event_begin, count, v,
						v->n_req, region_begin,
						prev_last, 1, allow_trailing,
						res);
		return 0;
	}

	/* Fast path: one required non-tap move, nothing else. */
	if (count == 1 && v->n_req == 1 && !v->n_opt &&
	    v->req[0]->kind != MM_MOVE_TAP && !can_absorb) {
		const struct mm_move *mv = v->req[0];
		const struct mm_key_event *ev = &m->prep->events[event_begin];
		if (!move_matches_event(m, &m->binds, mv, ev))
			return 0;
		if (event_begin > region_begin) {
			const struct mm_key_event *pev =
			    &m->prep->events[event_begin - 1];
			if (prev_last &&
			    !dur_satisfied(&prev_last->duration, pev->time_ms,
					   ev->time_ms))
				return 0;
		}
		bind_move(&m->binds, mv, ev->key);
		res->moves[0] = resolved(m, mv, ev->key,
					 mv->kind == MM_MOVE_PRESS);
		res->n = 1;
		return 1;
	}

	const struct mm_move *chosen[MAX_SET_MOVES];
	int n_chosen = 0;
	for (int i = 0; i < v->n_req; i++)
		chosen[n_chosen++] = v->req[i];
	if (try_optional_subsets(m, event_begin, count, v->opt, v->n_opt,
				 optional_slots, 0, chosen, n_chosen,
				 region_begin, prev_last, res))
		return 1;
	if (can_absorb &&
	    try_with_ignored(m, event_begin, count, v, v->n_req, region_begin,
			     prev_last, 1, allow_trailing, res))
		return 1;
	if (try_tap_press_partial(m, event_begin, count, v, v->n_req,
				  region_begin, prev_last, res)) {
		*dangling = 1;
		return 1;
	}
	if (can_absorb) {
		struct set_result partial;
		memset(&partial, 0, sizeof partial);
		if (try_with_ignored(m, event_begin, count, v, 0, region_begin,
				     prev_last, 1, allow_trailing, &partial) &&
		    partial.n > 0) {
			*dangling = 1;
			*res = partial;
			return 1;
		}
	}
	return 0;
}

/* ------------------------------------------------ assign to movesets */

static int min_for_remaining(const struct matcher *m, size_t from)
{
	int total = 0;
	for (size_t later = from; later < m->k; later++) {
		struct msview v;
		msview_build(&m->combo->sets[later], &v);
		int mn = v.is_wait_set ? 0 : view_min_moves(&v);
		if (m->allow_partial_last && later == m->k - 1 &&
		    !v.is_wait_set && mn > 1)
			mn = 1;
		total += mn;
	}
	return total;
}

static int assign_to_movesets(struct matcher *m, size_t msi, int ei, int eend,
			      int region_begin)
{
	if (msi == m->k)
		return ei == eend;

	struct msview v;
	msview_build(&m->combo->sets[msi], &v);

	if (v.is_wait_set) {
		const struct mm_move *w = v.wait;
		struct mm_duration wd = eff_dur(m, &w->duration);

		if (wait_can_absorb(w)) {
			int min_rest = min_for_remaining(m, msi + 1);
			int max_absorb = (eend - ei) - min_rest;
			int first_non_ignored = max_absorb;
			for (int i = 0; i < max_absorb; i++)
				if (!wait_matches_event(
					w, &m->prep->events[ei + i])) {
					first_non_ignored = i;
					break;
				}

			struct msview peek;
			int have_peek = 0;
			for (size_t p = msi + 1; p < m->k; p++) {
				struct msview pv;
				msview_build(&m->combo->sets[p], &pv);
				if (!pv.is_wait_set) {
					peek = pv;
					have_peek = 1;
					break;
				}
			}

			for (int absorb = first_non_ignored; absorb >= 0;
			     absorb--) {
				int next_ei = ei + absorb;
				if (next_ei < eend) {
					int prev_i = ei > region_begin
							 ? ei - 1
							 : region_begin - 1;
					if (prev_i >= 0 &&
					    !dur_satisfied(
						&wd,
						m->prep->events[prev_i].time_ms,
						m->prep->events[next_ei].time_ms))
						continue;
				}
				if (have_peek && view_min_moves(&peek) > 0 &&
				    next_ei < eend &&
				    !any_move_could_match(
					m, &m->binds, &peek,
					&m->prep->events[next_ei]))
					continue;

				int last_index = (int)m->prep->n - 1;
				int absorbs_last = absorb > 0 &&
						   last_index >= ei &&
						   last_index < next_ei;
				int saved_absorbed = m->last_event_absorbed;
				struct mm_keyset saved_pressed =
				    m->absorbed_pressed;
				if (absorbs_last)
					m->last_event_absorbed = 1;
				for (int i = 0; i < absorb; i++) {
					const struct mm_key_event *aev =
					    &m->prep->events[ei + i];
					if (aev->pressed)
						mm_keyset_add(
						    &m->absorbed_pressed,
						    aev->key);
				}
				if (assign_to_movesets(m, msi + 1, next_ei,
						       eend, next_ei))
					return 1;
				m->last_event_absorbed = saved_absorbed;
				m->absorbed_pressed = saved_pressed;
			}
			return 0;
		}

		/* Plain wait: consumes no event, asserts the gap. */
		if (ei > region_begin && ei < eend) {
			if (!dur_satisfied(&wd,
					   m->prep->events[ei - 1].time_ms,
					   m->prep->events[ei].time_ms))
				return 0;
		}
		return assign_to_movesets(m, msi + 1, ei, eend, ei);
	}

	int remaining = eend - ei;
	int min_rest = min_for_remaining(m, msi + 1);
	int max_count;
	if (view_can_absorb(&v))
		max_count = remaining - min_rest;
	else {
		max_count = view_max_moves(&v);
		if (max_count > remaining - min_rest)
			max_count = remaining - min_rest;
	}

	int min_count = view_min_moves(&v);
	if (m->allow_partial_last && msi == m->k - 1 && min_count > 1)
		min_count = 1;

	for (int count = max_count; count >= min_count; count--) {
		struct binds saved_binds = m->binds;
		struct expanded saved_expanded = m->expanded;
		int saved_dangling = m->has_dangling_tap_press;
		struct set_result res;
		int dangling = 0;
		const struct mm_resolved_move *prev_last =
		    m->n_matched ? &m->matched[m->n_matched - 1] : NULL;
		int allow_trailing =
		    msi + 1 < m->k || m->has_following_movesets;

		if (try_match_moveset(m, ei, count, &v, region_begin, prev_last,
				      allow_trailing, &res, &dangling)) {
			size_t saved_n = m->n_matched;
			int saved_last_idx = m->last_key_move_event_index;
			int saved_absorbed = m->last_event_absorbed;
			struct mm_keyset saved_pressed = m->absorbed_pressed;

			for (size_t i = 0;
			     i < res.n && m->n_matched < MM_MAX_MATCHED; i++)
				m->matched[m->n_matched++] = res.moves[i];
			m->last_key_move_event_index = ei + count - 1;
			if (res.last_event_absorbed)
				m->last_event_absorbed = 1;
			mm_keyset_union(&m->absorbed_pressed,
					&res.absorbed_pressed);
			if (dangling)
				m->has_dangling_tap_press = 1;

			if (dangling) {
				if (ei + count == eend)
					return 1;
			} else if (assign_to_movesets(m, msi + 1, ei + count,
						      eend, region_begin)) {
				return 1;
			}

			m->n_matched = saved_n;
			m->last_key_move_event_index = saved_last_idx;
			m->last_event_absorbed = saved_absorbed;
			m->absorbed_pressed = saved_pressed;
		}
		m->has_dangling_tap_press = saved_dangling;
		m->binds = saved_binds;
		m->expanded = saved_expanded;
	}
	return 0;
}

/* --------------------------------------------------------------- helpers */

static int prep_contains_required(const struct matcher *m)
{
	struct binds empty;
	binds_init(&empty);

	for (size_t s = 0; s < m->k; s++) {
		struct msview v;
		msview_build(&m->combo->sets[s], &v);
		if (v.is_wait_set || !v.n_req)
			continue;

		int found = 0;
		for (size_t e = 0; e < m->prep->n && !found; e++) {
			const struct mm_key_event *ev = &m->prep->events[e];
			for (int r = 0; r < v.n_req; r++) {
				const struct mm_move *mv = v.req[r];
				if (mv->kind == MM_MOVE_TAP
					? mm_keyset_has(&mv->key.keys, ev->key)
					: move_matches_event(m, &empty, mv,
							     ev)) {
					found = 1;
					break;
				}
			}
		}
		if (!found)
			return 0;
	}
	return 1;
}

static int all_wait_sets(const struct mm_combo *c, size_t k)
{
	for (size_t i = 0; i < k; i++) {
		struct msview v;
		msview_build(&c->sets[i], &v);
		if (!v.is_wait_set)
			return 0;
	}
	return 1;
}

/* ------------------------------------------------------------------ API */

void mm_prep_clear(struct mm_prep *prep)
{
	prep->n = 0;
}

void mm_prep_push(struct mm_prep *prep, const struct mm_key_event *ev)
{
	if (prep->n == MM_MAX_EVENTS) {
		memmove(prep->events, prep->events + 1,
			(MM_MAX_EVENTS - 1) * sizeof(*prep->events));
		prep->n--;
	}
	prep->events[prep->n++] = *ev;
}

void mm_prep_without(struct mm_prep *prep, const struct mm_keyset *keys)
{
	size_t w = 0;
	for (size_t i = 0; i < prep->n; i++)
		if (!mm_keyset_has(keys, prep->events[i].key))
			prep->events[w++] = prep->events[i];
	prep->n = w;
}

static void export_match(const struct matcher *m, int complete,
			 int moveset_count, struct mm_match *out)
{
	out->matched = 1;
	out->complete = complete;
	out->n_moves = m->n_matched;
	memcpy(out->moves, m->matched, m->n_matched * sizeof(*m->matched));
	out->matched_moveset_count = moveset_count;
	out->last_key_move_event_index = m->last_key_move_event_index;
	out->last_event_absorbed = m->last_event_absorbed;
	out->absorbed_pressed = m->absorbed_pressed;

	out->n_negated = 0;
	for (int i = 0; i < MM_MAX_BINDINGS && out->n_negated < MM_MAX_BINDINGS;
	     i++)
		if (m->binds.neg_alias_bound[i] >= 0) {
			out->negated[out->n_negated].alias = i;
			out->negated[out->n_negated].key = -1;
			out->negated[out->n_negated].bound =
			    m->binds.neg_alias_bound[i];
			out->n_negated++;
		}
	for (size_t i = 0;
	     i < m->binds.n_neg_lit && out->n_negated < MM_MAX_BINDINGS; i++) {
		out->negated[out->n_negated].alias = -1;
		out->negated[out->n_negated].key = m->binds.neg_lit[i].name_key;
		out->negated[out->n_negated].bound = m->binds.neg_lit[i].bound;
		out->n_negated++;
	}

	/* Merge single-key alias bindings under the expanded ones. */
	out->n_alias_keys = 0;
	for (size_t i = 0; i < m->expanded.n; i++)
		out->alias_keys[out->n_alias_keys++] = m->expanded.v[i];
	for (int i = 0; i < MM_MAX_BINDINGS; i++) {
		if (m->binds.alias_bound[i] < 0)
			continue;
		int present = 0;
		for (size_t j = 0; j < out->n_alias_keys; j++)
			if (out->alias_keys[j].alias == i)
				present = 1;
		if (!present && out->n_alias_keys < MM_MAX_BINDINGS) {
			out->alias_keys[out->n_alias_keys].alias = i;
			out->alias_keys[out->n_alias_keys].keys[0] =
			    m->binds.alias_bound[i];
			out->alias_keys[out->n_alias_keys].n = 1;
			out->n_alias_keys++;
		}
	}
}

void mm_prep_match(const struct mm_prep *prep, const struct mm_parse_ctx *ctx,
		   const struct mm_combo *combo,
		   const struct mm_duration *default_dur, struct mm_match *out)
{
	(void)ctx;
	memset(out, 0, sizeof *out);
	out->last_key_move_event_index = -1;

	size_t n_sets = combo->n_sets;
	if (!n_sets) {
		out->matched = 1;
		out->complete = 1;
		return;
	}
	if (all_wait_sets(combo, n_sets)) {
		out->matched = 1;
		out->complete = 1;
		out->matched_moveset_count = (int)n_sets;
		return;
	}
	if (!prep->n)
		return;

	for (size_t k = n_sets; k >= 1; k--) {
		if (all_wait_sets(combo, k))
			continue;

		struct matcher m;
		memset(&m, 0, sizeof m);
		m.prep = prep;
		m.combo = combo;
		m.k = k;
		m.default_dur = *default_dur;
		m.last_key_move_event_index = -1;
		m.has_following_movesets = k < n_sets;

		int min_total = 0, max_total = 0, has_absorbing = 0;
		for (size_t s = 0; s < k; s++) {
			struct msview v;
			msview_build(&combo->sets[s], &v);
			if (!v.is_wait_set) {
				min_total += view_min_moves(&v);
				max_total += view_max_moves(&v);
			}
			if (view_can_absorb(&v))
				has_absorbing = 1;
		}

		int partial_min = min_total;
		{
			struct msview last;
			msview_build(&combo->sets[k - 1], &last);
			if (!last.is_wait_set && view_min_moves(&last) > 1)
				partial_min =
				    min_total - view_min_moves(&last) + 1;
		}
		if (partial_min > (int)prep->n)
			continue;

		int can_absorb_prep = 0;
		if (has_absorbing) {
			for (size_t s = 0; s < k && !can_absorb_prep; s++) {
				struct msview v;
				msview_build(&combo->sets[s], &v);
				if (!view_can_absorb(&v))
					continue;
				for (size_t e = 0; e < prep->n; e++)
					if (wait_matches_event(
						v.wait, &prep->events[e])) {
						can_absorb_prep = 1;
						break;
					}
			}
		}
		int effective_max = can_absorb_prep
					? (int)prep->n
					: (max_total < (int)prep->n
					       ? max_total
					       : (int)prep->n);

		if (can_absorb_prep) {
			long total_wait_max = 0;
			int all_bounded = 1;
			for (size_t s = 0; s < k; s++) {
				struct msview v;
				msview_build(&combo->sets[s], &v);
				if (!view_can_absorb(&v))
					continue;
				struct mm_duration d = v.wait->duration;
				if (d.max_ms < 0) {
					all_bounded = 0;
					break;
				}
				total_wait_max += d.max_ms;
			}
			if (all_bounded && total_wait_max > 0) {
				long last_time =
				    prep->events[prep->n - 1].time_ms;
				long cutoff = last_time - total_wait_max;
				int max_suffix = (int)prep->n;
				for (int i = (int)prep->n - 1; i >= 0; i--)
					if (prep->events[i].time_ms < cutoff) {
						max_suffix =
						    (int)prep->n - i - 1;
						break;
					}
				int bound = max_suffix + max_total;
				if (bound < effective_max)
					effective_max = bound;
			}
		}

		if (has_absorbing) {
			struct matcher probe = m;
			if (!prep_contains_required(&probe))
				continue;
		}

		{
			struct msview first;
			msview_build(&combo->sets[0], &first);
			if (first.is_wait_set &&
			    first.wait->scope == MM_WAIT_KEYS &&
			    first.wait->all_except &&
			    mm_keyset_empty(&first.wait->ignored))
				partial_min = effective_max;
		}

		for (int total = effective_max; total >= partial_min; total--) {
			int is_partial = total < min_total;
			int region_begin = (int)prep->n - total;

			memset(&m.matched, 0, sizeof m.matched);
			m.n_matched = 0;
			binds_init(&m.binds);
			m.expanded.n = 0;
			m.last_event_absorbed = 0;
			m.last_key_move_event_index = -1;
			mm_keyset_clear(&m.absorbed_pressed);
			m.allow_partial_last = is_partial;
			m.has_dangling_tap_press = 0;

			if (assign_to_movesets(&m, 0, region_begin,
					       region_begin + total,
					       region_begin)) {
				int complete = !is_partial &&
					       k == n_sets &&
					       !m.has_dangling_tap_press;
				if (!m.n_matched && !complete)
					continue;
				export_match(&m, complete,
					     is_partial ? (int)k - 1 : (int)k,
					     out);
				return;
			}
		}
	}
}
