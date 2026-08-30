/*
 * mousemaster .properties configuration parser and mode registry.
 *
 * Mirrors mousemaster's ConfigurationParser pipeline: properties reading
 * (with line continuations), key/app/screen aliases, virtual key
 * declarations, the mode table with combo maps, mode extends resolution
 * (parents fill what children leave unset, topologically), conditional
 * property values ("dflt | combo -> value"), and reference validation.
 *
 * Section properties this module does not interpret (mouse, wheel, grid,
 * hint, indicator, zoom, hide-cursor, position-history, ...) are kept in
 * per-section property bags, with conditional values pre-split and their
 * branch combos parsed, so later modules consume them without reparsing.
 */

#ifndef MM_CONFIG_H
#define MM_CONFIG_H

#include "combo.h"

/*
 * One branch of a conditional value: "combo -> value" or, with an alias
 * remap, "combo -> remap -> value".
 */
struct mm_branch {
	char *combo_str;
	char *remap; /* NULL unless the 3-part form was used */
	char *value;
	struct mm_combolist combos;
};

/*
 * A property value split on top-level '|': at most one branch-less
 * default plus any number of combo branches. A value with no "->" is
 * only the default.
 */
struct mm_propval {
	char *raw;  /* the value as written */
	char *dflt; /* NULL when every segment is a branch */
	struct mm_branch *branches;
	size_t n_branches;
};

enum mm_cfgcmd_kind {
	MM_CFG_TO,
	MM_CFG_PRESS,
	MM_CFG_RELEASE,
	MM_CFG_START_MOVE,
	MM_CFG_STOP_MOVE,
	MM_CFG_START_WHEEL,
	MM_CFG_STOP_WHEEL,
	MM_CFG_TOGGLE,
	MM_CFG_SNAP,
	MM_CFG_MACRO,
	MM_CFG_BREAK_COMBO_PREPARATION,
	MM_CFG_SHRINK_GRID,
	MM_CFG_MOVE_GRID,
	MM_CFG_MOVE_TO_GRID_CENTER,
	MM_CFG_MOVE_TO_LAST_SELECTED_HINT,
	MM_CFG_SET_VARIABLE,
	MM_CFG_UNSET_VARIABLE,
	MM_CFG_RESET_VARIABLES,
	MM_CFG_SAVE_POSITION,
	MM_CFG_UNSAVE_POSITION,
	MM_CFG_CLEAR_POSITIONS,
	MM_CFG_CYCLE_NEXT_POSITION,
	MM_CFG_CYCLE_PREVIOUS_POSITION,
	MM_CFG_KINDS,
};

/*
 * One combo-map entry: <mode>-mode.<kind>.<arg>=<combos>. arg is the
 * target mode for "to", the button for press/release/toggle, the
 * direction for start/stop-move, start/stop-wheel and snap, the macro
 * name for "macro", and NULL for break-combo-preparation. For macros,
 * combo_str is the part before the first "->" and payload the macro
 * output (remap holds the middle part of the 3-part form).
 */
struct mm_cmd {
	enum mm_cfgcmd_kind kind;
	char *arg;
	char *value;     /* raw property value */
	char *combo_str; /* the substring combos were parsed from */
	char *payload;
	char *remap;
	struct mm_combolist combos;
};

struct mm_bag_entry {
	char *key; /* sub-key after the section name; "" for none */
	struct mm_propval val;
};

struct mm_bag {
	char *section;
	struct mm_bag_entry *v;
	size_t n;
};

struct mm_timeout {
	int enabled;      /* -1: unset */
	long ms;          /* -1: unset */
	char *mode;
	int only_if_idle; /* -1: unset */
};

/* Records "<mode>.<prop>=<parent mode>.<prop>" single-property inheritance. */
struct mm_propref {
	char *prop;
	char *parent;
};

struct mm_mode {
	char *name;

	char **parents; /* "a-mode=b-mode c-mode" */
	size_t n_parents;

	int push_mode_to_history_stack;
	int stop_commands_from_previous_mode;
	char *mode_after_unhandled_key_press;
	struct mm_timeout timeout;

	struct mm_cmd *cmds;
	size_t n_cmds;

	struct mm_bag *bags;
	size_t n_bags;

	struct mm_propref *refs;
	size_t n_refs;
	char **set_props; /* property names given directly in this mode */
	size_t n_set_props;
};

struct mm_app_alias {
	char *name;
	char **apps;
	size_t n_apps;
};

struct mm_config {
	struct mm_keyreg reg;
	struct mm_aliases aliases;
	struct mm_app_alias *app_aliases;
	size_t n_app_aliases;

	/* virtual-key.NAME=pressed keys, as registry ids */
	int *initially_pressed;
	size_t n_initially_pressed;

	struct mm_duration default_move_duration;

	struct mm_mode *modes;
	size_t n_modes;
};

int mm_config_parse_file(const char *path, struct mm_config *out, char *err,
			 size_t errsz);
int mm_config_parse_lines(const char *const *lines, size_t n,
			  struct mm_config *out, char *err, size_t errsz);
void mm_config_free(struct mm_config *cfg);

const struct mm_mode *mm_config_mode(const struct mm_config *cfg,
				     const char *name);
const struct mm_bag *mm_mode_bag(const struct mm_mode *mode,
				 const char *section);
const char *mm_bag_value(const struct mm_bag *bag, const char *key);
const struct mm_propval *mm_bag_propval(const struct mm_bag *bag,
					const char *key);

#endif
