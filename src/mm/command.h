/*
 * Commands attached to combos, and macro output moves.
 * Mirrors mousemaster's Command / Macro model, reduced to what the C
 * engine executes.
 */

#ifndef MM_COMMAND_H
#define MM_COMMAND_H

#include "combo.h"

enum mm_dir {
	MM_DIR_UP,
	MM_DIR_DOWN,
	MM_DIR_LEFT,
	MM_DIR_RIGHT,
};

enum mm_button {
	MM_BTN_LEFT,
	MM_BTN_MIDDLE,
	MM_BTN_RIGHT,
};

enum mm_macro_move_kind {
	MM_MACRO_OS_PRESS,      /* +key: send to OS */
	MM_MACRO_OS_RELEASE,    /* -key */
	MM_MACRO_WATCH_PRESS,   /* #key: feed the watcher (virtual keys) */
	MM_MACRO_WATCH_RELEASE, /* ~key */
	MM_MACRO_WATCH_TAP,     /* bare key: #key ~key */
	MM_MACRO_TEXT,          /* 'typed text' */
	MM_MACRO_WAIT,          /* wait-N */
};

struct mm_macro_move {
	enum mm_macro_move_kind kind;
	struct mm_keyref key; /* alias-backed refs resolve from the match */
	char *text;
	long wait_ms;
};

/* combo -> [alias remap ->] output */
struct mm_remap_entry {
	int alias;    /* alias being remapped */
	int from_key; /* -1: broadcast/positional */
	int to_key;
};

struct mm_macro {
	struct mm_macro_move *moves;
	size_t n;
	struct mm_remap_entry *remaps;
	size_t n_remaps;
	int positional; /* remap zips alias members to target keys */
};

enum mm_cmd_kind {
	MM_CMD_SWITCH_MODE,
	MM_CMD_START_MOVE,
	MM_CMD_STOP_MOVE,
	MM_CMD_PRESS_BUTTON,
	MM_CMD_RELEASE_BUTTON,
	MM_CMD_TOGGLE_BUTTON,
	MM_CMD_START_WHEEL,
	MM_CMD_STOP_WHEEL,
	MM_CMD_SNAP,
	MM_CMD_SHRINK_GRID,
	MM_CMD_MOVE_GRID,
	MM_CMD_MOVE_TO_GRID_CENTER,
	MM_CMD_MOVE_TO_LAST_SELECTED_HINT,
	MM_CMD_BREAK_PREP,
	MM_CMD_MACRO,
	MM_CMD_SET_VARIABLE,
	MM_CMD_UNSET_VARIABLE,
	MM_CMD_RESET_VARIABLES,
	MM_CMD_HINT_SELECT_KEY,
	MM_CMD_HINT_UNSELECT_KEY,
	MM_CMD_POSITION_SAVE,
	MM_CMD_POSITION_UNSAVE,
	MM_CMD_POSITION_CLEAR,
	MM_CMD_POSITION_CYCLE,
	MM_CMD_NOOP,
};

struct mm_command {
	enum mm_cmd_kind kind;
	enum mm_dir dir;
	enum mm_button button;
	char *name; /* mode / variable / history name */
	struct mm_macro macro;
	int cycle_delta;
};

/*
 * Parses a macro property value "combo -> [remap ->] output" that has
 * already been split: this parses only the remap+output part.
 */
int mm_parse_macro(struct mm_parse_ctx *ctx, const char *s,
		   struct mm_macro *out);
void mm_macro_free(struct mm_macro *m);
void mm_command_free(struct mm_command *c);

#endif
