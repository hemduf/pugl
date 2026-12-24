// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that the minimum and maximum size of a Win32 view are the size of its
// content, without the frame that a top-level window has around it

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
  return PUGL_SUCCESS;
}

static PuglView*
newView(PuglWorld* const world, const HWND parent)
{
  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetViewHint(view, PUGL_RESIZABLE, true));
  assert(!puglSetPositionHint(view, PUGL_DEFAULT_POSITION, 40, 40));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 480, 320));
  if (parent) {
    assert(!puglSetParent(view, (PuglNativeView)parent));
  }
  return view;
}

static void
checkContent(const HWND hwnd, const long width, const long height)
{
  RECT client;
  assert(GetClientRect(hwnd, &client));
  assert(client.right == width);
  assert(client.bottom == height);
}

static MINMAXINFO
sizeLimits(const HWND hwnd)
{
  MINMAXINFO info;
  memset(&info, 0, sizeof(info));
  info.ptMaxTrackSize.x = 7777;
  info.ptMaxTrackSize.y = 6666;
  SendMessage(hwnd, WM_GETMINMAXINFO, 0, (LPARAM)&info);
  return info;
}

static void
testTopLevel(PuglWorld* const world)
{
  static const UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;

  PuglView* const view = newView(world, NULL);
  assert(!puglSetSizeHint(view, PUGL_MIN_SIZE, 440, 240));
  assert(!puglRealize(view));
  const HWND hwnd = (HWND)puglGetNativeView(view);
  assert(hwnd);
  checkContent(hwnd, 480, 320);

  // Without a maximum size, the limit of the system stays
  assert(sizeLimits(hwnd).ptMaxTrackSize.x == 7777);
  assert(sizeLimits(hwnd).ptMaxTrackSize.y == 6666);

  // The smallest window has the minimum content, in each direction
  assert(SetWindowPos(hwnd, NULL, 0, 0, 10, 10, flags));
  checkContent(hwnd, 440, 240);

  // The largest window has the maximum content
  assert(!puglSetSizeHint(view, PUGL_MAX_SIZE, 640, 480));
  assert(SetWindowPos(hwnd, NULL, 0, 0, 900, 800, flags));
  checkContent(hwnd, 640, 480);

  // A size that the application asks for has the same limits
  assert(!puglSetSizeHint(view, PUGL_CURRENT_SIZE, 100, 100));
  checkContent(hwnd, 440, 240);
  assert(!puglSetSizeHint(view, PUGL_CURRENT_SIZE, 441, 479));
  checkContent(hwnd, 441, 479);

  puglFreeView(view);
}

static void
testChild(PuglWorld* const world)
{
  const HWND parent = CreateWindowExW(0,
                                      L"STATIC",
                                      L"Pugl host",
                                      WS_OVERLAPPEDWINDOW,
                                      0,
                                      0,
                                      400,
                                      400,
                                      NULL,
                                      NULL,
                                      NULL,
                                      NULL);
  assert(parent);

  // A child has no frame
  PuglView* const view = newView(world, parent);
  assert(!puglSetSizeHint(view, PUGL_MIN_SIZE, 440, 240));
  assert(!puglSetSizeHint(view, PUGL_MAX_SIZE, 640, 480));
  assert(!puglRealize(view));
  const MINMAXINFO info = sizeLimits((HWND)puglGetNativeView(view));
  assert(info.ptMinTrackSize.x == 440 && info.ptMinTrackSize.y == 240);
  assert(info.ptMaxTrackSize.x == 640 && info.ptMaxTrackSize.y == 480);

  puglFreeView(view);
  assert(DestroyWindow(parent));
}

int
main(void)
{
  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinSizeLimits"));

  testTopLevel(world);
  testChild(world);

  puglFreeWorld(world);
  return 0;
}
