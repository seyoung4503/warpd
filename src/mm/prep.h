/*
 * Combo preparation: the rolling buffer of recent key events, and the
 * backtracking suffix matcher (port of mousemaster's ComboPreparation).
 */

#ifndef MM_PREP_H
#define MM_PREP_H

#include "combo.h"
#include "event.h"

/* Rolling preparation buffer size. Bounds the matcher's recursion depth
 * and frame footprint; no shipped combo needs more than a few events. */
#define MM_MAX_EVENTS 64
#define MM_MAX_MATCHED 64
#define MM_MAX_BINDINGS 32

struct mm_prep {
	struct mm_key_event events[MM_MAX_EVENTS];
	size_t n;
};

/* A key move resolved to the concrete key it matched. */
struct mm_resolved_move {
	int key;
	int is_press;
	int eat;
	struct mm_duration duration;
};

/* name is an alias index (alias >= 0) or a literal key id (alias < 0). */
struct mm_binding {
	int alias;
	int key; /* the literal key id for negated literal-key moves */
	int bound; /* the concrete key the name resolved to */
};

#define MM_MAX_ALIAS_KEYS 16

struct mm_alias_keys {
	int alias;
	int keys[MM_MAX_ALIAS_KEYS];
	size_t n;
};

struct mm_match {
	int matched; /* 0: no match at all */
	int complete;
	size_t n_moves;
	struct mm_resolved_move moves[MM_MAX_MATCHED];
	int matched_moveset_count;
	int last_key_move_event_index; /* index into prep->events, -1 */
	int last_event_absorbed;
	struct mm_keyset absorbed_pressed;

	/* Alias resolution for macro output / conditional values. */
	struct mm_binding negated[MM_MAX_BINDINGS];
	size_t n_negated;
	struct mm_alias_keys alias_keys[MM_MAX_BINDINGS];
	size_t n_alias_keys;
};

void mm_prep_clear(struct mm_prep *prep);
void mm_prep_push(struct mm_prep *prep, const struct mm_key_event *ev);
/* Drops every event for a key in the set (used by break/without). */
void mm_prep_without(struct mm_prep *prep, const struct mm_keyset *keys);

/*
 * Matches the most recent events against the combo's move sets. The
 * matched events are always a suffix of the buffer; the longest match
 * (most move sets, then most events) wins. default_dur fills in move
 * durations of -1 (the default-combo-move-duration-millis setting).
 */
void mm_prep_match(const struct mm_prep *prep, const struct mm_parse_ctx *ctx,
		   const struct mm_combo *combo,
		   const struct mm_duration *default_dur, struct mm_match *out);

#endif
