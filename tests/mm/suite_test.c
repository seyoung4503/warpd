/*
 * Port of mousemaster's macos/test combo conformance suite
 * (run-combo-suite.sh + combo-suite.properties): the same simulated
 * event streams, asserting the same mode-switch sequences, eat
 * verdicts, and regurgitations against the C engine.
 *
 * DSL: numbers advance the clock (ms), "+x"/"-x" press/release,
 * a bare token taps (press, 30ms, release).
 */

#include "../../src/mm/watcher.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct platform;
int mm_runtime_load(struct platform *platform, const char *config_path);
struct mm_watcher *mm_runtime_watcher(void);
void mm_runtime_test_tick(double delta_seconds, long now_ms);

uint64_t get_time_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static struct mm_watcher *w;
static long now_ms;
static char seq[8192];
static const char *last_mode;

static int failures;

/* eat log: last verdict per "spec at time" */
struct eat_rec {
	char spec[16];
	int eat;
};
static struct eat_rec eats[512];
static size_t n_eats;

/* regurgitation capture */
static char regurg[512];
static void (*orig_send)(void *, int, int);

static void cap_send(void *ud, int key, int pressed)
{
	(void)ud;
	if (pressed) {
		strcat(regurg, "+");
		strcat(regurg, mm_key_name(w->ctx->reg, key));
		strcat(regurg, " ");
	}
}

static void record_mode(void)
{
	if (w->mode->name != last_mode &&
	    (!last_mode || strcmp(w->mode->name, last_mode))) {
		strcat(seq, w->mode->name);
		strcat(seq, " ");
		last_mode = w->mode->name;
	}
}

static void advance(long ms)
{
	long end = now_ms + ms;
	while (now_ms < end) {
		now_ms += 10;
		if (now_ms > end)
			now_ms = end;
		mm_watcher_update(w, now_ms);
		mm_runtime_test_tick(0.010, now_ms);
		record_mode();
	}
}

static void key_event(const char *spec)
{
	struct mm_key_event ev;
	ev.pressed = spec[0] == '+';
	ev.key = mm_key_lookup(w->ctx->reg, spec + 1);
	ev.time_ms = now_ms;
	if (ev.key < 0) {
		printf("FAIL  unknown key: %s\n", spec);
		failures++;
		return;
	}
	int eat = mm_watcher_key_event(w, &ev);
	if (n_eats < 512) {
		snprintf(eats[n_eats].spec, 16, "%s", spec);
		eats[n_eats].eat = eat;
		n_eats++;
	}
	record_mode();
}

static struct mm_keyset baseline_virtual;

static void run_phase(const char *dsl)
{
	char buf[4096];
	char *save = NULL;

	/* Every phase starts fresh from idle-mode, like a fresh app run. */
	mm_watcher_switch_mode(w, "idle-mode", now_ms);
	mm_prep_clear(&w->prep);
	mm_keyset_clear(&w->pressed);
	mm_keyset_clear(&w->unhandled_pressed);
	w->virtual_pressed = baseline_virtual;
	w->n_history = 0;
	memset(w->entry_blocked, 0, sizeof w->entry_blocked);
	w->n_eaten = 0;
	seq[0] = 0;
	last_mode = NULL;
	regurg[0] = 0;
	n_eats = 0;
	record_mode();

	snprintf(buf, sizeof buf, "%s", dsl);
	for (char *tok = strtok_r(buf, " ", &save); tok;
	     tok = strtok_r(NULL, " ", &save)) {
		if (isdigit((unsigned char)tok[0])) {
			advance(atol(tok));
		} else if (tok[0] == '+' || tok[0] == '-') {
			key_event(tok);
		} else {
			char spec[16];
			snprintf(spec, sizeof spec, "+%s", tok);
			key_event(spec);
			advance(30);
			spec[0] = '-';
			key_event(spec);
		}
	}
}

static void assert_seq(const char *name, const char *expected)
{
	if (!strcmp(seq, expected)) {
		printf("ok    %s\n", name);
	} else {
		printf("FAIL  %s\n  expected: %s\n  actual:   %s\n", name,
		       expected, seq);
		failures++;
	}
}

static void assert_eat(const char *name, const char *spec, int want)
{
	/* First verdict for the spec (later near-misses reuse the key). */
	int found = -1;
	for (size_t i = 0; i < n_eats && found < 0; i++)
		if (!strcmp(eats[i].spec, spec))
			found = eats[i].eat;
	if (found == want) {
		printf("ok    %s\n", name);
	} else {
		printf("FAIL  %s (eat=%d, want %d)\n", name, found, want);
		failures++;
	}
}

