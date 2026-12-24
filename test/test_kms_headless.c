// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Tests a headless world of the KMS platform that the program asks for.

  A world created with PUGL_KMS_WORLD_HEADLESS must not open any display, even
  when PUGL_KMS_DEVICE names one, and must leave the environment as it is.
  Another world of the same process still uses the environment.  The display
  is a plain file here, so opening it is seen with inotify, and a world that
  uses it fails (it is not a DRM device).

  The headless world realizes a stub view and delivers timer and expose
  events.  The test waits for them in its own loop, on the world's poll file
  descriptor and on a timerfd of its own, as an application would.
*/

#undef NDEBUG

#define _POSIX_C_SOURCE 200809L

#include <pugl/kms.h>
#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <assert.h>
#include <dirent.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define TIMER_ID 1U

typedef struct {
  unsigned numTimers;
  unsigned numExposes;
} PuglTest;

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglTest* const test = (PuglTest*)puglGetHandle(view);

  if (event->type == PUGL_TIMER) {
    assert(event->timer.id == TIMER_ID);
    ++test->numTimers;
  } else if (event->type == PUGL_EXPOSE) {
    ++test->numExposes;
  }

  return PUGL_SUCCESS;
}

/// Return true if the process has a file open whose path starts with `prefix`
static bool
hasOpenFile(const char* const prefix)
{
  DIR* const dir = opendir("/proc/self/fd");
  assert(dir);

  bool found = false;
  for (const struct dirent* entry = readdir(dir); entry && !found;
       entry                      = readdir(dir)) {
    char path[300]   = {0};
    char target[256] = {0};
    snprintf(path, sizeof(path), "/proc/self/fd/%s", entry->d_name);

    const ssize_t len = readlink(path, target, sizeof(target) - 1U);
    found             = len > 0 && !strncmp(target, prefix, strlen(prefix));
  }

  closedir(dir);
  return found;
}

/// Return true if the watched file was opened since the last call
static bool
wasOpened(const int notifyFd)
{
  union {
    struct inotify_event event;
    char                 bytes[4096];
  } buffer;

  bool opened = false;
  for (;;) {
    const ssize_t len = read(notifyFd, buffer.bytes, sizeof(buffer.bytes));
    if (len <= 0) {
      break;
    }

    for (ssize_t offset = 0; offset < len;) {
      struct inotify_event header;
      memcpy(&header, buffer.bytes + offset, sizeof(header));
      opened = opened || (header.mask & IN_OPEN);
      offset += (ssize_t)(sizeof(header) + header.len);
    }
  }

  return opened;
}

/// Wait in the application's own loop, and return the file that is readable
static int
waitForEvent(const int epollFd)
{
  struct epoll_event event = {0U, {0}};
  const int          n     = epoll_wait(epollFd, &event, 1, 5000);
  assert(n == 1);
  return event.data.fd;
}

static void
testHeadlessView(PuglWorld* const world)
{
  PuglTest            test     = {0U, 0U};
  const PuglKmsWorld* native   = (const PuglKmsWorld*)puglGetNativeWorld(world);
  PuglView* const     view     = puglNewView(world);
  const int           pollFd   = native->pollFd;
  const int           timer    = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
  const int           epollFd  = epoll_create1(EPOLL_CLOEXEC);
  struct epoll_event  event    = {EPOLLIN, {.fd = pollFd}};
  const struct itimerspec soon = {{0, 0}, {0, 20000000L}};

  assert(native->drmFd == -1);
  assert(pollFd >= 0 && timer >= 0 && epollFd >= 0);
  assert(!epoll_ctl(epollFd, EPOLL_CTL_ADD, pollFd, &event));
  event.data.fd = timer;
  assert(!epoll_ctl(epollFd, EPOLL_CTL_ADD, timer, &event));

  puglSetBackend(view, puglStubBackend());
  puglSetHandle(view, &test);
  puglSetEventFunc(view, onEvent);
  puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 320, 240);
  assert(!puglRealize(view));
  assert(!puglShow(view, PUGL_SHOW_RAISE));
  assert(!puglUpdate(world, 0.0));

  // The view keeps the size it was given, since there is no display
  const PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  assert(size.width == 320U && size.height == 240U);

  // Nothing to do: the application's own file wakes the loop, not Pugl's
  assert(!timerfd_settime(timer, 0, &soon, NULL));
  assert(waitForEvent(epollFd) == timer);
  uint64_t expirations = 0U;
  assert(read(timer, &expirations, sizeof(expirations)) ==
         (ssize_t)sizeof(expirations));

  // A redisplay wakes the loop through the poll file descriptor
  test.numExposes = 0U;
  assert(!puglObscureView(view));
  assert(waitForEvent(epollFd) == pollFd);
  assert(!puglUpdate(world, 0.0));
  assert(test.numExposes == 1U);

  // So do the view's timers
  assert(!puglStartTimer(view, TIMER_ID, 0.01));
  while (test.numTimers < 3U) {
    assert(waitForEvent(epollFd) == pollFd);
    assert(!puglUpdate(world, 0.0));
  }

  assert(!puglStopTimer(view, TIMER_ID));
  close(epollFd);
  close(timer);
  puglFreeView(view);
}

int
main(void)
{
  // A file that the environment names as the display
  char        display[] = "/tmp/pugl_test_kms_headless_XXXXXX";
  const int   displayFd = mkstemp(display);
  const int   notifyFd  = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  struct stat st;
  assert(displayFd >= 0 && notifyFd >= 0);
  close(displayFd);
  assert(inotify_add_watch(notifyFd, display, IN_OPEN) >= 0);

  // Watch the real displays too, if there are any
  const bool hasDri = !stat("/dev/dri", &st);
  if (hasDri) {
    assert(inotify_add_watch(notifyFd, "/dev/dri", IN_OPEN) >= 0);
  }

  setenv("PUGL_KMS_DEVICE", display, 1);
  unsetenv("PUGL_KMS_INPUT");
  assert(!wasOpened(notifyFd));

  // The program asks for a headless world: the display is never opened
  PuglWorld* const headless =
    puglNewWorld(PUGL_PROGRAM, (PuglWorldFlags)PUGL_KMS_WORLD_HEADLESS);
  assert(headless);
  assert(!wasOpened(notifyFd));
  assert(!hasOpenFile(display));
  assert(!hasOpenFile("/dev/dri/"));
  assert(!hasOpenFile("/dev/input/"));
  assert(!strcmp(getenv("PUGL_KMS_DEVICE"), display));

  // Another world of the process still uses the environment, so it fails
  assert(!puglNewWorld(PUGL_PROGRAM, 0U));
  assert(wasOpened(notifyFd));

  // The first world is still headless and works
  testHeadlessView(headless);
  assert(!wasOpened(notifyFd));

  // Without a device in the environment, the real displays aren't opened
  unsetenv("PUGL_KMS_DEVICE");
  PuglWorld* const second =
    puglNewWorld(PUGL_MODULE, (PuglWorldFlags)PUGL_KMS_WORLD_HEADLESS);
  assert(second);
  assert(!wasOpened(notifyFd));
  testHeadlessView(second);
  puglFreeWorld(second);

  // The environment variable still gives a headless world
  setenv("PUGL_KMS_DEVICE", "none", 1);
  PuglWorld* const fromEnv = puglNewWorld(PUGL_PROGRAM, 0U);
  assert(fromEnv);
  assert(!wasOpened(notifyFd));
  testHeadlessView(fromEnv);
  puglFreeWorld(fromEnv);

  puglFreeWorld(headless);
  close(notifyFd);
  unlink(display);
  return 0;
}
