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
@interface PuglIOSTestCustomTextInputView : PuglTextInputView
@end

@implementation PuglIOSTestCustomTextInputView
@end

static PuglStatus
puglIosTestIgnoreEvent(PuglView* const view, const PuglEvent* const event)
{
  (void)view;
  (void)event;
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
  puglSetEventFunc(view, puglIosTestIgnoreEvent);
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

@end
