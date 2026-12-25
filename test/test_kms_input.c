// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Tests keyboard and mouse input of the KMS platform with virtual devices.

  This creates a keyboard and a mouse with uinput after the world, so they are
  found by hot-plugging, sends events from them, and checks the events that the
  view receives, with a French layout to check keymaps and dead keys.  Then it
  removes the devices while a modifier is held, which must release it.

  When the platform is built without a keyboard (PUGL_TEST_KMS_KEYBOARD is 0),
  the keyboard must be ignored instead: it isn't grabbed or kept open, its keys
  send no events, and the mouse works as with a keyboard.

  Creating devices needs write access to /dev/uinput (usually only root), so
  the test is skipped without it.
*/

#undef NDEBUG

#define _POSIX_C_SOURCE 200809L

#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <linux/input.h>
#include <linux/uinput.h>

#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#ifndef PUGL_TEST_KMS_KEYBOARD
#  define PUGL_TEST_KMS_KEYBOARD 1
#endif

#define MAX_EVENTS 64U

typedef struct {
  PuglWorld* world;
  PuglView*  view;
  PuglEvent  events[MAX_EVENTS];
  size_t     numEvents;
} PuglTest;

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglTest* const test = (PuglTest*)puglGetHandle(view);

  switch (event->type) {
  case PUGL_KEY_PRESS:
  case PUGL_KEY_RELEASE:
  case PUGL_TEXT:
  case PUGL_POINTER_IN:
  case PUGL_POINTER_OUT:
  case PUGL_BUTTON_PRESS:
  case PUGL_BUTTON_RELEASE:
  case PUGL_MOTION:
  case PUGL_SCROLL:
    assert(test->numEvents < MAX_EVENTS);
    test->events[test->numEvents++] = *event;
    break;
  default:
    break;
  }

  return PUGL_SUCCESS;
}

static int
createDevice(const char* const name, const bool keyboard)
{
  const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return -1;
  }

  ioctl(fd, UI_SET_EVBIT, EV_SYN);
  ioctl(fd, UI_SET_EVBIT, EV_KEY);
  if (keyboard) {
    for (int key = KEY_ESC; key <= KEY_MICMUTE; ++key) {
      ioctl(fd, UI_SET_KEYBIT, key);
    }
  } else {
    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_RELBIT, REL_X);
    ioctl(fd, UI_SET_RELBIT, REL_Y);
    ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
    ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);
    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
    ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
  }

  struct uinput_setup setup = {{BUS_USB, 0x1209U, 0x0001U, 1U}, {0}, 0U};
  strncpy(setup.name, name, sizeof(setup.name) - 1U);
  if (ioctl(fd, UI_DEV_SETUP, &setup) || ioctl(fd, UI_DEV_CREATE)) {
    close(fd);
    return -1;
  }

  return fd;
}

static void
emit(const int fd, const int type, const int code, const int value)
{
  struct input_event event = {{0, 0}, (uint16_t)type, (uint16_t)code, value};
  const ssize_t      n     = write(fd, &event, sizeof(event));
  assert(n == (ssize_t)sizeof(event));
}

static void
report(const int fd)
{
  emit(fd, EV_SYN, SYN_REPORT, 0);
}

static void
tapKey(const int fd, const int code)
{
  emit(fd, EV_KEY, code, 1);
  report(fd);
  emit(fd, EV_KEY, code, 0);
  report(fd);
}

/// Update the world for a while, so events from the kernel arrive
static void
settle(PuglTest* const test)
{
  test->numEvents = 0U;
  for (unsigned i = 0U; i < 20U; ++i) {
    assert(!puglUpdate(test->world, 0.01));
  }
}

/// Check the number of events received, and show them if it is wrong
static void
checkCount(const PuglTest* const test, const size_t expected)
{
  if (test->numEvents != expected) {
    fprintf(stderr, "Expected %zu events, received:", expected);
    for (size_t i = 0U; i < test->numEvents; ++i) {
      fprintf(stderr, " %d", (int)test->events[i].type);
    }
    fprintf(stderr, "\n");
  }

  assert(test->numEvents == expected);
}

static const PuglEvent*
nextEvent(const PuglTest* const test, size_t* const index)
{
  assert(*index < test->numEvents);
  return &test->events[(*index)++];
}

#if PUGL_TEST_KMS_KEYBOARD

static void
checkKey(const PuglEvent* const event,
         const PuglEventType    type,
         const uint32_t         keycode,
         const uint32_t         key,
         const PuglMods         state)
{
  assert(event->type == type);
  assert(event->key.keycode == keycode);
  assert(event->key.key == key);
  assert(event->key.state == state);
}

