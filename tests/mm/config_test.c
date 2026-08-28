/*
 * Configuration parser tests: properties reading, aliases, virtual keys,
 * the mode table, extends resolution, conditional values, validation
 * errors, and an end-to-end parse of mousemaster's warpd.properties.
 */

#include "../../src/mm/config.h"

#include <stdio.h>
#include <string.h>

#define WARPD_PROPERTIES \
	"/Users/seyoung/workspace/mousemaster/configuration/warpd.properties"

static int failures;

static void ok(int cond, const char *what)
{
	if (cond) {
		printf("ok    %s\n", what);
	} else {
		printf("FAIL  %s\n", what);
		failures++;
	}
}

static int parse(const char *const *lines, size_t n, struct mm_config *cfg,
		 char *err, size_t errsz)
{
	err[0] = 0;
	return mm_config_parse_lines(lines, n, cfg, err, errsz);
}

static void expect_error(const char *const *lines, size_t n,
			 const char *needle, const char *what)
{
	struct mm_config cfg;
	char err[512];

	if (parse(lines, n, &cfg, err, sizeof err) == 0) {
		printf("FAIL  %s: expected an error\n", what);
		failures++;
		mm_config_free(&cfg);
		return;
	}
	if (!strstr(err, needle)) {
		printf("FAIL  %s: error \"%s\" does not mention \"%s\"\n",
		       what, err, needle);
		failures++;
	} else {
		printf("ok    %s (rejected: %s)\n", what, err);
	}
}

#define N(a) (sizeof(a) / sizeof(*(a)))

static const struct mm_cmd *find_cmd(const struct mm_mode *m,
				     enum mm_cfgcmd_kind kind, const char *arg)
{
	for (size_t i = 0; i < m->n_cmds; i++) {
		const struct mm_cmd *c = &m->cmds[i];
		if (c->kind != kind)
			continue;
		if (!arg && !c->arg)
			return c;
		if (arg && c->arg && !strcmp(arg, c->arg))
			return c;
	}
	return NULL;
}

static size_t count_cmds(const struct mm_mode *m, enum mm_cfgcmd_kind kind)
{
	size_t n = 0;
	for (size_t i = 0; i < m->n_cmds; i++)
		if (m->cmds[i].kind == kind)
			n++;
	return n;
}

static void test_aliases_and_virtual_keys(void)
{
	static const char *lines[] = {
	    "key-alias.directionkey=i j k l",
	    "key-alias.allkey=directionkey m",
	    "key-alias.hintkey.us-qwerty=a s d f",
	    "app-alias.editors=vim \"Visual Studio Code\"",
	    "virtual-key.warpv=pressed",
	    "virtual-key.warpw=released",
	    "default-combo-move-duration-millis=0-250",
	    "idle-mode.to.normal-mode=_{warpv} +directionkey",
	    "normal-mode.to.idle-mode=+esc",
	};
	struct mm_config cfg;
	char err[512];

	if (parse(lines, N(lines), &cfg, err, sizeof err) != 0) {
		printf("FAIL  aliases config did not parse: %s\n", err);
		failures++;
		return;
	}

	struct mm_alias *dir = mm_alias_lookup(&cfg.aliases, "directionkey");
	struct mm_alias *all = mm_alias_lookup(&cfg.aliases, "allkey");
	struct mm_alias *hint = mm_alias_lookup(&cfg.aliases, "hintkey");

	ok(dir && dir->n_members == 4, "key alias has its members");
	ok(all && all->n_members == 5, "alias reference expands");
	ok(hint && hint->n_members == 4, "layout-suffixed alias accepted");

	int warpv = mm_key_lookup(&cfg.reg, "warpv");
	int warpw = mm_key_lookup(&cfg.reg, "warpw");

	ok(warpv >= 0 && cfg.reg.keys[warpv].kind == MM_KEY_VIRTUAL,
	   "virtual key declared");
	ok(cfg.n_initially_pressed == 1 &&
	       cfg.initially_pressed[0] == warpv && warpw >= 0,
	   "pressed virtual key recorded");

	ok(cfg.default_move_duration.min_ms == 0 &&
	       cfg.default_move_duration.max_ms == 250,
	   "default combo move duration");

	ok(cfg.n_app_aliases == 1 && cfg.app_aliases[0].n_apps == 2 &&
	       !strcmp(cfg.app_aliases[0].apps[1], "Visual Studio Code"),
	   "app alias with quoted name");

	const struct mm_mode *idle = mm_config_mode(&cfg, "idle-mode");
	const struct mm_cmd *to = idle ? find_cmd(idle, MM_CFG_TO,
						  "normal-mode")
				       : NULL;

	ok(to && to->combos.n == 1 && to->combos.v[0].pre.n_pressed == 1,
	   "to combo parsed with virtual key precondition");

	mm_config_free(&cfg);
}

