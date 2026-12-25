// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a copy replaces everything another application had copied, and
// that it waits for an application that is using the clipboard

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <wchar.h>

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
  return PUGL_SUCCESS;
}

// Open the clipboard, which other programs may also open after each change
static void
openClipboard(const HWND owner)
{
  bool opened = OpenClipboard(owner);
  for (unsigned i = 0U; !opened && i < 100U; ++i) {
    Sleep(20U);
    opened = OpenClipboard(owner);
  }

  assert(opened);
}

static void
give(const UINT format, const void* const data, const size_t size)
{
  const HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
  assert(mem);

  void* const locked = GlobalLock(mem);
  assert(locked);
  memcpy(locked, data, size);
  GlobalUnlock(mem);

  assert(SetClipboardData(format, mem));
}

// Copy text as a web browser does, which offers it with its formatting
static void
copyFormatted(const HWND owner, const UINT html)
{
  static const wchar_t text[]   = L"old";
  static const char    markup[] = "<b>old</b>";

  openClipboard(owner);
  assert(EmptyClipboard());
  give(CF_UNICODETEXT, text, sizeof(text));
  give(html, markup, sizeof(markup));
  assert(CloseClipboard());
  assert(IsClipboardFormatAvailable(html));
}

static void
checkText(const wchar_t* const expected)
{
  openClipboard(NULL);

  const HANDLE mem = GetClipboardData(CF_UNICODETEXT);
  assert(mem);

  const wchar_t* const text = (const wchar_t*)GlobalLock(mem);
  assert(text);
  assert(!wcscmp(text, expected));

  GlobalUnlock(mem);
  assert(CloseClipboard());
}

static void
checkCopy(PuglView* const      view,
          const UINT           html,
          const char* const    text,
          const size_t         len,
          const wchar_t* const expected)
{
  copyFormatted((HWND)puglGetNativeView(view), html);
  assert(
    !puglSetClipboard(view, PUGL_CLIPBOARD_GENERAL, "text/plain", text, len));

  assert(!IsClipboardFormatAvailable(html));
  assert(GetClipboardOwner() == (HWND)puglGetNativeView(view));
  checkText(expected);
}

typedef struct {
  HANDLE opened;
  DWORD  duration;
} Holder;

// Hold the clipboard for a moment, as a clipboard manager does after each copy
static DWORD WINAPI
holdClipboard(void* const data)
{
  const Holder* const holder = (const Holder*)data;
  const HWND          hwnd   = CreateWindowExW(
    0, L"STATIC", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);

  assert(hwnd);
  openClipboard(hwnd);
  assert(SetEvent(holder->opened));
  Sleep(holder->duration);
  assert(CloseClipboard());
  assert(DestroyWindow(hwnd));
  return 0;
}

// Copy while another thread holds the clipboard, and return the result
static PuglStatus
copyWhileHeld(PuglView* const view, const UINT html, const DWORD duration)
{
  Holder holder = {CreateEventW(NULL, TRUE, FALSE, NULL), duration};
  assert(holder.opened);

  copyFormatted((HWND)puglGetNativeView(view), html);

  const HANDLE thread = CreateThread(NULL, 0, holdClipboard, &holder, 0, NULL);
  assert(thread);
  assert(WaitForSingleObject(holder.opened, 10000) == WAIT_OBJECT_0);

  const PuglStatus st =
    puglSetClipboard(view, PUGL_CLIPBOARD_GENERAL, "text/plain", "new", 3U);

  assert(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
  CloseHandle(thread);
  CloseHandle(holder.opened);
  return st;
}

int
main(void)
{
  const UINT html = RegisterClipboardFormatW(L"HTML Format");
  assert(html);

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinClipboard"));

  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 128, 128));
  assert(!puglRealize(view));

  // The length may include the terminator or not
  checkCopy(view, html, "new", 3U, L"new");
  checkCopy(view, html, "new", 4U, L"new");
  checkCopy(view, html, "", 0U, L"");
  checkCopy(
    view, html, "\xC3\xA9 \xF0\x9F\x98\x80", 7U, L"\x00E9 \xD83D\xDE00");

  // Data that isn't text leaves the clipboard as it was
  copyFormatted((HWND)puglGetNativeView(view), html);
  assert(
    puglSetClipboard(view, PUGL_CLIPBOARD_GENERAL, "image/png", "new", 3U) ==
    PUGL_UNSUPPORTED);
  assert(IsClipboardFormatAvailable(html));
  checkText(L"old");

  // A copy waits for an application that holds the clipboard for a moment
  assert(!copyWhileHeld(view, html, 20U));
  assert(!IsClipboardFormatAvailable(html));
  checkText(L"new");

  // A copy that fails leaves the clipboard as it was
  assert(copyWhileHeld(view, html, 1000U));
  assert(IsClipboardFormatAvailable(html));
  checkText(L"old");

  puglFreeView(view);
  puglFreeWorld(world);
  return 0;
}
