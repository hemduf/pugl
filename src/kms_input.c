// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Input devices of the KMS platform, read with evdev.

  Touch screens, keyboards, and mice are found when the world is created, and
  when they are plugged in later (USB or Bluetooth), by watching /dev/input.
  Keyboards are translated with xkbcommon, using the keymap given by the usual
  XKB_DEFAULT_* environment variables.  Keyboards and mice are grabbed, so
  that a console on the same display doesn't receive their input as well.
*/

#include "kms.h"

#include "internal.h"
#include "types.h"

#include <pugl/pugl.h>

#include <linux/input.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

/// Directory where input device nodes appear
#define PUGL_KMS_INPUT_DIR "/dev/input"

/// Number of `unsigned long` needed for a bit array of `n` bits
#define PUGL_KMS_LONGS(n) \
  (((n) + (8U * sizeof(unsigned long)) - 1U) / (8U * sizeof(unsigned long)))

bool
puglKmsTestBit(const unsigned long* const bits, const unsigned bit)
{
  const unsigned width = 8U * (unsigned)sizeof(unsigned long);
  return (bits[bit / width] >> (bit % width)) & 1UL;
}

static double
eventTime(const struct input_event* const ev)
{
  return (double)ev->input_event_sec + ((double)ev->input_event_usec / 1e6);
}

/// Return the view that receives input, if it is ready for events
static PuglView*
inputView(const PuglWorld* const world)
{
  PuglView* const view = world->impl->activeView;

  return (view && view->stage >= PUGL_VIEW_STAGE_CONFIGURED) ? view : NULL;
}

// Keyboard

