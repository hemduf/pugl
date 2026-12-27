// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests that every finger is reported, that the contacts and the events have a
// limit, and that no contact outlives its view

#include "internal.h"
#include "ios.h"

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <UIKit/UIKit.h>
#import <XCTest/XCTest.h>
#import <objc/runtime.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/// A touch with a position that the test chooses
@interface PuglIOSTestTouch : UITouch {
@public
  CGPoint position;
}
@end

@implementation PuglIOSTestTouch

- (CGPoint)locationInView:(UIView*)view
{
  (void)view;
  return position;
}

- (UITouchType)type
{
  return UITouchTypeDirect;
}

- (NSTimeInterval)timestamp
{
  return 1.0;
}

- (CGFloat)majorRadius
{
  return 5.0;
}

- (CGFloat)force
{
  return 0.0;
}

- (CGFloat)maximumPossibleForce
{
  return 0.0;
}

@end

/// An event that reports a touch as several samples
@interface PuglIOSTestCoalescedEvent : UIEvent {
@public
  NSArray<UITouch*>* samples;
}
@end

@implementation PuglIOSTestCoalescedEvent

- (NSArray<UITouch*>*)coalescedTouchesForTouch:(UITouch*)touch
{
  (void)touch;
  return samples;
}

@end

/// A view that announces bounds without having them
@interface PuglIOSTestBoundsView : UIView {
@public
  CGRect announced;
}
@end

@implementation PuglIOSTestBoundsView

- (CGRect)bounds
{
  return announced;
}

@end

/// A wrapper that announces a frame without having it
@interface PuglIOSTestFrameWrapper : PuglWrapperView {
@public
  CGRect announced;
}
@end

@implementation PuglIOSTestFrameWrapper

- (CGRect)frame
{
  return announced;
}

@end

/// The orientation that every turning wrapper announces
static UIInterfaceOrientation announcedOrientation =
  UIInterfaceOrientationUnknown;

/// A wrapper that turns when the test says so.  It adds no variable, so an
/// existing wrapper can become one.
@interface PuglIOSTestTurningWrapper : PuglWrapperView
@end

@implementation PuglIOSTestTurningWrapper

- (UIInterfaceOrientation)sceneOrientation
{
  return announcedOrientation;
}

@end

typedef enum {
  POINTER_KEEP,
  POINTER_HIDE,
  POINTER_UNREALIZE,
  POINTER_FREE,
} PuglIOSTestPointerAction;

typedef struct {
  PuglEventType            actionType; ///< Event that triggers the action
  PuglIOSTestPointerAction action;
  unsigned                 downs;
  unsigned                 moves;
  unsigned                 ups;
  unsigned                 cancels;
  unsigned                 clients;
  unsigned                 exposes;
  unsigned                 unrealizes;
  unsigned                 cancelsAtUnrealize;
  unsigned                 coalesced;
  PuglSpan                 widthAtCancel;
  PuglPointerEvent         last;
  PuglConfigureEvent       configure;
} PuglIOSTestPointerState;

static PuglStatus
puglIosTestPointerEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglIOSTestPointerState* const state =
    (PuglIOSTestPointerState*)puglGetHandle(view);

  switch (event->type) {
  case PUGL_POINTER_DOWN:
    ++state->downs;
    break;
  case PUGL_POINTER_MOVE:
    ++state->moves;
    state->coalesced +=
      !!(event->pointer.pointerFlags & PUGL_POINTER_IS_COALESCED);
    break;
  case PUGL_POINTER_UP:
    ++state->ups;
    break;
  case PUGL_POINTER_CANCEL:
    ++state->cancels;
    state->widthAtCancel = state->configure.width;
    break;
  case PUGL_CLIENT:
    ++state->clients;
    break;
  case PUGL_EXPOSE:
    ++state->exposes;
    break;
  case PUGL_CONFIGURE:
    state->configure = event->configure;
    break;
  case PUGL_UNREALIZE:
    ++state->unrealizes;
    state->cancelsAtUnrealize = state->cancels;
    break;
  default:
    break;
  }

  if (event->type >= PUGL_POINTER_DOWN && event->type <= PUGL_POINTER_CANCEL) {
    state->last = event->pointer;
  }

  if (state->action && event->type == state->actionType) {
    const PuglIOSTestPointerAction action = state->action;
    state->action                         = POINTER_KEEP;
    if (action == POINTER_HIDE) {
      puglHide(view);
    } else if (action == POINTER_UNREALIZE) {
      puglUnrealize(view);
    } else {
      puglFreeView(view);
    }
  }

  return PUGL_SUCCESS;
}