static void test_two_modes(void)
{
	static const char *lines[] = {
	    "idle-mode.to.normal-mode=_{leftalt} +c",
	    "normal-mode.to.idle-mode=+esc | +c",
	    "normal-mode.press.left=+m",
	    "normal-mode.macro.copy=+c -> +leftctrl +c -c -leftctrl",
	    "normal-mode.break-combo-preparation=+x",
	    "normal-mode.timeout.duration-millis=5000",
	    "normal-mode.timeout.mode=idle-mode",
	    "normal-mode.mode-after-unhandled-key-press=idle-mode",
	    "idle-mode.push-mode-to-history-stack=true",
	};
	struct mm_config cfg;
	char err[512];

	if (parse(lines, N(lines), &cfg, err, sizeof err) != 0) {
		printf("FAIL  two-mode config did not parse: %s\n", err);
		failures++;
		return;
	}

	const struct mm_mode *idle = mm_config_mode(&cfg, "idle-mode");
	const struct mm_mode *normal = mm_config_mode(&cfg, "normal-mode");

	ok(cfg.n_modes == 2 && idle && normal, "both modes registered");
	ok(idle->push_mode_to_history_stack == 1,
	   "push-mode-to-history-stack parsed");
	ok(idle->stop_commands_from_previous_mode == 1,
	   "idle-mode stop-commands defaults to true");
	ok(normal->stop_commands_from_previous_mode == 0,
	   "other modes stop-commands default to false");

	const struct mm_cmd *to = find_cmd(normal, MM_CFG_TO, "idle-mode");

	ok(to && to->combos.n == 2, "to combo alternatives parsed");

	const struct mm_cmd *macro = find_cmd(normal, MM_CFG_MACRO, "copy");

	ok(macro && !strcmp(macro->combo_str, "+c") &&
	       !strcmp(macro->payload, "+leftctrl +c -c -leftctrl"),
	   "macro split into combo and output");

	ok(find_cmd(normal, MM_CFG_BREAK_COMBO_PREPARATION, NULL) != NULL,
	   "break-combo-preparation parsed");

	ok(normal->timeout.enabled == 1 && normal->timeout.ms == 5000 &&
	       normal->timeout.mode &&
	       !strcmp(normal->timeout.mode, "idle-mode") &&
	       normal->timeout.only_if_idle == 1,
	   "timeout parsed with implied enabled and only-if-idle default");

	ok(normal->mode_after_unhandled_key_press &&
	       !strcmp(normal->mode_after_unhandled_key_press, "idle-mode"),
	   "mode-after-unhandled-key-press parsed");

	mm_config_free(&cfg);
}

static void test_mode_extends(void)
{
	static const char *lines[] = {
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode=_base-mode",
	    "normal-mode.to.idle-mode=+esc",
	    "normal-mode.press.left=+n",
	    "_base-mode.push-mode-to-history-stack=true",
	    "_base-mode.press.left=+m",
	    "_base-mode.press.right=+.",
	    "_base-mode.indicator.enabled=true",
	};
	struct mm_config cfg;
	char err[512];

	if (parse(lines, N(lines), &cfg, err, sizeof err) != 0) {
		printf("FAIL  extends config did not parse: %s\n", err);
		failures++;
		return;
	}

	const struct mm_mode *normal = mm_config_mode(&cfg, "normal-mode");
	const struct mm_cmd *left = find_cmd(normal, MM_CFG_PRESS, "left");
	const struct mm_cmd *right = find_cmd(normal, MM_CFG_PRESS, "right");

	ok(normal->push_mode_to_history_stack == 1,
	   "parent fills unset scalar");
	ok(left && !strcmp(left->value, "+n"),
	   "child press.left overrides parent");
	ok(right && !strcmp(right->value, "+."),
	   "parent press.right inherited");

	const struct mm_bag *ind = mm_mode_bag(normal, "indicator");

	ok(ind && mm_bag_value(ind, "enabled") &&
	       !strcmp(mm_bag_value(ind, "enabled"), "true"),
	   "parent section bag inherited");

	mm_config_free(&cfg);
}

