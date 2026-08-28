/*
 * mm: mousemaster-parity engine for warpd.
 *
 * Continuous mouse movement and wheel velocity model. Faithful port of
 * mousemaster's MouseManager.java (line numbers cited below refer to it)
 * plus the easing formulas from Easing.java.
 *
 * One deliberate deviation: MouseManager zeroes deltaDistanceX/Y after
 * handing the full double to the platform moveBy (line 149), whose
 * implementations truncate — dropping the fraction above the emitted
 * integer. Here the fractional remainder is kept in the accumulator so
 * no sub-pixel distance is ever lost.
 */

#include <math.h>
#include <string.h>

#include "motion.h"

/* Easing.java lines 11-17. */
static double ease_smoothstep(double t)
{
	return t * t * (3 - 2 * t);
}

static double ease_smootherstep(double t)
{
	return t * t * t * (t * (6 * t - 15) + 10);
}

/* Direction stacks (ArrayDeque<Boolean>, head = last pushed = active). */

static int stack_top(const struct mm_dir_stack *s)
{
	return s->fwd[s->len - 1];
}

static int stack_contains(const struct mm_dir_stack *s, int forward)
{
	int i;

	for (i = 0; i < s->len; i++)
		if (s->fwd[i] == !!forward)
			return 1;
	return 0;
}

static void stack_push(struct mm_dir_stack *s, int forward)
{
	if (s->len < MM_DIR_STACK_MAX)
		s->fwd[s->len++] = !!forward;
}

/* removeFirst (line 447): drop the most recently pushed matching entry. */
static void stack_remove_first(struct mm_dir_stack *s, int forward)
{
	int i, j;

	for (i = s->len - 1; i >= 0; i--) {
		if (s->fwd[i] == !!forward) {
			for (j = i; j < s->len - 1; j++)
				s->fwd[j] = s->fwd[j + 1];
			s->len--;
			return;
		}
	}
}

/* MouseManager.velocity, lines 266-294. */
double mm_motion_velocity(const struct mm_motion_cfg *cfg, double duration)
{
	double init = cfg->initial_velocity;
	double max = cfg->max_velocity;
	double accel = cfg->acceleration;
	double range = max - init;
	double t, u;

	if (init >= max)
		return max;
	switch (cfg->curve) {
	case MM_CURVE_POLYNOMIAL:
		return fmin(max, init + accel * pow(duration, cfg->poly_exponent));
	case MM_CURVE_LOGARITHMIC:
		return fmin(max, init + accel * log(1 + duration));
	case MM_CURVE_EXPONENTIAL:
		return fmin(max, init + accel * (exp(duration) - 1));
	case MM_CURVE_SMOOTHSTEP:
		t = range / accel;
		u = fmin(1, duration / t);
		return init + range * ease_smoothstep(u);
	case MM_CURVE_SMOOTHERSTEP:
		t = range / accel;
		u = fmin(1, duration / t);
		return init + range * ease_smootherstep(u);
	}
	return max;
}