static PuglView*
puglIosTestPointerMakeView(PuglWorld* const               world,
                           UIView* const                  parent,
                           PuglIOSTestPointerState* const state)
{
  PuglView* const view = puglNewView(world);
  if (view) {
    puglSetHandle(view, state);
    puglSetBackend(view, puglStubBackend());
    puglSetEventFunc(view, puglIosTestPointerEvent);
    puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 320U, 180U);
    puglSetParent(view, (PuglNativeView)(uintptr_t)parent);
    if (puglShow(view, PUGL_SHOW_PASSIVE)) {
      puglFreeView(view);
      return NULL;
    }
  }

  return view;
}

@interface PuglIOSTestPointerTests : XCTestCase {
  UIView*                 host;
  PuglWorld*              world;
  PuglView*               view;
  PuglWrapperView*        wrapper;
  NSMutableArray*         touches;
  PuglIOSTestPointerState state;
}
@end

@implementation PuglIOSTestPointerTests

- (void)setUp
{
  [super setUp];
  memset(&state, 0, sizeof(state));
  host  = [[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, 640.0, 360.0)];
  world = puglNewWorld(PUGL_MODULE, 0U);
  view  = puglIosTestPointerMakeView(world, host, &state);
  XCTAssertNotEqual(view, NULL);
  wrapper = [view->impl->wrapperView retain];
  touches = [[NSMutableArray alloc] init];
  for (unsigned i = 0U; i < PUGL_IOS_MAX_CONTACTS + 2U; ++i) {
    PuglIOSTestTouch* const touch = [[PuglIOSTestTouch alloc] init];
    touch->position               = CGPointMake(10.0 + i, 20.0);
    [touches addObject:touch];
    [touch release];
  }
}

- (void)tearDown
{
  if (view) {
    puglFreeView(view);
  }
  puglFreeWorld(world);
  [touches release];
  [wrapper release];
  [host release];
  [super tearDown];
}

- (NSSet*)touch:(unsigned)index
{
  return [NSSet setWithObject:[touches objectAtIndex:index]];
}

- (void)begin:(unsigned)count
{
  for (unsigned i = 0U; i < count; ++i) {
    [wrapper touchesBegan:[self touch:i] withEvent:nil];
  }
}

- (void)testWrapperReceivesEveryFinger
{
  UIView* const hit = [host hitTest:CGPointMake(CGRectGetMidX(wrapper.frame),
                                                CGRectGetMidY(wrapper.frame))
                          withEvent:nil];
  XCTAssertEqual(hit, wrapper);
  XCTAssertTrue(hit.multipleTouchEnabled);
}

- (void)testTwoFingersAreIndependent
{
  [self begin:2U];
  const PuglPointerId second = state.last.id;
  XCTAssertEqual(state.downs, 2U);
  XCTAssertFalse(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);

  PuglIOSTestTouch* const touch = [touches objectAtIndex:0U];
  touch->position               = CGPointMake(50.0, 60.0);
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  const PuglPointerId first = state.last.id;
  const double        scale = puglGetScaleFactor(view);
  XCTAssertNotEqual(first, second);
  XCTAssertTrue(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);
  XCTAssertEqual(state.last.x, 50.0 * scale);
  XCTAssertEqual(state.last.y, 60.0 * scale);
  XCTAssertEqual(state.last.pointerType, PUGL_POINTER_TOUCH);

  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.last.id, first);
  [wrapper touchesMoved:[self touch:1U] withEvent:nil];
  XCTAssertEqual(state.last.id, second);

  // Another finger only becomes primary after every contact has lifted
  [wrapper touchesBegan:[self touch:0U] withEvent:nil];
  XCTAssertFalse(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  [wrapper touchesEnded:[self touch:1U] withEvent:nil];
  [wrapper touchesBegan:[self touch:1U] withEvent:nil];
  XCTAssertTrue(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);
}

