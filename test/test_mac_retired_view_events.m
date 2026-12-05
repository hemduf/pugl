// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that a MacOS wrapper view ignores native events after it is retired

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <Cocoa/Cocoa.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void
check(const bool condition, const char* const expression, const unsigned line)
{
  if (!condition) {
    fprintf(
      stderr, "test_mac_retired_view_events.m:%u: %s\n", line, expression);
    exit(EXIT_FAILURE);
  }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

typedef enum {
  RETIRE_NEVER,
  RETIRE_ON_POINTER_IN,
  RETIRE_ON_POINTER_OUT,
  RETIRE_ON_EXPOSE,
} RetireTrigger;

typedef struct {
  RetireTrigger trigger;
  unsigned      events;
  unsigned      unrealizes;
} TestState;

@interface TestDraggingInfo : NSObject
- (NSPasteboard*)draggingPasteboard;
- (NSPoint)draggingLocation;
@end

@implementation TestDraggingInfo

- (NSPasteboard*)draggingPasteboard
{
  return [NSPasteboard pasteboardWithUniqueName];
}

- (NSPoint)draggingLocation
{
  return NSMakePoint(10.0, 10.0);
}

@end

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  TestState* const state = (TestState*)puglGetHandle(view);

  ++state->events;
  if (event->type == PUGL_UNREALIZE) {
    ++state->unrealizes;
  } else if ((event->type == PUGL_POINTER_IN &&
              state->trigger == RETIRE_ON_POINTER_IN) ||
             (event->type == PUGL_POINTER_OUT &&
              state->trigger == RETIRE_ON_POINTER_OUT) ||
             (event->type == PUGL_EXPOSE &&
              state->trigger == RETIRE_ON_EXPOSE)) {
    // Retire the native wrapper while it is dispatching this event
    CHECK(!puglUnrealize(view));
  }

  return PUGL_SUCCESS;
}

static PuglView*
newRealizedView(PuglWorld* const world,
                TestState* const state,
                NSView* const    parent)
{
  PuglView* const view = puglNewView(world);
  CHECK(view);

  if (parent) {
    CHECK(!puglSetParent(view, (PuglNativeView)parent));
  }

  puglSetBackend(view, puglStubBackend());
  puglSetHandle(view, state);
  puglSetEventFunc(view, onEvent);
  // This also checks that the world isn't left in the exposing state
  CHECK(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 160U, 100U));

  CHECK(!puglRealize(view));
  CHECK(!puglShow(view, PUGL_SHOW_PASSIVE));
  return view;
}

static NSEvent*
crossingEvent(NSWindow* const window, const NSEventType type)
{
  return [NSEvent enterExitEventWithType:type
                                location:NSMakePoint(20.0, 20.0)
                           modifierFlags:0
                               timestamp:0.0
                            windowNumber:[window windowNumber]
                                 context:nil
                             eventNumber:0
                          trackingNumber:0
                                userData:NULL];
}

static NSEvent*
mouseEvent(NSWindow* const window, const NSEventType type)
{
  return [NSEvent mouseEventWithType:type
                            location:NSMakePoint(20.0, 20.0)
                       modifierFlags:0
                           timestamp:0.0
                        windowNumber:[window windowNumber]
                             context:nil
                         eventNumber:0
                          clickCount:1
                            pressure:0.0f];
}

static NSEvent*
scrollEvent(void)
{
  CGEventRef const cgEvent =
    CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 1, 1);
  CHECK(cgEvent);

  NSEvent* const event = [NSEvent eventWithCGEvent:cgEvent];
  CFRelease(cgEvent);
  return event;
}

static NSEvent*
keyEvent(NSWindow* const window, const NSEventType type)
{
  return [NSEvent keyEventWithType:type
                          location:NSMakePoint(20.0, 20.0)
                     modifierFlags:(type == NSEventTypeFlagsChanged)
                                     ? NSEventModifierFlagShift
                                     : 0
                         timestamp:0.0
                      windowNumber:[window windowNumber]
                           context:nil
                        characters:@"a"
       charactersIgnoringModifiers:@"a"
                         isARepeat:NO
                           keyCode:(type == NSEventTypeFlagsChanged) ? 0x38
                                                                     : 0x00];
}

