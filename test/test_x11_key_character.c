// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that what a key writes is what the X11 keyboard map says

#undef NDEBUG

#include <puglutil/test_utils.h>

#include <pugl/pugl.h>
#include <pugl/stub.h>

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

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  if (event->type == PUGL_KEY_PRESS) {
    *(PuglKeyEvent*)puglGetHandle(view) = event->key;
  }

  return PUGL_SUCCESS;
}

/// Send a key event to the view as the server would
static void
sendKey(PuglView* const view,
        const int       type,
        const uint32_t  keycode,
        const unsigned  state)
{
  PuglWorld* const world   = puglGetWorld(view);
  Display* const   display = (Display*)puglGetNativeWorld(world);

  XEvent event           = {0};
  event.xkey.type        = type;
  event.xkey.display     = display;
  event.xkey.window      = (Window)puglGetNativeView(view);
  event.xkey.root        = DefaultRootWindow(display);
  event.xkey.same_screen = True;
  event.xkey.keycode     = keycode;
  event.xkey.state       = state;

  XPutBackEvent(display, &event);
  puglUpdate(world, 0.0);
}

/// Press a key, and return the key of the event
static uint32_t
pressKey(PuglView* const view, const uint32_t keycode, const unsigned state)
{
  PuglKeyEvent* const last = (PuglKeyEvent*)puglGetHandle(view);
  last->keycode            = 0U;
  sendKey(view, KeyPress, keycode, state);
  assert(last->keycode == keycode);
  return last->key;
}

/// Let this connection know a change of the keyboard map
static void
refreshMapping(Display* const display)
{
  XEvent event = {0};
  while (XCheckTypedEvent(display, MappingNotify, &event)) {
    XRefreshKeyboardMapping(&event.xmapping);
  }
}

/// Set what a key writes without and with shift
static void
mapKey(Display* const display,
       const uint32_t keycode,
       const KeySym   plain,
       const KeySym   shifted)
{
  KeySym symbols[2] = {plain, shifted};
  XChangeKeyboardMapping(display, (int)keycode, 2, symbols, 1);
  XSync(display, False);
  refreshMapping(display);
}

/// Test that the layout is known before the first key event, and follows them
static void
testSecondLayout(PuglView* const view, const uint32_t keycode)
{
  PuglWorld* const world   = puglGetWorld(view);
  Display* const   display = (Display*)puglGetNativeWorld(world);

  // The third and fourth symbols are those of the second layout
  KeySym symbols[4] = {XK_a, XK_A, XK_eacute, XK_Eacute};
  XChangeKeyboardMapping(display, (int)keycode, 4, symbols, 1);
  XSync(display, False);
  refreshMapping(display);

  assert(puglGetKeyCharacter(world, keycode, 0U) == 'a');
  assert(pressKey(view, keycode, XkbBuildCoreState(0U, 1U)) == 0xE9U);
  assert(puglGetKeyCharacter(world, keycode, 0U) == 0xE9U);

  // An event without a key, as input methods make them, has no layout
  sendKey(view, KeyRelease, 0U, 0U);
  assert(puglGetKeyCharacter(world, keycode, 0U) == 0xE9U);

  assert(pressKey(view, keycode, 0U) == 'a');
  assert(puglGetKeyCharacter(world, keycode, 0U) == 'a');

  XkbStateRec state = {0};
  assert(XkbLockGroup(display, XkbUseCoreKbd, 1U));
  assert(!XkbGetState(display, XkbUseCoreKbd, &state));
  if (state.group == 1U) {
    PuglWorld* const other = puglNewWorld(PUGL_PROGRAM, 0U);
    assert(other);
    assert(puglGetKeyCharacter(other, keycode, 0U) == 0xE9U);
    puglFreeWorld(other);
  } else {
    printf("The server has one layout\n");
  }

  assert(XkbLockGroup(display, XkbUseCoreKbd, 0U));
  XSync(display, False);
}

