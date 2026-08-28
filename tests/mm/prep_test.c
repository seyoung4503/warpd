/*
 * Matcher tests: behavioural scenarios from mousemaster's combo
 * reference (tap-dance, oneshot, chords, cooldown waits, alias
 * binding) run against mm_prep_match.
 */

#include "../../src/mm/prep.h"

#include <stdio.h>
#include <string.h>

static struct mm_keyreg reg;
static struct mm_aliases aliases;
static struct mm_parse_ctx ctx = {&reg, &aliases, {0}};
static struct mm_duration default_dur = {0, -1};

static int failures;

struct sim_event {
	const char *key; /* "+a" press, "-a" release */
	long at_ms;
};

static void run(const char *name, const char *combo_str,
		const struct sim_event *evs, size_t n_evs, int want_matched,
		int want_complete, int want_moves)
{
	struct mm_combolist list;
	struct mm_prep prep = {0};
	struct mm_match match;

	if (mm_parse_combolist(&ctx, combo_str, &list) < 0) {
		printf("FAIL  %-28s parse error: %s\n", name, ctx.err);
		failures++;
		return;
	}

	for (size_t i = 0; i < n_evs; i++) {
		struct mm_key_event ev;
		ev.pressed = evs[i].key[0] == '+';
		ev.key = mm_key_lookup(&reg, evs[i].key + 1);
		ev.time_ms = evs[i].at_ms;
		if (ev.key < 0) {
			printf("FAIL  %-28s unknown key %s\n", name, evs[i].key);
			failures++;
			mm_combolist_free(&list);
			return;
		}
		mm_prep_push(&prep, &ev);
	}

	/* Multi-combo: first alternative that matches wins. */
	memset(&match, 0, sizeof match);
	for (size_t i = 0; i < list.n; i++) {
		mm_prep_match(&prep, &ctx, &list.v[i], &default_dur, &match);
		if (match.matched)
			break;
	}

	if (match.matched != want_matched || match.complete != want_complete ||
	    (want_moves >= 0 && (int)match.n_moves != want_moves)) {
		printf("FAIL  %-28s matched=%d complete=%d moves=%zu "
		       "(want %d/%d/%d)\n",
		       name, match.matched, match.complete, match.n_moves,
		       want_matched, want_complete, want_moves);
		failures++;
	} else {
		printf("ok    %s\n", name);
	}

	mm_combolist_free(&list);
}

