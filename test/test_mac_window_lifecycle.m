// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests MacOS top-level window close requests and native teardown

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <Cocoa/Cocoa.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static void
check(const bool condition, const char* const expression, const unsigned line)
{
  if (!condition) {
    fprintf(stderr, "test_mac_window_lifecycle.m:%u: %s\n", line, expression);
    exit(EXIT_FAILURE);
  }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

typedef struct {
  unsigned closes;
} TestState;

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  TestState* const state = (TestState*)puglGetHandle(view);

  if (event->type == PUGL_CLOSE) {
    ++state->closes;
  }

  return PUGL_SUCCESS;
}

static PuglView*
newRealizedView(PuglWorld* const world, TestState* const state)
{
  PuglView* const view = puglNewView(world);
  CHECK(view);

  puglSetBackend(view, puglStubBackend());
  puglSetHandle(view, state);
  puglSetEventFunc(view, onEvent);
  puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 160U, 100U);

  CHECK(!puglRealize(view));
  CHECK(!puglShow(view, PUGL_SHOW_PASSIVE));
  return view;
}

static NSWindow*
viewWindow(PuglView* const view)
{
  return [(NSView*)puglGetNativeView(view) window];
}

int
main(void)
{
  NSAutoreleasePool* const pool = [NSAutoreleasePool new];

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  CHECK(world);
  puglSetWorldString(world, PUGL_CLASS_NAME, "PuglMacWindowLifecycleTest");

  // A user close request is sent to the application, which may refuse it
  TestState       requested = {0U};
  PuglView* const view      = newRealizedView(world, &requested);
  NSWindow* const window    = viewWindow(view);
  CHECK(window);
  CHECK([window isVisible]);

  [window performClose:nil];
  CHECK(requested.closes == 1U);
  CHECK([window isVisible]);

  // Accepting a request by unrealizing doesn't send another close event
  NSView* const wrapper = [(NSView*)puglGetNativeView(view) retain];
  CHECK(!puglUnrealize(view));
  CHECK(requested.closes == 1U);

  // A wrapper that outlives realization ignores screen changes
  NSWindow* const other =
    [[NSWindow alloc] initWithContentRect:NSMakeRect(0.0, 0.0, 64.0, 64.0)
                                styleMask:NSWindowStyleMaskTitled
                                  backing:NSBackingStoreBuffered
                                    defer:NO];
  [[NSNotificationCenter defaultCenter]
    postNotificationName:NSWindowDidChangeScreenNotification
                  object:other];
  [[NSNotificationCenter defaultCenter]
    postNotificationName:NSApplicationDidChangeScreenParametersNotification
                  object:NSApp];
  [other release];
  [wrapper release];
  puglFreeView(view);
  CHECK(requested.closes == 1U);

  // Freeing a realized view doesn't send a close event
  TestState freed = {0U};
  puglFreeView(newRealizedView(world, &freed));
  CHECK(freed.closes == 0U);

  // Closing the window without a request notifies the application once
  TestState       sent       = {0U};
  PuglView* const sentView   = newRealizedView(world, &sent);
  const PuglEvent closeEvent = {{PUGL_CLOSE, 0U}};
  CHECK(!puglSendEvent(sentView, &closeEvent));
  CHECK(sent.closes == 1U);
  puglFreeView(sentView);
  CHECK(sent.closes == 1U);

  puglFreeWorld(world);
  [pool drain];
  return 0;
}
