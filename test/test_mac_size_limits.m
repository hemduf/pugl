// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a MacOS window keeps a size within its limits, the limits
// included, and that a new limit replaces the previous one.  The windows fit in
// a screen of 1024 by 768 pixels, since AppKit shortens a window that doesn't.

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void
check(const bool condition, const char* const expression, const unsigned line)
{
  if (!condition) {
    fprintf(stderr, "test_mac_size_limits.m:%u: %s\n", line, expression);
    exit(EXIT_FAILURE);
  }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  bool* const unrealize = (bool*)puglGetHandle(view);
  if (unrealize && *unrealize && event->type == PUGL_CONFIGURE) {
    *unrealize = false;
    CHECK(!puglUnrealize(view));
  }

  return PUGL_SUCCESS;
}

static PuglView*
newView(PuglWorld* const world, const unsigned width, const unsigned height)
{
  PuglView* const view = puglNewView(world);
  CHECK(view);
  CHECK(!puglSetBackend(view, puglStubBackend()));
  CHECK(!puglSetEventFunc(view, onEvent));
  CHECK(!puglSetViewHint(view, PUGL_RESIZABLE, true));
  CHECK(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, width, height));
  return view;
}

static void
show(PuglView* const view)
{
  CHECK(!puglRealize(view));
  CHECK(!puglShow(view, PUGL_SHOW_PASSIVE));
}

/// Run the layout passes that follow an event loop iteration
static void
updateView(PuglView* const view)
{
  for (unsigned i = 0U; i < 5U; ++i) {
    CHECK(!puglUpdate(puglGetWorld(view), 0.02));
  }
}

/// Check the size after the next layout passes
static void
checkSize(PuglView* const view, const unsigned width, const unsigned height)
{
  updateView(view);

  NSView* const   native  = (NSView*)puglGetNativeView(view);
  NSWindow* const window  = [native window];
  const NSRect    content = [window
    convertRectToBacking:[window contentRectForFrameRect:[window frame]]];
  const PuglArea  size    = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  if (size.width != width || size.height != height) {
    fprintf(stderr,
            "expected %ux%u, got %ux%u\n",
            width,
            height,
            (unsigned)size.width,
            (unsigned)size.height);
  }
  CHECK(size.width == width);
  CHECK(size.height == height);
  CHECK((unsigned)content.size.width == width);
  CHECK((unsigned)content.size.height == height);
}

static void
setAndCheckSize(PuglView* const view,
                const unsigned  width,
                const unsigned  height)
{
  CHECK(!puglSetSizeHint(view, PUGL_CURRENT_SIZE, width, height));
  checkSize(view, width, height);
}

/// Check the limits that a resize by the user gets
static void
checkLimits(PuglView* const view,
            const PuglArea  minimum,
            const PuglArea  maximum)
{
  NSWindow* const window = [(NSView*)puglGetNativeView(view) window];
  const double    scale  = [window backingScaleFactor];
  const NSSize    min    = [window contentMinSize];
  const NSSize    max    = [window contentMaxSize];
  CHECK(min.width * scale == minimum.width);
  CHECK(min.height * scale == minimum.height);
  CHECK(max.width * scale == maximum.width);
  CHECK(max.height * scale == maximum.height);
}

static void
testRequestedSizes(PuglWorld* const world)
{
  PuglView* const view = newView(world, 640U, 480U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 400U, 300U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 800U, 600U));

  // The limits are set before the window is shown
  const PuglArea minimum = {400U, 300U};
  const PuglArea maximum = {800U, 600U};
  CHECK(!puglRealize(view));
  checkLimits(view, minimum, maximum);
  CHECK(!puglShow(view, PUGL_SHOW_PASSIVE));
  checkSize(view, 640U, 480U);
  checkLimits(view, minimum, maximum);

  // Exactly the limits, from another size each time
  setAndCheckSize(view, 400U, 300U);
  setAndCheckSize(view, 640U, 480U);
  setAndCheckSize(view, 800U, 600U);
  setAndCheckSize(view, 640U, 480U);

  // Just inside the limits, and at a limit in one direction only
  setAndCheckSize(view, 402U, 302U);
  setAndCheckSize(view, 798U, 598U);
  setAndCheckSize(view, 400U, 480U);
  setAndCheckSize(view, 640U, 300U);
  setAndCheckSize(view, 800U, 480U);
  setAndCheckSize(view, 640U, 600U);

  // A size outside the limits is changed to the nearest one inside
  CHECK(!puglSetSizeHint(view, PUGL_CURRENT_SIZE, 100U, 480U));
  checkSize(view, 400U, 480U);
  CHECK(!puglSetSizeHint(view, PUGL_CURRENT_SIZE, 1000U, 100U));
  checkSize(view, 800U, 300U);

  puglFreeView(view);
}