int main(int argc, char **argv)
{
	const char *path =
	    argc > 1 ? argv[1]
		     : "../mousemaster/macos/test/combo-suite.properties";

	if (mm_runtime_load(NULL, path) < 0) {
		printf("FAIL  could not load %s\n", path);
		return 1;
	}
	w = mm_runtime_watcher();
	orig_send = w->ops.send_key;
	(void)orig_send;
	w->ops.send_key = cap_send;
	baseline_virtual = w->virtual_pressed;
	now_ms = 10000;

	/* phase 1: each feature drives its mode switch */
	run_phase("t 300"
		  " +a +b 150 -a -b 200 z 200"
		  " +c 250 -c 200 z 200"
		  " +leftshift 100 d 100 -leftshift 200 z 200"
		  " e 200 z 200"
		  " f 200 z 200"
		  " n 200 z 200"
		  " k 200 z 200"
		  " j 400"
		  " h 200 i 200 z 200");
	assert_seq("p1 mode sequence",
		   "idle-mode hub-mode s1-mode hub-mode s2-mode hub-mode "
		   "s3-mode hub-mode s4-mode hub-mode s5-mode hub-mode "
		   "s9-mode hub-mode s8-mode hub-mode s6-mode hub-mode ");

	/* phase 2: near misses drive nothing; only genuine partial
	 * matches regurgitate */
	run_phase("t 300"
		  " i 300"
		  " d 300"
		  " +leftctrl 100 e 100 -leftctrl 300"
		  " +a 200 -a 300"
		  " +c 40 -c 300");
	assert_seq("p2 never left hub-mode", "idle-mode hub-mode ");
	if (strstr(regurg, "+a") && strstr(regurg, "+c") &&
	    !strstr(regurg, "+d") && !strstr(regurg, "+e") &&
	    !strstr(regurg, "+i")) {
		printf("ok    p2 regurgitated exactly the eaten partials\n");
	} else {
		printf("FAIL  p2 regurgitated [%s], want +a and +c only\n",
		       regurg);
		failures++;
	}

	/* phase 3: interleavings, shared prefixes, state across switch */
	run_phase("t 300"
		  " +b +a 150 -b -a 250 z 250"
		  " +o 150 +p 150 -p 120 -o 300 z 250"
		  " +q 150 +r 150 -r 120 -q 300 z 250"
		  " +q 150 +s 150 -s 120 -q 300 z 250"
		  " +leftalt 200 +v 150 -v 300"
		  " +w 150 -w 300 -leftalt 250 z 250"
		  " +p 150 +o 150 -o 120 -p 300");
	assert_seq("p3 mode sequence",
		   "idle-mode hub-mode s1-mode hub-mode s10-mode hub-mode "
		   "s11-mode hub-mode s12-mode hub-mode s13-mode s14-mode "
		   "hub-mode ");

	/* phase 4: durations, waits and optionality */
	run_phase("t 300"
		  " +l 120 -l 350 z 300"
		  " +x 80 +y 80 -x 60 -y 350 z 300"
		  " +1 300 +2 150 -1 60 -2 350 z 300"
		  " +3 100 +v 100 +4 150 -3 60 -4 60 -v 350 z 300"
		  " +5 100 +w 100 +6 150 -5 60 -6 60 -w 350 z 300"
		  " +7 200 -7 350 z 300"
		  " +l 400 -l 300"
		  " +x 400 +y 150 -x 60 -y 300"
		  " +1 60 +2 150 -1 60 -2 300");
	assert_seq("p4 mode sequence",
		   "idle-mode hub-mode s15-mode hub-mode s16-mode hub-mode "
		   "s17-mode hub-mode s18-mode hub-mode s19-mode hub-mode "
		   "s20-mode hub-mode ");
	assert_eat("p4 #{*} does not eat the ignored key", "+v", 0);
	assert_eat("p4 +{*} eats the ignored key", "+w", 1);

	/* phase 5: which events an ignore list ignores */
	run_phase("t 300"
		  " +9 100 +u 100 +0 150 -9 60 -u 60 -0 350 z 300"
		  " +; 100 +u 100 +' 150 -; 60 -u 60 -' 350 z 300"
		  " +[ 100 +, 100 +] 150 -[ 60 -, 60 -] 350 z 300"
		  " +9 100 +, 100 +0 150 -9 60 -, 60 -0 300"
		  " +; 100 u 100 +' 150 -; 60 -' 300"
		  " +[ 100 +u 100 +] 150 -[ 60 -u 60 -] 300");
	assert_seq("p5 mode sequence",
		   "idle-mode hub-mode s21-mode hub-mode s22-mode hub-mode "
		   "s23-mode hub-mode ");

	/* phase 6: a set nested in a sequence, optional release */
	run_phase("t 300"
		  " +/ 100 += 80 +. 80 -/ 350 z 300"
		  " +tab 150 -tab 350 z 300"
		  " +/ 100 +. 80 -/ 300");
	assert_seq("p6 mode sequence",
		   "idle-mode hub-mode s24-mode hub-mode s25-mode hub-mode ");

	/* phase 7: eating ignore lists, alias expansion under optionality */
	run_phase("t 300"
		  " +f1 100 +u 100 +f2 150 -f1 60 -u 60 -f2 350 z 300"
		  " +f3 100 +space 100 +f4 150 -f3 60 -space 60 -f4 350 z 300"
		  " +f7 100 +backspace 100 +f8 150 -f7 60 -backspace 60 -f8 350 z 300"
		  " +f5 100 -f5 100 +f6 150 -f6 350 z 300"
		  " +f9 100 -f9 100 +f10 150 -f10 350 z 300"
		  " +uparrow 150 -uparrow 350 z 300"
		  " +f12 150 -f12 350 z 300"
		  " +f12 100 +leftarrow 100 -f12 60 -leftarrow 350 z 300"
		  " +f1 100 +backspace 100 +f2 150 -f1 60 -backspace 60 -f2 300"
		  " +f3 100 -f3 100 +f4 150 -f4 300"
		  " +f7 100 +f11 100 +f8 150 -f7 60 -f11 60 -f8 300"
		  " +f5 700 -f5 100 +f6 150 -f6 300");
	assert_seq("p7 mode sequence",
		   "idle-mode hub-mode s26-mode hub-mode s27-mode hub-mode "
		   "s29-mode hub-mode s28-mode hub-mode s32-mode hub-mode "
		   "s30-mode hub-mode s31-mode hub-mode s31-mode hub-mode ");
	assert_eat("p7 +{u} eats the listed key", "+u", 1);
	assert_eat("p7 +{+} eats the interleaved press", "+space", 1);
	assert_eat("p7 +!{f11} eats the unexcepted key", "+backspace", 1);
	assert_eat("p7 #{-} does not eat the release", "-f5", 0);
	assert_eat("p7 +{-} eats the release", "-f9", 1);

	/* phase 8: alias expansion forms and a plain tap */
	run_phase("t 300"
		  " +end 100 +pageup 150 -end 60 -pageup 350 z 300"
		  " pagedown 150 insert 350 z 300"
		  " enter 150 del 350 z 300"
		  " numpad1 350 z 300"
		  " +numpad5 150 -numpad5 350 z 300"
		  " home 350 z 300"
		  " +pageup 100 +end 150 -pageup 60 -end 300"
		  " insert 150 pagedown 300");
	assert_seq("p8 mode sequence",
		   "idle-mode hub-mode s33-mode hub-mode s34-mode hub-mode "
		   "s35-mode hub-mode s36-mode hub-mode s37-mode hub-mode "
		   "s38-mode hub-mode ");

	/* phase 9: negation, remaining preconditions, macro output */
	run_phase("t 300"
		  " +numpad6 150 -numpad6 250"
		  " +numpad7 150 -numpad7 250"
		  " +numpad9 150 -numpad9 300 z 300"
		  " +numpadadd 150 -numpadadd 350 z 300"
		  " +leftctrl 100 +numpadsubtract 150 -numpadsubtract 60 -leftctrl 350 z 300"
		  " +numpaddivide 150 -numpaddivide 350 z 300"
		  " +h 150 -h 250 +i 150 -i 350 z 300"
		  " +numpadmultiply 150 -numpadmultiply 250 +i 150 -i 300"
		  " +numpaddecimal 150 -numpaddecimal 400 z 300"
		  " +numpad8 150 -numpad8 400 z 300"
		  " +leftshift 100 +numpadadd 150 -numpadadd 60 -leftshift 300"
		  " +leftalt 100 +numpadsubtract 150 -numpadsubtract 60 -leftalt 300");
	assert_seq("p9 mode sequence",
		   "idle-mode hub-mode neg-mode s39-mode hub-mode s40-mode "
		   "hub-mode s41-mode hub-mode s43-mode hub-mode s6-mode "
		   "hub-mode s38-mode hub-mode s45-mode hub-mode ");

	/* phase 10: the mode history stack and the timeout */
	run_phase("t 300"
		  " minus 300"
		  " backslash 300"
		  " underscore 400"
		  " z 300"
		  " pipe 900");
	assert_seq("p10 mode sequence",
		   "idle-mode hub-mode s46-mode s47-mode s46-mode hub-mode "
		   "s48-mode hub-mode ");

	/* phase 11: a timeout that only fires when the mouse is idle */
	run_phase("t 300"
		  " caret 300"
		  " +plus 1500 -plus"
		  " 100 hash 300"
		  " z 300"
		  " caret 300 900");
	assert_seq("p11 mode sequence",
		   "idle-mode hub-mode s49-mode s50-mode hub-mode s49-mode "
		   "hub-mode ");

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