/// Return true if a key code is a keyboard key, not a button
static bool
isKeyboardKey(const unsigned code)
{
  return code < BTN_MISC || (code >= KEY_OK && code < BTN_DPAD_UP) ||
         (code > BTN_DPAD_RIGHT && code < BTN_TRIGGER_HAPPY);
}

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
  struct xkb_state* const state = keyboard->state;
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
      !(keyboard->baseState = xkb_state_new(keyboard->keymap))) {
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
  PuglKmsKeyboard* const    keyboard = &impl->keyboard;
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
static void
resetKeyboard(PuglWorld* const world)
{
  PuglWorldInternals* const impl     = world->impl;
  PuglKmsKeyboard* const    keyboard = &impl->keyboard;
  if (!keyboard->state) {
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
        if (isKeyboardKey(code) && puglKmsTestBit(keys, code)) {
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
  const int                 len   = keyText(&impl->keyboard, keycode, text, 8U);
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

static void
handleKey(PuglWorld* const world,
          const unsigned   code,
          const int        value,
          const double     time)
{
  PuglWorldInternals* const impl     = world->impl;
  PuglKmsKeyboard* const    keyboard = &impl->keyboard;
  const xkb_keycode_t       keycode  = code + 8U; // Like X11
  const bool                repeat   = value == 2;
  const bool                press    = value != 0;

  if (!keyboard->state ||
      (repeat && !xkb_keymap_key_repeats(keyboard->keymap, keycode))) {
    return;
  }

  PuglView* const view = inputView(world);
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
    if (press && inputView(world) == view) {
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

// Mouse

/**
   Send a crossing event if the pointer isn't yet in the active view.

   @return True if the view still receives input after the event is handled.
*/
static bool
enterView(PuglWorld* const world, PuglView* const view, const double time)
{
  PuglWorldInternals* const impl = world->impl;
  if (impl->pointerView == view) {
    return true;
  }

  const double x = impl->pointerX;
  const double y = impl->pointerY;

  impl->pointerView = view;

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.crossing  = (PuglCrossingEvent){PUGL_POINTER_IN,
                                        0U,
                                        time,
                                        x,
                                        y,
                                        x,
                                        y,
                                        keyboardMods(&impl->keyboard),
                                        PUGL_CROSSING_NORMAL};
  puglDispatchEvent(view, &event);
  return inputView(world) == view;
}

/// Send a crossing event if the pointer is in a view, and forget the view
static void
leavePointerView(PuglWorld* const world, const double time)
{
  PuglWorldInternals* const impl = world->impl;
  PuglView* const           view = impl->pointerView;
  if (!view) {
    return;
  }

  const double x = impl->pointerX;
  const double y = impl->pointerY;

  impl->pointerView = NULL;

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.crossing  = (PuglCrossingEvent){PUGL_POINTER_OUT,
                                        0U,
                                        time,
                                        x,
                                        y,
                                        x,
                                        y,
                                        keyboardMods(&impl->keyboard),
                                        PUGL_CROSSING_NORMAL};
  puglDispatchEvent(view, &event);
}

/// Show the cursor (of the active view) after the mouse is used
static void
showCursor(PuglWorld* const world, const PuglView* const view)
{
  puglKmsUpdateCursor(
    world, view ? view->impl->cursor : PUGL_CURSOR_ARROW, true);
}

/// Send the motion accumulated in a frame
static void
flushMotion(PuglWorld* const    world,
            PuglKmsInput* const input,
            const double        time)
{
  PuglWorldInternals* const impl = world->impl;
  if (!input->dx && !input->dy) {
    return;
  }

  // Move within the view (which covers the screen) in logical pixels
  PuglView* const view = inputView(world);
  const PuglArea  size =
    view ? puglKmsViewSize(view)
         : (PuglArea){(PuglSpan)impl->width, (PuglSpan)impl->height};
  const double maxX = size.width ? size.width - 1.0 : 0.0;
  const double maxY = size.height ? size.height - 1.0 : 0.0;

  impl->pointerX = fmin(fmax(impl->pointerX + input->dx, 0.0), maxX);
  impl->pointerY = fmin(fmax(impl->pointerY + input->dy, 0.0), maxY);
  input->dx      = 0;
  input->dy      = 0;

  showCursor(world, view);
  if (!view || !enterView(world, view, time)) {
    return;
  }

  const double x = impl->pointerX;
  const double y = impl->pointerY;

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.motion    = (PuglMotionEvent){
    PUGL_MOTION, 0U, time, x, y, x, y, keyboardMods(&impl->keyboard)};
  puglDispatchEvent(view, &event);
}

static void
handleButton(PuglWorld* const world,
             const unsigned   code,
             const int        value,
             const double     time)
{
  PuglWorldInternals* const impl = world->impl;
  PuglView* const           view = inputView(world);

  showCursor(world, view);
  if (!view || !enterView(world, view, time)) {
    return;
  }

  // BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, then the others, like Pugl's buttons
  const double x = impl->pointerX;
  const double y = impl->pointerY;

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.button    = (PuglButtonEvent){
    value ? PUGL_BUTTON_PRESS : PUGL_BUTTON_RELEASE,
    0U,
    time,
    x,
    y,
    x,
    y,
    keyboardMods(&impl->keyboard),
    code - BTN_LEFT,
  };

  puglDispatchEvent(view, &event);
}

static void
dispatchScroll(PuglWorld* const          world,
               PuglView* const           view,
               const double              time,
               const PuglScrollDirection direction,
               const double              dx,
               const double              dy)
{
  PuglWorldInternals* const impl = world->impl;
  const double              x    = impl->pointerX;
  const double              y    = impl->pointerY;

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.scroll    = (PuglScrollEvent){PUGL_SCROLL,
                                      0U,
                                      time,
                                      x,
                                      y,
                                      x,
                                      y,
                                      keyboardMods(&impl->keyboard),
                                      direction,
                                      dx,
                                      dy};

  puglDispatchEvent(view, &event);
}

/// Send the wheel motion accumulated in a frame
static void
flushWheel(PuglWorld* const world, PuglKmsInput* const input, const double time)
{
  const int wheelX = input->wheelX;
  const int wheelY = input->wheelY;

  input->wheelX = 0;
  input->wheelY = 0;

  PuglView* const view = inputView(world);
  if ((!wheelX && !wheelY) || !view) {
    return;
  }

  showCursor(world, view);
  if (!enterView(world, view, time)) {
    return;
  }

  // A positive REL_WHEEL value is a turn away from the user, which scrolls up
  if (wheelY) {
    dispatchScroll(world,
                   view,
                   time,
                   wheelY > 0 ? PUGL_SCROLL_UP : PUGL_SCROLL_DOWN,
                   0.0,
                   (double)wheelY);
  }

  if (wheelX && inputView(world) == view) {
    dispatchScroll(world,
                   view,
                   time,
                   wheelX > 0 ? PUGL_SCROLL_RIGHT : PUGL_SCROLL_LEFT,
                   (double)wheelX,
                   0.0);
  }
}

// Touch

static PuglPointerId
contactId(const PuglKmsInput* const input, const int trackingId)
{
  return ((PuglPointerId)(input->number + 1U) << 16U) |
         ((PuglPointerId)trackingId & 0xFFFFU);
}

static void
contactPosition(const PuglWorld* const    world,
                const PuglKmsInput* const input,
                const PuglKmsSlot* const  slot,
                double* const             x,
                double* const             y)
{
  const PuglWorldInternals* const impl = world->impl;

  const double nx = (double)(slot->x - input->minX) * impl->nativeWidth /
                    (double)(input->maxX - input->minX + 1);
  const double ny = (double)(slot->y - input->minY) * impl->nativeHeight /
                    (double)(input->maxY - input->minY + 1);

  puglKmsNativeToLogical(world, nx, ny, x, y);
}

static void
dispatchEmulatedMouse(PuglView* const     view,
                      const PuglEventType type,
                      const double        time,
                      const double        x,
                      const double        y)
{
  PuglEvent event = {{PUGL_NOTHING, 0U}};

  if (type == PUGL_BUTTON_PRESS || type == PUGL_BUTTON_RELEASE) {
    event.button = (PuglButtonEvent){type, 0U, time, x, y, x, y, 0U, 0U};
  } else if (type == PUGL_MOTION) {
    event.motion = (PuglMotionEvent){PUGL_MOTION, 0U, time, x, y, x, y, 0U};
  } else {
    event.crossing =
      (PuglCrossingEvent){type, 0U, time, x, y, x, y, 0U, PUGL_CROSSING_NORMAL};
  }

  puglDispatchEvent(view, &event);
}

/// Dispatch a contact change, with mouse events for the primary contact
static void
dispatchContact(PuglWorld* const    world,
                const PuglEventType type,
                const PuglPointerId id,
                const double        time,
                const double        x,
                const double        y)
{
  PuglWorldInternals* const impl = world->impl;

  if (type == PUGL_POINTER_DOWN) {
    if (!impl->numContacts++) {
      impl->primaryPointer = id;
    }
  }

  const bool primary = id == impl->primaryPointer;

  if (type == PUGL_POINTER_UP || type == PUGL_POINTER_CANCEL) {
    if (impl->numContacts) {
      --impl->numContacts;
    }

    if (primary) {
      impl->primaryPointer = PUGL_POINTER_ID_NONE;
    }
  }

  PuglView* const view = inputView(world);
  if (!view) {
    return;
  }

  if (type == PUGL_POINTER_DOWN) {
    // The mouse cursor is in the way of fingers
    puglKmsUpdateCursor(world, view->impl->cursor, false);
  }

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.pointer   = (PuglPointerEvent){
    type,
    0U,
    time,
    x,
    y,
    0U,
    id,
    PUGL_POINTER_TOUCH,
    primary ? (PuglPointerFlags)PUGL_POINTER_IS_PRIMARY : 0U,
    (double)NAN,
    (double)NAN,
    (double)NAN,
  };

  puglDispatchEvent(view, &event);

  if (primary && view == impl->activeView) {
    // Crossings only if the mouse pointer isn't already in the view
    const bool crossing = impl->pointerView != view;
    if (type == PUGL_POINTER_DOWN) {
      if (crossing) {
        dispatchEmulatedMouse(view, PUGL_POINTER_IN, time, x, y);
      }
      dispatchEmulatedMouse(view, PUGL_BUTTON_PRESS, time, x, y);
    } else if (type == PUGL_POINTER_MOVE) {
      dispatchEmulatedMouse(view, PUGL_MOTION, time, x, y);
    } else {
      dispatchEmulatedMouse(view, PUGL_BUTTON_RELEASE, time, x, y);
      if (crossing) {
        dispatchEmulatedMouse(view, PUGL_POINTER_OUT, time, x, y);
      }
    }
  }
}

/// Cancel every active contact of a touch device
static void
cancelContacts(PuglWorld* const world, PuglKmsInput* const input)
{
  const double time = puglGetTime(world);

  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    PuglKmsSlot* const slot = &input->slots[s];
    if (slot->lastId >= 0) {
      double x = 0.0;
      double y = 0.0;
      contactPosition(world, input, slot, &x, &y);
      const int id    = slot->lastId;
      slot->lastId    = -1;
      slot->ignoredId = id; // The finger may stay down, but is done here
      dispatchContact(
        world, PUGL_POINTER_CANCEL, contactId(input, id), time, x, y);
    }
  }
}

/// Return the index of a slot, or PUGL_KMS_MAX_SLOTS to ignore it
static unsigned
slotIndex(const int value)
{
  return (value < 0 || (unsigned)value >= PUGL_KMS_MAX_SLOTS)
           ? PUGL_KMS_MAX_SLOTS
           : (unsigned)value;
}

/// Set one multitouch axis of a slot
static void
setSlotValue(PuglKmsSlot* const slot, const unsigned code, const int value)
{
  switch (code) {
  case ABS_MT_TRACKING_ID:
    slot->trackingId = value;
    break;
  case ABS_MT_POSITION_X:
    slot->x     = value;
    slot->moved = true;
    break;
  case ABS_MT_POSITION_Y:
    slot->y     = value;
    slot->moved = true;
    break;
  default:
    break;
  }
}

/// Load the state of all slots and the current slot from the device
static void
loadTouchState(PuglKmsInput* const input)
{
  struct input_absinfo slotInfo = {0, 0, 0, 0, 0, 0};
  if (puglKmsIoctl(input->source.fd, EVIOCGABS(ABS_MT_SLOT), &slotInfo) < 0) {
    return;
  }

  input->numSlots = (slotInfo.maximum < 0) ? 1U
                    : ((unsigned)slotInfo.maximum >= PUGL_KMS_MAX_SLOTS)
                      ? PUGL_KMS_MAX_SLOTS
                      : (unsigned)slotInfo.maximum + 1U;

  input->slot = slotIndex(slotInfo.value);

  struct {
    uint32_t code;
    int32_t  values[PUGL_KMS_MAX_SLOTS];
  } request = {0, {0}};

  static const uint32_t codes[] = {
    ABS_MT_TRACKING_ID, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};

  for (unsigned c = 0U; c < 3U; ++c) {
    // The kernel fills only the slots the device has, so others stay empty
    request.code = codes[c];
    for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
      request.values[s] = (codes[c] == ABS_MT_TRACKING_ID) ? -1 : 0;
    }

    const size_t size =
      sizeof(request.code) + (input->numSlots * sizeof(request.values[0]));
    if (puglKmsIoctl(input->source.fd, EVIOCGMTSLOTS(size), &request) < 0) {
      continue;
    }

    for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
      PuglKmsSlot* const slot  = &input->slots[s];
      const int          value = s < input->numSlots ? request.values[s] : -1;
      setSlotValue(slot, codes[c], value);
    }
  }
}

/// Dispatch the changes of a complete touch frame (after SYN_REPORT)
static void
touchFrame(PuglWorld* const world, PuglKmsInput* const input, const double time)
{
  // Ended contacts first, so a reused slot reports up before down
  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    PuglKmsSlot* const slot = &input->slots[s];
    if (slot->lastId >= 0 && slot->trackingId != slot->lastId) {
      double x = 0.0;
      double y = 0.0;
      contactPosition(world, input, slot, &x, &y);

      // Update first, since the handler may cancel contacts by switching view
      const int id = slot->lastId;
      slot->lastId = -1;
      dispatchContact(world, PUGL_POINTER_UP, contactId(input, id), time, x, y);
    }
  }

  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    PuglKmsSlot* const slot  = &input->slots[s];
    const bool         moved = slot->moved;

    slot->moved = false;
    if (slot->trackingId != slot->ignoredId) {
      slot->ignoredId = -1; // The ignored contact has ended
    }

    if (slot->trackingId < 0 || slot->trackingId == slot->ignoredId) {
      continue;
    }

    double x = 0.0;
    double y = 0.0;
    contactPosition(world, input, slot, &x, &y);

    const PuglPointerId id = contactId(input, slot->trackingId);
    if (slot->trackingId != slot->lastId) {
      slot->lastId = slot->trackingId; // First, as for an ended contact
      dispatchContact(world, PUGL_POINTER_DOWN, id, time, x, y);
    } else if (moved) {
      dispatchContact(world, PUGL_POINTER_MOVE, id, time, x, y);
    }
  }
}

// Devices

/// Return the kinds of input a device is used as (and read touch axes)
static unsigned
classifyInput(const int fd, PuglKmsInput* const input)
{
  unsigned long        props[PUGL_KMS_LONGS(INPUT_PROP_CNT)] = {0U};
  unsigned long        evBits[PUGL_KMS_LONGS(EV_CNT)]        = {0U};
  unsigned long        keyBits[PUGL_KMS_LONGS(KEY_CNT)]      = {0U};
  unsigned long        relBits[PUGL_KMS_LONGS(REL_CNT)]      = {0U};
  unsigned long        absBits[PUGL_KMS_LONGS(ABS_CNT)]      = {0U};
  struct input_absinfo xInfo = {0, 0, 0, 0, 0, 0};
  struct input_absinfo yInfo = {0, 0, 0, 0, 0, 0};
  unsigned             kinds = 0U;

  if (puglKmsIoctl(fd, EVIOCGPROP(sizeof(props)), props) < 0 ||
      puglKmsIoctl(fd, EVIOCGBIT(0, sizeof(evBits)), evBits) < 0) {
    return 0U;
  }

  const bool hasKeys =
    puglKmsTestBit(evBits, EV_KEY) &&
    puglKmsIoctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits) >= 0;
  const bool hasRel =
    puglKmsTestBit(evBits, EV_REL) &&
    puglKmsIoctl(fd, EVIOCGBIT(EV_REL, sizeof(relBits)), relBits) >= 0;
  const bool hasAbs =
    puglKmsTestBit(evBits, EV_ABS) &&
    puglKmsIoctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) >= 0;

  // A touch screen (directly on the display) with multitouch slots
  if (hasAbs && puglKmsTestBit(props, INPUT_PROP_DIRECT) &&
      puglKmsTestBit(absBits, ABS_MT_SLOT) &&
      puglKmsTestBit(absBits, ABS_MT_TRACKING_ID) &&
      puglKmsTestBit(absBits, ABS_MT_POSITION_X) &&
      puglKmsTestBit(absBits, ABS_MT_POSITION_Y) &&
      puglKmsIoctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &xInfo) >= 0 &&
      puglKmsIoctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &yInfo) >= 0 &&
      xInfo.maximum > xInfo.minimum && yInfo.maximum > yInfo.minimum) {
    kinds |= PUGL_KMS_INPUT_TOUCH;
    input->minX = xInfo.minimum;
    input->maxX = xInfo.maximum;
    input->minY = yInfo.minimum;
    input->maxY = yInfo.maximum;
  }

  // A keyboard with letters (not just buttons, like a power key)
  if (hasKeys && puglKmsTestBit(keyBits, KEY_A) &&
      puglKmsTestBit(keyBits, KEY_Z) && puglKmsTestBit(keyBits, KEY_SPACE)) {
    kinds |= PUGL_KMS_INPUT_KEYBOARD;
  }

  // A mouse (or trackball, and so on) that moves relatively
  if (hasKeys && hasRel && puglKmsTestBit(relBits, REL_X) &&
      puglKmsTestBit(relBits, REL_Y) && puglKmsTestBit(keyBits, BTN_LEFT)) {
    kinds |= PUGL_KMS_INPUT_MOUSE;
  }

  return kinds;
}