static void test_single_property_inheritance(void)
{
	static const char *lines[] = {
	    "idle-mode.to.a-mode=+a",
	    "idle-mode.to.b-mode=+b",
	    "a-mode.to.idle-mode=+esc",
	    "b-mode.to.idle-mode=+esc",
	    "a-mode.hint.font-size=10",
	    "a-mode.hint.type=grid",
	    "a-mode.start-move.up=+k",
	    "a-mode.start-move.down=+j",
	    "b-mode.hint=a-mode.hint",
	    "b-mode.hint.font-size=20",
	    "b-mode.start-move=a-mode.start-move",
	};
	struct mm_config cfg;
	char err[512];

	if (parse(lines, N(lines), &cfg, err, sizeof err) != 0) {
		printf("FAIL  single-property config did not parse: %s\n",
		       err);
		failures++;
		return;
	}

	const struct mm_mode *b = mm_config_mode(&cfg, "b-mode");
	const struct mm_bag *hint = mm_mode_bag(b, "hint");

	ok(hint && mm_bag_value(hint, "font-size") &&
	       !strcmp(mm_bag_value(hint, "font-size"), "20"),
	   "own sub-key wins over referenced section");
	ok(hint && mm_bag_value(hint, "type") &&
	       !strcmp(mm_bag_value(hint, "type"), "grid"),
	   "missing sub-key copied from referenced section");
	ok(count_cmds(b, MM_CFG_START_MOVE) == 2,
	   "combo section copied through property reference");

	mm_config_free(&cfg);
}

static void test_conditional_values(void)
{
	static const char *lines[] = {
	    "key-alias.slow=d",
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode.to.idle-mode=+esc",
	    "normal-mode.mouse.max-velocity=2200 | _{slow} -> 250 | _{leftshift} ^{slow} -> 4500",
	};
	struct mm_config cfg;
	char err[512];

	if (parse(lines, N(lines), &cfg, err, sizeof err) != 0) {
		printf("FAIL  conditional config did not parse: %s\n", err);
		failures++;
		return;
	}

	const struct mm_mode *normal = mm_config_mode(&cfg, "normal-mode");
	const struct mm_bag *mouse = mm_mode_bag(normal, "mouse");
	const struct mm_bag_entry *e = NULL;

	for (size_t i = 0; mouse && i < mouse->n; i++)
		if (!strcmp(mouse->v[i].key, "max-velocity"))
			e = &mouse->v[i];

	ok(e && e->val.dflt && !strcmp(e->val.dflt, "2200"),
	   "conditional default value");
	ok(e && e->val.n_branches == 2, "conditional branch count");
	ok(e && e->val.n_branches == 2 &&
	       !strcmp(e->val.branches[0].value, "250") &&
	       e->val.branches[0].combos.n == 1 &&
	       e->val.branches[0].combos.v[0].pre.n_pressed == 1,
	   "first branch combo and value");
	ok(e && e->val.n_branches == 2 &&
	       !strcmp(e->val.branches[1].value, "4500") &&
	       e->val.branches[1].combos.v[0].pre.has_unpressed,
	   "second branch keeps its unpressed precondition");

	mm_config_free(&cfg);
}

static void test_errors(void)
{
	static const char *dup[] = {
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode.to.idle-mode=+esc",
	    "idle-mode.to.normal-mode=+b",
	};
	expect_error(dup, N(dup), "defined twice", "duplicate property key");

	static const char *unknown_mode[] = {
	    "idle-mode.to.ghost-mode=+a",
	};
	expect_error(unknown_mode, N(unknown_mode),
		     "Definition of mode ghost-mode is missing",
		     "unknown mode reference");

	static const char *unknown_key[] = {
	    "idle-mode.to.normal-mode=+notakey",
	    "normal-mode.to.idle-mode=+esc",
	};
	expect_error(unknown_key, N(unknown_key), "unknown key",
		     "unknown key in combo");

	static const char *mode_cycle[] = {
	    "idle-mode.to.a-mode=+a",
	    "idle-mode.to.b-mode=+b",
	    "a-mode=b-mode",
	    "b-mode=a-mode",
	    "a-mode.to.idle-mode=+esc",
	    "b-mode.to.idle-mode=+esc",
	};
	expect_error(mode_cycle, N(mode_cycle), "cycle", "mode extends cycle");

	static const char *prop_cycle[] = {
	    "idle-mode.to.a-mode=+a",
	    "idle-mode.to.b-mode=+b",
	    "a-mode.to.idle-mode=+esc",
	    "b-mode.to.idle-mode=+esc",
	    "a-mode.hint=b-mode.hint",
	    "b-mode.hint=a-mode.hint",
	};
	expect_error(prop_cycle, N(prop_cycle), "cycle",
		     "property reference cycle");

	static const char *unreachable[] = {
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode.to.idle-mode=+esc",
	    "lost-mode.to.idle-mode=+b",
	};
	expect_error(unreachable, N(unreachable), "not referenced anywhere",
		     "unreachable mode");

	static const char *abstract_target[] = {
	    "idle-mode.to._hidden-mode=+a",
	    "_hidden-mode.to.idle-mode=+esc",
	};
	expect_error(abstract_target, N(abstract_target), "abstract mode",
		     "switching to an abstract mode");

	static const char *undefined_parent[] = {
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode=_ghost-mode",
	    "normal-mode.to.idle-mode=+esc",
	};
	expect_error(undefined_parent, N(undefined_parent),
		     "which is not defined", "undefined parent mode");

	static const char *dup_default[] = {
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode.to.idle-mode=+esc",
	    "normal-mode.mouse.max-velocity=100 | 200 | _{leftshift} -> 300",
	};
	expect_error(dup_default, N(dup_default), "Multiple default",
		     "multiple defaults in a conditional value");
}

