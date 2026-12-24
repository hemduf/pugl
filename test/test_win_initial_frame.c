// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a new top-level Win32 window opens inside the work area of its
// monitor, unless the application has chosen its position

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

typedef struct {
  RECT     window;
  RECT     client;
  PuglArea size;
} Frame;

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
  return PUGL_SUCCESS;
}

static RECT
workArea(const HWND hwnd)
{
  MONITORINFO info;
  memset(&info, 0, sizeof(info));
  info.cbSize = sizeof(info);
  assert(
    GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &info));
  return info.rcWork;
}

static bool
isInside(const RECT rect, const RECT area)
{
  return rect.left >= area.left && rect.top >= area.top &&
         rect.right <= area.right && rect.bottom <= area.bottom;
}

static PuglView*
newView(PuglWorld* const world,
        const long       width,
        const long       height,
        const bool       resizable)
{
  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetViewHint(view, PUGL_RESIZABLE, resizable));
  assert(!puglSetSizeHint(
    view, PUGL_DEFAULT_SIZE, (unsigned)width, (unsigned)height));
  return view;
}

static Frame
realizedFrame(PuglView* const view)
{
  assert(!puglRealize(view));

  Frame      frame;
  const HWND hwnd = (HWND)puglGetNativeView(view);
  assert(hwnd);
  assert(GetWindowRect(hwnd, &frame.window));
  assert(GetClientRect(hwnd, &frame.client));

  // Once it is configured, the view knows the size that its window really has
  assert(!puglShow(view, PUGL_SHOW_PASSIVE));
  assert(!puglUpdate(puglGetWorld(view), 0.0));
  frame.size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  assert(frame.size.width == frame.client.right);
  assert(frame.size.height == frame.client.bottom);
  return frame;
}

static void
testFittingWindow(PuglWorld* const world, const RECT area)
{
  for (int resizable = 0; resizable < 2; ++resizable) {
    PuglView* const view  = newView(world, 300, 200, resizable);
    const Frame     frame = realizedFrame(view);
    assert(frame.size.width == 300 && frame.size.height == 200);
    assert(isInside(frame.window, area));
    puglFreeView(view);
  }
}

// Return the height of a view whose resizable window is a little higher than the
// work area.  The system limits the size, so it cannot be much more.
static long
largeHeight(PuglWorld* const world, const RECT area)
{
  PuglView* const view  = newView(world, 300, 200, true);
  const Frame     frame = realizedFrame(view);
  const long      frameHeight =
    frame.window.bottom - frame.window.top - frame.client.bottom;

  puglFreeView(view);
  return area.bottom - area.top + 8 - frameHeight;
}

static void
testLargeWindow(PuglWorld* const world, const RECT area)
{
  const long width  = area.right - area.left + 200;
  const long height = area.bottom - area.top + 200;

  // A window with a fixed size keeps it, and its title bar is in reach
  PuglView* view  = newView(world, width, height, false);
  Frame     frame = realizedFrame(view);
  assert(frame.size.width == width && frame.size.height == height);
  assert(frame.window.left == area.left && frame.window.top == area.top);
  puglFreeView(view);

  // Only the direction that is too large changes
  view  = newView(world, 300, height, false);
  frame = realizedFrame(view);
  assert(frame.size.width == 300 && frame.size.height == height);
  assert(frame.window.left > area.left && frame.window.top == area.top);
  puglFreeView(view);

  // A resizable window fits
  view  = newView(world, width, height, true);
  frame = realizedFrame(view);
  assert(EqualRect(&frame.window, &area));
  puglFreeView(view);

  // Except if its minimum size does not
  const long minHeight = largeHeight(world, area);
  view                 = newView(world, width, height, true);
  assert(!puglSetSizeHint(view, PUGL_MIN_SIZE, 300, (unsigned)minHeight));
  frame = realizedFrame(view);
  assert(frame.size.height == minHeight);
  assert(frame.window.right - frame.window.left == area.right - area.left);
  assert(frame.window.left == area.left && frame.window.top == area.top);
  puglFreeView(view);
}

// A window with an aspect ratio keeps its size, and its title bar is in reach
static void
testAspectRatio(PuglWorld* const world, const RECT area)
{
  const PuglSizeHint hints[] = {
    PUGL_FIXED_ASPECT, PUGL_MIN_ASPECT, PUGL_MAX_ASPECT};
  const long size = largeHeight(world, area);

  for (size_t i = 0U; i < sizeof(hints) / sizeof(hints[0]); ++i) {
    PuglView* const view = newView(world, size, size, true);
    assert(!puglSetSizeHint(view, hints[i], 1, 1));
    const Frame frame = realizedFrame(view);
    assert(frame.size.width == size && frame.size.height == size);
    assert(frame.window.top == area.top);
    puglFreeView(view);
  }
}

static void
testChosenPosition(PuglWorld* const world, const RECT area)
{
  const long height = area.bottom - area.top + 200;

  PuglView* const view = newView(world, 300, height, false);
  assert(!puglSetPositionHint(view, PUGL_DEFAULT_POSITION, 40, -50));
  assert(!puglRealize(view));

  POINT origin = {0, 0};
  assert(ClientToScreen((HWND)puglGetNativeView(view), &origin));
  assert(origin.x == 40 && origin.y == -50);
  puglFreeView(view);
}

static void
testTransientWindow(PuglWorld* const world, const RECT area)
{
  // A dialog over a window in the corner of the screen is moved inside
  const HWND parent = CreateWindowExW(0,
                                      L"STATIC",
                                      L"Pugl owner",
                                      WS_POPUP,
                                      area.right - 40,
                                      area.bottom - 40,
                                      40,
                                      40,
                                      NULL,
                                      NULL,
                                      NULL,
                                      NULL);
  assert(parent);

  PuglView* const view = newView(world, 300, 200, false);
  assert(!puglSetTransientParent(view, (PuglNativeView)parent));
  const Frame frame = realizedFrame(view);
  assert(frame.size.width == 300 && frame.size.height == 200);
  assert(frame.window.right == area.right);
  assert(frame.window.bottom == area.bottom);
  puglFreeView(view);
  assert(DestroyWindow(parent));
}

static void
testEmbeddedView(PuglWorld* const world, const RECT area)
{
  const long height = area.bottom - area.top + 200;
  const HWND parent = CreateWindowExW(
    0, L"STATIC", L"Pugl host", WS_POPUP, 0, 0, 200, 200, NULL, NULL, NULL, NULL);
  assert(parent);

  PuglView* const view = newView(world, 300, height, true);
  assert(!puglSetParent(view, (PuglNativeView)parent));
  const Frame frame = realizedFrame(view);
  assert(frame.size.width == 300 && frame.size.height == height);
  puglFreeView(view);
  assert(DestroyWindow(parent));
}

int
main(void)
{
  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinInitialFrame"));

  const RECT area = workArea(NULL);
  testFittingWindow(world, area);
  testLargeWindow(world, area);
  testAspectRatio(world, area);
  testChosenPosition(world, area);
  testTransientWindow(world, area);
  testEmbeddedView(world, area);

  puglFreeWorld(world);
  return 0;
}