static void
testChangedLimits(PuglWorld* const world)
{
  PuglView* const view = newView(world, 640U, 480U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 400U, 300U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 800U, 600U));
  show(view);

  // A lower minimum and a higher maximum replace the previous limits
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 200U, 160U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 880U, 620U));
  setAndCheckSize(view, 300U, 200U);
  setAndCheckSize(view, 200U, 160U);
  setAndCheckSize(view, 860U, 610U);
  setAndCheckSize(view, 880U, 620U);
  const PuglArea minimum = {200U, 160U};
  const PuglArea maximum = {880U, 620U};
  checkLimits(view, minimum, maximum);

  // The widest limits that can be set
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 1U, 1U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, INT16_MAX, INT16_MAX));
  setAndCheckSize(view, 180U, 140U);
  setAndCheckSize(view, 820U, 616U);

  // The window follows a limit that excludes its size
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 600U, 500U));
  checkSize(view, 600U, 500U);
  setAndCheckSize(view, 300U, 200U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 420U, 320U));
  checkSize(view, 420U, 320U);

  puglFreeView(view);
}

static void
testInitialSize(PuglWorld* const world)
{
  PuglView* const small = newView(world, 200U, 480U);
  CHECK(!puglSetSizeHint(small, PUGL_MIN_SIZE, 400U, 300U));
  CHECK(!puglSetPositionHint(small, PUGL_DEFAULT_POSITION, 120, 140));
  show(small);
  checkSize(small, 400U, 480U);

  // The limit doesn't move the window
  const PuglPoint position = puglGetPositionHint(small, PUGL_CURRENT_POSITION);
  CHECK(position.x == 120);
  CHECK(position.y == 140);
  puglFreeView(small);

  PuglView* const large = newView(world, 640U, 480U);
  CHECK(!puglSetSizeHint(large, PUGL_MAX_SIZE, 500U, 400U));
  show(large);
  checkSize(large, 500U, 400U);
  puglFreeView(large);
}

static void
checkPosition(PuglView* const view, const int x, const int y)
{
  const PuglPoint position = puglGetPositionHint(view, PUGL_CURRENT_POSITION);
  CHECK(position.x == x);
  CHECK(position.y == y);
}

/// Test that a limit that resizes the window doesn't move it
static void
testPosition(PuglWorld* const world)
{
  PuglView* const view = newView(world, 480U, 400U);
  CHECK(!puglSetPositionHint(view, PUGL_DEFAULT_POSITION, 160, 180));
  CHECK(!puglRealize(view));
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 600U, 440U));
  CHECK(!puglShow(view, PUGL_SHOW_PASSIVE));
  checkSize(view, 600U, 440U);
  checkPosition(view, 160, 180);

  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 640U, 500U));
  checkSize(view, 640U, 500U);
  checkPosition(view, 160, 180);

  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 100U, 100U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 500U, 300U));
  checkSize(view, 500U, 300U);
  checkPosition(view, 160, 180);
  puglFreeView(view);
}

static void
checkAspect(PuglWorld* const   world,
            const PuglSizeHint hint,
            const PuglArea     aspect,
            const PuglArea     requested,
            const PuglArea     expected)
{
  PuglView* const view = newView(world, 600U, 600U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 400U, 300U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 800U, 600U));
  CHECK(!puglSetSizeHint(view, hint, aspect.width, aspect.height));
  show(view);
  CHECK(!puglSetSizeHint(
    view, PUGL_CURRENT_SIZE, requested.width, requested.height));
  checkSize(view, expected.width, expected.height);
  puglFreeView(view);
}

/// Test that a size rounded to an aspect ratio stays the same afterwards
static void
checkStableAspect(PuglWorld* const world,
                  const PuglArea   aspect,
                  const PuglArea   requested)
{
  PuglView* const view = newView(world, 640U, 480U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 60U, 40U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 1000U, 640U));
  CHECK(!puglSetSizeHint(view, PUGL_FIXED_ASPECT, aspect.width, aspect.height));
  show(view);
  CHECK(!puglSetSizeHint(
    view, PUGL_CURRENT_SIZE, requested.width, requested.height));
  for (unsigned i = 0U; i < 5U; ++i) {
    CHECK(!puglUpdate(world, 0.02));
  }

  // The size has the aspect ratio, to within a point in one direction
  NSWindow* const window = [(NSView*)puglGetNativeView(view) window];
  const PuglArea  size   = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  const double    point  = [window backingScaleFactor];
  const double    ratio  = aspect.width / (double)aspect.height;
  CHECK(fabs(size.width - (size.height * ratio)) <= point ||
        fabs(size.height - (size.width / ratio)) <= point);

  for (unsigned i = 0U; i < 8U; ++i) {
    [[NSNotificationCenter defaultCenter]
      postNotificationName:NSWindowDidChangeScreenNotification
                    object:window];
  }
  checkSize(view, size.width, size.height);
  puglFreeView(view);
}