/// Send every native event entry point to a wrapper that has been retired
static void
sendNativeEvents(NSView* const wrapper, NSWindow* const window)
{
  NSResponder* const responder = (NSResponder*)wrapper;

  [responder mouseEntered:crossingEvent(window, NSEventTypeMouseEntered)];
  [responder mouseExited:crossingEvent(window, NSEventTypeMouseExited)];
  [responder cursorUpdate:mouseEvent(window, NSEventTypeMouseMoved)];
  [responder mouseMoved:mouseEvent(window, NSEventTypeMouseMoved)];
  [responder mouseDragged:mouseEvent(window, NSEventTypeLeftMouseDragged)];
  [responder
    rightMouseDragged:mouseEvent(window, NSEventTypeRightMouseDragged)];
  [responder
    otherMouseDragged:mouseEvent(window, NSEventTypeOtherMouseDragged)];
  [responder mouseDown:mouseEvent(window, NSEventTypeLeftMouseDown)];
  [responder mouseUp:mouseEvent(window, NSEventTypeLeftMouseUp)];
  [responder rightMouseDown:mouseEvent(window, NSEventTypeRightMouseDown)];
  [responder rightMouseUp:mouseEvent(window, NSEventTypeRightMouseUp)];
  [responder otherMouseDown:mouseEvent(window, NSEventTypeOtherMouseDown)];
  [responder otherMouseUp:mouseEvent(window, NSEventTypeOtherMouseUp)];
  [responder scrollWheel:scrollEvent()];
  [responder keyDown:keyEvent(window, NSEventTypeKeyDown)];
  [responder keyUp:keyEvent(window, NSEventTypeKeyUp)];
  [responder flagsChanged:keyEvent(window, NSEventTypeFlagsChanged)];
  [(id<NSTextInputClient>)wrapper insertText:@"a"
                            replacementRange:NSMakeRange(NSNotFound, 0)];

  [wrapper viewWillStartLiveResize];
  [wrapper viewDidEndLiveResize];
  (void)[wrapper intrinsicContentSize];

  TestDraggingInfo* const         info = [TestDraggingInfo new];
  id<NSDraggingDestination> const destination =
    (id<NSDraggingDestination>)wrapper;
  CHECK([destination draggingEntered:(id<NSDraggingInfo>)info] ==
        NSDragOperationNone);
  CHECK([destination draggingUpdated:(id<NSDraggingInfo>)info] ==
        NSDragOperationNone);
  CHECK(![destination performDragOperation:(id<NSDraggingInfo>)info]);
  [destination draggingExited:(id<NSDraggingInfo>)info];
  [info release];

  NSTimer* const timer =
    [NSTimer timerWithTimeInterval:1.0
                            target:wrapper
                          selector:@selector(timerTick:)
                          userInfo:[NSNumber numberWithUnsignedLong:1UL]
                           repeats:NO];
  [wrapper performSelector:@selector(timerTick:) withObject:timer];
}

/// Check that a retired wrapper has no tracking area and dispatches nothing
static void
checkRetiredWrapper(NSView* const          wrapper,
                    NSWindow* const        window,
                    const TestState* const state)
{
  CHECK([[wrapper trackingAreas] count] == 0U);

  const unsigned events = state->events;
  sendNativeEvents(wrapper, window);
  CHECK(state->events == events);
}

