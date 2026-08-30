/*
 * UI-hint element enumeration via the accessibility API, ported from
 * mousemaster's MacosUiAutomation: walk the frontmost application's
 * focused window, depth-capped, collecting actionable elements.
 *
 * Every AX call is bounded by a deadline — a slow or hung app must
 * never wedge the caller (see PORTING.md safety rules).
 */

#include "macos.h"

uint64_t get_time_us();

#define MAX_DEPTH 16
#define DEDUPE_PX 13.0

struct ax_ctx {
	struct ui_element *out;
	size_t max;
	size_t n;
	uint64_t deadline_us;
};

static int expired(struct ax_ctx *ctx)
{
	return get_time_us() > ctx->deadline_us;
}

static int too_close(struct ax_ctx *ctx, double cx, double cy)
{
	for (size_t i = 0; i < ctx->n; i++) {
		double dx = ctx->out[i].x - cx;
		double dy = ctx->out[i].y - cy;
		if (dx > -DEDUPE_PX && dx < DEDUPE_PX && dy > -DEDUPE_PX &&
		    dy < DEDUPE_PX)
			return 1;
	}
	return 0;
}

static int element_actionable(AXUIElementRef el)
{
	CFStringRef role = NULL;
	int actionable = 0;

	if (AXUIElementCopyAttributeValue(el, kAXRoleAttribute,
					  (CFTypeRef *)&role) ==
		kAXErrorSuccess &&
	    role) {
		static const CFStringRef roles[] = {
		    CFSTR("AXTextField"), CFSTR("AXTextArea"),
		    CFSTR("AXComboBox"), CFSTR("AXSecureTextField"),
		};
		for (size_t i = 0; i < sizeof roles / sizeof *roles; i++)
			if (CFStringCompare(role, roles[i], 0) ==
			    kCFCompareEqualTo)
				actionable = 1;
		CFRelease(role);
	}
	if (actionable)
		return 1;

	CFArrayRef actions = NULL;
	if (AXUIElementCopyActionNames(el, &actions) == kAXErrorSuccess &&
	    actions) {
		CFIndex n = CFArrayGetCount(actions);
		for (CFIndex i = 0; i < n; i++) {
			CFStringRef a = CFArrayGetValueAtIndex(actions, i);
			if (CFStringCompare(a, CFSTR("AXPress"), 0) ==
				kCFCompareEqualTo ||
			    CFStringCompare(a, CFSTR("AXOpen"), 0) ==
				kCFCompareEqualTo)
				actionable = 1;
		}
		CFRelease(actions);
	}
	return actionable;
}

static int element_frame(AXUIElementRef el, CGPoint *pos, CGSize *size)
{
	AXValueRef v = NULL;
	int ok = 0;

	if (AXUIElementCopyAttributeValue(el, kAXPositionAttribute,
					  (CFTypeRef *)&v) == kAXErrorSuccess &&
	    v) {
		ok = AXValueGetValue(v, kAXValueTypeCGPoint, pos);
		CFRelease(v);
	}
	if (!ok)
		return 0;

	v = NULL;
	ok = 0;
	if (AXUIElementCopyAttributeValue(el, kAXSizeAttribute,
					  (CFTypeRef *)&v) == kAXErrorSuccess &&
	    v) {
		ok = AXValueGetValue(v, kAXValueTypeCGSize, size);
		CFRelease(v);
	}
	return ok;
}

static void walk(struct ax_ctx *ctx, AXUIElementRef el, int depth)
{
	if (depth > MAX_DEPTH || ctx->n >= ctx->max || expired(ctx))
		return;

	CGPoint pos;
	CGSize size;
	if (element_frame(el, &pos, &size) && size.width > 0 &&
	    size.height > 0 && element_actionable(el)) {
		double cx = pos.x + size.width / 2;
		double cy = pos.y + size.height / 2;
		if (!too_close(ctx, cx, cy)) {
			ctx->out[ctx->n].x = cx;
			ctx->out[ctx->n].y = cy;
			ctx->out[ctx->n].w = size.width;
			ctx->out[ctx->n].h = size.height;
			ctx->n++;
		}
	}

	CFArrayRef children = NULL;
	if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute,
					  (CFTypeRef *)&children) !=
		kAXErrorSuccess ||
	    !children)
		return;

	CFIndex n = CFArrayGetCount(children);
	for (CFIndex i = 0; i < n && ctx->n < ctx->max && !expired(ctx); i++)
		walk(ctx, (AXUIElementRef)CFArrayGetValueAtIndex(children, i),
		     depth + 1);
	CFRelease(children);
}

size_t osx_ui_elements(struct ui_element *out, size_t max, int timeout_ms)
{
	struct ax_ctx ctx = {out, max, 0,
			     get_time_us() + (uint64_t)timeout_ms * 1000};

	NSRunningApplication *app =
	    [[NSWorkspace sharedWorkspace] frontmostApplication];
	if (!app)
		return 0;

	AXUIElementRef appel =
	    AXUIElementCreateApplication([app processIdentifier]);
	if (!appel)
		return 0;

	/* Bound every AX round-trip so a hung app cannot wedge us. */
	AXUIElementSetMessagingTimeout(appel, timeout_ms / 1000.0f);

	AXUIElementRef window = NULL;
	if (AXUIElementCopyAttributeValue(appel, kAXFocusedWindowAttribute,
					  (CFTypeRef *)&window) ==
		kAXErrorSuccess &&
	    window) {
		walk(&ctx, window, 0);
		CFRelease(window);
	}
	CFRelease(appel);

	return ctx.n;
}