/// Test that a window with an aspect ratio stays within its limits
static void
testAspects(PuglWorld* const world)
{
  static const PuglArea square  = {1U, 1U};
  static const PuglArea wide    = {2U, 1U};
  static const PuglArea minimum = {400U, 300U};
  static const PuglArea maximum = {800U, 600U};
  static const PuglArea outside = {300U, 300U};
  static const PuglArea small   = {400U, 400U};
  static const PuglArea large   = {600U, 600U};
  static const PuglArea low     = {600U, 300U};
  static const PuglArea lowest  = {800U, 400U};

  checkAspect(world, PUGL_FIXED_ASPECT, square, minimum, small);
  checkAspect(world, PUGL_FIXED_ASPECT, square, maximum, large);
  checkAspect(world, PUGL_FIXED_ASPECT, square, outside, small);
  checkAspect(world, PUGL_FIXED_ASPECT, wide, minimum, low);
  checkAspect(world, PUGL_FIXED_ASPECT, wide, maximum, lowest);
  checkAspect(world, PUGL_MIN_ASPECT, square, minimum, minimum);
  checkAspect(world, PUGL_MIN_ASPECT, square, maximum, maximum);
  checkAspect(world, PUGL_MAX_ASPECT, square, minimum, small);
  checkAspect(world, PUGL_MAX_ASPECT, square, maximum, large);

  // Ratios that most sizes can only have to within a point
  static const PuglArea screen    = {16U, 9U};
  static const PuglArea paper     = {707U, 1000U};
  static const PuglArea strip     = {100U, 1U};
  static const PuglArea forScreen = {876U, 606U};
  static const PuglArea forPaper  = {882U, 612U};
  static const PuglArea narrow    = {333U, 608U};
  checkStableAspect(world, screen, forScreen);
  checkStableAspect(world, screen, narrow);
  checkStableAspect(world, paper, forPaper);
  checkStableAspect(world, paper, narrow);

  // A direction that the ratio rounds down to nothing keeps one pixel
  PuglView* const thin = newView(world, 640U, 480U);
  CHECK(!puglSetSizeHint(thin, PUGL_MAX_SIZE, 50U, 50U));
  CHECK(!puglSetSizeHint(thin, PUGL_MIN_ASPECT, strip.width, strip.height));
  CHECK(!puglRealize(thin));
  const NSSize limit =
    [[(NSView*)puglGetNativeView(thin) window] contentMaxSize];
  CHECK(limit.height > 0.0);
  puglFreeView(thin);

  // The limits that a resize by the user gets have the aspect ratio
  PuglView* const view = newView(world, 600U, 300U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 400U, 300U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 800U, 600U));
  show(view);
  CHECK(!puglSetSizeHint(view, PUGL_FIXED_ASPECT, 2U, 1U));
  checkSize(view, 600U, 300U);
  checkLimits(view, low, lowest);
  puglFreeView(view);
}

/// Test changes of the screen, after which the limits are applied again
static void
testScreenChange(PuglWorld* const world)
{
  bool            unrealize = false;
  PuglView* const view      = newView(world, 480U, 400U);
  puglSetHandle(view, &unrealize);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 400U, 300U));
  CHECK(!puglSetPositionHint(view, PUGL_DEFAULT_POSITION, 160, 180));
  show(view);
  checkSize(view, 480U, 400U);

  NSNotificationCenter* const center = [NSNotificationCenter defaultCenter];
  NSView* const               native = (NSView*)puglGetNativeView(view);
  NSWindow* const             window = [native window];
  const NSUInteger            before = [[native constraints] count];
  for (unsigned i = 0U; i < 8U; ++i) {
    [center postNotificationName:NSWindowDidChangeScreenNotification
                          object:window];
  }
  checkSize(view, 480U, 400U);
  checkPosition(view, 160, 180);
  CHECK([[native constraints] count] == before);

  // The application may unrealize the view when the limits resize the window
  const double scale = [window backingScaleFactor];
  [window setContentSize:NSMakeSize(200.0 / scale, 200.0 / scale)];
  unrealize = true;
  [center postNotificationName:NSWindowDidChangeScreenNotification
                        object:window];
  CHECK(!unrealize);
  CHECK(!puglGetNativeView(view));
  puglFreeView(view);
}