static PuglKmsInput*
findInput(const PuglWorld* const world,
          const unsigned         number,
          size_t* const          index)
{
  const PuglWorldInternals* const impl = world->impl;
  for (size_t i = 0U; i < impl->numInputs; ++i) {
    if (impl->inputs[i]->number == number) {
      if (index) {
        *index = i;
      }
      return impl->inputs[i];
    }
  }

  return NULL;
}

/// Open an input device, if it is one that is used
static PuglKmsInput*
openInput(PuglWorld* const world, const unsigned number)
{
  char path[32] = {0};
  snprintf(path, sizeof(path), PUGL_KMS_INPUT_DIR "/event%u", number);

  // Writing is only for keyboard LEDs, so reading is enough
  int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      return NULL;
    }
  }

  PuglKmsInput* const input = (PuglKmsInput*)calloc(1, sizeof(PuglKmsInput));
  if (!input) {
    close(fd);
    return NULL;
  }

  input->source.type = PUGL_KMS_SOURCE_INPUT;
  input->source.fd   = fd;
  input->number      = number;
  input->kinds       = classifyInput(fd, input);
  if ((input->kinds & PUGL_KMS_INPUT_KEYBOARD) &&
      !initKeyboard(&world->impl->keyboard)) {
    input->kinds &= ~(unsigned)PUGL_KMS_INPUT_KEYBOARD;
  }

  if (!input->kinds) {
    close(fd);
    free(input);
    return NULL;
  }

  // Use the same clock as puglGetTime() for event times
  int clockId = CLOCK_MONOTONIC;
  puglKmsIoctl(fd, EVIOCSCLOCKID, &clockId);

  // Take keyboards and mice from any console on the display
  if (input->kinds & (PUGL_KMS_INPUT_KEYBOARD | PUGL_KMS_INPUT_MOUSE)) {
    puglKmsIoctl(fd, EVIOCGRAB, (void*)(uintptr_t)1U);
  }

  if (input->kinds & PUGL_KMS_INPUT_TOUCH) {
    input->numSlots = PUGL_KMS_MAX_SLOTS;
    for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
      input->slots[s].trackingId = -1;
      input->slots[s].lastId     = -1;
      input->slots[s].ignoredId  = -1;
    }

    // Start from the device's state, ignoring contacts that began before
    loadTouchState(input);
    for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
      input->slots[s].ignoredId = input->slots[s].trackingId;
      input->slots[s].moved     = false;
    }
  }

  return input;
}

