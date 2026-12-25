// Copyright 2012-2026 David Robillard <d@drobilla.net>
// Copyright 2017 Hanspeter Portner <dev@open-music-kontrollers.ch>
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_MAC_H
#define PUGL_SRC_MAC_H

#include "types.h"

#include <pugl/pugl.h>

#import <AppKit/NSApplication.h>
#import <AppKit/NSCursor.h>
#import <AppKit/NSTextInputClient.h>
#import <AppKit/NSView.h>
#import <AppKit/NSWindow.h>
#import <Foundation/NSArray.h>
#import <Foundation/NSGeometry.h>

#include <stdint.h>

@interface PuglWrapperView : NSView<NSTextInputClient, NSDraggingDestination>

- (bool)isOpaque;
- (void)dispatchBlank;
- (void)dispatchExpose:(NSRect)rect type:(PuglEventType)type;
- (void)dispatchFlush;
- (void)setReshaped;
- (void)screenDidChange:(NSNotification*)notification;

// A subclass may preserve logical focus during a temporary responder handoff.
// It must return NO when the view is hidden, detached, or its host loses focus.
- (BOOL)puglPreserveEmbeddedFocus;

@end

@interface PuglWindow : NSWindow
@end

struct PuglWorldInternalsImpl {
  NSApplication*     app;
  NSAutoreleasePool* autoreleasePool;
};

struct PuglInternalsImpl {
  NSApplication*   app;
  PuglWrapperView* wrapperView;
  NSView*          drawView;
  NSCursor*        cursor;
  PuglWindow*      window;
  NSMutableArray*  registeredDropTypes;
  uint32_t         mods;
  bool             mouseTracked;
  double           minSizeScale; ///< Scale factor of PUGL_MIN_SIZE, or zero
  double           maxSizeScale; ///< Scale factor of PUGL_MAX_SIZE, or zero
};

#endif // PUGL_SRC_MAC_H