/// Test characters that a US keyboard doesn't have, with a key that isn't used
static void
testOtherCharacters(PuglView* const view)
{
  PuglWorld* const world   = puglGetWorld(view);
  Display* const   display = (Display*)puglGetNativeWorld(world);

  uint32_t code = 255U;
  while (code > 8U &&
         XkbKeycodeToKeysym(display, (KeyCode)code, 0U, 0U) != NoSymbol) {
    --code;
  }

  if (code <= 8U) {
    printf("All keys are used\n");
    return;
  }

  // The locale of this process is "C", where the string of e acute isn't UTF-8
  mapKey(display, code, XK_eacute, XK_Eacute);
  assert(puglGetKeyCharacter(world, code, 0U) == 0xE9U);
  assert(puglGetKeyCharacter(world, code, PUGL_MOD_SHIFT) == 0xC9U);
  assert(pressKey(view, code, 0U) == 0xE9U);
  assert(pressKey(view, code, ShiftMask) == 0xE9U);
  assert(pressKey(view, code, LockMask) == 0xE9U);

  // Cyrillic ef
  mapKey(display, code, 0x01000444U, 0x01000424U);
  assert(puglGetKeyCharacter(world, code, 0U) == 0x0444U);
  assert(puglGetKeyCharacter(world, code, PUGL_MOD_SHIFT) == 0x0424U);
  assert(pressKey(view, code, 0U) == 0x0444U);
  assert(pressKey(view, code, LockMask) == 0x0444U);

  // The same with the older symbol that real layouts have needs the locale
  mapKey(display, code, XK_Cyrillic_ef, XK_Cyrillic_EF);
  assert(!puglGetKeyCharacter(world, code, 0U));
  assert(!pressKey(view, code, 0U));

  // A dead key writes nothing, although Xlib has a string for it
  mapKey(display, code, XK_dead_circumflex, XK_dead_diaeresis);
  assert(!puglGetKeyCharacter(world, code, 0U));
  assert(!puglGetKeyCharacter(world, code, PUGL_MOD_SHIFT));
  assert(!pressKey(view, code, 0U));

  testSecondLayout(view, code);

  mapKey(display, code, NoSymbol, NoSymbol);
  assert(!puglGetKeyCharacter(world, code, 0U));
}

int
main(int argc, char** argv)
{
  puglParseTestOptions(&argc, &argv);

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  assert(world);

  Display* const display = (Display*)puglGetNativeWorld(world);
  assert(display);

  PuglKeyEvent last = {PUGL_NOTHING, 0U, 0.0, 0.0, 0.0, 0.0, 0.0, 0U, 0U, 0U};

  PuglView* const view = puglNewView(world);
  assert(view);
  puglSetHandle(view, &last);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 128, 128));
  assert(!puglRealize(view));

  unsigned nLetters = 0U;
  unsigned nShifted = 0U;
  for (uint32_t code = 8U; code <= 255U; ++code) {
    const uint32_t plain   = puglGetKeyCharacter(world, code, 0U);
    const uint32_t shifted = puglGetKeyCharacter(world, code, PUGL_MOD_SHIFT);

    // Every ASCII character of the map is what the key writes
    const uint32_t mapped        = mappedCharacter(display, code, 0U);
    const uint32_t mappedShifted = mappedCharacter(display, code, 1U);
    assert(!mapped || plain == mapped);
    assert(!mapped || !mappedShifted || shifted == mappedShifted);

    // The others change nothing
    assert(puglGetKeyCharacter(world,
                               code,
                               PUGL_MOD_CTRL | PUGL_MOD_ALT | PUGL_MOD_SUPER |
                                 PUGL_MOD_CAPS_LOCK) == plain);

    // The key of an event is the character that it writes without modifiers
    if (plain > 0x20U && plain < 0x7FU) {
      const uint32_t key = pressKey(view, code, ShiftMask | LockMask);
      assert(key == plain || (key >= 0xE000U && key <= 0xF8FFU));
    }

    if (plain >= 'a' && plain <= 'z') {
      assert(shifted == plain - 'a' + 'A');
      ++nLetters;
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

  testOtherCharacters(view);

  puglFreeView(view);
  puglFreeWorld(world);
  return 0;
}
