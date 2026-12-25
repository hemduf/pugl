// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Keyboards of the KMS platform, translated with xkbcommon.

  The keymap is given by the usual XKB_DEFAULT_* environment variables, and is
  loaded the first time a keyboard is found.  Dead keys follow the compose
  sequences of the locale.  All keyboards share one state, like a seat.

  A build without xkbcommon uses kms_keyboard_none.c instead, which ignores
  keyboards.
*/

#include "kms.h"

#include "internal.h"
#include "types.h"

#include <pugl/pugl.h>

#include <linux/input.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/// Keyboard state shared by all keyboards (like a seat)
struct PuglKmsKeyboardImpl {
  struct xkb_context*       context;
  struct xkb_keymap*        keymap;
  struct xkb_state*         state;     ///< Full state, for text
  struct xkb_state*         baseState; ///< Without Shift/Lock/Control, for keys
  struct xkb_state*         charState; ///< For puglKmsKeyCharacter()
  struct xkb_compose_table* composeTable;
  struct xkb_compose_state* compose;
  uint32_t                  shift; ///< Modifier indices
  uint32_t                  lock;
  uint32_t                  control;
  uint32_t                  alt;
  uint32_t                  num;
  uint32_t                  super;
  unsigned                  leds;   ///< Bitwise OR of (1 << LED_*) shown
  bool                      failed; ///< No keymap could be loaded
};

static bool
modIsActive(struct xkb_state* const state, const xkb_mod_index_t index)
{
  return index != XKB_MOD_INVALID &&
         xkb_state_mod_index_is_active(state, index, XKB_STATE_MODS_EFFECTIVE) >
           0;
}

/// Return the current keyboard modifiers
static PuglMods
keyboardMods(const PuglKmsKeyboard* const keyboard)
{
  struct xkb_state* const state = keyboard ? keyboard->state : NULL;
  if (!state) {
    return 0U;
  }

  return (modIsActive(state, keyboard->shift) ? PUGL_MOD_SHIFT : 0U) |
         (modIsActive(state, keyboard->control) ? PUGL_MOD_CTRL : 0U) |
         (modIsActive(state, keyboard->alt) ? PUGL_MOD_ALT : 0U) |
         (modIsActive(state, keyboard->super) ? PUGL_MOD_SUPER : 0U) |
         (modIsActive(state, keyboard->num) ? PUGL_MOD_NUM_LOCK : 0U) |
         ((xkb_state_led_name_is_active(state, XKB_LED_NAME_SCROLL) > 0)
            ? PUGL_MOD_SCROLL_LOCK
            : 0U) |
         (modIsActive(state, keyboard->lock) ? PUGL_MOD_CAPS_LOCK : 0U);
}

/// Return the locale whose compose sequences are used
static const char*
composeLocale(void)
{
  static const char* const vars[] = {"LC_ALL", "LC_CTYPE", "LANG"};

  for (unsigned i = 0U; i < 3U; ++i) {
    const char* const value = getenv(vars[i]);
    if (value && value[0]) {
      if (!strcmp(value, "C") || !strcmp(value, "POSIX")) {
        break;
      }

      return value;
    }
  }

  return "en_US.UTF-8"; // The usual sequences, rather than none at all
}

static void
freeKeyboard(PuglKmsKeyboard* const keyboard)
{
  xkb_compose_state_unref(keyboard->compose);
  xkb_compose_table_unref(keyboard->composeTable);
  xkb_state_unref(keyboard->charState);
  xkb_state_unref(keyboard->baseState);
  xkb_state_unref(keyboard->state);
  xkb_keymap_unref(keyboard->keymap);
  xkb_context_unref(keyboard->context);
  memset(keyboard, 0, sizeof(PuglKmsKeyboard));
}

