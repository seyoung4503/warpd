/*
 * Tests for the mm motion/wheel velocity model.
 *
 * Expected values are hand-derived from MouseManager.java (line numbers
 * cited per test) rather than recomputed through the code under test.
 */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../src/mm/motion.h"

static int failures;

#define CHECK(cond) check((cond), #cond, __LINE__)

static void check(int cond, const char *expr, int line)
{
	if (cond) {
		printf("ok   line %d: %s\n", line, expr);
	} else {
		printf("FAIL line %d: %s\n", line, expr);
		failures++;
	}
}

static struct mm_motion_cfg linear_cfg(double init, double max, double accel,
				       double decel)
{
	struct mm_motion_cfg cfg = {
		.initial_velocity = init,
		.max_velocity = max,
		.acceleration = accel,
		.deceleration = decel,
		.curve = MM_CURVE_POLYNOMIAL,
		.poly_exponent = 1,
		.smooth_jump_velocity = 1000,
	};
	return cfg;
}

/* Sum emitted pixels over n ticks of dt seconds. */
static void run_ticks(struct mm_motion *m, int n, double dt,
		      long *sum_dx, long *sum_dy)
{
	int i, dx, dy;

	for (i = 0; i < n; i++) {
		mm_motion_update(m, dt, &dx, &dy);
		*sum_dx += dx;
		*sum_dy += dy;
	}
}

/*
 * Ramp: v(t) = min(1200, 400 + 1000 * t^1) (MouseManager lines 274-276),
 * so v reaches max exactly at t = 0.8. Distance over [0, 0.8] is
 * 400*0.8 + 1000*0.8²/2 = 640; the discrete right-endpoint sum with
 * 1 ms ticks overshoots by at most v_max*dt/2 per step boundary effects,
 * well under 2 px.
 */
static void test_ramp(void)
{
	struct mm_motion_cfg cfg = linear_cfg(400, 1200, 1000, 5);
	struct mm_motion m;
	long dx = 0, dy = 0;

	CHECK(fabs(mm_motion_velocity(&cfg, 0.8) - 1200) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&cfg, 2.0) - 1200) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&cfg, 0.2) - 600) < 1e-9);

	mm_motion_init(&m, &cfg);
	mm_motion_press_dir(&m, 0, 1);
	run_ticks(&m, 800, 0.001, &dx, &dy);
	CHECK(labs(dx - 640) <= 2);
	CHECK(dy == 0);
	mm_motion_release_dir(&m, 0, 1);
}

/*
 * Direction stack (lines 407-479): last pressed wins, releasing pops back
 * to the still-held direction, releasing everything decelerates to a stop.
 * Constant velocity 100 px/s (initial >= max short-circuits to max,
 * line 269-270).
 */
static void test_direction_stack(void)
{
	struct mm_motion_cfg cfg = linear_cfg(100, 100, 1000, 10);
	struct mm_motion m;
	long dx, dy;

	mm_motion_init(&m, &cfg);
	mm_motion_press_dir(&m, 0, 1);	/* right */
	dx = dy = 0;
	run_ticks(&m, 100, 0.001, &dx, &dy);
	CHECK(dx >= 9 && dx <= 10);

	mm_motion_press_dir(&m, 0, 0);	/* left takes over */
	dx = dy = 0;
	run_ticks(&m, 100, 0.001, &dx, &dy);
	CHECK(dx <= -9 && dx >= -10);

	mm_motion_release_dir(&m, 0, 0); /* back to right */
	CHECK(mm_motion_moving(&m));
	dx = dy = 0;
	run_ticks(&m, 100, 0.001, &dx, &dy);
	CHECK(dx >= 9 && dx <= 10);

	mm_motion_release_dir(&m, 0, 1); /* decelerate */
	CHECK(mm_motion_moving(&m));
	dx = dy = 0;
	run_ticks(&m, 1000, 0.001, &dx, &dy);
	/* v(t) = 100 e^(-10t) < 1 at t = ln(100)/10 ≈ 0.46 s (lines
	 * 344-348, 157), so 1 s is plenty; distance ≈ ∫ = 10 * (1 - 0.01). */
	CHECK(!mm_motion_moving(&m));
	CHECK(dx >= 7 && dx <= 11);
}

/*
 * Diagonal: both axes accumulate v*dt/sqrt(2) (lines 129-130); at a
 * constant 1000 px/s each axis covers 1000/sqrt(2) ≈ 707.1 px in 1 s.
 */
static void test_diagonal(void)
{
	struct mm_motion_cfg cfg = linear_cfg(1000, 1000, 1000, 5);
	struct mm_motion m;
	long dx = 0, dy = 0;

	mm_motion_init(&m, &cfg);
	mm_motion_press_dir(&m, 0, 1);
	mm_motion_press_dir(&m, 1, 1);
	run_ticks(&m, 1000, 0.001, &dx, &dy);
	CHECK(fabs(dx - 1000 / sqrt(2)) <= 2);
	CHECK(fabs(dy - 1000 / sqrt(2)) <= 2);
	mm_motion_release_dir(&m, 0, 1);
	mm_motion_release_dir(&m, 1, 1);
}