/* MouseManager.inverseVelocityDuration, lines 299-342. */
double mm_motion_inverse_velocity_duration(const struct mm_motion_cfg *cfg,
					   double velocity)
{
	double init = cfg->initial_velocity;
	double max = cfg->max_velocity;
	double accel = cfg->acceleration;
	double x, range, t, nv, u, g, gprime;
	double u2, u3, u4, u5;
	int i;

	if (velocity <= init || accel <= 0)
		return 0;
	x = (velocity - init) / accel;
	switch (cfg->curve) {
	case MM_CURVE_POLYNOMIAL:
		return pow(x, 1.0 / cfg->poly_exponent);
	case MM_CURVE_LOGARITHMIC:
		return exp(x) - 1;
	case MM_CURVE_EXPONENTIAL:
		return log(1 + x);
	case MM_CURVE_SMOOTHSTEP:
		range = max - init;
		t = range / accel;
		nv = fmin(1, (velocity - init) / range);
		/* Newton's method: solve 3u² - 2u³ = nv (lines 314-322). */
		u = 0.5;
		for (i = 0; i < 10; i++) {
			g = 3 * u * u - 2 * u * u * u - nv;
			gprime = 6 * u - 6 * u * u;
			if (fabs(gprime) < 1e-10)
				break;
			u -= g / gprime;
			u = fmax(0, fmin(1, u));
		}
		return u * t;
	case MM_CURVE_SMOOTHERSTEP:
		range = max - init;
		t = range / accel;
		nv = fmin(1, (velocity - init) / range);
		/* Newton's method: solve 6u⁵ - 15u⁴ + 10u³ = nv (lines 329-338). */
		u = 0.5;
		for (i = 0; i < 10; i++) {
			u2 = u * u;
			u3 = u2 * u;
			u4 = u3 * u;
			u5 = u4 * u;
			g = 6 * u5 - 15 * u4 + 10 * u3 - nv;
			gprime = 30 * u4 - 60 * u3 + 30 * u2;
			if (fabs(gprime) < 1e-10)
				break;
			u -= g / gprime;
			u = fmax(0, fmin(1, u));
		}
		return u * t;
	}
	return 0;
}

/* MouseManager.decelerationVelocity, lines 344-348. */
static double deceleration_velocity(const struct mm_motion_cfg *cfg,
				    double velocity_at_start, double duration)
{
	return velocity_at_start * exp(-cfg->deceleration * duration);
}

void mm_motion_init(struct mm_motion *m, const struct mm_motion_cfg *cfg)
{
	memset(m, 0, sizeof *m);
	m->cfg = *cfg;
}

/* MouseManager.modeChanged, lines 686-718 (velocity carry-over only). */
void mm_motion_set_cfg(struct mm_motion *m, const struct mm_motion_cfg *cfg)
{
	double v;

	if (m->move_duration != 0 && (m->xstack.len || m->ystack.len)) {
		v = mm_motion_velocity(&m->cfg, m->move_duration);
		m->move_duration = mm_motion_inverse_velocity_duration(cfg, v);
		m->delta_x = m->delta_y = 0;
	}
	if (m->decelerating) {
		v = deceleration_velocity(&m->cfg, m->velocity_at_decel_start,
					  m->decel_duration);
		if (v <= 0) {
			m->decelerating = 0;
		} else {
			m->velocity_at_decel_start = v;
			m->decel_duration = 0;
		}
	}
	m->cfg = *cfg;
}

/* MouseManager.startDeceleration, lines 350-368. */
static void start_deceleration(struct mm_motion *m)
{
	double v;

	if (m->move_duration == 0)
		return;
	if (m->cfg.deceleration <= 0) {
		m->move_duration = 0;
		return;
	}
	v = mm_motion_velocity(&m->cfg, m->move_duration);
	if (v <= 0)
		return;
	m->decelerating = 1;
	m->decel_duration = 0;
	m->velocity_at_decel_start = v;
	m->decel_x_active = m->last_x_active;
	m->decel_x_forward = m->last_x_forward;
	m->decel_y_active = m->last_y_active;
	m->decel_y_forward = m->last_y_forward;
	m->move_duration = 0;
}

/* MouseManager.cancelDeceleration, lines 370-377. */
static void cancel_deceleration(struct mm_motion *m)
{
	double v = deceleration_velocity(&m->cfg, m->velocity_at_decel_start,
					 m->decel_duration);

	m->decelerating = 0;
	m->decel_duration = 0;
	m->move_duration = mm_motion_inverse_velocity_duration(&m->cfg, v);
	m->delta_x = m->delta_y = 0;
}

/* MouseManager.startMove{Up,Down,Left,Right}, lines 407-437. */
void mm_motion_press_dir(struct mm_motion *m, int axis, int forward)
{
	struct mm_dir_stack *s = axis ? &m->ystack : &m->xstack;

	if (m->decelerating)
		cancel_deceleration(m);
	if (s->len && stack_contains(s, forward))
		return;
	stack_push(s, forward);
}

