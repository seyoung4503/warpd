/* Watcher behavioural tests: eat verdicts, mode switching, unhandled
 * pass-through, regurgitation, trailing-min tap-dance, all-wait
 * self-switch, virtual keys. */

#include "../../src/mm/watcher.h"

#include <stdio.h>
#include <string.h>

static struct mm_keyreg reg;
static struct mm_aliases aliases;
static struct mm_parse_ctx ctx = {&reg, &aliases, {0}};
static struct mm_duration default_dur = {0, -1};

static int failures;

/* Captured effects */
static char fired_log[64][64];
static size_t n_fired;
static struct {
	int key;
	int pressed;
} sent[64];
static size_t n_sent;

static void reset_capture(void)
{
	n_fired = 0;
	n_sent = 0;
}

static void cap_run(void *ud, const struct mm_command *cmd,
		    const struct mm_match *match)
{
	(void)ud;
	(void)match;
	if (n_fired < 64)
		snprintf(fired_log[n_fired++], 64, "%s",
			 cmd->name ? cmd->name : "cmd");
}

static void cap_send(void *ud, int key, int pressed)
{
	(void)ud;
	if (n_sent < 64) {
		sent[n_sent].key = key;
		sent[n_sent].pressed = pressed;
		n_sent++;
	}
}

static struct mm_watcher_ops ops = {NULL, cap_run, cap_send, NULL};

static void check(const char *name, int cond)
{
	if (cond) {
		printf("ok    %s\n", name);
	} else {
		printf("FAIL  %s\n", name);
		failures++;
	}
}

static void entry_add(struct mm_wmode *mode, const char *combo,
		      enum mm_cmd_kind kind, const char *arg)
{
	struct mm_wentry *e = &mode->entries[mode->n_entries++];

	if (mm_parse_combolist(&ctx, combo, &e->combos) < 0) {
		printf("FAIL  parse %s: %s\n", combo, ctx.err);
		failures++;
		mode->n_entries--;
		return;
	}
	e->cmds = calloc(1, sizeof(*e->cmds));
	e->n_cmds = 1;
	e->cmds[0].kind = kind;
	e->cmds[0].name = arg ? strdup(arg) : NULL;
}

static void entry_add_macro(struct mm_wmode *mode, const char *combo,
			    const char *output)
{
	struct mm_wentry *e = &mode->entries[mode->n_entries++];

	if (mm_parse_combolist(&ctx, combo, &e->combos) < 0 ||
	    mm_parse_macro(&ctx, output,
			   &(struct mm_macro){0}) < 0) {
		printf("FAIL  parse macro %s -> %s: %s\n", combo, output,
		       ctx.err);
		failures++;
		mode->n_entries--;
		return;
	}
	e->cmds = calloc(1, sizeof(*e->cmds));
	e->n_cmds = 1;
	e->cmds[0].kind = MM_CMD_MACRO;
	e->cmds[0].name = strdup("macro");
	mm_parse_macro(&ctx, output, &e->cmds[0].macro);
}

static int key(const char *name)
{
	return mm_key_lookup(&reg, name);
}

static int ev(struct mm_watcher *w, const char *spec, long at)
{
	struct mm_key_event e;
	e.pressed = spec[0] == '+';
	e.key = key(spec + 1);
	e.time_ms = at;
	return mm_watcher_key_event(w, &e);
}

