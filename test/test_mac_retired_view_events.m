// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests the lifetime of a MacOS wrapper view: it ignores native events after it
// is retired, survives being retired while it dispatches, and releases its
// state

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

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
  RETIRE_ON_DATA_OFFER,
} RetireTrigger;

typedef struct {
  RetireTrigger trigger;
  unsigned      events;
  unsigned      unrealizes;
  unsigned      timers;
  const bool*   wrapperFreed;
} TestState;

/// Sets a flag when the object it is attached to is deallocated
@interface DeallocSentinel : NSObject {
@public
  bool* deallocated;
}
@end

@implementation DeallocSentinel

- (void)dealloc
{
  *deallocated = true;
  [super dealloc];
}

@end

static char sentinelKey = 0;

/// Attach a sentinel that sets `deallocated` when `object` is deallocated
static void
watchDealloc(id const object, bool* const deallocated)
{
  DeallocSentinel* const sentinel = [DeallocSentinel new];
  sentinel->deallocated           = deallocated;
  *deallocated                    = false;
  objc_setAssociatedObject(
    object, &sentinelKey, sentinel, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  [sentinel release];
}

/// Return an object instance variable of the private wrapper view class
static id
wrapperIvar(NSView* const wrapper, const char* const name)
{
  const Ivar ivar = class_getInstanceVariable([wrapper class], name);
  CHECK(ivar);
  return object_getIvar(wrapper, ivar);
}

@interface TestDraggingInfo : NSObject {
  NSPasteboard* pasteboard;
}
- (NSPasteboard*)draggingPasteboard;
- (NSPoint)draggingLocation;
@end

@implementation TestDraggingInfo

- (instancetype)init
{
  if ((self = [super init])) {
    pasteboard = [[NSPasteboard pasteboardWithUniqueName] retain];
    [pasteboard clearContents];
    [pasteboard setString:@"pugl" forType:NSPasteboardTypeString];
  }

  return self;
}

- (void)dealloc
{
  [pasteboard releaseGlobally];
  [pasteboard release];
  [super dealloc];
}

- (NSPasteboard*)draggingPasteboard
{
  return pasteboard;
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
  } else if (event->type == PUGL_TIMER) {
    ++state->timers;
  } else if ((event->type == PUGL_POINTER_IN &&
              state->trigger == RETIRE_ON_POINTER_IN) ||
             (event->type == PUGL_POINTER_OUT &&
              state->trigger == RETIRE_ON_POINTER_OUT) ||
             (event->type == PUGL_EXPOSE &&
              state->trigger == RETIRE_ON_EXPOSE)) {
    // Retire the native wrapper while it is dispatching this event
    CHECK(!puglUnrealize(view));
  } else if (event->type == PUGL_DATA_OFFER &&
             state->trigger == RETIRE_ON_DATA_OFFER) {
    // Accept the drag, then retire the wrapper that is still dispatching it
    CHECK(!puglAcceptOffer(
      view, &event->offer, 0U, PUGL_DATA_ACTION_COPY, 0, 0, 1U, 1U));
    // Drain what AppKit autoreleases, as an application's own pool would, so
    // only the dispatching wrapper itself can keep it alive
    @autoreleasepool {
      CHECK(!puglUnrealize(view));
    }

    // The wrapper must outlive the dispatch that is still using it
    CHECK(!*state->wrapperFreed);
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
  TestState       unrealized = {.trigger = RETIRE_NEVER};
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
  TestState       freed        = {.trigger = RETIRE_NEVER};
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
    TestState       state         = {.trigger = triggers[i]};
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

/// Realize a view whose wrapper only the view and its parent own
static PuglView*
newOwnedView(PuglWorld* const world,
             TestState* const state,
             NSView* const    parent,
             bool* const      wrapperFreed)
{
  PuglView* view = NULL;

  // Drain what AppKit autoreleases while it realizes and shows the view
  @autoreleasepool {
    view = newRealizedView(world, state, parent);
    watchDealloc((NSView*)puglGetNativeView(view), wrapperFreed);
  }

  return view;
}

/// Offer a drag to a wrapper that the application retires while it decides
static void
testRetireDuringDragOffer(PuglWorld* const world,
                          NSView* const    parent,
                          const bool       entered)
{
  bool      freed = false;
  TestState state = {.trigger = RETIRE_ON_DATA_OFFER, .wrapperFreed = &freed};
  PuglView* const view   = newOwnedView(world, &state, parent, &freed);
  NSDragOperation result = NSDragOperationCopy;

  @autoreleasepool {
    TestDraggingInfo* const         info = [TestDraggingInfo new];
    id<NSDraggingDestination> const destination =
      (id<NSDraggingDestination>)puglGetNativeView(view);

    // Retiring the view releases the wrapper while it dispatches the offer
    result = entered ? [destination draggingEntered:(id<NSDraggingInfo>)info]
                     : [destination draggingUpdated:(id<NSDraggingInfo>)info];
    [info release];
  }

  // The wrapper outlives the dispatch, then reports no drop on a retired view
  CHECK(state.unrealizes == 1U);
  CHECK(result == NSDragOperationNone);
  CHECK(freed);

  puglFreeView(view);
}

/// Check that a stopped timer is forgotten and doesn't fire
static void
testStopTimer(PuglWorld* const world)
{
  TestState       state   = {.trigger = RETIRE_NEVER};
  PuglView* const view    = newRealizedView(world, &state, nil);
  NSView* const   wrapper = [(NSView*)puglGetNativeView(view) retain];

  CHECK(!puglStartTimer(view, 1U, 0.001));
  CHECK(!puglStartTimer(view, 2U, 60.0));
  NSDictionary* const timers = wrapperIvar(wrapper, "userTimers");
  CHECK([timers count] == 2U);

  // Stopping a timer removes it, so it can't be stopped twice
  CHECK(!puglStopTimer(view, 1U));
  CHECK([timers count] == 1U);
  CHECK(puglStopTimer(view, 1U) == PUGL_UNKNOWN_ERROR);

  [[NSRunLoop currentRunLoop]
    runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
  CHECK(state.timers == 0U);

  CHECK(!puglStopTimer(view, 2U));
  CHECK([timers count] == 0U);

  puglFreeView(view);
  [wrapper release];
}

/// Check that a freed wrapper releases the objects it owns
static void
testWrapperReleasesState(PuglWorld* const world, NSView* const parent)
{
  TestState       state        = {.trigger = RETIRE_NEVER};
  bool            wrapperFreed = false;
  bool            timersFreed  = false;
  bool            markedFreed  = false;
  PuglView* const view = newOwnedView(world, &state, parent, &wrapperFreed);

  @autoreleasepool {
    NSView* const wrapper = (NSView*)puglGetNativeView(view);
    watchDealloc(wrapperIvar(wrapper, "userTimers"), &timersFreed);
    watchDealloc(wrapperIvar(wrapper, "markedText"), &markedFreed);
    CHECK(!puglStartTimer(view, 1U, 60.0));
    puglFreeView(view);
  }

  CHECK(wrapperFreed);
  CHECK(timersFreed);
  CHECK(markedFreed);
}

/// Check that a nested expose doesn't end the outer one's world state
static void
testNestedExpose(PuglWorld* const world)
{
  // A hidden view saves and restores the world state without drawing
  TestState       state = {.trigger = RETIRE_NEVER};
  PuglView* const view  = puglNewView(world);
  CHECK(view);
  puglSetBackend(view, puglStubBackend());
  puglSetHandle(view, &state);
  puglSetEventFunc(view, onEvent);
  CHECK(!puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 160U, 100U));
  CHECK(!puglRealize(view));

  NSView* const wrapper = (NSView*)puglGetNativeView(view);
  CHECK(![[wrapper window] isVisible]);

  PuglView* const probe = puglNewView(world);
  CHECK(probe);
  CHECK(!puglSetPositionHint(probe, PUGL_DEFAULT_POSITION, 1, 1));

  [wrapper performSelector:@selector(dispatchBlank)];
  CHECK(puglSetPositionHint(probe, PUGL_DEFAULT_POSITION, 1, 1) ==
        PUGL_BAD_CALL);

  [wrapper performSelector:@selector(dispatchBlank)];
  [wrapper performSelector:@selector(dispatchFlush)];
  CHECK(puglSetPositionHint(probe, PUGL_DEFAULT_POSITION, 1, 1) ==
        PUGL_BAD_CALL);

  [wrapper performSelector:@selector(dispatchFlush)];
  CHECK(!puglSetPositionHint(probe, PUGL_DEFAULT_POSITION, 1, 1));

  // An unmatched flush leaves the world state alone
  [wrapper performSelector:@selector(dispatchFlush)];
  CHECK(!puglSetPositionHint(probe, PUGL_DEFAULT_POSITION, 1, 1));

  puglFreeView(probe);
  puglFreeView(view);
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
  testRetireDuringDragOffer(world, nil, true);
  testRetireDuringDragOffer(world, nil, false);
  testWrapperReleasesState(world, nil);
  testStopTimer(world);
  testNestedExpose(world);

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
  testRetireDuringDragOffer(world, parent, true);
  testRetireDuringDragOffer(world, parent, false);
  testWrapperReleasesState(world, parent);

  [host close];
  [parent release];
  [host release];

  puglFreeWorld(world);
  [pool drain];
  return 0;
}