/// Retire wrappers of top-level or embedded views in every supported way
static void
testRetiredWrappers(PuglWorld* const world, NSView* const parent)
{
  // A realized wrapper tracks the pointer
  TestState       unrealized = {RETIRE_NEVER, 0U, 0U};
  PuglView* const view       = newRealizedView(world, &unrealized, parent);
  NSView* const   wrapper    = [(NSView*)puglGetNativeView(view) retain];
  NSWindow* const window     = [[wrapper window] retain];
  CHECK(window);
  CHECK([[wrapper trackingAreas] count] > 0U);

  // A running timer must not fire into a retired wrapper
  CHECK(!puglStartTimer(view, 1U, 0.001));

  // Unrealizing retires the wrapper, but AppKit may still route queued events
  CHECK(!puglUnrealize(view));
  CHECK(unrealized.unrealizes == 1U);
  checkRetiredWrapper(wrapper, window, &unrealized);

  const unsigned eventsBeforeRunLoop = unrealized.events;
  [[NSRunLoop currentRunLoop]
    runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
  CHECK(unrealized.events == eventsBeforeRunLoop);

  puglFreeView(view);
  checkRetiredWrapper(wrapper, window, &unrealized);
  [window release];
  [wrapper release];

  // Freeing a realized view retires its wrapper the same way
  TestState       freed        = {RETIRE_NEVER, 0U, 0U};
  PuglView* const freedView    = newRealizedView(world, &freed, parent);
  NSView* const   freedWrapper = [(NSView*)puglGetNativeView(freedView) retain];
  NSWindow* const freedWindow  = [[freedWrapper window] retain];
  puglFreeView(freedView);
  checkRetiredWrapper(freedWrapper, freedWindow, &freed);
  [freedWindow release];
  [freedWrapper release];

  // An event handler may retire the wrapper while it dispatches an event
  static const RetireTrigger triggers[] = {
    RETIRE_ON_POINTER_IN, RETIRE_ON_POINTER_OUT, RETIRE_ON_EXPOSE};
  for (size_t i = 0U; i < sizeof(triggers) / sizeof(triggers[0]); ++i) {
    TestState       state         = {triggers[i], 0U, 0U};
    PuglView* const reentrantView = newRealizedView(world, &state, parent);
    NSView* const   reentrantWrapper =
      [(NSView*)puglGetNativeView(reentrantView) retain];
    NSWindow* const reentrantWindow = [[reentrantWrapper window] retain];

    if (triggers[i] == RETIRE_ON_POINTER_IN) {
      [reentrantWrapper
        mouseEntered:crossingEvent(reentrantWindow, NSEventTypeMouseEntered)];
    } else if (triggers[i] == RETIRE_ON_EXPOSE) {
      // AppKit keeps the views it draws alive for the whole draw
      NSView* const drawView =
        [[[reentrantWrapper subviews] firstObject] retain];
      CHECK(drawView);
      [drawView drawRect:[drawView bounds]];
      [drawView release];
    } else {
      [reentrantWrapper
        mouseExited:crossingEvent(reentrantWindow, NSEventTypeMouseExited)];
    }

    CHECK(state.unrealizes == 1U);
    checkRetiredWrapper(reentrantWrapper, reentrantWindow, &state);

    puglFreeView(reentrantView);
    [reentrantWindow release];
    [reentrantWrapper release];
  }

  // Retiring a view while exposing doesn't leave the world exposing
  PuglView* const probe = puglNewView(world);
  CHECK(probe);
  CHECK(!puglSetSizeHint(probe, PUGL_DEFAULT_SIZE, 10U, 10U));
  puglFreeView(probe);
}

int
main(void)
{
  NSAutoreleasePool* const pool = [NSAutoreleasePool new];

  PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0U);
  CHECK(world);
  puglSetWorldString(world, PUGL_CLASS_NAME, "PuglMacRetiredViewEventsTest");

  // Top-level views own their window
  testRetiredWrappers(world, nil);

  // Embedded views are children of a host view that outlives them
  NSWindow* const host =
    [[NSWindow alloc] initWithContentRect:NSMakeRect(0.0, 0.0, 320.0, 200.0)
                                styleMask:NSWindowStyleMaskTitled
                                  backing:NSBackingStoreBuffered
                                    defer:NO];
  [host setReleasedWhenClosed:NO];
  NSView* const parent =
    [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, 320.0, 200.0)];
  [host setContentView:parent];
  [host orderFront:nil];

  testRetiredWrappers(world, parent);

  [host close];
  [parent release];
  [host release];

  puglFreeWorld(world);
  [pool drain];
  return 0;
}