- (void)testContactLimit
{
  [self begin:PUGL_IOS_MAX_CONTACTS - 1U];
  XCTAssertEqual(state.downs, PUGL_IOS_MAX_CONTACTS - 1U);
  [wrapper touchesBegan:[self touch:PUGL_IOS_MAX_CONTACTS - 1U] withEvent:nil];
  XCTAssertEqual(state.downs, PUGL_IOS_MAX_CONTACTS);

  // One more is ignored until it lifts, even if there is room before
  const unsigned extra = PUGL_IOS_MAX_CONTACTS;
  [wrapper touchesBegan:[self touch:extra] withEvent:nil];
  XCTAssertEqual(state.downs, PUGL_IOS_MAX_CONTACTS);
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.ups, 1U);
  [wrapper touchesMoved:[self touch:extra] withEvent:nil];
  [wrapper touchesEnded:[self touch:extra] withEvent:nil];
  XCTAssertEqual(state.moves, 0U);
  XCTAssertEqual(state.ups, 1U);

  [wrapper touchesBegan:[self touch:extra + 1U] withEvent:nil];
  XCTAssertEqual(state.downs, PUGL_IOS_MAX_CONTACTS + 1U);
  [wrapper touchesMoved:[self touch:extra + 1U] withEvent:nil];
  XCTAssertEqual(state.moves, 1U);
}

- (void)testIdentifiersSkipNoneAndActive
{
  [self begin:1U];
  const PuglPointerId first = state.last.id;
  wrapper->nextPointerId    = UINT32_MAX;
  [wrapper touchesBegan:[self touch:1U] withEvent:nil];
  XCTAssertEqual(state.last.id, UINT32_MAX);
  XCTAssertEqual(first, 1U);
  [wrapper touchesBegan:[self touch:2U] withEvent:nil];
  XCTAssertEqual(state.last.id, 2U);
}

- (void)testHideCancelsContacts
{
  [self begin:3U];
  XCTAssertEqual(puglHide(view), PUGL_SUCCESS);
  XCTAssertEqual(state.cancels, 3U);
  XCTAssertEqual(state.last.x, 12.0 * puglGetScaleFactor(view));

  // The fingers are still down, but they are no longer contacts of the view
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  [wrapper touchesCancelled:[self touch:1U] withEvent:nil];
  XCTAssertEqual(state.moves + state.ups, 0U);
  XCTAssertEqual(state.cancels, 3U);

  XCTAssertEqual(puglShow(view, PUGL_SHOW_PASSIVE), PUGL_SUCCESS);
  [wrapper touchesBegan:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.downs, 4U);
  XCTAssertTrue(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);
}

- (void)testUnrealizeCancelsContactsFirst
{
  [self begin:3U];
  XCTAssertEqual(puglUnrealize(view), PUGL_SUCCESS);
  XCTAssertEqual(state.unrealizes, 1U);
  XCTAssertEqual(state.cancelsAtUnrealize, 3U);
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.ups, 0U);
}

- (void)testFreeIsSilent
{
  [self begin:3U];
  puglFreeView(view);
  view = NULL;
  XCTAssertEqual(state.cancels, 0U);
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.ups, 0U);
}

- (void)testHideBeforeTheNextFingerOfTheSameEvent
{
  NSSet* const both = [NSSet
    setWithObjects:[touches objectAtIndex:0U], [touches objectAtIndex:1U], nil];
  state.actionType  = PUGL_POINTER_DOWN;
  state.action      = POINTER_HIDE;
  [wrapper touchesBegan:both withEvent:nil];
  XCTAssertEqual(state.downs, 1U);
  XCTAssertEqual(state.cancels, 1U);
  for (unsigned i = 0U; i < PUGL_IOS_MAX_CONTACTS; ++i) {
    XCTAssertEqual(wrapper->contacts[i].touch, NULL);
  }
}

- (void)testReusedTouchReplacesItsContact
{
  [self begin:1U];
  const PuglPointerId first = state.last.id;
  [self begin:1U];
  XCTAssertEqual(state.cancels, 1U);
  XCTAssertNotEqual(state.last.id, first);
  XCTAssertTrue(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);
  const PuglPointerId second = state.last.id;
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.last.id, second);
  for (unsigned i = 0U; i < PUGL_IOS_MAX_CONTACTS; ++i) {
    XCTAssertEqual(wrapper->contacts[i].touch, NULL);
  }
}