/*
 * Subpixel: 30 px/s with 1 ms ticks adds 0.03 px per tick; the accumulator
 * flushes whole pixels and keeps the remainder, so 1 s yields 29 or 30 px
 * total, never less.
 */
static void test_subpixel(void)
{
	struct mm_motion_cfg cfg = linear_cfg(30, 30, 1000, 5);
	struct mm_motion m;
	long dx = 0, dy = 0;

	mm_motion_init(&m, &cfg);
	mm_motion_press_dir(&m, 1, 1);
	run_ticks(&m, 1000, 0.001, &dx, &dy);
	CHECK(dx == 0);
	CHECK(dy >= 29 && dy <= 31);
	mm_motion_release_dir(&m, 1, 1);
}

/*
 * Deceleration: after release, v(t) = v0 * e^(-decel * t) (lines 344-348);
 * with v0 = 1000, decel = 5 the stop threshold v < 1 (line 157) is crossed
 * at t = ln(1000)/5 ≈ 1.3816 s. Distance ≈ ∫₀^∞ 1000 e^(-5t) dt = 200.
 */
static void test_deceleration(void)
{
	struct mm_motion_cfg cfg = linear_cfg(1000, 1000, 1000, 5);
	struct mm_motion m;
	long dx, dy;

	mm_motion_init(&m, &cfg);
	mm_motion_press_dir(&m, 0, 1);
	dx = dy = 0;
	run_ticks(&m, 100, 0.001, &dx, &dy);

	mm_motion_release_dir(&m, 0, 1);
	CHECK(mm_motion_moving(&m));
	dx = dy = 0;
	run_ticks(&m, 1380, 0.001, &dx, &dy);
	CHECK(mm_motion_moving(&m));	/* v ≈ 1000 e^(-6.9) ≈ 1.006 */
	CHECK(labs(dx - 200) <= 3);
	run_ticks(&m, 2, 0.001, &dx, &dy);
	CHECK(!mm_motion_moving(&m));	/* v ≈ 0.996 < 1 at t = 1.382 */
	/* And a fresh press moves immediately again. */
	mm_motion_press_dir(&m, 0, 1);
	dx = dy = 0;
	run_ticks(&m, 10, 0.001, &dx, &dy);
	CHECK(dx > 0);
	mm_motion_release_dir(&m, 0, 1);
}

/*
 * Smoothstep / smootherstep ramps use T = (max - init)/accel (lines
 * 283-292): T = 800/1000 = 0.8 s here, and both easings hit 0.5 at the
 * midpoint, so v(0.4) = 400 + 800*0.5 = 800 and v(0.8) = 1200.
 * Quarter-point spot checks from Easing.java: smoothstep(0.25) =
 * 0.0625*(3 - 0.5) = 0.15625 → 525; smootherstep(0.25) =
 * 0.015625*(0.25*(1.5 - 15) + 10) = 0.103515625 → 482.8125.
 */
static void test_smooth_ramps(void)
{
	struct mm_motion_cfg ss = linear_cfg(400, 1200, 1000, 5);
	struct mm_motion_cfg sss = ss;

	ss.curve = MM_CURVE_SMOOTHSTEP;
	sss.curve = MM_CURVE_SMOOTHERSTEP;

	CHECK(fabs(mm_motion_velocity(&ss, 0.8) - 1200) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&ss, 5.0) - 1200) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&ss, 0.4) - 800) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&ss, 0.2) - 525) < 1e-9);

	CHECK(fabs(mm_motion_velocity(&sss, 0.8) - 1200) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&sss, 0.4) - 800) < 1e-9);
	CHECK(fabs(mm_motion_velocity(&sss, 0.2) - 482.8125) < 1e-9);
}

/*
 * inverseVelocityDuration (lines 299-342) must invert velocity() for every
 * curve; the smooth cases use 10 Newton iterations, so allow 1e-6.
 */
static void test_inverse_velocity(void)
{
	struct mm_motion_cfg cfg = linear_cfg(400, 1200, 1000, 5);
	enum mm_curve curves[] = {
		MM_CURVE_POLYNOMIAL, MM_CURVE_LOGARITHMIC,
		MM_CURVE_EXPONENTIAL, MM_CURVE_SMOOTHSTEP,
		MM_CURVE_SMOOTHERSTEP,
	};
	size_t i;
	double d, v;

	cfg.poly_exponent = 2;
	for (i = 0; i < sizeof curves / sizeof curves[0]; i++) {
		cfg.curve = curves[i];
		d = mm_motion_inverse_velocity_duration(&cfg, 700);
		v = mm_motion_velocity(&cfg, d);
		CHECK(fabs(v - 700) < 1e-6);
	}
	/* At or below initial velocity the duration is 0 (line 303). */
	CHECK(mm_motion_inverse_velocity_duration(&cfg, 400) == 0);
}