static void test_continuation_and_comments(void)
{
	static const char *lines[] = {
	    "# a comment",
	    "! another comment",
	    "",
	    "key-alias.fourkeys=a b \\",
	    "    c d",
	    "idle-mode.to.normal-mode=+a",
	    "normal-mode.to.idle-mode=+esc",
	};
	struct mm_config cfg;
	char err[512];

	if (parse(lines, N(lines), &cfg, err, sizeof err) != 0) {
		printf("FAIL  continuation config did not parse: %s\n", err);
		failures++;
		return;
	}

	struct mm_alias *a = mm_alias_lookup(&cfg.aliases, "fourkeys");

	ok(a && a->n_members == 4, "line continuation joins alias members");
	mm_config_free(&cfg);
}

static void test_warpd_properties(void)
{
	struct mm_config cfg;
	char err[512] = {0};

	if (mm_config_parse_file(WARPD_PROPERTIES, &cfg, err, sizeof err) !=
	    0) {
		printf("FAIL  warpd.properties did not parse:\n      %s\n",
		       err);
		failures++;
		return;
	}
	printf("ok    warpd.properties parsed: %zu modes\n", cfg.n_modes);

	const struct mm_mode *normal = mm_config_mode(&cfg, "normal-mode");
	const struct mm_mode *drag = mm_config_mode(&cfg, "drag-mode");
	const struct mm_mode *oneshot = mm_config_mode(&cfg, "oneshot-mode");

	ok(normal && drag && oneshot, "expected modes present");
	ok(normal->push_mode_to_history_stack == 1,
	   "normal-mode pushes to history stack");

	/* drag-mode.mouse=normal-mode.mouse */
	const struct mm_bag *mouse = mm_mode_bag(drag, "mouse");
	const char *maxvel = mouse ? mm_bag_value(mouse, "max-velocity")
				   : NULL;

	ok(maxvel && strstr(maxvel, "2200"),
	   "drag-mode inherits normal-mode.mouse");

	/* drag-mode.start-move=normal-mode.start-move */
	ok(count_cmds(drag, MM_CFG_START_MOVE) == 4,
	   "drag-mode inherits the four start-move combos");

	/* oneshot-mode.press=normal-mode.press */
	const struct mm_cmd *press = find_cmd(oneshot, MM_CFG_PRESS, "left");

	ok(press && strstr(press->value, "+n"),
	   "oneshot-mode inherits normal-mode.press.left");

	/* normal-mode=_indicator-mode brings the indicator bag along. */
	const struct mm_bag *ind = mm_mode_bag(normal, "indicator");
	const char *ind_enabled = ind ? mm_bag_value(ind, "enabled") : NULL;

	ok(ind_enabled && !strcmp(ind_enabled, "true"),
	   "normal-mode extends _indicator-mode");

	/* _indicator-mode.indicator.color has one default and 4 branches. */
	const struct mm_bag_entry *color = NULL;
	if (ind)
		for (size_t i = 0; i < ind->n; i++)
			if (!strcmp(ind->v[i].key, "color"))
				color = &ind->v[i];
	ok(color && color->val.dflt && !strcmp(color->val.dflt, "#FF0000") &&
	       color->val.n_branches == 4,
	   "indicator color branches on mouse state");

	/* click animation macro: 3 combo alternatives, long output. */
	const struct mm_mode *indm = mm_config_mode(&cfg, "_indicator-mode");
	const struct mm_cmd *anim =
	    indm ? find_cmd(indm, MM_CFG_MACRO, "clickanimation") : NULL;

	ok(anim && anim->combos.n == 3 && anim->payload &&
	       strstr(anim->payload, "~mouseburst"),
	   "click animation macro parsed");

	/* Every command in every mode carries at least one parsed combo. */
	size_t bad = 0;
	for (size_t i = 0; i < cfg.n_modes; i++)
		for (size_t j = 0; j < cfg.modes[i].n_cmds; j++)
			if (cfg.modes[i].cmds[j].combos.n == 0)
				bad++;
	ok(bad == 0, "all combo-map entries have parsed combos");

	mm_config_free(&cfg);
}

int main(void)
{
	test_aliases_and_virtual_keys();
	test_two_modes();
	test_mode_extends();
	test_single_property_inheritance();
	test_conditional_values();
	test_errors();
	test_continuation_and_comments();
	test_warpd_properties();

	if (failures) {
		printf("\n%d FAILURE%s\n", failures, failures > 1 ? "S" : "");
		return 1;
	}
	printf("\nall tests passed\n");
	return 0;
}