- (void)testCoalescedSamples
{
  PuglIOSTestCoalescedEvent* const event =
    [[[PuglIOSTestCoalescedEvent alloc] init] autorelease];
  event->samples = [touches subarrayWithRange:NSMakeRange(3U, 3U)];

  [self begin:1U];
  [wrapper touchesMoved:[self touch:0U] withEvent:event];
  XCTAssertEqual(state.moves, 3U);
  XCTAssertEqual(state.coalesced, 2U);
  XCTAssertFalse(state.last.pointerFlags & PUGL_POINTER_IS_COALESCED);
  XCTAssertEqual(state.last.x, 15.0 * puglGetScaleFactor(view));

  // The samples stop when the handler of one of them cancels the contact
  state.actionType = PUGL_POINTER_MOVE;
  state.action     = POINTER_HIDE;
  [wrapper touchesMoved:[self touch:0U] withEvent:event];
  XCTAssertEqual(state.moves, 4U);
  XCTAssertEqual(state.cancels, 1U);
}

- (void)testCancelHandlerCanEndTheView
{
  // Another view of the same world keeps its own contact all along
  [self begin:1U];

  const PuglIOSTestPointerAction actions[] = {
    POINTER_HIDE, POINTER_UNREALIZE, POINTER_FREE};
  for (unsigned hide = 0U; hide < 2U; ++hide) {
    for (unsigned i = 0U; i < 3U; ++i) {
      PuglIOSTestPointerState other = {0};
      PuglView* const ended = puglIosTestPointerMakeView(world, host, &other);
      PuglWrapperView* const endedWrapper = [ended->impl->wrapperView retain];
      for (unsigned t = 0U; t < 3U; ++t) {
        [endedWrapper touchesBegan:[self touch:t] withEvent:nil];
      }

      other.actionType = PUGL_POINTER_CANCEL;
      other.action     = actions[i];
      (void)(hide ? puglHide(ended) : puglUnrealize(ended));

      // Each contact is cancelled once at most, and freeing is silent
      XCTAssertEqual(other.cancels, actions[i] == POINTER_FREE ? 1U : 3U);
      XCTAssertLessThanOrEqual(other.unrealizes, 1U);
      for (unsigned c = 0U; c < PUGL_IOS_MAX_CONTACTS; ++c) {
        XCTAssertEqual(endedWrapper->contacts[c].touch, NULL);
      }

      if (actions[i] != POINTER_FREE) {
        puglFreeView(ended);
      }
      [endedWrapper release];
    }
  }

  XCTAssertEqual(state.downs, 1U);
  XCTAssertEqual(state.cancels, 0U);
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.ups, 1U);
}

/// Let the test choose the orientation, with fingers down in portrait
- (void)beginInPortrait:(unsigned)count
{
  object_setClass(wrapper, [PuglIOSTestTurningWrapper class]);
  announcedOrientation = UIInterfaceOrientationPortrait;
  [self begin:count];
  XCTAssertEqual(state.cancels, 0U);
}

- (void)testTurnWithLayoutCancelsContacts
{
  [self beginInPortrait:2U];
  const PuglSpan width = state.configure.width;
  announcedOrientation = UIInterfaceOrientationLandscapeLeft;
  wrapper.frame        = CGRectMake(0.0, 0.0, 200.0, 300.0);
  [wrapper layoutSubviews];
  XCTAssertEqual(state.cancels, 2U);

  // The contacts end while the client has the size that they refer to
  XCTAssertNotEqual(state.configure.width, width);
  XCTAssertEqual(state.widthAtCancel, width);
  [wrapper layoutSubviews];

  // The fingers that are still down are ignored until they lift
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  [wrapper touchesCancelled:[self touch:1U] withEvent:nil];
  XCTAssertEqual(state.moves, 0U);
  XCTAssertEqual(state.ups, 0U);
  XCTAssertEqual(state.cancels, 2U);

  // Then a finger is reported as usual
  [wrapper touchesBegan:[self touch:0U] withEvent:nil];
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.downs, 3U);
  XCTAssertEqual(state.moves, 1U);
  XCTAssertEqual(state.ups, 1U);
  XCTAssertEqual(state.cancels, 2U);
}