static void
checkText(const PuglEvent* const event, const char* const text)
{
  assert(event->type == PUGL_TEXT);
  assert(!strcmp(event->text.string, text));
}

static void
testKeyboard(PuglTest* const test, const int fd, const bool compose)
{
  size_t i = 0U;

  // The A key (Q on QWERTY) with and without Shift
  tapKey(fd, KEY_Q);
  emit(fd, EV_KEY, KEY_LEFTSHIFT, 1);
  report(fd);
  tapKey(fd, KEY_Q);
  emit(fd, EV_KEY, KEY_LEFTSHIFT, 0);
  report(fd);
  settle(test);

  checkKey(nextEvent(test, &i), PUGL_KEY_PRESS, KEY_Q + 8U, 'a', 0U);
  checkText(nextEvent(test, &i), "a");
  checkKey(nextEvent(test, &i), PUGL_KEY_RELEASE, KEY_Q + 8U, 'a', 0U);
  checkKey(nextEvent(test, &i),
           PUGL_KEY_PRESS,
           KEY_LEFTSHIFT + 8U,
           PUGL_KEY_SHIFT_L,
           0U);
  checkKey(
    nextEvent(test, &i), PUGL_KEY_PRESS, KEY_Q + 8U, 'a', PUGL_MOD_SHIFT);
  checkText(nextEvent(test, &i), "A");
  checkKey(
    nextEvent(test, &i), PUGL_KEY_RELEASE, KEY_Q + 8U, 'a', PUGL_MOD_SHIFT);
  checkKey(nextEvent(test, &i),
           PUGL_KEY_RELEASE,
           KEY_LEFTSHIFT + 8U,
           PUGL_KEY_SHIFT_L,
           0U);
  assert(i == test->numEvents);

  // Special keys have no text, and the top row is symbols without Shift
  i = 0U;
  tapKey(fd, KEY_F5);
  tapKey(fd, KEY_1);
  settle(test);
  checkKey(nextEvent(test, &i), PUGL_KEY_PRESS, KEY_F5 + 8U, PUGL_KEY_F5, 0U);
  checkKey(nextEvent(test, &i), PUGL_KEY_RELEASE, KEY_F5 + 8U, PUGL_KEY_F5, 0U);
  checkKey(nextEvent(test, &i), PUGL_KEY_PRESS, KEY_1 + 8U, '&', 0U);
  checkText(nextEvent(test, &i), "&");
  checkKey(nextEvent(test, &i), PUGL_KEY_RELEASE, KEY_1 + 8U, '&', 0U);
  assert(i == test->numEvents);

  // The dead circumflex (right of P) then E enters one character
  if (compose) {
    i = 0U;
    tapKey(fd, KEY_LEFTBRACE);
    tapKey(fd, KEY_E);
    settle(test);
    assert(nextEvent(test, &i)->type == PUGL_KEY_PRESS);
    assert(nextEvent(test, &i)->type == PUGL_KEY_RELEASE);
    checkKey(nextEvent(test, &i), PUGL_KEY_PRESS, KEY_E + 8U, 'e', 0U);
    checkText(nextEvent(test, &i), "\xC3\xAA");
    checkKey(nextEvent(test, &i), PUGL_KEY_RELEASE, KEY_E + 8U, 'e', 0U);
    assert(i == test->numEvents);
  }
}

/// Check what the keys write on the French layout, without pressing them
static void
testKeyCharacters(const PuglTest* const test)
{
  PuglWorld* const world     = test->world;
  const size_t     numEvents = test->numEvents;

  assert(puglGetKeyCharacter(world, KEY_Q + 8U, 0U) == 'a');
  assert(puglGetKeyCharacter(world, KEY_Q + 8U, PUGL_MOD_SHIFT) == 'A');
  assert(puglGetKeyCharacter(world, KEY_Q + 8U, PUGL_MOD_CAPS_LOCK) == 'A');
  assert(puglGetKeyCharacter(world, KEY_1 + 8U, 0U) == '&');
  assert(puglGetKeyCharacter(world, KEY_1 + 8U, PUGL_MOD_SHIFT) == '1');
  assert(puglGetKeyCharacter(world, KEY_2 + 8U, 0U) == 0xE9U);
  assert(puglGetKeyCharacter(world, KEY_2 + 8U, PUGL_MOD_SHIFT) == '2');
  assert(puglGetKeyCharacter(world, KEY_DOT + 8U, 0U) == ':');
  assert(puglGetKeyCharacter(world, KEY_DOT + 8U, PUGL_MOD_SHIFT) == '/');
  assert(puglGetKeyCharacter(world, KEY_SPACE + 8U, 0U) == ' ');

  // Control, alt, and super change nothing
  assert(puglGetKeyCharacter(
           world, KEY_1 + 8U, PUGL_MOD_CTRL | PUGL_MOD_ALT | PUGL_MOD_SUPER) ==
         '&');

  // A dead key, keys that write nothing, and codes that no key has
  assert(!puglGetKeyCharacter(world, KEY_LEFTBRACE + 8U, 0U));
  assert(!puglGetKeyCharacter(world, KEY_F5 + 8U, 0U));
  assert(!puglGetKeyCharacter(world, KEY_ENTER + 8U, 0U));
  assert(!puglGetKeyCharacter(world, KEY_LEFTSHIFT + 8U, 0U));
  assert(!puglGetKeyCharacter(world, 0U, 0U));
  assert(!puglGetKeyCharacter(world, UINT32_MAX, 0U));

  assert(test->numEvents == numEvents);
}

