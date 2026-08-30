/*
 * ComboWatcher port: owns the preparation buffer, matches the current
 * mode's combos on every key event, decides eat/pass-through and
 * regurgitation, fires commands, and handles wall-clock deadlines
 * (trailing-min combos, all-wait combos).
 */

#ifndef MM_WATCHER_H
#define MM_WATCHER_H

#include "command.h"
#include "prep.h"

#define MM_MAX_ENTRIES 256
#define MM_MAX_MODES 64
#define MM_MAX_VARS 32

/* One "combo property": alternatives + the commands they trigger. */
struct mm_wentry {
	struct mm_combolist combos;
	struct mm_command *cmds;
	size_t n_cmds;
};

struct mm_wmode {
	char name[64];
	struct mm_wentry entries[MM_MAX_ENTRIES];
	size_t n_entries;
	char after_unhandled[64]; /* mode-after-unhandled-key-press, "" none */
	long timeout_ms;          /* 0: disabled */
	char timeout_mode[64];
	int timeout_only_if_idle;
	int push_to_history;
};

struct mm_watcher_ops {
	void *ud;
	/* Fired for each command of a completed combo, in order. */
	void (*run_command)(void *ud, const struct mm_command *cmd,
			    const struct mm_match *match);
	/* Regurgitation and pass-through re-injection into the OS. */
	void (*send_key)(void *ud, int key, int pressed);
	void (*mode_changed)(void *ud, const struct mm_wmode *mode);
};

struct mm_eaten_key {
	int key;
	/* Entries whose (partial) match ate this key; the key regurgitates
	 * when none of them still matches and none completed. */
	const struct mm_wentry *eaters[16];
	size_t n_eaters;
	int completed; /* a completed combo consumed it: never regurgitate */
	int regurgitated;
};

struct mm_waiting {
	const struct mm_wentry *entry;
	const struct mm_combo *combo;
	struct mm_match match;
	long deadline_ms;
};

struct mm_watcher {
	struct mm_parse_ctx *ctx;
	struct mm_duration default_dur;
	struct mm_wmode *modes;
	size_t n_modes;
	struct mm_wmode *mode;

	struct mm_prep prep;
	struct mm_keyset pressed;
	struct mm_keyset virtual_pressed;
	struct mm_keyset unhandled_pressed;
	struct mm_eaten_key eaten[MM_MAX_EVENTS];
	size_t n_eaten;

	struct mm_waiting waiting[32];
	size_t n_waiting;
	int entry_blocked[MM_MAX_ENTRIES]; /* blocked from rerunning */

	char variables[MM_MAX_VARS][32];
	size_t n_vars;

	/* Keys named by any precondition of the current mode's combos:
	 * pressing one is never "unhandled" (Java's
	 * partOfPressed/UnpressedComboPreconditionOnly). */
	struct mm_keyset precond_keys;

	long mode_entry_ms;
	long last_event_ms;
	int switching; /* suppress SwitchMode during second pass */

	/* Mode history stack (push-mode-to-history-stack /
	 * previous-mode-from-history-stack). */
	struct mm_wmode *history[16];
	size_t n_history;

	/* Set by the engine tick: mouse neither moving nor wheeling.
	 * Gates timeout.only-if-idle. Defaults to 1. not_idle_ms is the
	 * last moment the mouse was busy, restarting the idle countdown. */
	int idle_hint;
	long not_idle_ms;

	struct mm_watcher_ops ops;
	const char *active_app; /* process name for app preconditions */
};

void mm_watcher_init(struct mm_watcher *w, struct mm_parse_ctx *ctx,
		     struct mm_wmode *modes, size_t n_modes,
		     const struct mm_duration *default_dur,
		     const struct mm_watcher_ops *ops);

/* Returns 1 when the event must be eaten (not passed to the OS). */
int mm_watcher_key_event(struct mm_watcher *w, const struct mm_key_event *ev);

/* Wall-clock driven work: waiting combos, all-wait combos, timeouts. */
void mm_watcher_update(struct mm_watcher *w, long now_ms);

void mm_watcher_switch_mode(struct mm_watcher *w, const char *name,
			    long now_ms);

/* Macro-driven virtual key press/release (feeds back into matching). */
void mm_watcher_virtual_key(struct mm_watcher *w, int key, int pressed,
			    long now_ms);

/*
 * Records a key consumed outside the watcher (hint selection): keeps the
 * pressed set and eaten list in sync without running combo matching, so
 * preconditions like _{leftalt} do not see ghost keys afterwards.
 */
void mm_watcher_note_consumed(struct mm_watcher *w, int key, int pressed);

struct mm_wmode *mm_watcher_find_mode(struct mm_watcher *w, const char *name);

/* Evaluates a combo's precondition against the current key state (used
 * for conditional property values: "dflt | _{vk} -> value"). */
int mm_watcher_precondition(const struct mm_watcher *w,
			    const struct mm_combo *combo);

#endif