static void
addInput(PuglWorld* const world, const unsigned number)
{
  PuglWorldInternals* const impl = world->impl;
  if (findInput(world, number, NULL)) {
    return;
  }

  PuglKmsInput* const input = openInput(world, number);
  if (!input) {
    return;
  }

  struct epoll_event   event  = {EPOLLIN, {.ptr = &input->source}};
  PuglKmsInput** const inputs = (PuglKmsInput**)realloc(
    impl->inputs, (impl->numInputs + 1U) * sizeof(PuglKmsInput*));
  if (inputs) {
    impl->inputs = inputs;
  }

  if (!inputs ||
      epoll_ctl(impl->native.pollFd, EPOLL_CTL_ADD, input->source.fd, &event)) {
    close(input->source.fd);
    free(input);
    return;
  }

  impl->inputs[impl->numInputs++] = input;
  if (input->kinds & PUGL_KMS_INPUT_MOUSE) {
    ++impl->numMice;
  }

  if (input->kinds & PUGL_KMS_INPUT_KEYBOARD) {
    resetKeyboard(world); // Sync with keys that are already down
  }
}

static void
closeInput(const PuglWorld* const world, PuglKmsInput* const input)
{
  struct epoll_event event = {EPOLLIN, {.ptr = &input->source}};

  epoll_ctl(
    world->impl->native.pollFd, EPOLL_CTL_DEL, input->source.fd, &event);
  close(input->source.fd);
  free(input);
}

