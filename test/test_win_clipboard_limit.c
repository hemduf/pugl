// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a text from another application is measured before any memory is
// allocated for it, and refused if it is larger than the maximum

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#if defined(_MSC_VER) && defined(_DEBUG)
#  include <crtdbg.h>
#  define COUNT_ALLOCATIONS 1
#else
#  define COUNT_ALLOCATIONS 0
#endif

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define UNITS(text) ((sizeof(text) / sizeof(wchar_t)) - 1U)

static unsigned numAllocations = 0U;

#if COUNT_ALLOCATIONS

static bool refuseAllocations = false;

static int __cdecl
onAllocation(const int                  type,
             void* const                data,
             const size_t               size,
             const int                  block,
             const long                 request,
             const unsigned char* const file,
             const int                  line)
{
  (void)data;
  (void)size;
  (void)request;
  (void)file;
  (void)line;

  // The runtime allocates blocks for itself, which must not be refused
  if (type == _HOOK_FREE || block == _CRT_BLOCK) {
    return 1;
  }

  ++numAllocations;
  return !refuseAllocations;
}

#endif

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
  return PUGL_SUCCESS;
}

// Leave the clipboard open and empty
static void
openEmptyClipboard(PuglView* const view)
{
  const HWND owner = (HWND)puglGetNativeView(view);

  // Other programs may also open the clipboard after each change
  bool opened = OpenClipboard(owner);
  for (unsigned i = 0U; !opened && i < 100U; ++i) {
    Sleep(20U);
    opened = OpenClipboard(owner);
  }

  assert(opened);
  assert(EmptyClipboard());
}

// Copy some units exactly as they are, as another application can do
static void
copyUnits(PuglView* const      view,
          const wchar_t* const units,
          const size_t         numUnits)
{
  openEmptyClipboard(view);

  const HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, numUnits * sizeof(wchar_t));
  assert(mem);

  void* const locked = GlobalLock(mem);
  assert(locked);
  memcpy(locked, units, numUnits * sizeof(wchar_t));
  GlobalUnlock(mem);

  assert(SetClipboardData(CF_UNICODETEXT, mem));
  assert(CloseClipboard());
}

// Get the text, and count the allocations that this takes
static const char*
getText(PuglView* const view, size_t* const len)
{
  *len           = 12345U;
  numAllocations = 0U;

#if COUNT_ALLOCATIONS
  const _CRT_ALLOC_HOOK previous = _CrtSetAllocHook(onAllocation);
#endif

  const void* const data =
    puglGetClipboard(view, PUGL_CLIPBOARD_GENERAL, 0U, len);

#if COUNT_ALLOCATIONS
  _CrtSetAllocHook(previous);
#endif

  // The clipboard is free again for other applications
  assert(GetOpenClipboardWindow() != (HWND)puglGetNativeView(view));
  return (const char*)data;
}

static void
checkAccepted(PuglView* const view, const char* const expected)
{
  const size_t      size = strlen(expected);
  size_t            len  = 0U;
  const char* const text = getText(view, &len);

  assert(text);
  assert(len == size);
  assert(!memcmp(text, expected, size + 1U));
  assert(!COUNT_ALLOCATIONS || numAllocations);
}

static void
checkRefused(PuglView* const view, const size_t size)
{
  size_t len = 0U;
  assert(!getText(view, &len));
  assert(len == size);
  assert(!numAllocations);
}

// Check that a text is accepted at its exact size and refused one byte below
static void
checkLimit(PuglView* const      view,
           const wchar_t* const units,
           const size_t         numUnits,
           const char* const    expected)
{
  const int size = (int)strlen(expected);

  copyUnits(view, units, numUnits + 1U);
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, PUGL_DONT_CARE));
  checkAccepted(view, expected);
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, INT_MAX));
  checkAccepted(view, expected);
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, size));
  checkAccepted(view, expected);
  if (size) {
    assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, size - 1));
    checkRefused(view, (size_t)size);
  }
}

#define CHECK_LIMIT(view, units, expected) \
  checkLimit(view, units, UNITS(units), expected)