static CGFloat simulatedScale = 1.0;

static CGFloat
scaleOfScreen(id self, SEL command)
{
  (void)self;
  (void)command;
  return simulatedScale;
}

/// Check the size of the window and its limits, all in points
static void
checkPoints(PuglView* const view,
            const NSSize    size,
            const NSSize    minimum,
            const NSSize    maximum)
{
  updateView(view);

  NSWindow* const window = [(NSView*)puglGetNativeView(view) window];
  const NSSize content   = [window contentRectForFrameRect:[window frame]].size;
  if (!NSEqualSizes(content, size)) {
    fprintf(stderr,
            "at scale %g, expected %gx%g points, got %gx%g\n",
            simulatedScale,
            size.width,
            size.height,
            content.width,
            content.height);
  }
  CHECK(NSEqualSizes(content, size));
  CHECK(NSEqualSizes([window contentMinSize], minimum));
  CHECK(NSEqualSizes([window contentMaxSize], maximum));

  const PuglArea pixels = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  CHECK(pixels.width == size.width * simulatedScale);
  CHECK(pixels.height == size.height * simulatedScale);
}

static void
moveToScale(PuglView* const view, const double scale)
{
  NSWindow* const window = [(NSView*)puglGetNativeView(view) window];
  simulatedScale         = scale;
  [[NSNotificationCenter defaultCenter]
    postNotificationName:NSWindowDidChangeScreenNotification
                  object:window];
}

static void
setLimit(PuglView* const view, const PuglSizeHint hint, const NSSize points)
{
  CHECK(!puglSetSizeHint(view,
                         hint,
                         (unsigned)(points.width * simulatedScale),
                         (unsigned)(points.height * simulatedScale)));
}

static void
checkScaleChange(PuglWorld* const world, const double from, const double to)
{
  const NSSize size    = NSMakeSize(480.0, 400.0);
  const NSSize minimum = NSMakeSize(300.0, 260.0);
  const NSSize maximum = NSMakeSize(600.0, 500.0);
  const NSSize lower   = NSMakeSize(280.0, 240.0);
  const NSSize higher  = NSMakeSize(620.0, 520.0);

  simulatedScale       = from;
  PuglView* const view = newView(
    world, (unsigned)(size.width * from), (unsigned)(size.height * from));
  setLimit(view, PUGL_MIN_SIZE, minimum);
  setLimit(view, PUGL_MAX_SIZE, maximum);
  show(view);
  checkPoints(view, size, minimum, maximum);

  // The window keeps its size and its limits, there and back
  moveToScale(view, to);
  checkPoints(view, size, minimum, maximum);
  const PuglArea pixels = puglGetSizeHint(view, PUGL_MIN_SIZE);
  CHECK(pixels.width == minimum.width * to);
  CHECK(pixels.height == minimum.height * to);
  moveToScale(view, from);
  checkPoints(view, size, minimum, maximum);

  // Limits that the application sets again in the new scale are kept as is
  moveToScale(view, to);
  setLimit(view, PUGL_MIN_SIZE, minimum);
  setLimit(view, PUGL_MAX_SIZE, maximum);
  checkPoints(view, size, minimum, maximum);

  // The application may set them before the notification of the new screen
  simulatedScale = from;
  setLimit(view, PUGL_MIN_SIZE, lower);
  moveToScale(view, from);
  checkPoints(view, size, lower, maximum);
  simulatedScale = to;
  setLimit(view, PUGL_MAX_SIZE, higher);
  moveToScale(view, to);
  checkPoints(view, size, lower, higher);

  // It may also ask for a size, which is limited in the new scale
  simulatedScale = from;
  setLimit(view, PUGL_CURRENT_SIZE, lower);
  moveToScale(view, from);
  checkPoints(view, lower, lower, higher);
  simulatedScale = to;
  setLimit(view, PUGL_CURRENT_SIZE, higher);
  moveToScale(view, to);
  checkPoints(view, higher, lower, higher);

  // While the window is on no screen, nothing is resized or forgotten
  moveToScale(view, 0.0);
  moveToScale(view, from);
  checkPoints(view, higher, lower, higher);

  // A new window has the previous limits, whatever its scale is
  CHECK(!puglUnrealize(view));
  simulatedScale = to;
  setLimit(view, PUGL_DEFAULT_SIZE, size);
  show(view);
  checkPoints(view, size, lower, higher);

  // Limits set while there is no window belong to the scale of the next one
  CHECK(!puglUnrealize(view));
  simulatedScale = from;
  setLimit(view, PUGL_DEFAULT_SIZE, size);
  setLimit(view, PUGL_MIN_SIZE, minimum);
  setLimit(view, PUGL_MAX_SIZE, maximum);
  show(view);
  checkPoints(view, size, minimum, maximum);

  puglFreeView(view);
}