#else

/// Return the number of files the process has open
static unsigned
countOpenFiles(void)
{
  DIR* const dir = opendir("/proc/self/fd");
  assert(dir);

  unsigned count = 0U;
  for (const struct dirent* entry = readdir(dir); entry; entry = readdir(dir)) {
    count += entry->d_name[0] != '.';
  }

  closedir(dir);
  return count;
}

/// Open the event device node of a uinput device
static int
openEventNode(const int uinputFd)
{
  char sysname[64] = {0};
  assert(ioctl(uinputFd, UI_GET_SYSNAME(sizeof(sysname)), sysname) >= 0);

  char dirPath[128] = {0};
  snprintf(dirPath, sizeof(dirPath), "/sys/devices/virtual/input/%s", sysname);
  DIR* const dir = opendir(dirPath);
  assert(dir);

  int fd = -1;
  for (const struct dirent* entry = readdir(dir); entry && fd < 0;
       entry                      = readdir(dir)) {
    if (!strncmp(entry->d_name, "event", 5U)) {
      char path[300] = {0};
      snprintf(path, sizeof(path), "/dev/input/%s", entry->d_name);
      fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
  }

  closedir(dir);
  assert(fd >= 0);
  return fd;
}

/// Check that a keyboard is ignored by a platform built without keyboards
static void
testIgnoredKeyboard(PuglTest* const test, const int fd, const unsigned files)
{
  // Nothing is kept open for the keyboard
  assert(countOpenFiles() == files + 1U); // Only the uinput device itself

  // The keyboard isn't grabbed, so another program can take it
  const int node = openEventNode(fd);
  assert(!ioctl(node, EVIOCGRAB, (void*)(uintptr_t)1U));
  assert(!ioctl(node, EVIOCGRAB, (void*)(uintptr_t)0U));
  close(node);

  // Its keys send nothing
  tapKey(fd, KEY_Q);
  emit(fd, EV_KEY, KEY_LEFTSHIFT, 1);
  report(fd);
  tapKey(fd, KEY_F5);
  emit(fd, EV_KEY, KEY_LEFTSHIFT, 0);
  report(fd);
  settle(test);
  assert(test->numEvents == 0U);
}

#endif

static void
testMouse(PuglTest* const test, const int fd)
{
  size_t i = 0U;

  // The pointer starts at the top left (a headless world has no centre)
  emit(fd, EV_REL, REL_X, 10);
  emit(fd, EV_REL, REL_Y, 5);
  report(fd);
  emit(fd, EV_KEY, BTN_RIGHT, 1);
  report(fd);
  emit(fd, EV_KEY, BTN_RIGHT, 0);
  report(fd);
  emit(fd, EV_REL, REL_WHEEL, -1);
  report(fd);
  emit(fd, EV_REL, REL_X, -100);
  report(fd);
  settle(test);

  const PuglEvent* event = nextEvent(test, &i);
  assert(event->type == PUGL_POINTER_IN);
  event = nextEvent(test, &i);
  assert(event->type == PUGL_MOTION);
  assert(event->motion.x == 10.0 && event->motion.y == 5.0);
  event = nextEvent(test, &i);
  assert(event->type == PUGL_BUTTON_PRESS);
  assert(event->button.button == 1U);
  assert(event->button.x == 10.0 && event->button.y == 5.0);
  event = nextEvent(test, &i);
  assert(event->type == PUGL_BUTTON_RELEASE);
  assert(event->button.button == 1U);
  event = nextEvent(test, &i);
  assert(event->type == PUGL_SCROLL);
  assert(event->scroll.direction == PUGL_SCROLL_DOWN);
  assert(event->scroll.dx == 0.0 && event->scroll.dy == -1.0);
  event = nextEvent(test, &i);
  assert(event->type == PUGL_MOTION);
  assert(event->motion.x == 0.0 && event->motion.y == 5.0); // Clamped
  assert(i == test->numEvents);
}

int
main(void)
{
  // Create the devices after the world, to test hot-plugging
  setenv("PUGL_KMS_DEVICE", "none", 1);
  setenv("PUGL_KMS_INPUT", "1", 1);
  setenv("XKB_DEFAULT_RULES", "evdev", 1);
  setenv("XKB_DEFAULT_MODEL", "pc105", 1);
  setenv("XKB_DEFAULT_LAYOUT", "fr", 1);
  setenv("XKB_DEFAULT_VARIANT", "", 1);
  setenv("XKB_DEFAULT_OPTIONS", "", 1);
  setenv("LANG", "en_US.UTF-8", 1);

  if (access("/dev/uinput", W_OK)) {
    fprintf(stderr, "Skipping test, /dev/uinput isn't writable\n");
    return 77;
  }

  PuglTest test = {
    puglNewWorld(PUGL_PROGRAM, 0), NULL, {{{PUGL_NOTHING, 0U}}}, 0U};

  test.view = puglNewView(test.world);
  puglSetBackend(test.view, puglStubBackend());
  puglSetHandle(test.view, &test);
  puglSetEventFunc(test.view, onEvent);
  puglSetSizeHint(test.view, PUGL_DEFAULT_SIZE, 256, 128);
  assert(!puglShow(test.view, PUGL_SHOW_RAISE));
  settle(&test);

#if PUGL_TEST_KMS_KEYBOARD
  const int keyboard = createDevice("Pugl Test Keyboard", true);
  const int mouse    = createDevice("Pugl Test Mouse", false);
  assert(keyboard >= 0 && mouse >= 0);
  const struct timespec delay = {0, 200000000L};
  nanosleep(&delay, NULL); // Let udev settle the device nodes
  settle(&test);

  const bool compose =
    !access("/usr/share/X11/locale/en_US.UTF-8/Compose", R_OK);

  testKeyCharacters(&test);
  testKeyboard(&test, keyboard, compose);
  testKeyCharacters(&test);
  testMouse(&test, mouse);

  // Removing a keyboard releases its keys, so Shift doesn't stay down
  emit(keyboard, EV_KEY, KEY_LEFTSHIFT, 1);
  report(keyboard);
  settle(&test);
  ioctl(keyboard, UI_DEV_DESTROY);
  close(keyboard);
  settle(&test);
  emit(mouse, EV_REL, REL_X, 1);
  report(mouse);
  settle(&test);
  checkCount(&test, 1U);
  assert(test.events[0].type == PUGL_MOTION);
  assert(!test.events[0].motion.state);
#else
  // The keyboard alone first, to see that nothing is opened for it
  const unsigned        files    = countOpenFiles();
  const int             keyboard = createDevice("Pugl Test Keyboard", true);
  const struct timespec delay    = {0, 200000000L};
  assert(keyboard >= 0);
  nanosleep(&delay, NULL); // Let udev settle the device nodes
  settle(&test);
  testIgnoredKeyboard(&test, keyboard, files);

  // The mouse works as with a keyboard, without any modifiers from it
  const int mouse = createDevice("Pugl Test Mouse", false);
  assert(mouse >= 0);
  nanosleep(&delay, NULL);
  settle(&test);
  emit(keyboard, EV_KEY, KEY_LEFTSHIFT, 1);
  report(keyboard);
  testMouse(&test, mouse);
  for (size_t i = 0U; i < test.numEvents; ++i) {
    assert(test.events[i].type != PUGL_MOTION || !test.events[i].motion.state);
  }
  emit(keyboard, EV_KEY, KEY_LEFTSHIFT, 0);
  report(keyboard);

  // Removing the keyboard changes nothing
  ioctl(keyboard, UI_DEV_DESTROY);
  close(keyboard);
  settle(&test);
  assert(test.numEvents == 0U);
  assert(countOpenFiles() == files + 2U); // The mouse, here and in Pugl
#endif

  // Removing the last mouse takes the pointer out of the view
  ioctl(mouse, UI_DEV_DESTROY);
  close(mouse);
  settle(&test);
  checkCount(&test, 1U);
  assert(test.events[0].type == PUGL_POINTER_OUT);

  puglFreeView(test.view);
  puglFreeWorld(test.world);
  return 0;
}