/*
 * Config change mid-move (modeChanged, lines 688-692): the ramp resumes
 * on the new curve at the current speed. Linear ramp reaches 800 px/s at
 * t = 0.4; smoothstep with the same range hits 800 at u = 0.5, i.e.
 * move_duration = 0.4 again, and velocity is continuous across the swap.
 */
static void test_cfg_change_resume(void)
{
	struct mm_motion_cfg lin = linear_cfg(400, 1200, 1000, 5);
	struct mm_motion_cfg ss = lin;
	struct mm_motion m;
	long dx = 0, dy = 0;

	ss.curve = MM_CURVE_SMOOTHSTEP;
	mm_motion_init(&m, &lin);
	mm_motion_press_dir(&m, 0, 1);
	run_ticks(&m, 400, 0.001, &dx, &dy);
	mm_motion_set_cfg(&m, &ss);
	CHECK(fabs(mm_motion_velocity(&m.cfg, m.move_duration) - 800) < 1e-6);
	CHECK(fabs(m.move_duration - 0.4) < 1e-6);
	mm_motion_release_dir(&m, 0, 1);
}

/*
 * Smooth jump (lines 190-228): smootherstep interpolation at
 * smooth_jump_velocity px/s. (0,0) → (300,400) is 500 px, so the jump
 * lasts 0.5 s at 1000 px/s; progress is monotonic and ends exactly on
 * the target.
 */
static void test_smooth_jump(void)
{
	struct mm_motion_cfg cfg = linear_cfg(400, 1200, 1000, 5);
	struct mm_motion m;
	double x, y, px, py;
	int i, ret;

	mm_motion_init(&m, &cfg);
	mm_motion_start_jump(&m, 0, 0, 300, 400);
	px = py = 0;
	ret = 1;
	for (i = 0; i < 1000 && ret; i++) {
		ret = mm_motion_jump_update(&m, 0.001, &x, &y);
		CHECK(x >= px && y >= py);
		if (x < px || y < py)
			return;	/* don't spam 1000 failures */
		px = x;
		py = y;
	}
	CHECK(ret == 0);
	CHECK(x == 300 && y == 400);
	CHECK(i >= 490 && i <= 510);

	/* Backward jump reaches its target exactly too. */
	mm_motion_start_jump(&m, 300, 400, 0, 0);
	ret = 1;
	for (i = 0; i < 1000 && ret; i++)
		ret = mm_motion_jump_update(&m, 0.001, &x, &y);
	CHECK(x == 0 && y == 0);
}

/*
 * Wheel: full per-frame delta on each active axis, no sqrt(2), no pixel
 * quantization (lines 240-243); deceleration stops when the per-frame
 * delta drops below 1 (line 250). At 10 ms ticks and decel 5, that is
 * v < 100, i.e. t = ln(10)/5 ≈ 0.46 s after release.
 */
static void test_wheel(void)
{
	struct mm_motion_cfg cfg = linear_cfg(1000, 1000, 1000, 5);
	struct mm_wheel w;
	double dx, dy, prev, total;
	int i;

	mm_wheel_init(&w, &cfg);
	mm_wheel_press_dir(&w, 1, 1);
	total = 0;
	for (i = 0; i < 50; i++) {
		mm_wheel_update(&w, 0.01, &dx, &dy);
		CHECK(dx == 0);
		if (dx != 0)
			return;
		total += dy;
	}
	CHECK(fabs(total - 500) < 1e-6);

	/* Opposite direction takes over, then pops back. */
	mm_wheel_press_dir(&w, 1, 0);
	mm_wheel_update(&w, 0.01, &dx, &dy);
	CHECK(dy < 0);
	mm_wheel_release_dir(&w, 1, 0);
	mm_wheel_update(&w, 0.01, &dx, &dy);
	CHECK(dy > 0);

	mm_wheel_release_dir(&w, 1, 1);
	CHECK(mm_wheel_wheeling(&w));
	prev = 1e9;
	total = 0;
	for (i = 0; i < 100 && mm_wheel_wheeling(&w); i++) {
		mm_wheel_update(&w, 0.01, &dx, &dy);
		CHECK(dy >= 0 && dy < prev);
		if (dy < 0 || dy >= prev)
			return;
		prev = dy > 0 ? dy : prev;
		total += dy;
	}
	CHECK(!mm_wheel_wheeling(&w));
	/* ∫₀^0.46 1000 e^(-5t) dt ≈ 180, discretization shaves a bit. */
	CHECK(total > 160 && total < 185);
}

int main(void)
{
	test_ramp();
	test_direction_stack();
	test_diagonal();
	test_subpixel();
	test_deceleration();
	test_smooth_ramps();
	test_inverse_velocity();
	test_cfg_change_resume();
	test_smooth_jump();
	test_wheel();

	if (failures) {
		printf("%d FAILED\n", failures);
		return 1;
	}
	printf("all ok\n");
	return 0;
}
