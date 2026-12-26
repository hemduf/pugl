// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_IOS_H
#define PUGL_SRC_IOS_H

#include <pugl/pugl.h>

#import <UIKit/UIKit.h>

#include <mach/mach_time.h>

#include <stdbool.h>
#include <stdint.h>

/*
   Objective-C class names are process-global, even when Pugl is statically
   linked into a plug-in bundle.  Consumers that may coexist with another
   embedded copy of Pugl must define PUGL_OBJC_CLASS_PREFIX to a consumer-unique
   identifier (for example, MyPluginPugl) to avoid runtime class collisions.
*/
#ifndef PUGL_OBJC_CLASS_PREFIX
#  error "PUGL_OBJC_CLASS_PREFIX must be a consumer-unique Objective-C class prefix"
#endif

#define PUGL_OBJC_JOIN_INNER(a, b) a##b
#define PUGL_OBJC_JOIN(a, b) PUGL_OBJC_JOIN_INNER(a, b)
#define PuglWrapperView PUGL_OBJC_JOIN(PUGL_OBJC_CLASS_PREFIX, WrapperView)
#define PuglTextInputView PUGL_OBJC_JOIN(PUGL_OBJC_CLASS_PREFIX, TextInputView)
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

@interface PuglTextInputView : UIView <UIKeyInput> {
@public
  PuglView* puglview;
}
@end

struct PuglWorldInternalsImpl {
  UIScreen*                 screen;
  struct mach_timebase_info timebaseInfo;
};

struct PuglInternalsImpl {
  PuglWrapperView*   wrapperView;
  PuglTextInputView* textInputView;
  UIView*            drawView;
  UIWindow*        window;
  UIViewController* viewController;
  NSData*          clipboardData;
  NSString*        clipboardType;
  bool             responderTransfer;
};

#endif // PUGL_SRC_IOS_H
