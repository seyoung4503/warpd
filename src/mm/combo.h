/*
 * Combo model and parser, mirroring mousemaster's data model
 * (ComboMove / MoveSet / ComboSequence / ComboPrecondition / Combo).
 *
 * Durations are milliseconds; min = -1 means "use the configured default",
 * max = -1 means unbounded. A move's duration constrains the gap between
 * its event and the NEXT matched event.
 */

#ifndef MM_COMBO_H
#define MM_COMBO_H

#include "mm.h"

struct mm_duration {
	long min_ms; /* -1: default */
	long max_ms; /* -1: unbounded */
};

/*
 * Key selector of a key move: a literal key is a singleton set.
 * negated ("+!x" / "+!alias") matches any key outside the set.
 * alias >= 0 records which alias the set came from, for alias binding
 * and macro output resolution.
 */
struct mm_keyref {
	struct mm_keyset keys;
	int alias; /* alias index, -1 for a literal key */
	int key;   /* literal key id, -1 when alias-backed */
	int negated;
};

enum mm_move_kind {
	MM_MOVE_PRESS,   /* +key (eat) / #key (no eat) */
	MM_MOVE_RELEASE, /* -key */
	MM_MOVE_TAP,     /* bare key: press then release, always eaten, 2 slots */
	MM_MOVE_WAIT,    /* wait / #{...} / +{...} / #!{...} / #{+} / #{-} */
};

enum mm_wait_scope {
	MM_WAIT_KEYS,     /* ignore keys in (or outside) the set */
	MM_WAIT_PRESSES,  /* #{+}: ignore all presses */
	MM_WAIT_RELEASES, /* #{-}: ignore all releases */
};

struct mm_move {
	enum mm_move_kind kind;
	struct mm_duration duration;

	/* press/release/tap */
	struct mm_keyref key;
	int eat;      /* presses: +key vs #key; taps always eat */
	int optional; /* ? suffix */
	int expanded; /* produced by *alias expansion */

	/* wait */
	enum mm_wait_scope scope;
	struct mm_keyset ignored;
	int all_except; /* #!{...}: ignore everything outside the set */
	int wait_eat;   /* +{...}: absorbed events are eaten */
};

/*
 * One move set: sequential single moves become a set with one required
 * move; {..} braces become a set whose key moves match in any order,
 * with at most one wait absorbing interleaved events. A set holding only
 * a wait is a pure wait set (wait_only).
 */
struct mm_moveset {
	struct mm_move *moves;
	size_t n;
	int any_order;
	int wait_only;
	int at_least_one; /* {*alias+}: >=1 of the optional moves must match */
};

struct mm_pressed_group {
	/* Group satisfied when every candidate key is inside the union of
	 * the sets and each set holds at least one candidate. An empty
	 * group is the "none" keyword. */
	struct mm_keyset *sets;
	size_t n;
	int none;
};

struct mm_precondition {
	struct mm_keyset unpressed;
	int has_unpressed;

	struct mm_pressed_group *pressed; /* OR of groups */
	size_t n_pressed;

	char **apps_must; /* one must be active */
	size_t n_apps_must;
	char **apps_must_not; /* all must be inactive */
	size_t n_apps_must_not;
};

struct mm_combo {
	struct mm_precondition pre;
	struct mm_moveset *sets;
	size_t n_sets;
};

struct mm_combolist {
	struct mm_combo *v;
	size_t n;
};

struct mm_parse_ctx {
	struct mm_keyreg *reg;
	struct mm_aliases *aliases;
	char err[256];
};

/*
 * Parses a full combo property value (alternatives separated by
 * top-level '|'). Returns 0 on success, -1 with ctx->err set on error.
 */
int mm_parse_combolist(struct mm_parse_ctx *ctx, const char *s,
		       struct mm_combolist *out);

void mm_combolist_free(struct mm_combolist *list);

/* Renders a parsed combo back to a canonical string (for tests). */
void mm_combo_dump(const struct mm_parse_ctx *ctx, const struct mm_combo *c,
		   char *buf, size_t sz);

#endif
