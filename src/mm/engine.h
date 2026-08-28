/*
 * mm engine: wires the watcher into warpd's platform layer. Grabs the
 * keyboard (mousemaster's macOS model), re-injects non-eaten events,
 * synthesizes key auto-repeat for re-injected holds, executes macro
 * outputs, and dispatches commands to feature backends.
 */

#ifndef MM_ENGINE_H
#define MM_ENGINE_H

#include "../platform.h"
#include "watcher.h"

struct mm_engine;

/* Feature backends; NULL entries log and no-op. */
struct mm_features {
	void *ud;
	void (*start_move)(void *ud, enum mm_dir dir);
	void (*stop_move)(void *ud, enum mm_dir dir);
	void (*start_wheel)(void *ud, enum mm_dir dir);
	void (*stop_wheel)(void *ud, enum mm_dir dir);
	void (*button)(void *ud, enum mm_button btn, int pressed, int toggle);
	void (*snap)(void *ud, enum mm_dir dir);
	void (*grid_shrink)(void *ud, enum mm_dir dir);
	void (*grid_move)(void *ud, enum mm_dir dir);
	void (*grid_center)(void *ud);
	void (*move_to_last_hint)(void *ud);
	void (*position)(void *ud, enum mm_cmd_kind kind, int delta);
	void (*hint_key)(void *ud, int key, int select);
	void (*tick)(void *ud, double delta_seconds, long now_ms);
	void (*mode_changed)(void *ud, const struct mm_wmode *mode);
};

struct mm_engine {
	struct platform *platform;
	struct mm_parse_ctx *ctx;
	struct mm_watcher watcher;
	struct mm_features features;

	/* mm key id <-> warpd platform key code */
	uint8_t code_of[MM_MAX_KEYS];
	int key_of[256];

	/* Selective input policy: in idle-mode only the keys the mode's
	 * combos mention are eaten (and re-injected on a pass verdict);
	 * everything else flows through the tap untouched. Other modes
	 * grab the whole keyboard as before. */
	int grabbing;
	uint8_t eat_mask[256];

	/* Synthetic auto-repeat for re-injected held keys. */
	int repeat_code; /* -1: none */
	long repeat_next_ms;
	int repeat_started;

	int running;
};

int mm_engine_init(struct mm_engine *e, struct platform *platform,
		   struct mm_parse_ctx *ctx, struct mm_wmode *modes,
		   size_t n_modes, const struct mm_duration *default_dur,
		   const struct mm_features *features);

/* Blocking run loop: grabs the keyboard and processes events. */
void mm_engine_run(struct mm_engine *e);

/* Feeds one already-translated event (for tests / simulation). */
int mm_engine_event(struct mm_engine *e, int mm_key, int pressed, long now_ms);
void mm_engine_tick(struct mm_engine *e, long now_ms);

/* Executes a macro's output against the platform. */
void mm_engine_run_macro(struct mm_engine *e, const struct mm_macro *macro,
			 const struct mm_match *match);

#endif