/* MouseManager.stopMove{Up,Down,Left,Right}, lines 439-479. */
void mm_motion_release_dir(struct mm_motion *m, int axis, int forward)
{
	struct mm_dir_stack *s = axis ? &m->ystack : &m->xstack;

	stack_remove_first(s, forward);
	if (!s->len || stack_top(s) != !!forward) {
		if (axis)
			m->delta_y = 0;
		else
			m->delta_x = 0;
	}
	if (!m->xstack.len && !m->ystack.len)
		start_deceleration(m);
}

int mm_motion_moving(const struct mm_motion *m)
{
	return m->xstack.len || m->ystack.len || m->decelerating;
}

/*
 * Flush whole pixels out of the accumulators, signed by direction.
 * The fractional remainder stays (see the header comment).
 */
static void flush_deltas(struct mm_motion *m, int x_forward, int y_forward,
			 int *out_dx, int *out_dy)
{
	int whole;

	whole = (int)m->delta_x;
	m->delta_x -= whole;
	*out_dx = x_forward ? whole : -whole;
	whole = (int)m->delta_y;
	m->delta_y -= whole;
	*out_dy = y_forward ? whole : -whole;
}

/* MouseManager.update, movement and deceleration branches, lines 114-187. */
void mm_motion_update(struct mm_motion *m, double delta_seconds,
		      int *out_dx, int *out_dy)
{
	double v;
	int big;

	*out_dx = *out_dy = 0;
	if (m->xstack.len || m->ystack.len) {
		m->move_duration += delta_seconds;
		v = mm_motion_velocity(&m->cfg, m->move_duration);
		/* Save direction for potential deceleration (lines 120-126). */
		m->last_x_active = m->xstack.len != 0;
		if (m->last_x_active)
			m->last_x_forward = stack_top(&m->xstack);
		m->last_y_active = m->ystack.len != 0;
		if (m->last_y_active)
			m->last_y_forward = stack_top(&m->ystack);
		if (m->xstack.len && m->ystack.len) {
			m->delta_x += v * delta_seconds / sqrt(2);
			m->delta_y += v * delta_seconds / sqrt(2);
			big = m->delta_x >= 1 && m->delta_y >= 1;
		} else if (m->xstack.len) {
			m->delta_x += v * delta_seconds;
			m->delta_y = 0;
			big = m->delta_x >= 1;
		} else {
			m->delta_x = 0;
			m->delta_y += v * delta_seconds;
			big = m->delta_y >= 1;
		}
		if (big && !m->jumping)
			flush_deltas(m,
				     m->xstack.len && stack_top(&m->xstack),
				     m->ystack.len && stack_top(&m->ystack),
				     out_dx, out_dy);
	} else if (m->decelerating) {
		m->decel_duration += delta_seconds;
		v = deceleration_velocity(&m->cfg, m->velocity_at_decel_start,
					  m->decel_duration);
		if (v < 1) {
			m->decelerating = 0;
			m->delta_x = m->delta_y = 0;
			return;
		}
		if (m->decel_x_active && m->decel_y_active) {
			m->delta_x += v * delta_seconds / sqrt(2);
			m->delta_y += v * delta_seconds / sqrt(2);
			big = m->delta_x >= 1 && m->delta_y >= 1;
		} else if (m->decel_x_active) {
			m->delta_x += v * delta_seconds;
			m->delta_y = 0;
			big = m->delta_x >= 1;
		} else {
			m->delta_x = 0;
			m->delta_y += v * delta_seconds;
			big = m->delta_y >= 1;
		}
		if (big && !m->jumping)
			flush_deltas(m,
				     m->decel_x_active && m->decel_x_forward,
				     m->decel_y_active && m->decel_y_forward,
				     out_dx, out_dy);
	}
}

