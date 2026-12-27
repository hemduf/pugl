// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#include "internal.h"
#include "ios.h"

#include <pugl/ios.h>
#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <UIKit/UIKit.h>
#import <XCTest/XCTest.h>

/// What an application does to add a protocol
@interface PuglIOSTestCustomTextInputView : PuglTextInputView {
@public
  unsigned inserted;
}
@end

@implementation PuglIOSTestCustomTextInputView

- (void)insertText:(NSString*)text
{
  ++inserted;
  [super insertText:text];
}

@end

typedef struct {
  unsigned focusIn;
  unsigned focusOut;
  uint32_t character;
} PuglIOSTestCustomState;

static PuglStatus
puglIosTestCustomEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglIOSTestCustomState* const state =
    (PuglIOSTestCustomState*)puglGetHandle(view);

  if (state && event->type == PUGL_FOCUS_IN) {
    ++state->focusIn;
  } else if (state && event->type == PUGL_FOCUS_OUT) {
    ++state->focusOut;
  } else if (state && event->type == PUGL_TEXT) {
    state->character = event->text.character;
  }

  return PUGL_SUCCESS;
}

@interface PuglIOSTestTextInputPrefixTests : XCTestCase
@end

@implementation PuglIOSTestTextInputPrefixTests

- (void)testRuntimeResponderTopologyUsesConsumerPrefix
{
  XCTAssertEqualObjects(NSStringFromClass([PuglWrapperView class]),
                        @"PuglIOSTestWrapperView");
  XCTAssertEqualObjects(NSStringFromClass([PuglTextInputView class]),
                        @"PuglIOSTestTextInputView");

  XCTAssertFalse([PuglWrapperView conformsToProtocol:@protocol(UIKeyInput)]);
  XCTAssertTrue([PuglTextInputView conformsToProtocol:@protocol(UIKeyInput)]);
}

- (void)testTextInputClass
{
  UIView* const parent =
    [[[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, 100.0, 50.0)]
      autorelease];
  PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0U);
  PuglView* const view = puglNewView(world);
  puglSetEventFunc(view, puglIosTestCustomEvent);
  puglSetBackend(view, puglStubBackend());
  puglSetParent(view, (PuglNativeView)parent);
  puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 100, 50);

  Class const custom = [PuglIOSTestCustomTextInputView class];
  XCTAssertEqual(puglSetTextInputClass(NULL, custom), PUGL_BAD_PARAMETER);
  XCTAssertEqual(puglSetTextInputClass(view, [UIView class]),
                 PUGL_BAD_PARAMETER);
  XCTAssertEqual(puglSetTextInputClass(view, [PuglWrapperView class]),
                 PUGL_BAD_PARAMETER);

  // A refused class changes nothing
  XCTAssertEqual(puglRealize(view), PUGL_SUCCESS);
  XCTAssertEqual([view->impl->textInputView class], [PuglTextInputView class]);
  XCTAssertEqual(puglSetTextInputClass(view, custom), PUGL_FAILURE);
  XCTAssertEqual(puglUnrealize(view), PUGL_SUCCESS);

  XCTAssertEqual(puglSetTextInputClass(view, custom), PUGL_SUCCESS);
  XCTAssertEqual(puglRealize(view), PUGL_SUCCESS);
  PuglTextInputView* const textInputView =
    [[view->impl->textInputView retain] autorelease];
  XCTAssertEqual([textInputView class], custom);
  XCTAssertEqual(textInputView->puglview, view);
  XCTAssertEqual(textInputView.superview, view->impl->wrapperView);
  XCTAssertEqual(puglUnrealize(view), PUGL_SUCCESS);
  XCTAssertTrue(textInputView->puglview == NULL);

  // The class stays for the next realization, and Nil gives the default back
  XCTAssertEqual(puglRealize(view), PUGL_SUCCESS);
  XCTAssertEqual([view->impl->textInputView class], custom);
  XCTAssertEqual(puglUnrealize(view), PUGL_SUCCESS);
  XCTAssertEqual(puglSetTextInputClass(view, Nil), PUGL_SUCCESS);
  XCTAssertEqual(puglRealize(view), PUGL_SUCCESS);
  XCTAssertEqual([view->impl->textInputView class], [PuglTextInputView class]);

  puglFreeView(view);
  puglFreeWorld(world);
}

- (void)testTextInputClassKeepsFocusAndText
{
  UIWindow* const window =
    [[UIWindow alloc] initWithFrame:CGRectMake(0.0, 0.0, 640.0, 360.0)];
  UIViewController* const controller = [[UIViewController alloc] init];
  window.rootViewController = controller;
  [window makeKeyAndVisible];
  [controller.view layoutIfNeeded];

  PuglIOSTestCustomState state = {0U, 0U, 0U};
  PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0U);
  PuglView* const view = puglNewView(world);
  puglSetHandle(view, &state);
  puglSetEventFunc(view, puglIosTestCustomEvent);
  puglSetBackend(view, puglStubBackend());
  puglSetParent(view, (PuglNativeView)controller.view);
  puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 100, 50);
  XCTAssertEqual(
    puglSetTextInputClass(view, [PuglIOSTestCustomTextInputView class]),
    PUGL_SUCCESS);
  XCTAssertEqual(puglRealize(view), PUGL_SUCCESS);
  XCTAssertEqual(puglShow(view, PUGL_SHOW_PASSIVE), PUGL_SUCCESS);
  XCTAssertEqual(puglGrabFocus(view), PUGL_SUCCESS);
  XCTAssertEqual(state.focusIn, 1U);

  // The view keeps its focus while the subclass takes the text and gives it up
  PuglIOSTestCustomTextInputView* const textInputView =
    (PuglIOSTestCustomTextInputView*)view->impl->textInputView;
  XCTAssertEqual(puglStartTextInput(view), PUGL_SUCCESS);
  XCTAssertTrue(textInputView.isFirstResponder);
  XCTAssertTrue(puglIsTextInputActive(view));
  [textInputView insertText:@"a"];
  XCTAssertEqual(textInputView->inserted, 1U);
  XCTAssertEqual(state.character, (uint32_t)'a');
  XCTAssertEqual(puglStopTextInput(view), PUGL_SUCCESS);
  XCTAssertFalse(textInputView.isFirstResponder);
  XCTAssertTrue(puglHasFocus(view));
  XCTAssertEqual(state.focusIn, 1U);
  XCTAssertEqual(state.focusOut, 0U);

  // The user closes the keyboard: UIKit chooses the next first responder, which
  // can be the native view
  XCTAssertEqual(puglStartTextInput(view), PUGL_SUCCESS);
  XCTAssertTrue([textInputView resignFirstResponder]);
  XCTAssertFalse(puglIsTextInputActive(view));
  XCTAssertEqual(state.focusOut,
                 view->impl->wrapperView.isFirstResponder ? 0U : 1U);
  XCTAssertEqual(puglHasFocus(view), state.focusOut == 0U);

  puglFreeView(view);
  puglFreeWorld(world);
  window.hidden = YES;
  window.rootViewController = nil;
  [controller release];
  [window release];
}

@end
