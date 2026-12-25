// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests what the keys write on several keyboard layouts on Win32

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <windows.h>

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  uint32_t keycode;
  uint32_t plain;
  uint32_t shifted;
  uint32_t altGr;
} PuglTestKey;

typedef struct {
  const char* name;
  PuglTestKey keys[6];
} PuglTestLayout;

static const PuglTestLayout layouts[] = {
  // US: 1, A, /, =, `, and ;
  {"00000409",
   {{0x02U, '1', '!', 0U},
    {0x1EU, 'a', 'A', 0U},
    {0x35U, '/', '?', 0U},
    {0x0DU, '=', '+', 0U},
    {0x29U, '`', '~', 0U},
    {0x27U, ';', ':', 0U}}},
  // French: &, e acute, the dead circumflex, u grave, a in the place of Q, :
  {"0000040c",
   {{0x02U, '&', '1', 0U},
    {0x03U, 0xE9U, '2', 0U},
    {0x1AU, 0U, 0U, 0U},
    {0x28U, 0xF9U, '%', 0U},
    {0x10U, 'a', 'A', 0U},
    {0x34U, ':', '/', 0U}}},
  // German: 7, sharp s, o umlaut, Z in the place of Y, Q with @, and -
  {"00000407",
   {{0x08U, '7', '/', '{'},
    {0x0CU, 0xDFU, '?', '\\'},
    {0x27U, 0xF6U, 0xD6U, 0U},
    {0x15U, 'z', 'Z', 0U},
    {0x10U, 'q', 'Q', '@'},
    {0x35U, '-', '_', 0U}}},
  // Russian: ef in the place of A, yu in the place of the period, and .
  {"00000419",
   {{0x1EU, 0x0444U, 0x0424U, 0U},
    {0x34U, 0x044EU, 0x042EU, 0U},
    {0x35U, '.', ',', 0U},
    {0x02U, '1', '!', 0U},
    {0x03U, '2', '"', 0U},
    {0x2EU, 0x0441U, 0x0421U, 0U}}},
};

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  if (event->type == PUGL_KEY_PRESS) {
    *(PuglKeyEvent*)puglGetHandle(view) = event->key;
  }

  return PUGL_SUCCESS;
}

/// Press a dead key, or the key after it
static int
typeKey(const uint32_t keycode, wchar_t* const buf)
{
  BYTE state[256] = {0U};

  return ToUnicode(
    MapVirtualKey(keycode, MAPVK_VSC_TO_VK), keycode, state, buf, 4, 0U);
}

/// Send the press of a key to the view as Windows would, and return its key
static uint32_t
pressKey(PuglView* const view, const uint32_t keycode)
{
  PuglKeyEvent* const last = (PuglKeyEvent*)puglGetHandle(view);
  last->keycode            = 0U;

  SendMessageW((HWND)puglGetNativeView(view),
               WM_KEYDOWN,
               MapVirtualKey(keycode, MAPVK_VSC_TO_VK),
               (LPARAM)((keycode << 16U) | 1U));

  assert(last->keycode == keycode);
  return last->key;
}

/// Test that a dead key that waits for the next key changes nothing
static void
testDeadKey(PuglWorld* const world, PuglView* const view)
{
  static const uint32_t circumflex = 0x1AU;
  static const uint32_t a          = 0x10U;
  static const uint32_t ampersand  = 0x02U;

  wchar_t buf[5] = {0};

  // A world that has not read the layout can't tell until the accent is typed
  assert(typeKey(circumflex, buf) == -1);
  assert(!puglGetKeyCharacter(world, a, 0U));
  assert(typeKey(a, buf) == 1 && buf[0] == 0xE2U);
  assert(puglGetKeyCharacter(world, a, 0U) == 'a');

  // Then an accent makes no difference, and is still there for the next key
  assert(typeKey(circumflex, buf) == -1);
  assert(puglGetKeyCharacter(world, a, 0U) == 'a');
  assert(puglGetKeyCharacter(world, ampersand, 0U) == '&');
  assert(puglGetKeyCharacter(world, ampersand, PUGL_MOD_SHIFT) == '1');
  assert(!puglGetKeyCharacter(world, circumflex, 0U));
  assert(pressKey(view, a) == 'a');
  assert(pressKey(view, ampersand) == '&');
  assert(pressKey(view, 0x1CU) == PUGL_KEY_ENTER);
  assert(typeKey(a, buf) == 1 && buf[0] == 0xE2U);
}

