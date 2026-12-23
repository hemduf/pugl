// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that closing a Win32 view with an OpenGL backend destroys its window,
// so that no later message reaches the freed view

#undef NDEBUG

#include <pugl/gl.h>
#include <pugl/pugl.h>

#include <windows.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
  return PUGL_SUCCESS;
}

static void
testClose(PuglWorld* const world, const bool unrealizeFirst)
{
  const HWND parent = CreateWindowExW(0,
                                      L"STATIC",
                                      L"Pugl host",
                                      WS_OVERLAPPED,
                                      0,
                                      0,
                                      200,
                                      200,
                                      NULL,
                                      NULL,
                                      NULL,
                                      NULL);
  assert(parent);

  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglGlBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetParent(view, (PuglNativeView)parent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 180, 120));
  assert(!puglRealize(view));

  const HWND child = (HWND)puglGetNativeView(view);
  assert(IsWindow(child));

  if (unrealizeFirst) {
    // The window goes with the unrealized view
    assert(!puglUnrealize(view));
    assert(!puglGetNativeView(view));
    assert(!IsWindow(child));
  }

  puglFreeView(view);
  assert(!IsWindow(child));

  // The host outlives the view, and has no child left to send messages to
  assert(!GetWindow(parent, GW_CHILD));
  assert(DestroyWindow(parent));
}

int
main(void)
{
  PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinGlClose"));

  testClose(world, false);
  testClose(world, true);

  puglFreeWorld(world);
  return 0;
}
