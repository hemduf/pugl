// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that the scale factor on Win32 is the one that Windows uses for this
// program, whose manifest declares support for no version of Windows. This can
// only fail on a display with a scale other than 100%.

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

static const PuglPoint origin = {0, 0};

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
  return PUGL_SUCCESS;
}

static bool
isNear(const double a, const double b)
{
  return a - b < 0.001 && b - a < 0.001;
}

static double
systemScale(void)
{
  const HDC hdc = GetDC(NULL);
  assert(hdc);
  const int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
  ReleaseDC(NULL, hdc);
  return dpi / 96.0;
}

// Windows scales the windows of a program that is not aware of the DPI itself
static void
testUnaware(void)
{
  PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0U);
  assert(world);
  assert(isNear(puglGetWorldScaleFactor(world, 0U, origin), 1.0));
  puglFreeWorld(world);
}

static void
testAware(void)
{
  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  assert(world);

  const double expected = systemScale();
  printf("scale of the system %.2f, of the world %.2f\n",
         expected,
         puglGetWorldScaleFactor(world, 0U, origin));
  assert(isNear(puglGetWorldScaleFactor(world, 0U, origin), expected));

  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 320, 240));
  assert(!puglRealize(view));
  assert(isNear(puglGetScaleFactor(view), expected));
  assert(isNear(puglGetWorldScaleFactor(world, puglGetNativeView(view), origin),
                expected));

  puglFreeView(view);
  puglFreeWorld(world);
}

int
main(void)
{
  testUnaware();
  testAware();
  return 0;
}