static bool
isLoaded(const HKL layout)
{
  HKL       loaded[64];
  const int count = GetKeyboardLayoutList(64, loaded);
  for (int i = 0; i < count; ++i) {
    if (loaded[i] == layout) {
      return true;
    }
  }

  return false;
}

static void
testLayout(PuglWorld* const            world,
           PuglView* const             view,
           const PuglTestLayout* const layout)
{
  for (size_t i = 0U; i < sizeof(layout->keys) / sizeof(layout->keys[0]); ++i) {
    const PuglTestKey* const key     = &layout->keys[i];
    const uint32_t           keycode = key->keycode;

    const uint32_t plain = puglGetKeyCharacter(world, keycode, 0U);
    const uint32_t shifted =
      puglGetKeyCharacter(world, keycode, PUGL_MOD_SHIFT);
    const uint32_t altGr = puglGetKeyCharacter(world, keycode, PUGL_MOD_ALT);
    printf("%s key %02X: %04X %04X %04X\n",
           layout->name,
           keycode,
           plain,
           shifted,
           altGr);

    assert(plain == key->plain);
    assert(shifted == key->shifted);
    assert(!key->altGr || altGr == key->altGr);

    // The others change nothing, and neither does the state of the
    // keyboard or a dead key that was asked for before
    assert(puglGetKeyCharacter(world,
                               keycode,
                               PUGL_MOD_CTRL | PUGL_MOD_SUPER |
                                 PUGL_MOD_CAPS_LOCK) == plain);
    assert(pressKey(view, keycode) == plain);
  }
}

int
main(void)
{
  PuglKeyEvent last = {PUGL_NOTHING, 0U, 0.0, 0.0, 0.0, 0.0, 0.0, 0U, 0U, 0U};

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  assert(world);
  assert(!puglSetWorldString(world, PUGL_CLASS_NAME, "PuglWinKeyCharacter"));

  PuglView* const view = puglNewView(world);
  assert(view);
  puglSetHandle(view, &last);
  assert(!puglSetBackend(view, puglStubBackend()));
  assert(!puglSetEventFunc(view, onEvent));
  assert(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 128, 128));
  assert(!puglRealize(view));

  // The layouts are only for this thread, and are unloaded if this loads them
  const HKL original = GetKeyboardLayout(0);
  unsigned  nTested  = 0U;
  for (size_t i = 0U; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
    HKL       before[64];
    const int nBefore = GetKeyboardLayoutList(64, before);
    const HKL layout  = LoadKeyboardLayoutA(layouts[i].name, KLF_NOTELLSHELL);
    if (!layout) {
      printf("%s is not installed\n", layouts[i].name);
      continue;
    }

    bool wasLoaded = false;
    for (int l = 0; l < nBefore && !wasLoaded; ++l) {
      wasLoaded = before[l] == layout;
    }

    assert(ActivateKeyboardLayout(layout, 0U));
    if (GetKeyboardLayout(0) == layout) {
      if (!strcmp(layouts[i].name, "0000040c")) {
        testDeadKey(world, view);
      }

      testLayout(world, view, &layouts[i]);
      ++nTested;
    }

    ActivateKeyboardLayout(original, 0U);
    if (!wasLoaded && isLoaded(layout)) {
      UnloadKeyboardLayout(layout);
    }
  }

  // Keys that write nothing, or a control character, and codes without a key
  assert(!puglGetKeyCharacter(world, 0x01U, 0U)); // Escape
  assert(!puglGetKeyCharacter(world, 0x1CU, 0U)); // Enter
  assert(!puglGetKeyCharacter(world, 0x0FU, 0U)); // Tab
  assert(!puglGetKeyCharacter(world, 0x2AU, 0U)); // Shift
  assert(!puglGetKeyCharacter(world, 0x3BU, 0U)); // F1
  assert(!puglGetKeyCharacter(world, 0x4BU, 0U)); // Left
  assert(!puglGetKeyCharacter(world, 0x00U, 0U));
  assert(!puglGetKeyCharacter(world, 0x100U, 0U));
  assert(!puglGetKeyCharacter(world, UINT32_MAX, 0U));
  assert(puglGetKeyCharacter(world, 0x39U, 0U) == ' ');

  puglFreeView(view);
  puglFreeWorld(world);

  // Windows loads no layout in a session without a desktop
  return nTested ? 0 : 77;
}