/// Forget a device that was unplugged
static void
removeInput(PuglWorld* const world, PuglKmsInput* const input)
{
  PuglWorldInternals* const impl  = world->impl;
  size_t                    index = 0U;
  if (findInput(world, input->number, &index) != input) {
    return;
  }

  if (input->kinds & PUGL_KMS_INPUT_TOUCH) {
    cancelContacts(world, input);
  }

  const unsigned kinds = input->kinds;
  memmove(impl->inputs + index,
          impl->inputs + index + 1U,
          (impl->numInputs - index - 1U) * sizeof(PuglKmsInput*));
  --impl->numInputs;
  closeInput(world, input);

  if ((kinds & PUGL_KMS_INPUT_MOUSE) && !--impl->numMice) {
    // The last mouse is gone, so is its pointer
    leavePointerView(world, puglGetTime(world));
    puglKmsUpdateCursor(world, impl->cursor.shape, false);
  }

  if (kinds & PUGL_KMS_INPUT_KEYBOARD) {
    resetKeyboard(world); // Release the keys that were down on it
  }
}

/// Handle a complete frame of events from a device (at SYN_REPORT)
static void
inputFrame(PuglWorld* const world, PuglKmsInput* const input, const double time)
{
  if (input->kinds & PUGL_KMS_INPUT_TOUCH) {
    touchFrame(world, input, time);
  }

  if (input->kinds & PUGL_KMS_INPUT_MOUSE) {
    flushMotion(world, input, time);
    flushWheel(world, input, time);
  }
}

