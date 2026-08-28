/*
 * End-to-end test: load a real mousemaster configuration through the
 * runtime (no platform), then drive the watcher with simulated key
 * events and assert mode transitions and command effects — the same
 * shape as mousemaster's --simulation-key-events conformance suite.
 */

#include "../../src/mm/engine.h"
#include "../../src/mm/runtime.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

uint64_t get_time_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int mm_runtime_load(struct platform *platform, const char *config_path);
struct mm_watcher *mm_runtime_watcher(void);

static int failures;

static void check(const char *name, int cond)
{
	if (cond) {
		printf("ok    %s\n", name);
	} else {
		printf("FAIL  %s\n", name);
		failures++;
	}
}

static int ev(struct mm_watcher *w, const char *spec, long at)
{
	struct mm_key_event e;
	e.pressed = spec[0] == '+';
	e.key = mm_key_lookup(w->ctx->reg, spec + 1);
	e.time_ms = at;
	if (e.key < 0) {
		printf("FAIL  unknown key %s\n", spec + 1);
		failures++;
		return -1;
	}
	return mm_watcher_key_event(w, &e);
}

int main(int argc, char **argv)
{
	const char *path = argc > 1
			       ? argv[1]
			       : "../mousemaster/configuration/warpd.properties";

	if (mm_runtime_load(NULL, path) < 0) {
		printf("FAIL  could not load %s\n", path);
		return 1;
	}
	struct mm_watcher *w = mm_runtime_watcher();

	check("starts in idle-mode", !strcmp(w->mode->name, "idle-mode"));
	check("modes loaded", w->n_modes >= 2);

	/* The behavioural assertions below are for the warpd preset. */
	if (!strstr(path, "warpd.properties")) {
		printf("\n%s (%d failure%s)\n",
		       failures ? "FAILED" : "PASSED", failures,
		       failures == 1 ? "" : "s");
		return failures ? 1 : 0;
	}

	/*
	 * mousemaster's warpd preset: idle-mode.to.normal-mode is
	 * "_{leftalt} +c" — hold left-alt, press c.
	 */
	/* leftalt starts combo "+leftalt-0 +leftshift-0 +x": eaten now,
	 * regurgitated later if that combo dies. */
	check("leftalt eaten as combo start", ev(w, "+leftalt", 1000) == 1);
	check("alt+c eaten", ev(w, "+c", 1100) == 1);
	check("alt+c enters normal-mode",
	      !strcmp(w->mode->name, "normal-mode"));
	ev(w, "-c", 1150);
	ev(w, "-leftalt", 1200);

	/* esc leaves normal mode back to idle. */
	ev(w, "+esc", 2000);
	ev(w, "-esc", 2050);
	check("esc returns to idle-mode",
	      !strcmp(w->mode->name, "idle-mode"));

	/* A plain letter in idle-mode is not eaten (normal typing). */
	int eat = ev(w, "+a", 3000);
	ev(w, "-a", 3050);
	check("idle typing passes through", eat == 0);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