- (void)testTurnWithoutLayoutIsSeenByTheNextTouch
{
  // A half turn, or a view with a fixed size: UIKit asks for no layout
  [self beginInPortrait:2U];
  announcedOrientation = UIInterfaceOrientationPortraitUpsideDown;
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.cancels, 2U);
  XCTAssertEqual(state.moves, 0U);

  [wrapper touchesBegan:[self touch:2U] withEvent:nil];
  announcedOrientation = UIInterfaceOrientationPortrait;
  [wrapper touchesEnded:[self touch:2U] withEvent:nil];
  XCTAssertEqual(state.cancels, 3U);
  XCTAssertEqual(state.ups, 0U);

  [wrapper touchesBegan:[self touch:3U] withEvent:nil];
  announcedOrientation = UIInterfaceOrientationLandscapeRight;
  [wrapper touchesBegan:[self touch:4U] withEvent:nil];
  XCTAssertEqual(state.cancels, 4U);
  XCTAssertEqual(state.downs, 5U);
  XCTAssertTrue(state.last.pointerFlags & PUGL_POINTER_IS_PRIMARY);
}

- (void)testSizeChangeKeepsContacts
{
  // The first contact begins in no window, so before any known orientation
  [self begin:1U];
  XCTAssertEqual(wrapper->contactOrientation, UIInterfaceOrientationUnknown);
  object_setClass(wrapper, [PuglIOSTestTurningWrapper class]);
  announcedOrientation = UIInterfaceOrientationPortrait;
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  wrapper.frame = CGRectMake(0.0, 0.0, 200.0, 300.0);
  [wrapper layoutSubviews];

  // A view that leaves its window for a moment has no known orientation
  announcedOrientation = UIInterfaceOrientationUnknown;
  [wrapper layoutSubviews];
  announcedOrientation = UIInterfaceOrientationPortrait;
  [wrapper touchesMoved:[self touch:0U] withEvent:nil];
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.cancels, 0U);
  XCTAssertEqual(state.moves, 2U);
  XCTAssertEqual(state.ups, 1U);
}

- (void)testTurnHandlerCanEndTheView
{
  const PuglIOSTestPointerAction actions[] = {
    POINTER_HIDE, POINTER_UNREALIZE, POINTER_FREE};
  for (unsigned i = 0U; i < 6U; ++i) {
    [self beginInPortrait:2U];
    state.actionType     = PUGL_POINTER_CANCEL;
    state.action         = actions[i / 2U];
    announcedOrientation = UIInterfaceOrientationLandscapeLeft;
    if (i % 2U) {
      [wrapper layoutSubviews];
    } else {
      [wrapper touchesBegan:[self touch:2U] withEvent:nil];
    }

    // The contacts end once, and the new finger does not start one
    XCTAssertEqual(state.downs, 2U);
    XCTAssertEqual(state.cancels, actions[i / 2U] == POINTER_FREE ? 1U : 2U);
    if (actions[i / 2U] == POINTER_FREE) {
      view = NULL;
    }
    [self tearDown];
    [self setUp];
  }
}

- (void)testTurnHandlerCanFreeTheViewInASizeRequest
{
  [self beginInPortrait:1U];
  state.actionType     = PUGL_POINTER_CANCEL;
  state.action         = POINTER_FREE;
  announcedOrientation = UIInterfaceOrientationLandscapeLeft;
  puglSetSizeHint(view, PUGL_CURRENT_SIZE, 200U, 300U);
  view = NULL;
  XCTAssertEqual(state.cancels, 1U);
  XCTAssertEqual(wrapper->puglview, NULL);
}

