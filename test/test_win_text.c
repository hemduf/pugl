// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that the UTF-16 units Windows sends arrive as complete characters

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
  size_t        count;
  PuglTextEvent last;
} PuglTestText;

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  if (event->type == PUGL_TEXT) {
    PuglTestText* const text = (PuglTestText*)puglGetHandle(view);
    ++text->count;
    text->last = event->text;
  }

  return PUGL_SUCCESS;
}

static void
sendUnit(PuglView* const view, const WPARAM unit)
{
  SendMessageW((HWND)puglGetNativeView(view), WM_CHAR, unit, 1);
}

static void
checkLast(const PuglTestText* const text,
          const size_t              count,
          const uint32_t            character,
          const char* const         string)
{
  assert(text->count == count);
  assert(text->last.character == character);
  assert(!strcmp(text->last.string, string));
}

int
main(void)
{
  PuglTestText text = {
    0U, {PUGL_NOTHING, 0U, 0.0, 0.0, 0.0, 0.0, 0.0, 0U, 0U, 0U, ""}};
  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinText"));

  PuglView* const view = puglNewView(world);
  assert(view);
  puglSetHandle(view, &text);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 128, 128));
  assert(!puglRealize(view));

  // Characters that fit in one unit
  sendUnit(view, 'a');
  checkLast(&text, 1U, 'a', "a");
  sendUnit(view, 0x00E9);
  checkLast(&text, 2U, 0x00E9U, "\xC3\xA9");
  sendUnit(view, 0x20AC);
  checkLast(&text, 3U, 0x20ACU, "\xE2\x82\xAC");

  // A pair is one character, and it is complete in the text
  sendUnit(view, 0xD83D);
  assert(text.count == 3U);
  sendUnit(view, 0xDE00);
  checkLast(&text, 4U, 0x1F600U, "\xF0\x9F\x98\x80");

  // The first and the last pair
  sendUnit(view, 0xD800);
  sendUnit(view, 0xDC00);
  checkLast(&text, 5U, 0x10000U, "\xF0\x90\x80\x80");
  sendUnit(view, 0xDBFF);
  sendUnit(view, 0xDFFF);
  checkLast(&text, 6U, 0x10FFFFU, "\xF4\x8F\xBF\xBF");

  // A half without the other one is ignored, and the next character is right
  sendUnit(view, 0xDE00);
  assert(text.count == 6U);
  sendUnit(view, 0xD83D);
  sendUnit(view, 'b');
  checkLast(&text, 7U, 'b', "b");
  sendUnit(view, 0xDE00);
  assert(text.count == 7U);
  sendUnit(view, 0xD83D);
  sendUnit(view, 0xD83D);
  sendUnit(view, 0xDE00);
  checkLast(&text, 8U, 0x1F600U, "\xF0\x9F\x98\x80");

  puglFreeView(view);
  puglFreeWorld(world);
  return 0;
}