/// Test that a window with odd limits isn't resized by their rounding
static void
testOddLimits(PuglWorld* const world)
{
  simulatedScale       = 2.0;
  PuglView* const view = newView(world, 801U, 601U);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 801U, 601U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 801U, 601U));
  show(view);

  NSWindow* const window = [(NSView*)puglGetNativeView(view) window];
  const NSRect    before = [window frame];
  moveToScale(view, 1.0);
  CHECK(NSEqualRects([window frame], before));

  const PuglArea minimum = puglGetSizeHint(view, PUGL_MIN_SIZE);
  const PuglArea maximum = puglGetSizeHint(view, PUGL_MAX_SIZE);
  CHECK(minimum.width == 400U && minimum.height == 300U);
  CHECK(maximum.width == 401U && maximum.height == 301U);

  // The widest limits stay within what a size can be
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 1U, 1U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, INT16_MAX, INT16_MAX));
  moveToScale(view, 2.0);
  const PuglArea widest = puglGetSizeHint(view, PUGL_MAX_SIZE);
  CHECK(widest.width == INT16_MAX && widest.height == INT16_MAX);
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 1U, 1U));
  moveToScale(view, 1.0);
  const PuglArea least = puglGetSizeHint(view, PUGL_MIN_SIZE);
  CHECK(least.width == 1U && least.height == 1U);
  puglFreeView(view);
}

/// Test moves to a screen with another scale factor, simulated by its method
static void
testScaleChange(PuglWorld* const world)
{
  Method const method =
    class_getInstanceMethod([NSScreen class], @selector(backingScaleFactor));
  CHECK(method);
  IMP const original = method_setImplementation(method, (IMP)scaleOfScreen);

  checkScaleChange(world, 2.0, 1.0);
  checkScaleChange(world, 1.0, 2.0);
  testOddLimits(world);

  method_setImplementation(method, original);
}

static void
testConstraintCount(PuglWorld* const world)
{
  PuglView* const view = newView(world, 640U, 480U);
  show(view);

  NSView* const    native = (NSView*)puglGetNativeView(view);
  const NSUInteger before = [[native constraints] count];
  for (unsigned i = 0U; i < 8U; ++i) {
    CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 200U + i, 160U));
    CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 1000U + i, 700U));
  }
  CHECK([[native constraints] count] == before);

  puglFreeView(view);
}

static void
checkFrame(PuglView* const view, const double width, const double height)
{
  NSView* const native = (NSView*)puglGetNativeView(view);
  const NSSize  size   = [native convertRectToBacking:[native frame]].size;
  CHECK(size.width == width);
  CHECK(size.height == height);
}

static void
testEmbedded(PuglWorld* const world)
{
  NSWindow* const host =
    [[NSWindow alloc] initWithContentRect:NSMakeRect(0.0, 0.0, 400.0, 400.0)
                                styleMask:NSWindowStyleMaskTitled
                                  backing:NSBackingStoreBuffered
                                    defer:NO];

  // The limits of an embedded view are advice for its host
  PuglView* const view = newView(world, 160U, 100U);
  CHECK(!puglSetParent(view, (PuglNativeView)[host contentView]));
  CHECK(!puglSetSizeHint(view, PUGL_MIN_SIZE, 200U, 120U));
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 300U, 200U));
  show(view);
  checkFrame(view, 160.0, 100.0);
  CHECK(!puglSetSizeHint(view, PUGL_CURRENT_SIZE, 340U, 220U));
  checkFrame(view, 340.0, 220.0);
  CHECK(!puglSetSizeHint(view, PUGL_MAX_SIZE, 280U, 180U));
  checkFrame(view, 340.0, 220.0);

  puglFreeView(view);
  [host release];
}

int
main(void)
{
  NSAutoreleasePool* const pool = [NSAutoreleasePool new];

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  CHECK(world);
  puglSetWorldString(world, PUGL_CLASS_NAME, "PuglMacSizeLimitsTest");

  testRequestedSizes(world);
  testChangedLimits(world);
  testInitialSize(world);
  testPosition(world);
  testAspects(world);
  testScreenChange(world);
  testScaleChange(world);
  testConstraintCount(world);
  testEmbedded(world);

  puglFreeWorld(world);
  [pool drain];
  return 0;
}