/// Resynchronize a device after events were dropped
static void
resyncInput(PuglWorld* const world, PuglKmsInput* const input)
{
  input->dropped = false;
  input->dx      = 0;
  input->dy      = 0;
  input->wheelX  = 0;
  input->wheelY  = 0;

  if (input->kinds & PUGL_KMS_INPUT_TOUCH) {
    loadTouchState(input);
    touchFrame(world, input, puglGetTime(world));
  }

  if (input->kinds & PUGL_KMS_INPUT_KEYBOARD) {
    resetKeyboard(world);
  }
}

static void
handleInputEvent(PuglWorld* const                world,
                 PuglKmsInput* const             input,
                 const struct input_event* const ev)
{
  const unsigned kinds = input->kinds;

  if (ev->type == EV_SYN) {
    if (ev->code == SYN_DROPPED) {
      input->dropped = true;
    } else if (ev->code == SYN_REPORT) {
      inputFrame(world, input, eventTime(ev));
    }
  } else if (ev->type == EV_KEY) {
    if ((kinds & PUGL_KMS_INPUT_MOUSE) && ev->code >= BTN_LEFT &&
        ev->code <= BTN_TASK) {
      flushMotion(world, input, eventTime(ev)); // Press where the pointer is
      handleButton(world, ev->code, ev->value, eventTime(ev));
    } else if ((kinds & PUGL_KMS_INPUT_KEYBOARD) && isKeyboardKey(ev->code)) {
      handleKey(world, ev->code, ev->value, eventTime(ev));
    }
  } else if (ev->type == EV_REL && (kinds & PUGL_KMS_INPUT_MOUSE)) {
    if (ev->code == REL_X) {
      input->dx += ev->value;
    } else if (ev->code == REL_Y) {
      input->dy += ev->value;
    } else if (ev->code == REL_WHEEL) {
      input->wheelY += ev->value;
    } else if (ev->code == REL_HWHEEL) {
      input->wheelX += ev->value;
    }
  } else if (ev->type == EV_ABS && (kinds & PUGL_KMS_INPUT_TOUCH)) {
    if (ev->code == ABS_MT_SLOT) {
      input->slot = slotIndex(ev->value);
    } else if (input->slot < PUGL_KMS_MAX_SLOTS) {
      setSlotValue(&input->slots[input->slot], ev->code, ev->value);
    }
  }
}