/// Load the keymap, once, the first time a keyboard is found
static bool
initKeyboard(PuglKmsKeyboard* const keyboard)
{
  if (keyboard->keymap || keyboard->failed) {
    return !keyboard->failed;
  }

  // The rules, layout, and so on, come from XKB_DEFAULT_* variables
  if (!(keyboard->context = xkb_context_new(XKB_CONTEXT_NO_FLAGS)) ||
      !(keyboard->keymap = xkb_keymap_new_from_names(
          keyboard->context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS)) ||
      !(keyboard->state = xkb_state_new(keyboard->keymap)) ||
      !(keyboard->baseState = xkb_state_new(keyboard->keymap)) ||
      !(keyboard->charState = xkb_state_new(keyboard->keymap))) {
    freeKeyboard(keyboard);
    keyboard->failed = true;
    return false;
  }

  struct xkb_keymap* const keymap = keyboard->keymap;
  keyboard->shift   = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
  keyboard->lock    = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CAPS);
  keyboard->control = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
  keyboard->alt     = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_ALT);
  keyboard->num     = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_NUM);
  keyboard->super   = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_LOGO);

  // Compose sequences (for dead keys) are optional
  keyboard->composeTable = xkb_compose_table_new_from_locale(
    keyboard->context, composeLocale(), XKB_COMPOSE_COMPILE_NO_FLAGS);
  if (keyboard->composeTable) {
    keyboard->compose =
      xkb_compose_state_new(keyboard->composeTable, XKB_COMPOSE_STATE_NO_FLAGS);
  }

  return true;
}

static xkb_mod_mask_t
modMask(const xkb_mod_index_t index)
{
  return (index == XKB_MOD_INVALID) ? 0U : (1U << index);
}

/// Update the state used to find unshifted keys from the full state
static void
syncBaseState(const PuglKmsKeyboard* const keyboard)
{
  struct xkb_state* const state   = keyboard->state;
  const xkb_mod_mask_t    ignored = modMask(keyboard->shift) |
                                    modMask(keyboard->lock) |
                                    modMask(keyboard->control);

  xkb_state_update_mask(
    keyboard->baseState,
    xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED) & ~ignored,
    xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED) & ~ignored,
    xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED) & ~ignored,
    xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_DEPRESSED),
    xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_LATCHED),
    xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_LOCKED));
}

/// Show the lock states on the LEDs of every keyboard
static void
updateLeds(PuglWorld* const world)
{
  PuglWorldInternals* const impl     = world->impl;
  PuglKmsKeyboard* const    keyboard = impl->keyboard;
  struct xkb_state* const   state    = keyboard->state;

  const bool caps = xkb_state_led_name_is_active(state, XKB_LED_NAME_CAPS) > 0;
  const bool num  = xkb_state_led_name_is_active(state, XKB_LED_NAME_NUM) > 0;
  const bool scroll =
    xkb_state_led_name_is_active(state, XKB_LED_NAME_SCROLL) > 0;

  const unsigned leds = (caps ? (1U << LED_CAPSL) : 0U) |
                        (num ? (1U << LED_NUML) : 0U) |
                        (scroll ? (1U << LED_SCROLLL) : 0U);
  if (leds == keyboard->leds) {
    return;
  }

  keyboard->leds = leds;

  const struct input_event events[] = {
    {{0, 0}, EV_LED, LED_CAPSL, caps},
    {{0, 0}, EV_LED, LED_NUML, num},
    {{0, 0}, EV_LED, LED_SCROLLL, scroll},
    {{0, 0}, EV_SYN, SYN_REPORT, 0},
  };

  for (size_t i = 0U; i < impl->numInputs; ++i) {
    if (impl->inputs[i]->kinds & PUGL_KMS_INPUT_KEYBOARD) {
      if (write(impl->inputs[i]->source.fd, events, sizeof(events)) < 0) {
        // Read-only device, LEDs simply stay as they are
      }
    }
  }
}

/**
   Rebuild the keyboard state from the keys that are down now.

   This is used when events were lost, or a keyboard was removed, so that keys
   (especially modifiers) don't stay stuck down.
*/
void
puglKmsResetKeyboard(PuglWorld* const world)
{
  PuglWorldInternals* const impl     = world->impl;
  PuglKmsKeyboard* const    keyboard = impl->keyboard;
  if (!keyboard || !keyboard->state) {
    return;
  }

  struct xkb_state* const state = xkb_state_new(keyboard->keymap);
  if (!state) {
    return;
  }

  // Keep the lock states, like Caps Lock
  xkb_state_update_mask(
    state,
    0U,
    0U,
    xkb_state_serialize_mods(keyboard->state, XKB_STATE_MODS_LOCKED),
    0U,
    0U,
    xkb_state_serialize_layout(keyboard->state, XKB_STATE_LAYOUT_LOCKED));

  for (size_t i = 0U; i < impl->numInputs; ++i) {
    const PuglKmsInput* const input                         = impl->inputs[i];
    unsigned long             keys[PUGL_KMS_LONGS(KEY_CNT)] = {0U};
    if ((input->kinds & PUGL_KMS_INPUT_KEYBOARD) &&
        puglKmsIoctl(input->source.fd, EVIOCGKEY(sizeof(keys)), keys) >= 0) {
      for (unsigned code = 0U; code < KEY_CNT; ++code) {
        if (puglKmsIsKeyboardKey(code) && puglKmsTestBit(keys, code)) {
          xkb_state_update_key(state, code + 8U, XKB_KEY_DOWN);
        }
      }
    }
  }

  xkb_state_unref(keyboard->state);
  keyboard->state = state;
  if (keyboard->compose) {
    xkb_compose_state_reset(keyboard->compose);
  }

  syncBaseState(keyboard);
  updateLeds(world);
}

