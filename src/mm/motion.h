/*
 * mm: mousemaster-parity engine for warpd.
 *
 * Continuous mouse movement and wheel velocity model, ported from
 * mousemaster's MouseManager.java. Pure math: no OS calls, no clocks.
 * The caller feeds elapsed time into the update functions and applies
 * the returned deltas itself.
 */

#ifndef MM_MOTION_H
#define MM_MOTION_H

enum mm_curve {
	MM_CURVE_POLYNOMIAL,
	MM_CURVE_LOGARITHMIC,
	MM_CURVE_EXPONENTIAL,
	MM_CURVE_SMOOTHSTEP,
	MM_CURVE_SMOOTHERSTEP,
};

/* Mirrors VelocityConfiguration.java (+ Mouse.smoothJumpVelocity). */
struct mm_motion_cfg {
	double initial_velocity;	/* px/s */
	double max_velocity;		/* px/s */
	double acceleration;		/* curve-dependent units, see velocity() */
	double deceleration;		/* 1/s, exponential decay rate */
	enum mm_curve curve;
	double poly_exponent;		/* MM_CURVE_POLYNOMIAL only */
	double smooth_jump_velocity;	/* px/s */
};

/*
 * Direction stack for one axis (MouseManager's ArrayDeque<Boolean>).
 * fwd[len - 1] is the top (last pressed, i.e. the active direction).
 * Forward means right or down. Move stacks hold at most one entry per
 * direction; wheel stacks only reject a push equal to the current top,
 * so they can grow deeper.
 */
#define MM_DIR_STACK_MAX 8

struct mm_dir_stack {
	int fwd[MM_DIR_STACK_MAX];
	int len;
};

struct mm_motion {
	struct mm_motion_cfg cfg;

	double move_duration;
	double delta_x, delta_y;	/* subpixel accumulators (>= 0) */
	struct mm_dir_stack xstack, ystack;

	int decelerating;
	double decel_duration;
	double velocity_at_decel_start;
	int decel_x_active, decel_x_forward;
	int decel_y_active, decel_y_forward;
	/* Direction saved on the last update frame (MouseManager lines 33-35). */
	int last_x_active, last_x_forward;
	int last_y_active, last_y_forward;

	int jumping;
	double jump_duration;
	double jump_begin_x, jump_begin_y;
	double jump_end_x, jump_end_y;
	double jump_x, jump_y;		/* last emitted position */
};

/* Curve evaluation, exposed for tests and the wheel model. */
double mm_motion_velocity(const struct mm_motion_cfg *cfg, double duration);
/* Duration that produces the given velocity (MouseManager line 299). */
double mm_motion_inverse_velocity_duration(const struct mm_motion_cfg *cfg,
					   double velocity);

void mm_motion_init(struct mm_motion *m, const struct mm_motion_cfg *cfg);
/*
 * Swap configuration mid-move (MouseManager.modeChanged): the ramp resumes
 * at the current speed by re-deriving move_duration on the new curve.
 */
void mm_motion_set_cfg(struct mm_motion *m, const struct mm_motion_cfg *cfg);

/* axis: 0 = x, 1 = y. forward: nonzero = right/down. */
void mm_motion_press_dir(struct mm_motion *m, int axis, int forward);
void mm_motion_release_dir(struct mm_motion *m, int axis, int forward);

/*
 * Advance by delta_seconds; out_dx and out_dy receive the signed integer
 * pixel deltas to apply (0 when nothing crossed a pixel boundary, and
 * always 0 while a smooth jump is in flight).
 */
void mm_motion_update(struct mm_motion *m, double delta_seconds,
		      int *out_dx, int *out_dy);
int mm_motion_moving(const struct mm_motion *m);

void mm_motion_start_jump(struct mm_motion *m, double from_x, double from_y,
			  double to_x, double to_y);
/*
 * Advance the smooth jump; out_x and out_y receive the absolute position to
 * warp to. Returns nonzero while the jump is still in flight, 0 once the
 * target has been reached (the outputs then equal the target).
 */
int mm_motion_jump_update(struct mm_motion *m, double delta_seconds,
			  double *out_x, double *out_y);

/*
 * Wheel model: same velocity curves and deceleration, but deltas are
 * fractional (no subpixel accumulation, no sqrt(2) diagonal scaling)
 * and deceleration stops once a frame's delta falls below 1
 * (MouseManager lines 229-259).
 */
struct mm_wheel {
	struct mm_motion_cfg cfg;

	double duration;
	struct mm_dir_stack xstack, ystack;

	int decelerating;
	double decel_duration;
	double velocity_at_decel_start;
	int decel_x_active, decel_x_forward;
	int decel_y_active, decel_y_forward;
	int last_x_active, last_x_forward;
	int last_y_active, last_y_forward;
};

void mm_wheel_init(struct mm_wheel *w, const struct mm_motion_cfg *cfg);
void mm_wheel_set_cfg(struct mm_wheel *w, const struct mm_motion_cfg *cfg);
void mm_wheel_press_dir(struct mm_wheel *w, int axis, int forward);
void mm_wheel_release_dir(struct mm_wheel *w, int axis, int forward);
/* Signed fractional wheel deltas for this frame. */
void mm_wheel_update(struct mm_wheel *w, double delta_seconds,
		     double *out_dx, double *out_dy);
int mm_wheel_wheeling(const struct mm_wheel *w);

#endif