- (void)testRealTurn
{
  if (@available(iOS 16.0, *)) {
    UIWindowScene* const scene =
      (UIWindowScene*)[UIApplication sharedApplication]
        .connectedScenes.anyObject;
    UIWindow* const window =
      [[[UIWindow alloc] initWithWindowScene:scene] autorelease];
    window.rootViewController = [[[UIViewController alloc] init] autorelease];
    [window makeKeyAndVisible];
    [window.rootViewController.view addSubview:host];

    __block bool refused = false;
    void (^const turn)(UIInterfaceOrientationMask, UIInterfaceOrientation) =
      ^(UIInterfaceOrientationMask mask, UIInterfaceOrientation orientation) {
        [scene requestGeometryUpdateWithPreferences:
                 [[[UIWindowSceneGeometryPreferencesIOS alloc]
                   initWithInterfaceOrientations:mask] autorelease]
                                       errorHandler:^(NSError* error) {
                                         (void)error;
                                         refused = true;
                                       }];
        NSDate* const limit = [NSDate dateWithTimeIntervalSinceNow:5.0];
        while (scene.interfaceOrientation != orientation && !refused &&
               [limit timeIntervalSinceNow] > 0.0) {
          [[NSRunLoop currentRunLoop]
            runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
        }
      };

    turn(UIInterfaceOrientationMaskPortrait, UIInterfaceOrientationPortrait);
    [self begin:1U];
    turn(UIInterfaceOrientationMaskLandscapeRight,
         UIInterfaceOrientationLandscapeRight);
    const bool turned =
      scene.interfaceOrientation == UIInterfaceOrientationLandscapeRight;
    [wrapper touchesMoved:[self touch:0U] withEvent:nil];
    const unsigned moves   = state.moves;
    const unsigned cancels = state.cancels;

    turn(UIInterfaceOrientationMaskPortrait, UIInterfaceOrientationPortrait);
    [host removeFromSuperview];
    window.hidden = YES;

    if (refused) {
      XCTSkip(@"This device does not let an application turn itself");
    }
    XCTAssertTrue(turned);
    XCTAssertEqual(moves, 0U);
    XCTAssertEqual(cancels, 1U);
  } else {
    XCTSkip(@"An application can only turn itself since iOS 16");
  }
}

- (void)testEndedContactIsNotCancelled
{
  [self begin:2U];
  state.actionType = PUGL_POINTER_UP;
  state.action     = POINTER_HIDE;
  [wrapper touchesEnded:[self touch:0U] withEvent:nil];
  XCTAssertEqual(state.ups, 1U);
  XCTAssertEqual(state.cancels, 1U);
}

- (void)testEventQueueLimit
{
  PuglEvent event;
  memset(&event, 0, sizeof(event));
  event.client.type = PUGL_CLIENT;

  for (unsigned i = 0U; i < PUGL_IOS_MAX_PENDING_EVENTS; ++i) {
    XCTAssertEqual(puglSendEvent(view, &event), PUGL_SUCCESS);
  }
  XCTAssertEqual(puglSendEvent(view, &event), PUGL_FAILURE);

  XCTAssertEqual(puglUpdate(world, 0.0), PUGL_SUCCESS);
  XCTAssertEqual(state.clients, PUGL_IOS_MAX_PENDING_EVENTS);
  XCTAssertEqual(puglSendEvent(view, &event), PUGL_SUCCESS);
}

- (void)testAnnouncedSizes
{
  const CGFloat scale = (CGFloat)puglGetScaleFactor(view);

  PuglIOSTestFrameWrapper* const large =
    [[PuglIOSTestFrameWrapper alloc] initWithFrame:CGRectZero];
  large->puglview = view;

  const struct {
    CGFloat   points;
    PuglSpan  span;
    PuglCoord coord;
  } cases[] = {
    {0.0, 1U, 0},
    {-10.0 / scale, 1U, -10},
    {NAN, 1U, 0},
    {10.0 / scale, 10U, 10},
    {32766.0 / scale, 32766U, 32766},
    {32767.0 / scale, 32767U, 32767},
    {32768.0 / scale, 32767U, 32767},
    {65537.0 / scale, 32767U, 32767},
    {1.0e300, 32767U, 32767},
    {INFINITY, 32767U, 32767},
  };
  for (unsigned i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    large->announced = CGRectMake(
      -cases[i].points, cases[i].points, cases[i].points, cases[i].points);
    [large dispatchCurrentConfiguration];
    XCTAssertEqual(state.configure.width, cases[i].span);
    XCTAssertEqual(state.configure.height, cases[i].span);
    XCTAssertEqual(state.configure.x, -cases[i].coord);
    XCTAssertEqual(state.configure.y, cases[i].coord);
  }

  large->puglview = NULL;
  [large release];
}

- (void)testAncestorCenter
{
  const CGFloat                scale  = (CGFloat)puglGetScaleFactor(view);
  PuglIOSTestBoundsView* const parent = [[PuglIOSTestBoundsView alloc] init];
  view->transientParent               = (PuglNativeView)(uintptr_t)parent;

  parent->announced = CGRectMake(0.0, 0.0, 200.0 / scale, 100.0 / scale);
  XCTAssertEqual(puglGetAncestorCenter(view).x, 100);
  XCTAssertEqual(puglGetAncestorCenter(view).y, 50);
  parent->announced = CGRectMake(0.0, 0.0, 66000.0 / scale, 1.0e300);
  XCTAssertEqual(puglGetAncestorCenter(view).x, INT16_MAX);
  XCTAssertEqual(puglGetAncestorCenter(view).y, INT16_MAX);

  view->transientParent = 0U;
  [parent release];
}

- (void)testStubViewHasNoBitmap
{
  UIView* const drawView = view->impl->drawView;
  XCTAssertFalse([drawView respondsToSelector:@selector(drawRect:)] &&
                 [drawView methodForSelector:@selector(drawRect:)] !=
                   [UIView instanceMethodForSelector:@selector(drawRect:)]);

  state.exposes = 0U;
  [drawView setNeedsDisplay];
  [drawView.layer displayIfNeeded];
  XCTAssertEqual(state.exposes, 1U);
  XCTAssertNil(drawView.layer.contents);

  XCTAssertEqual(puglObscureRegion(view, 0, 0, 10U, 10U), PUGL_SUCCESS);
  [drawView.layer displayIfNeeded];
  XCTAssertEqual(state.exposes, 2U);
}

- (unsigned)exposesNow
{
  state.exposes = 0U;
  [view->impl->drawView.layer displayIfNeeded];
  return state.exposes;
}

/// Return whether the view stops asking for exposures
- (bool)comesToRest
{
  for (unsigned i = 0U; i < 10U; ++i) {
    [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
    if (![self exposesNow]) {
      return true;
    }
  }

  return false;
}

- (void)testSafeAreaExposesTheView
{
  UIWindowScene* const scene =
    (UIWindowScene*)[UIApplication.sharedApplication.connectedScenes anyObject];
  UIWindow* const window = [[UIWindow alloc] initWithWindowScene:scene];
  UIViewController* const controller = [[UIViewController alloc] init];
  window.rootViewController          = controller;
  window.hidden                      = NO;
  host.frame                         = controller.view.bounds;
  puglSetSizeHint(view,
                  PUGL_CURRENT_SIZE,
                  (PuglSpan)(host.bounds.size.width * 2.0),
                  (PuglSpan)(host.bounds.size.height * 2.0));
  wrapper.frame = host.bounds;

  [controller.view addSubview:host];
  XCTAssertTrue([self comesToRest]);

  // The view leaves its window and comes back
  [host removeFromSuperview];
  XCTAssertTrue([self comesToRest]);
  [controller.view addSubview:host];
  XCTAssertGreaterThanOrEqual([self exposesNow], 1U);
  XCTAssertTrue([self comesToRest]);

  // Other insets, at the same size
  const PuglSpan width               = state.configure.width;
  const PuglSpan height              = state.configure.height;
  const CGFloat  bottom              = wrapper.safeAreaInsets.bottom;
  controller.additionalSafeAreaInsets = UIEdgeInsetsMake(0.0, 0.0, 50.0, 0.0);
  [window layoutIfNeeded];
  XCTAssertEqualWithAccuracy(wrapper.safeAreaInsets.bottom, bottom + 50.0, 0.5);
  XCTAssertGreaterThanOrEqual([self exposesNow], 1U);
  XCTAssertTrue([self comesToRest]);
  XCTAssertEqual(state.configure.width, width);
  XCTAssertEqual(state.configure.height, height);

  // A wrapper that outlives its view
  puglFreeView(view);
  view = NULL;
  [wrapper safeAreaInsetsDidChange];

  [host removeFromSuperview];
  window.hidden = YES;
  [controller release];
  [window release];
}

@end