static PuglKey
keyInRange(const xkb_keysym_t sym,
           const xkb_keysym_t min,
           const xkb_keysym_t max,
           const PuglKey      base)
{
  return (sym >= min && sym <= max) ? (PuglKey)(base + (sym - min))
                                    : PUGL_KEY_NONE;
}

static PuglKey
keySymToSpecial(const xkb_keysym_t sym)
{
  PuglKey key = PUGL_KEY_NONE;
  if ((key = keyInRange(sym, XKB_KEY_F1, XKB_KEY_F12, PUGL_KEY_F1)) ||
      (key = keyInRange(sym, XKB_KEY_Page_Up, XKB_KEY_End, PUGL_KEY_PAGE_UP)) ||
      (key = keyInRange(sym, XKB_KEY_Home, XKB_KEY_Down, PUGL_KEY_HOME)) ||
      (key = keyInRange(
         sym, XKB_KEY_Shift_L, XKB_KEY_Control_R, PUGL_KEY_SHIFT_L)) ||
      (key = keyInRange(sym, XKB_KEY_Alt_L, XKB_KEY_Super_R, PUGL_KEY_ALT_L)) ||
      (key = keyInRange(
         sym, XKB_KEY_KP_Home, XKB_KEY_KP_Down, PUGL_KEY_PAD_HOME)) ||
      (key = keyInRange(sym, XKB_KEY_KP_0, XKB_KEY_KP_9, PUGL_KEY_PAD_0)) ||
      (key = keyInRange(
         sym, XKB_KEY_KP_Begin, XKB_KEY_KP_Delete, PUGL_KEY_PAD_CLEAR)) ||
      (key = keyInRange(
         sym, XKB_KEY_KP_Multiply, XKB_KEY_KP_Divide, PUGL_KEY_PAD_MULTIPLY))) {
    return key;
  }

  // clang-format off
  switch (sym) {
  case XKB_KEY_ISO_Level3_Shift: return PUGL_KEY_ALT_R;
  case XKB_KEY_Pause:            return PUGL_KEY_PAUSE;
  case XKB_KEY_Scroll_Lock:      return PUGL_KEY_SCROLL_LOCK;
  case XKB_KEY_Print:            return PUGL_KEY_PRINT_SCREEN;
  case XKB_KEY_Insert:           return PUGL_KEY_INSERT;
  case XKB_KEY_Menu:             return PUGL_KEY_MENU;
  case XKB_KEY_Num_Lock:         return PUGL_KEY_NUM_LOCK;
  case XKB_KEY_KP_Enter:         return PUGL_KEY_PAD_ENTER;
  case XKB_KEY_KP_Page_Up:       return PUGL_KEY_PAD_PAGE_UP;
  case XKB_KEY_KP_Page_Down:     return PUGL_KEY_PAD_PAGE_DOWN;
  case XKB_KEY_KP_End:           return PUGL_KEY_PAD_END;
  case XKB_KEY_KP_Equal:         return PUGL_KEY_PAD_EQUAL;
  case XKB_KEY_Caps_Lock:        return PUGL_KEY_CAPS_LOCK;
  default: break;
  }
  // clang-format on

  return PUGL_KEY_NONE;
}

/// Return the text a key press enters, after compose sequences
static int
keyText(PuglKmsKeyboard* const keyboard,
        const xkb_keycode_t    keycode,
        char* const            text,
        const size_t           size)
{
  struct xkb_compose_state* const compose = keyboard->compose;
  const xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->state, keycode);

  if (compose &&
      xkb_compose_state_feed(compose, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
    const enum xkb_compose_status status =
      xkb_compose_state_get_status(compose);

    if (status == XKB_COMPOSE_COMPOSING) {
      return 0;
    }

    if (status == XKB_COMPOSE_COMPOSED) {
      const int len = xkb_compose_state_get_utf8(compose, text, size);
      xkb_compose_state_reset(compose);
      return len;
    }

    if (status == XKB_COMPOSE_CANCELLED) {
      xkb_compose_state_reset(compose);
      return 0;
    }
  }

  return xkb_state_key_get_utf8(keyboard->state, keycode, text, size);
}