static void
handleDevice(PuglWorld* const world, PuglKmsInput* const input)
{
  struct input_event events[64];

  for (;;) {
    const ssize_t len = read(input->source.fd, events, sizeof(events));
    if (len < 0 && errno == ENODEV) {
      removeInput(world, input);
      return;
    }

    if (len < (ssize_t)sizeof(struct input_event)) {
      break;
    }

    const size_t count = (size_t)len / sizeof(struct input_event);
    for (size_t i = 0U; i < count; ++i) {
      const struct input_event* const ev = &events[i];

      if (input->dropped) {
        // Discard everything up to the next report, then resynchronize
        if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
          resyncInput(world, input);
        }
      } else {
        handleInputEvent(world, input, ev);
      }
    }
  }
}

/// Return the number of an input device node name like "event3"
static bool
parseEventNumber(const char* const name, unsigned* const number)
{
  if (strncmp(name, "event", 5U) || !name[5]) {
    return false;
  }

  char*               end   = NULL;
  const unsigned long value = strtoul(name + 5, &end, 10);
  if (*end || value > 0xFFFFU) {
    return false;
  }

  *number = (unsigned)value;
  return true;
}

static void
handleHotplug(PuglWorld* const world)
{
  // Events are aligned like inotify_event, and names are in the buffer
  union {
    struct inotify_event event;
    char                 bytes[4096];
  } buffer;

  for (;;) {
    const ssize_t len =
      read(world->impl->hotplug.fd, buffer.bytes, sizeof(buffer.bytes));
    if (len <= 0) {
      break;
    }

    for (ssize_t offset = 0; offset < len;) {
      struct inotify_event header;
      memcpy(&header, buffer.bytes + offset, sizeof(header));

      const char* const name   = buffer.bytes + offset + sizeof(header);
      unsigned          number = 0U;
      if (header.len && parseEventNumber(name, &number)) {
        addInput(world, number); // Also retried when permissions change
      }

      offset += (ssize_t)(sizeof(header) + header.len);
    }
  }
}