/* MouseManager.moveTo, lines 636-664. */
void mm_motion_start_jump(struct mm_motion *m, double from_x, double from_y,
			  double to_x, double to_y)
{
	if (to_x == from_x && to_y == from_y) {
		m->jumping = 0;
		m->jump_duration = 0;
		return;
	}
	if (m->jumping && to_x == m->jump_end_x && to_y == m->jump_end_y)
		return;
	/* If already jumping but one direction flips, reset velocity
	 * (lines 650-655; jumping(h,f) is lines 670-676). */
	if (m->jumping &&
	    ((m->jump_x < m->jump_end_x && to_x < m->jump_end_x) ||
	     (m->jump_x > m->jump_end_x && to_x > m->jump_end_x) ||
	     (m->jump_y < m->jump_end_y && to_y < m->jump_end_y) ||
	     (m->jump_y > m->jump_end_y && to_y > m->jump_end_y)))
		m->jump_duration = 0;
	m->jump_begin_x = from_x;
	m->jump_begin_y = from_y;
	m->jump_x = from_x;
	m->jump_y = from_y;
	m->jumping = 1;
	m->jump_end_x = to_x;
	m->jump_end_y = to_y;
}

/* MouseManager.update, jump branch, lines 190-228. */
int mm_motion_jump_update(struct mm_motion *m, double delta_seconds,
			  double *out_x, double *out_y)
{
	double total, percent;
	double next_x, next_y;
	double moving_delta;

	if (!m->jumping) {
		*out_x = m->jump_x;
		*out_y = m->jump_y;
		return 0;
	}
	m->jump_duration += delta_seconds;
	total = hypot(m->jump_end_x - m->jump_begin_x,
		      m->jump_end_y - m->jump_begin_y) /
		m->cfg.smooth_jump_velocity;
	percent = fmin(1, m->jump_duration / total);
	percent = ease_smootherstep(percent);
	/* Java truncates the interpolated position to int (lines 198-199). */
	next_x = trunc(m->jump_begin_x +
		       (m->jump_end_x - m->jump_begin_x) * percent);
	next_y = trunc(m->jump_begin_y +
		       (m->jump_end_y - m->jump_begin_y) * percent);
	/* Merge concurrent user movement into an axis the jump has already
	 * finished (lines 200-216). */
	if (percent != 1) {
		if (m->jump_x == m->jump_end_x) {
			moving_delta = !m->xstack.len ? 0 :
				trunc(m->delta_x *
				      (stack_top(&m->xstack) ? 1 : -1));
			m->delta_x -= trunc(m->delta_x);
			next_x += moving_delta;
			m->jump_end_x += moving_delta;
		}
		if (m->jump_y == m->jump_end_y) {
			moving_delta = !m->ystack.len ? 0 :
				trunc(m->delta_y *
				      (stack_top(&m->ystack) ? 1 : -1));
			m->delta_y -= trunc(m->delta_y);
			next_y += moving_delta;
			m->jump_end_y += moving_delta;
		}
	}
	m->jump_x = next_x;
	m->jump_y = next_y;
	*out_x = next_x;
	*out_y = next_y;
	if (percent == 1) {
		m->jumping = 0;
		m->jump_duration = 0;
		return 0;
	}
	return 1;
}

/* Wheel model: MouseManager wheel paths, lines 229-259 and 379-405. */

void mm_wheel_init(struct mm_wheel *w, const struct mm_motion_cfg *cfg)
{
	memset(w, 0, sizeof *w);
	w->cfg = *cfg;
}

/* MouseManager.modeChanged wheel part, lines 704-718. */
void mm_wheel_set_cfg(struct mm_wheel *w, const struct mm_motion_cfg *cfg)
{
	double v;

	if (w->duration != 0 && (w->xstack.len || w->ystack.len)) {
		v = mm_motion_velocity(&w->cfg, w->duration);
		w->duration = mm_motion_inverse_velocity_duration(cfg, v);
	}
	if (w->decelerating) {
		v = deceleration_velocity(&w->cfg, w->velocity_at_decel_start,
					  w->decel_duration);
		if (v <= 0) {
			w->decelerating = 0;
		} else {
			w->velocity_at_decel_start = v;
			w->decel_duration = 0;
		}
	}
	w->cfg = *cfg;
}

