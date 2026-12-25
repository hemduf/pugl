// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that what a key writes is what the X11 keyboard map says

#undef NDEBUG

#include <puglutil/test_utils.h>

#include <pugl/pugl.h>

#include <X11/X.h>
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static uint32_t
mappedCharacter(Display* const display,
                const uint32_t keycode,
                const unsigned level)
{
  const KeySym sym = XkbKeycodeToKeysym(display, (KeyCode)keycode, 0U, level);
  return (sym >= XK_space && sym <= XK_asciitilde) ? (uint32_t)sym : 0U;
}

int
main(int argc, char** argv)
{
  puglParseTestOptions(&argc, &argv);

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  assert(world);

  Display* const display = (Display*)puglGetNativeWorld(world);
  assert(display);

  unsigned nLetters = 0U;
  unsigned nShifted = 0U;
  for (uint32_t code = 8U; code <= 255U; ++code) {
    const uint32_t plain   = puglGetKeyCharacter(world, code, 0U);
    const uint32_t shifted = puglGetKeyCharacter(world, code, PUGL_MOD_SHIFT);
    const uint32_t caps = puglGetKeyCharacter(world, code, PUGL_MOD_CAPS_LOCK);

    // Every ASCII character of the map is what the key writes
    const uint32_t mapped        = mappedCharacter(display, code, 0U);
    const uint32_t mappedShifted = mappedCharacter(display, code, 1U);
    assert(!mapped || plain == mapped);
    assert(!mapped || !mappedShifted || shifted == mappedShifted);

    // Control, alt, and super change nothing
    assert(puglGetKeyCharacter(
             world, code, PUGL_MOD_CTRL | PUGL_MOD_ALT | PUGL_MOD_SUPER) ==
           plain);

    // Caps lock is only for the letters
    if (plain >= 'a' && plain <= 'z') {
      assert(shifted == plain - 'a' + 'A');
      assert(caps == shifted);
      ++nLetters;
    } else if (plain && plain < 0x80U) {
      assert(caps == plain);
    }

    nShifted += plain && shifted && plain != shifted;
  }

  printf("%u letters, %u keys with shift\n", nLetters, nShifted);
  assert(nLetters >= 26U);
  assert(nShifted >= 26U);

  // Keys that write nothing, or a control character
  const KeySym others[] = {XK_Return, XK_Escape, XK_Tab, XK_Left, XK_F1};
  for (unsigned i = 0U; i < sizeof(others) / sizeof(others[0]); ++i) {
    const KeyCode code = XKeysymToKeycode(display, others[i]);
    assert(!code || !puglGetKeyCharacter(world, code, 0U));
  }

  // Codes that no key has
  assert(!puglGetKeyCharacter(world, 0U, 0U));
  assert(!puglGetKeyCharacter(world, 7U, 0U));
  assert(!puglGetKeyCharacter(world, 256U, 0U));
  assert(!puglGetKeyCharacter(world, UINT32_MAX, 0U));

  puglFreeWorld(world);
  return 0;
}