static void
dispatchText(PuglWorld* const    world,
             PuglView* const     view,
             const xkb_keycode_t keycode,
             const double        time,
             const PuglMods      mods)
{
  PuglWorldInternals* const impl    = world->impl;
  char                      text[8] = {0};
  const int                 len   = keyText(impl->keyboard, keycode, text, 8U);
  const uint8_t             first = (uint8_t)text[0];
  const double              x     = impl->pointerX;
  const double              y     = impl->pointerY;

  // Only printable text, not control characters (like with Control)
  if (len <= 0 || len >= 8 || first < 0x20U || first == 0x7FU) {
    return;
  }

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.text      = (PuglTextEvent){PUGL_TEXT,
                                    0U,
                                    time,
                                    x,
                                    y,
                                    x,
                                    y,
                                    mods,
                                    keycode,
                                    puglDecodeUTF8((const uint8_t*)text),
                                    {0}};

  memcpy(event.text.string, text, sizeof(text));
  puglDispatchEvent(view, &event);
}

void
puglKmsHandleKey(PuglWorld* const world,
                 const unsigned   code,
                 const int        value,
                 const double     time)
{
  PuglWorldInternals* const impl     = world->impl;
  PuglKmsKeyboard* const    keyboard = impl->keyboard;
  const xkb_keycode_t       keycode  = code + 8U; // Like X11
  const bool                repeat   = value == 2;
  const bool                press    = value != 0;

  if (!keyboard || !keyboard->state ||
      (repeat && !xkb_keymap_key_repeats(keyboard->keymap, keycode))) {
    return;
  }

  PuglView* const view = puglKmsInputView(world);
  if (view && view->impl->hasFocus &&
      !(repeat && view->hints[PUGL_IGNORE_KEY_REPEAT])) {
    // Like X11, the state is from before the event, without the key itself
    const xkb_keysym_t sym =
      xkb_state_key_get_one_sym(keyboard->baseState, keycode);
    const PuglKey  special = keySymToSpecial(sym);
    const PuglMods mods    = keyboardMods(keyboard);
    const double   x       = impl->pointerX;
    const double   y       = impl->pointerY;

    PuglEvent event = {{PUGL_NOTHING, 0U}};
    event.key       = (PuglKeyEvent){
      press ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE,
      0U,
      time,
      x,
      y,
      x,
      y,
      special ? puglFilterMods(mods, special) : mods,
      keycode,
      special ? (uint32_t)special : xkb_keysym_to_utf32(sym),
    };

    puglDispatchEvent(view, &event);
    if (press && puglKmsInputView(world) == view) {
      dispatchText(world, view, keycode, time, mods);
    }
  }

  if (!repeat) {
    xkb_state_update_key(
      keyboard->state, keycode, press ? XKB_KEY_DOWN : XKB_KEY_UP);
    syncBaseState(keyboard);
    updateLeds(world);
  }
}

bool
puglKmsInitKeyboard(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;
  if (!impl->keyboard) {
    impl->keyboard = (PuglKmsKeyboard*)calloc(1, sizeof(PuglKmsKeyboard));
    if (!impl->keyboard) {
      return false;
    }
  }

  return initKeyboard(impl->keyboard);
}

void
puglKmsFreeKeyboard(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;
  if (impl->keyboard) {
    freeKeyboard(impl->keyboard);
    free(impl->keyboard);
    impl->keyboard = NULL;
  }
}

PuglMods
puglKmsKeyboardMods(const PuglWorld* const world)
{
  return keyboardMods(world->impl->keyboard);
}

uint32_t
puglKmsKeyCharacter(const PuglWorld* const world,
                    const uint32_t         keycode,
                    const PuglMods         mods)
{
  const PuglKmsKeyboard* const keyboard = world->impl->keyboard;
  if (!keyboard || !keyboard->charState) {
    return 0U;
  }

  xkb_state_update_mask(
    keyboard->charState,
    ((mods & PUGL_MOD_SHIFT) ? modMask(keyboard->shift) : 0U),
    0U,
    ((mods & PUGL_MOD_CAPS_LOCK) ? modMask(keyboard->lock) : 0U),
    0U,
    0U,
    xkb_state_serialize_layout(keyboard->state, XKB_STATE_LAYOUT_EFFECTIVE));

  return xkb_state_key_get_utf32(keyboard->charState, keycode);
}
