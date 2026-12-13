// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a Win32 view outlives a native window destroyed by its host, and
// that this does not affect other views

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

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

static HWND
newHostWindow(const wchar_t* const title)
{
  const HWND hwnd = CreateWindowExW(
    0, L"STATIC", title, WS_OVERLAPPED, 0, 0, 200, 200, NULL, NULL, NULL, NULL);
  assert(hwnd);
  return hwnd;
}

static PuglView*
newChildView(PuglWorld* const world, const HWND parent)
{
  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetParent(view, (PuglNativeView)parent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 180, 120));
  assert(!puglRealize(view));
  assert(puglGetNativeView(view));
  return view;
}

static void
testHostDestroy(const bool destroyParent)
{
  const HWND parent        = newHostWindow(L"Pugl host");
  const HWND siblingParent = newHostWindow(L"Pugl sibling host");

  PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinHostDestroy"));

  PuglView* const view         = newChildView(world, parent);
  PuglView* const sibling      = newChildView(world, siblingParent);
  const HWND      child        = (HWND)puglGetNativeView(view);
  const HWND      siblingChild = (HWND)puglGetNativeView(sibling);

  // The host destroys the view's window, directly or with its parent
  assert(DestroyWindow(destroyParent ? parent : child));
  assert(!IsWindow(child));

  // The view forgets the destroyed window, and the other view is unaffected
  assert(!puglGetNativeView(view));
  assert(!puglGetVisible(view));
  assert(IsWindow(siblingChild));
  assert((HWND)puglGetNativeView(sibling) == siblingChild);

  // Calls that need the window fail, without creating a new one
  assert(puglStartTimer(view, 1, 0.01));
  assert(puglStopTimer(view, 1));
  assert(puglShow(view, PUGL_SHOW_PASSIVE));
  assert(puglHide(view));
  assert(puglObscureView(view));
  assert(puglObscureRegion(view, 0, 0, 1, 1));
  assert(puglGrabFocus(view));
  assert(!puglHasFocus(view));
  assert(!puglGetNativeView(view));

  // The world still updates, and the view can be freed
  assert(!puglUpdate(world, 0.0));
  puglFreeView(view);

  // The other view still works and is torn down normally
  assert(!puglObscureView(sibling));
  assert(!puglUpdate(world, 0.0));
  assert(IsWindow(siblingChild));
  assert(!puglUnrealize(sibling));
  assert(!IsWindow(siblingChild));
  puglFreeView(sibling);
  puglFreeWorld(world);

  if (!destroyParent) {
    assert(DestroyWindow(parent));
  }
  assert(DestroyWindow(siblingParent));
}

int
main(void)
{
  testHostDestroy(true);
  testHostDestroy(false);
  return 0;
}