int
main(void)
{
  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinClipboardLimit"));

  PuglView* const view = puglNewView(world);
  assert(view);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 128, 128));
  assert(!puglRealize(view));

  // An empty text is a text
  CHECK_LIMIT(view, L"", "");

  // The first and last characters of each length in UTF-8
  static const wchar_t oneToTwo[]    = {0x7F, 0x80, 0};
  static const wchar_t twoToThree[]  = {0x7FF, 0x800, 0};
  static const wchar_t aroundPairs[] = {0xD7FF, 0xE000, 0xFFFF, 0};
  static const wchar_t firstPair[]   = {0xD800, 0xDC00, 0};
  static const wchar_t lastPair[]    = {0xDBFF, 0xDFFF, 0};
  CHECK_LIMIT(view, L"plain", "plain");
  CHECK_LIMIT(view, oneToTwo, "\x7F\xC2\x80");
  CHECK_LIMIT(view, twoToThree, "\xDF\xBF\xE0\xA0\x80");
  CHECK_LIMIT(view, aroundPairs, "\xED\x9F\xBF\xEE\x80\x80\xEF\xBF\xBF");
  CHECK_LIMIT(view, firstPair, "\xF0\x90\x80\x80");
  CHECK_LIMIT(view, lastPair, "\xF4\x8F\xBF\xBF");

  // Windows replaces a surrogate without its other half
  static const wchar_t highAlone[] = {'a', 0xD83D, 0};
  static const wchar_t highThen[]  = {0xD83D, 'a', 0};
  static const wchar_t lowAlone[]  = {0xDE00, 0};
  static const wchar_t reversed[]  = {0xDE00, 0xD83D, 0};
  static const wchar_t doubled[]   = {0xD83D, 0xD83D, 0xDE00, 0};
  CHECK_LIMIT(view, highAlone, "a\xEF\xBF\xBD");
  CHECK_LIMIT(view, highThen, "\xEF\xBF\xBD\x61");
  CHECK_LIMIT(view, lowAlone, "\xEF\xBF\xBD");
  CHECK_LIMIT(view, reversed, "\xEF\xBF\xBD\xEF\xBF\xBD");
  CHECK_LIMIT(view, doubled, "\xEF\xBF\xBD\xF0\x9F\x98\x80");

  // The text ends at its terminator, whatever follows
  static const wchar_t longer[] = {'a', 'b', 0, 'c', 'd', 0};
  copyUnits(view, longer, UNITS(longer) + 1U);
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, 2));
  checkAccepted(view, "ab");

  // Windows writes a missing terminator itself, over the last unit
  copyUnits(view, L"abcdefgh", 8U);
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, 7));
  checkAccepted(view, "abcdefg");
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, 6));
  checkRefused(view, 7U);

  // A maximum of zero only accepts an empty text
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, 0));
  checkRefused(view, 7U);
  copyUnits(view, L"", 1U);
  checkAccepted(view, "");

  // The text before a refused one is gone, and the next one is accepted
  assert(!puglSetViewHint(view, PUGL_MAX_CLIPBOARD_TEXT, 3));
  copyUnits(view, L"abc", 4U);
  checkAccepted(view, "abc");
  copyUnits(view, L"abcd", 5U);
  checkRefused(view, 4U);
  copyUnits(view, L"xyz", 4U);
  checkAccepted(view, "xyz");

#if COUNT_ALLOCATIONS
  // A failed allocation gives no text and no size
  size_t len        = 0U;
  refuseAllocations = true;
  assert(!getText(view, &len));
  refuseAllocations = false;
  assert(!len);
  assert(numAllocations == 1U);
  checkAccepted(view, "xyz");
#endif

  // Another type or an empty clipboard gives no size either
  size_t none = 7U;
  assert(!puglGetClipboard(view, PUGL_CLIPBOARD_GENERAL, 1U, &none));
  assert(!none);
  openEmptyClipboard(view);
  assert(CloseClipboard());
  checkRefused(view, 0U);

  puglFreeView(view);
  puglFreeWorld(world);
  return 0;
}