void
puglKmsOpenInputs(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;

  // Watch for new devices first, so none are missed while scanning
  impl->hotplug.type = PUGL_KMS_SOURCE_HOTPLUG;
  impl->hotplug.fd   = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (impl->hotplug.fd >= 0) {
    struct epoll_event event = {EPOLLIN, {.ptr = &impl->hotplug}};
    if (inotify_add_watch(
          impl->hotplug.fd, PUGL_KMS_INPUT_DIR, IN_CREATE | IN_ATTRIB) < 0 ||
        epoll_ctl(
          impl->native.pollFd, EPOLL_CTL_ADD, impl->hotplug.fd, &event)) {
      close(impl->hotplug.fd);
      impl->hotplug.fd = -1;
    }
  }

  DIR* const dir = opendir(PUGL_KMS_INPUT_DIR);
  if (dir) {
    for (const struct dirent* entry = readdir(dir); entry;
         entry                      = readdir(dir)) {
      unsigned number = 0U;
      if (parseEventNumber(entry->d_name, &number)) {
        addInput(world, number);
      }
    }

    closedir(dir);
  }

  // Start with the pointer in the centre
  impl->pointerX = floor(impl->width / 2.0);
  impl->pointerY = floor(impl->height / 2.0);
}

void
puglKmsCloseInputs(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;

  for (size_t i = 0U; i < impl->numInputs; ++i) {
    closeInput(world, impl->inputs[i]);
  }

  if (impl->hotplug.fd >= 0) {
    close(impl->hotplug.fd);
  }

  free(impl->inputs);
  freeKeyboard(&impl->keyboard);
  impl->inputs     = NULL;
  impl->numInputs  = 0U;
  impl->numMice    = 0U;
  impl->hotplug.fd = -1;
}

void
puglKmsHandleInput(PuglWorld* const world, PuglKmsSource* const source)
{
  if (source->type == PUGL_KMS_SOURCE_HOTPLUG) {
    handleHotplug(world);
  } else {
    // The source is the first member of its device, so they share an address
    handleDevice(world, (PuglKmsInput*)source);
  }
}

void
puglKmsLeaveView(PuglWorld* const world, PuglView* const view)
{
  PuglWorldInternals* const impl = world->impl;

  // Contacts on the view will never end there
  for (size_t i = 0U; i < impl->numInputs; ++i) {
    if (impl->inputs[i]->kinds & PUGL_KMS_INPUT_TOUCH) {
      cancelContacts(world, impl->inputs[i]);
    }
  }

  if (impl->pointerView == view) {
    leavePointerView(world, puglGetTime(world));
  }
}
