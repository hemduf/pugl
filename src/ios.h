// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_IOS_H
#define PUGL_SRC_IOS_H

#include <pugl/ios.h>
#include <pugl/pugl.h>

#import <UIKit/UIKit.h>

#include <mach/mach_time.h>

#include <stdbool.h>
#include <stdint.h>

#define PuglWrapperView PUGL_OBJC_JOIN(PUGL_OBJC_CLASS_PREFIX, WrapperView)
#define PuglOpenGLView PUGL_OBJC_JOIN(PUGL_OBJC_CLASS_PREFIX, OpenGLView)
#define PuglStubView PUGL_OBJC_JOIN(PUGL_OBJC_CLASS_PREFIX, StubView)

/// Maximum number of simultaneous contacts tracked per view
#define PUGL_IOS_MAX_CONTACTS 16U

/// Maximum number of events that wait for puglUpdateWorld() per view
#define PUGL_IOS_MAX_PENDING_EVENTS 256U

/// An active touch or pen contact
typedef struct {
  const void*     touch;   ///< Address of the UITouch, or null if unused
  PuglPointerId   id;      ///< Identifier in events
  PuglPointerType type;    ///< Physical source
  double          x;       ///< Last reported view-relative X coordinate
  double          y;       ///< Last reported view-relative Y coordinate
  bool            primary; ///< First contact of the sequence
} PuglIosContact;

@interface PuglWrapperView : UIView {
@public
  PuglView*              puglview;
  NSMutableDictionary*   userTimers;
  NSMutableArray*        pendingEvents;
  NSLock*                pendingEventLock;
  PuglIosContact         contacts[PUGL_IOS_MAX_CONTACTS];
  PuglPointerId          nextPointerId;
  UIInterfaceOrientation contactOrientation; ///< Last known, 0 before
}

- (void)dispatchExpose:(CGRect)rect;
- (PuglStatus)dispatchCurrentConfiguration;
- (PuglStatus)queueEvent:(const PuglEvent*)event;
- (void)drainPendingEvents;
- (void)cancelContacts;
- (UIInterfaceOrientation)sceneOrientation;

@end

struct PuglWorldInternalsImpl {
  UIScreen*                 screen;
  struct mach_timebase_info timebaseInfo;
};

struct PuglInternalsImpl {
  PuglWrapperView*   wrapperView;
  PuglTextInputView* textInputView;
  Class              textInputClass;
  UIView*            drawView;
  UIWindow*        window;
  UIViewController* viewController;
  NSData*          clipboardData;
  NSString*        clipboardType;
  bool             responderTransfer;
};

#endif // PUGL_SRC_IOS_H
