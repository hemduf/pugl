// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a MacOS window keeps its full screen style when the screen
// changes, since AppKit only allows a full screen transition to change it.  The
// state is simulated, so that the test doesn't take over the screen.

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

typedef NSWindowStyleMask (*GetStyleFunc)(id, SEL);
typedef void (*SetStyleFunc)(id, SEL, NSWindowStyleMask);

static GetStyleFunc       realGetStyle    = NULL;
static SetStyleFunc       realSetStyle    = NULL;
static bool               isFullScreen    = false;
static unsigned           numStyleChanges = 0U;
static NSWindowStyleMask  requestedStyle  = 0U;
static PuglViewStyleFlags configuredStyle = 0U;

static void
check(const bool condition, const char* const expression, const unsigned line)
{
  if (!condition) {
    fprintf(stderr, "test_mac_full_screen.m:%u: %s\n", line, expression);
    exit(EXIT_FAILURE);
  }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

/// Return the style of the window, with the simulated full screen flag
static NSWindowStyleMask
getStyle(id self, SEL command)
{
  return realGetStyle(self, command) |
         (isFullScreen ? NSWindowStyleMaskFullScreen : 0U);
}

/// Record the requested style, and set it without the full screen flag
static void
setStyle(id self, SEL command, NSWindowStyleMask style)
{
  ++numStyleChanges;
  requestedStyle = style;

  // The real window is never in full screen
  const bool wasFullScreen = isFullScreen;
  isFullScreen             = false;
  realSetStyle(self, command, style & ~NSWindowStyleMaskFullScreen);
  isFullScreen = wasFullScreen;
}

static void
replaceStyleMethods(NSWindow* const window)
{
  Class const  windowClass = [window class];
  Method const getter =
    class_getInstanceMethod(windowClass, @selector(styleMask));
  Method const setter =
    class_getInstanceMethod(windowClass, @selector(setStyleMask:));

  realGetStyle = (GetStyleFunc)method_getImplementation(getter);
  realSetStyle = (SetStyleFunc)method_getImplementation(setter);

  // Replace the methods of the class of the window only, not of NSWindow
  class_replaceMethod(windowClass,
                      @selector(styleMask),
                      (IMP)getStyle,
                      method_getTypeEncoding(getter));
  class_replaceMethod(windowClass,
                      @selector(setStyleMask:),
                      (IMP)setStyle,
                      method_getTypeEncoding(setter));
}

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;

  if (event->type == PUGL_CONFIGURE) {
    configuredStyle = event->configure.style;
  }

  return PUGL_SUCCESS;
}

/// Change the screen and check that the style is set exactly as expected
static void
checkScreenChange(NSWindow* const          window,
                  NSNotificationName const name,
                  const NSWindowStyleMask  expected)
{
  const unsigned before = numStyleChanges;
  [[NSNotificationCenter defaultCenter] postNotificationName:name
                                                      object:window];

  if (requestedStyle != expected) {
    fprintf(stderr,
            "expected style %#lx, got %#lx\n",
            (unsigned long)expected,
            (unsigned long)requestedStyle);
  }
  CHECK(numStyleChanges == before + 1U);
  CHECK(requestedStyle == expected);
  CHECK([window styleMask] == expected);
}

static void
testScreenChange(PuglView* const view, NSNotificationName const name)
{
  const NSWindowStyleMask fixed = NSWindowStyleMaskTitled |
                                  NSWindowStyleMaskClosable |
                                  NSWindowStyleMaskMiniaturizable;

  const NSWindowStyleMask resizable = fixed | NSWindowStyleMaskResizable;
  const NSWindowStyleMask full      = NSWindowStyleMaskFullScreen;

  NSWindow* const window = [(NSView*)puglGetNativeView(view) window];

  // A normal window stays one, and follows a change of the resizable hint
  isFullScreen = false;
  checkScreenChange(window, name, resizable);
  CHECK(!(puglGetViewStyle(view) & PUGL_VIEW_STYLE_FULLSCREEN));
  CHECK(!puglSetViewHint(view, PUGL_RESIZABLE, false));
  checkScreenChange(window, name, fixed);
  CHECK(!puglSetViewHint(view, PUGL_RESIZABLE, true));
  checkScreenChange(window, name, resizable);

  // A window in full screen stays there, however often the screen changes
  isFullScreen = true;
  checkScreenChange(window, name, resizable | full);
  checkScreenChange(window, name, resizable | full);
  CHECK(!puglSetViewHint(view, PUGL_RESIZABLE, false));
  checkScreenChange(window, name, fixed | full);
  CHECK(!puglSetViewHint(view, PUGL_RESIZABLE, true));
  checkScreenChange(window, name, resizable | full);
  CHECK(puglGetViewStyle(view) & PUGL_VIEW_STYLE_FULLSCREEN);
  CHECK(configuredStyle & PUGL_VIEW_STYLE_FULLSCREEN);

  // Nothing of it remains after the window has left full screen
  isFullScreen = false;
  checkScreenChange(window, name, resizable);
  CHECK(!(puglGetViewStyle(view) & PUGL_VIEW_STYLE_FULLSCREEN));
  CHECK(!(configuredStyle & PUGL_VIEW_STYLE_FULLSCREEN));
}

int
main(void)
{
  NSAutoreleasePool* const pool = [NSAutoreleasePool new];

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  CHECK(world);
  puglSetWorldString(world, PUGL_CLASS_NAME, "PuglMacFullScreenTest");

  PuglView* const view = puglNewView(world);
  CHECK(view);
  CHECK(!puglSetBackend(view, puglStubBackend()));
  CHECK(!puglSetEventFunc(view, onEvent));
  CHECK(!puglSetViewHint(view, PUGL_RESIZABLE, true));
  CHECK(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 480U, 400U));
  CHECK(!puglRealize(view));
  CHECK(!puglShow(view, PUGL_SHOW_PASSIVE));
  CHECK(!puglUpdate(world, 0.02));

  replaceStyleMethods([(NSView*)puglGetNativeView(view) window]);
  testScreenChange(view, NSWindowDidChangeScreenNotification);
  testScreenChange(view, NSApplicationDidChangeScreenParametersNotification);

  puglFreeView(view);
  puglFreeWorld(world);
  [pool drain];
  return 0;
}