int main(void)
{
	static const char *keys[] = {"a", "b", "c", "x", "f1", "esc",
				     "leftshift", "leftctrl"};
	for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
		mm_key_intern(&reg, keys[i], MM_KEY_REAL);
	mm_key_intern(&reg, "iszoom", MM_KEY_VIRTUAL);
	mm_alias_add(&aliases, &reg, "osk", "leftshift leftctrl");

	static struct mm_wmode modes[4];
	struct mm_watcher w;

	/* --- Scenario 1: mode switch + eat --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "idle-mode");
	snprintf(modes[1].name, 64, "normal-mode");
	entry_add(&modes[0], "+a", MM_CMD_SWITCH_MODE, "normal-mode");
	entry_add(&modes[1], "+b", MM_CMD_NOOP, "click");
	mm_watcher_init(&w, &ctx, modes, 2, &default_dur, &ops);
	reset_capture();

	check("switch eats trigger", ev(&w, "+a", 0) == 1);
	check("mode switched", w.mode == &modes[1]);
	check("new mode combo eats", ev(&w, "+b", 100) == 1);
	check("command fired", n_fired == 1 && !strcmp(fired_log[0], "click"));

	/* --- Scenario 2: non-eating press + unhandled contagion --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "idle-mode");
	entry_add(&modes[0], "#a", MM_CMD_NOOP, "hash-a");
	mm_watcher_init(&w, &ctx, modes, 1, &default_dur, &ops);
	reset_capture();

	check("#a not eaten", ev(&w, "+a", 0) == 0);
	check("#a fired", n_fired == 1);
	check("unknown key passes", ev(&w, "+x", 100) == 0);
	/* x is held and unhandled: even the combo key passes through now */
	check("contagion passes combo key", ev(&w, "+a", 200) == 0);
	check("contagion no fire", n_fired == 1);
	ev(&w, "-a", 250);
	ev(&w, "-x", 300);
	reset_capture();
	check("after release combo works again", ev(&w, "+a", 400) == 0);
	check("fired again", n_fired == 1);

	/* --- Scenario 3: regurgitation of dead eaten keys --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "idle-mode");
	entry_add(&modes[0], "+leftshift +a", MM_CMD_NOOP, "shift-a");
	mm_watcher_init(&w, &ctx, modes, 1, &default_dur, &ops);
	reset_capture();

	check("shift eaten (partial)", ev(&w, "+leftshift", 0) == 1);
	check("nothing sent yet", n_sent == 0);
	/* b kills the combo: shift must be regurgitated as a press */
	ev(&w, "+b", 100);
	check("shift regurgitated",
	      n_sent >= 1 && sent[0].key == key("leftshift") &&
		  sent[0].pressed == 1);

	/* --- Scenario 4: completed combo keys never regurgitate --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "idle-mode");
	entry_add(&modes[0], "+leftshift +a", MM_CMD_NOOP, "shift-a");
	mm_watcher_init(&w, &ctx, modes, 1, &default_dur, &ops);
	reset_capture();
	ev(&w, "+leftshift", 0);
	ev(&w, "+a", 50);
	check("combo fired", n_fired == 1);
	ev(&w, "-a", 100);
	ev(&w, "-leftshift", 150);
	check("no regurgitation after completion", n_sent == 0);

	/* --- Scenario 5: trailing-min tap-dance --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "idle-mode");
	entry_add(&modes[0], "+f1 -f1-200", MM_CMD_NOOP, "single");
	entry_add(&modes[0], "+f1 -f1-0-200 +f1 -f1", MM_CMD_NOOP, "double");
	entry_add(&modes[0], "+f1 -f1-0-200 +f1 -f1", MM_CMD_BREAK_PREP, NULL);
	mm_watcher_init(&w, &ctx, modes, 1, &default_dur, &ops);
	reset_capture();

	ev(&w, "+f1", 1000);
	ev(&w, "-f1", 1050);
	check("single delayed", n_fired == 0);
	mm_watcher_update(&w, 1100);
	check("single still waiting", n_fired == 0);
	mm_watcher_update(&w, 1300);
	check("single fired after deadline",
	      n_fired == 1 && !strcmp(fired_log[0], "single"));

	reset_capture();
	ev(&w, "+f1", 2000);
	ev(&w, "-f1", 2050);
	ev(&w, "+f1", 2150);
	check("double: not yet", n_fired == 0);
	ev(&w, "-f1", 2200);
	check("double fired immediately",
	      n_fired == 1 && !strcmp(fired_log[0], "double"));
	mm_watcher_update(&w, 3000);
	check("single suppressed after double", n_fired == 1);

	/* --- Scenario 6: all-wait self-switch --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "abc-mode");
	entry_add(&modes[0], "wait-1000", MM_CMD_NOOP, "tick");
	mm_watcher_init(&w, &ctx, modes, 1, &default_dur, &ops);
	reset_capture();
	mm_watcher_switch_mode(&w, "abc-mode", 0);
	mm_watcher_update(&w, 500);
	check("wait not elapsed", n_fired == 0);
	mm_watcher_update(&w, 1200);
	check("wait fired", n_fired == 1 && !strcmp(fired_log[0], "tick"));
	mm_watcher_update(&w, 1300);
	check("wait fires once per entry", n_fired == 1);

	/* --- Scenario 7: virtual key gating --- */
	memset(modes, 0, sizeof modes);
	snprintf(modes[0].name, 64, "idle-mode");
	entry_add_macro(&modes[0], "^{iszoom} +a", "#iszoom");
	entry_add(&modes[0], "_{iszoom} +b", MM_CMD_NOOP, "zoomed-b");
	mm_watcher_init(&w, &ctx, modes, 1, &default_dur, &ops);
	reset_capture();

	check("b gated before zoom", ev(&w, "+b", 0) == 0);
	check("no fire before zoom", n_fired == 0);
	ev(&w, "-b", 20);
	ev(&w, "+a", 100); /* sets iszoom */
	ev(&w, "-a", 150);
	check("b fires once zoomed", ev(&w, "+b", 200) == 1);
	check("zoomed-b fired",
	      n_fired >= 1 && !strcmp(fired_log[n_fired - 1], "zoomed-b"));

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