/* MouseManager.startWheelDeceleration, lines 379-397. */
static void start_wheel_deceleration(struct mm_wheel *w)
{
	double v;

	if (w->duration == 0)
		return;
	if (w->cfg.deceleration <= 0) {
		w->duration = 0;
		return;
	}
	v = mm_motion_velocity(&w->cfg, w->duration);
	if (v <= 0)
		return;
	w->decelerating = 1;
	w->decel_duration = 0;
	w->velocity_at_decel_start = v;
	w->decel_x_active = w->last_x_active;
	w->decel_x_forward = w->last_x_forward;
	w->decel_y_active = w->last_y_active;
	w->decel_y_forward = w->last_y_forward;
	w->duration = 0;
}

/* MouseManager.cancelWheelDeceleration, lines 399-405. */
static void cancel_wheel_deceleration(struct mm_wheel *w)
{
	double v = deceleration_velocity(&w->cfg, w->velocity_at_decel_start,
					 w->decel_duration);

	w->decelerating = 0;
	w->decel_duration = 0;
	w->duration = mm_motion_inverse_velocity_duration(&w->cfg, v);
}

/*
 * MouseManager.startWheel{Up,Down,Left,Right}, lines 568-598. Unlike the
 * move stacks, only a push equal to the current top is rejected.
 */
void mm_wheel_press_dir(struct mm_wheel *w, int axis, int forward)
{
	struct mm_dir_stack *s = axis ? &w->ystack : &w->xstack;

	if (w->decelerating)
		cancel_wheel_deceleration(w);
	if (s->len && stack_top(s) == !!forward)
		return;
	stack_push(s, forward);
}

/* MouseManager.stopWheel{Up,Down,Left,Right}, lines 600-622. */
void mm_wheel_release_dir(struct mm_wheel *w, int axis, int forward)
{
	struct mm_dir_stack *s = axis ? &w->ystack : &w->xstack;

	stack_remove_first(s, forward);
	if (!w->xstack.len && !w->ystack.len)
		start_wheel_deceleration(w);
}

int mm_wheel_wheeling(const struct mm_wheel *w)
{
	return w->xstack.len || w->ystack.len || w->decelerating;
}

/* MouseManager.update wheel branches, lines 229-259. */
void mm_wheel_update(struct mm_wheel *w, double delta_seconds,
		     double *out_dx, double *out_dy)
{
	double v, dist;

	*out_dx = *out_dy = 0;
	if (w->xstack.len || w->ystack.len) {
		w->duration += delta_seconds;
		v = mm_motion_velocity(&w->cfg, w->duration);
		dist = v * delta_seconds;
		w->last_x_active = w->xstack.len != 0;
		if (w->last_x_active)
			w->last_x_forward = stack_top(&w->xstack);
		w->last_y_active = w->ystack.len != 0;
		if (w->last_y_active)
			w->last_y_forward = stack_top(&w->ystack);
		if (w->xstack.len)
			*out_dx = stack_top(&w->xstack) ? dist : -dist;
		if (w->ystack.len)
			*out_dy = stack_top(&w->ystack) ? dist : -dist;
	} else if (w->decelerating) {
		w->decel_duration += delta_seconds;
		v = deceleration_velocity(&w->cfg, w->velocity_at_decel_start,
					  w->decel_duration);
		dist = v * delta_seconds;
		/* Note: the Java stop condition is on the per-frame delta,
		 * not the velocity (line 250). */
		if (dist < 1) {
			w->decelerating = 0;
			return;
		}
		if (w->decel_x_active)
			*out_dx = w->decel_x_forward ? dist : -dist;
		if (w->decel_y_active)
			*out_dy = w->decel_y_forward ? dist : -dist;
	}
}