int main(void)
{
	static const char *keys[] = {
	    "a", "b", "c", "x", "f1", "esc", "space", "capslock",
	    "leftshift", "leftctrl", "leftalt", "rightalt",
	};
	for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
		mm_key_intern(&reg, keys[i], MM_KEY_REAL);

	mm_alias_add(&aliases, &reg, "mod", "leftshift leftctrl");
	mm_alias_add(&aliases, &reg, "letter", "a b c");

	/* Sequential presses */
	run("two presses complete", "+a +b",
	    (struct sim_event[]){{"+a", 0}, {"+b", 50}}, 2, 1, 1, 2);
	run("two presses partial", "+a +b",
	    (struct sim_event[]){{"+a", 0}}, 1, 1, 0, 1);
	run("wrong key no match", "+a +b",
	    (struct sim_event[]){{"+b", 0}}, 1, 0, 0, -1);
	run("suffix wins", "+a +b",
	    (struct sim_event[]){{"+x", 0}, {"+a", 10}, {"+b", 20}}, 3, 1, 1, 2);

	/* Taps */
	run("tap complete", "a",
	    (struct sim_event[]){{"+a", 0}, {"-a", 40}}, 2, 1, 1, 2);
	run("tap dangling press", "a",
	    (struct sim_event[]){{"+a", 0}}, 1, 1, 0, 1);
	run("tap wrong release", "a",
	    (struct sim_event[]){{"+a", 0}, {"-b", 40}}, 2, 0, 0, -1);

	/* Any-order chord */
	run("chord in order", "{+a +b}",
	    (struct sim_event[]){{"+a", 0}, {"+b", 10}}, 2, 1, 1, 2);
	run("chord reversed", "{+a +b}",
	    (struct sim_event[]){{"+b", 0}, {"+a", 10}}, 2, 1, 1, 2);
	run("chord duration ok", "{+a +b}-0-200",
	    (struct sim_event[]){{"+a", 0}, {"+b", 150}}, 2, 1, 1, 2);
	run("chord duration exceeded", "{+a +b}-0-200",
	    (struct sim_event[]){{"+a", 0}, {"+b", 300}}, 2, 1, 0, 1);

	/* Optionals */
	run("optional skipped", "{+a #b?} +c",
	    (struct sim_event[]){{"+a", 0}, {"+c", 10}}, 2, 1, 1, 2);
	run("optional taken", "{+a #b?} +c",
	    (struct sim_event[]){{"+b", 0}, {"+a", 5}, {"+c", 10}}, 3, 1, 1, 3);

	/* Durations between moves */
	run("quick tap ok", "+a-0-250 -a",
	    (struct sim_event[]){{"+a", 0}, {"-a", 100}}, 2, 1, 1, 2);
	/* A violated duration yields no match at all: the matched events
	 * must be a suffix, and the stale prefix cannot be skipped. The
	 * watcher is what resets the preparation in this case. */
	run("quick tap too slow", "+a-0-250 -a",
	    (struct sim_event[]){{"+a", 0}, {"-a", 400}}, 2, 0, 0, -1);
	run("min duration ok", "+a-100 +b",
	    (struct sim_event[]){{"+a", 0}, {"+b", 200}}, 2, 1, 1, 2);
	run("min duration violated", "+a-100 +b",
	    (struct sim_event[]){{"+a", 0}, {"+b", 50}}, 2, 0, 0, -1);

	/* Wait moves */
	run("ignored key between", "+a #{x}-0-500 +b",
	    (struct sim_event[]){{"+a", 0}, {"+x", 100}, {"-x", 150},
				 {"+b", 200}},
	    4, 1, 1, 2);
	run("ignore all between", "+a #{*}-0-500 +b",
	    (struct sim_event[]){{"+a", 0}, {"+c", 100}, {"+b", 200}}, 3, 1, 1,
	    2);
	run("ignore releases", "+a #{-}-0-500 +b",
	    (struct sim_event[]){{"+a", 0}, {"-a", 100}, {"+b", 200}}, 3, 1, 1,
	    2);
	run("plain wait min ok", "+a wait-100 +b",
	    (struct sim_event[]){{"+a", 0}, {"+b", 200}}, 2, 1, 1, 2);
	run("plain wait min violated", "+a wait-100 +b",
	    (struct sim_event[]){{"+a", 0}, {"+b", 50}}, 2, 0, 0, -1);

	/* Leading wait cooldown (double-tap guard) */
	run("cooldown respected", "#!{leftshift}-200 +leftshift",
	    (struct sim_event[]){{"-leftshift", 700}, {"+leftshift", 1000}}, 2,
	    1, 1, 1);
	run("cooldown violated", "#!{leftshift}-200 +leftshift",
	    (struct sim_event[]){{"-leftshift", 900}, {"+leftshift", 1000}}, 2,
	    0, 0, -1);

	/* Alias binding consistency */
	run("alias bound", "+mod -mod",
	    (struct sim_event[]){{"+leftshift", 0}, {"-leftshift", 50}}, 2, 1,
	    1, 2);
	run("alias mismatch", "+mod -mod",
	    (struct sim_event[]){{"+leftshift", 0}, {"-leftctrl", 50}}, 2, 0, 0,
	    -1);

	/* Negation */
	run("negated matches other", "+!mod",
	    (struct sim_event[]){{"+a", 0}}, 1, 1, 1, 1);
	run("negated rejects member", "+!mod",
	    (struct sim_event[]){{"+leftshift", 0}}, 1, 0, 0, -1);

	/* Oneshot modifier recipe */
	run("oneshot", "#!{mod}-200 {*mod+} #!{letter mod}-0-2000 +letter",
	    (struct sim_event[]){{"+leftshift", 1000}, {"-leftshift", 1050},
				 {"+a", 1500}},
	    3, 1, 1, 3);

	/* Tap-dance double tap */
	run("double tap", "#!{f1}-200 +f1 -f1-0-200 +f1 -f1-200",
	    (struct sim_event[]){{"+f1", 1000}, {"-f1", 1050}, {"+f1", 1150},
				 {"-f1", 1200}},
	    4, 1, 1, 4);
	run("double tap too slow", "#!{f1}-200 +f1 -f1-0-200 +f1 -f1-200",
	    (struct sim_event[]){{"+f1", 1000}, {"-f1", 1050}, {"+f1", 1400},
				 {"-f1", 1450}},
	    4, 1, 0, -1);

	/* Multi-combo alternatives */
	run("second alternative", "+esc | +a -a",
	    (struct sim_event[]){{"+a", 0}, {"-a", 50}}, 2, 1, 1, 2);

	/* Combo preparation carry-over (press in one combo, release later) */
	run("release completes", "+a -a",
	    (struct sim_event[]){{"+a", 0}, {"-a", 500}}, 2, 1, 1, 2);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
