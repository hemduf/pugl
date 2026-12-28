// Copyright 2012-2026 David Robillard <d@drobilla.net>
// Copyright 2017 Hanspeter Portner <dev@open-music-kontrollers.ch>
// SPDX-License-Identifier: ISC

#include "mac.h"

#include "internal.h"
#include "macros.h"
#include "platform.h"

#include <pugl/pugl.h>

#import <AppKit/NSApplication.h>
#import <AppKit/NSCursor.h>
#import <AppKit/NSLayoutConstraint.h>
#import <AppKit/NSPasteboardItem.h>
#import <AppKit/NSResponder.h>
#import <AppKit/NSScreen.h>
#import <AppKit/NSTrackingArea.h>
#import <AppKit/NSView.h>
#import <AppKit/NSWindow.h>
#import <AppKit/NSWindowScripting.h>
#import <CoreVideo/CVDisplayLink.h>
#import <Foundation/NSArray.h>
#import <Foundation/NSGeometry.h>

#include <stdint.h>
#include <stdlib.h>

// NOLINTBEGIN(performance-no-int-to-ptr)

#ifndef __MAC_10_10
typedef NSUInteger NSEventModifierFlags;
typedef NSUInteger NSEventSubtype;
#endif

#ifndef __MAC_10_12
typedef NSUInteger NSWindowStyleMask;
#endif

typedef struct {
  const char* uti;
  const char* mimeType;
} Datatype;

#define NUM_DATATYPES 16

static const Datatype kDatatypes[NUM_DATATYPES + 1] = {
  {"com.apple.pasteboard.promised-file-url", "text/uri-list"},
  {"org.7-zip.7-zip-archive", "application/x-7z-compressed"},
  {"org.gnu.gnu-zip-tar-archive", "application/tar+gzip"},
  {"public.7z-archive", "application/x-7z-compressed"},
  {"public.cpio-archive", "application/x-cpio"},
  {"public.deb-archive", "application/vnd.debian.binary-package"},
  {"public.file-url", "text/uri-list"},
  {"public.html", "text/html"},
  {"public.png", "image/png"},
  {"public.rar-archive", "application/x-rar-compressed"},
  {"public.rpm-archive", "application/x-rpm"},
  {"public.rtf", "text/rtf"},
  {"public.url", "text/uri-list"},
  {"public.utf8-plain-text", "text/plain"},
  {"public.utf8-tab-separated-values-text", "text/tab-separated-values"},
  {"public.xz-archive", "application/x-xz"},
  {NULL, NULL},
};

static NSString*
mimeTypeForUti(const NSString* const uti)
{
  const char* const utiString = [uti UTF8String];

  // First try internal map to override types the system won't convert sensibly
  for (const Datatype* datatype = kDatatypes; datatype->uti; ++datatype) {
    if (!strcmp(utiString, datatype->uti)) {
      return [NSString stringWithUTF8String:datatype->mimeType];
    }
  }

  // Try to get the MIME type from the system
  return (NSString*)CFBridgingRelease(UTTypeCopyPreferredTagWithClass(
    (__bridge CFStringRef)uti, kUTTagClassMIMEType));
}

static NSString*
utiForMimeType(const NSString* const mimeType)
{
  const char* const mimeTypeString = [mimeType UTF8String];

  // First try internal map to override types the system won't convert sensibly
  for (const Datatype* datatype = kDatatypes; datatype->mimeType; ++datatype) {
    if (!strcmp(mimeTypeString, datatype->mimeType)) {
      return [NSString stringWithUTF8String:datatype->uti];
    }
  }

  // Try to get the UTI from the system
  CFStringRef uti = UTTypeCreatePreferredIdentifierForTag(
    kUTTagClassMIMEType, (__bridge CFStringRef)mimeType, NULL);

  if (uti && !UTTypeIsDynamic(uti)) {
    CFRelease(uti);
    uti = NULL;
  }

  return (NSString*)CFBridgingRelease(uti);
}

static NSRect
rectToScreen(const NSScreen* screen, NSRect rect)
{
  const double screenHeight = [screen frame].size.height;

  rect.origin.y = screenHeight - rect.origin.y - rect.size.height;
  return rect;
}

static NSRect
rectFromScreen(const NSScreen* screen, NSRect rect)
{
  /* The math happens to work out to the same expression because this is just
     an inversion of the Y axis based on the screen height.  This function is
     preserved to make the code clearer and more future-proof since the use
     cases are distinctly either a "from" or "to" conversion. */

  return rectToScreen(screen, rect);
}

// Return the screen of a view, defaulting to the main screen
static NSScreen*
viewScreen(const PuglView* view)
{
  return view->impl->window ? [view->impl->window screen]
         : [view->impl->wrapperView window]
           ? [[view->impl->wrapperView window] screen]
           : [NSScreen mainScreen];
}

// Return a screen at a point, defaulting to the main screen
static NSScreen*
pointScreen(const PuglPoint point)
{
  const NSArray<NSScreen*>* const screens    = [NSScreen screens];
  const NSUInteger                numScreens = [screens count];
  for (NSUInteger i = 0; i < numScreens; ++i) {
    const NSRect frame = [[screens objectAtIndex:i] frame];
    if (point.x >= frame.origin.x &&
        point.x < frame.origin.x + frame.size.width &&
        point.y >= frame.origin.y &&
        point.y < frame.origin.y + frame.size.height) {
      return [screens objectAtIndex:i];
    }
  }

  return [NSScreen mainScreen];
}

static CGDirectDisplayID
screenDisplayID(const NSScreen* const screen)
{
  NSDictionary* const desc         = [screen deviceDescription];
  NSNumber* const     screenNumber = [desc objectForKey:@"NSScreenNumber"];
  return screenNumber.unsignedIntValue;
}

static NSRect
nsRectToPoints(const PuglView* view, const NSRect rect)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakeRect(rect.origin.x / scaleFactor,
                    rect.origin.y / scaleFactor,
                    rect.size.width / scaleFactor,
                    rect.size.height / scaleFactor);
}

static NSRect
nsRectFromPoints(const PuglView* view, const NSRect rect)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakeRect(rect.origin.x * scaleFactor,
                    rect.origin.y * scaleFactor,
                    rect.size.width * scaleFactor,
                    rect.size.height * scaleFactor);
}

static NSPoint
nsPointFromPoints(const PuglView* view, const NSPoint point)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakePoint(point.x * scaleFactor, point.y * scaleFactor);
}

static NSSize
sizePoints(PuglView* view, const PuglSpan width, const PuglSpan height)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakeSize(width / scaleFactor, height / scaleFactor);
}

static PuglViewStyleFlags
getCurrentViewStyleFlags(PuglView* const view)
{
  const bool isResizing = view->resizing;

  if (!view->impl->window) {
    const bool isMapped =
      view->impl->wrapperView && ![view->impl->wrapperView isHidden];

    return (isMapped ? PUGL_VIEW_STYLE_MAPPED : 0U) |
           (isResizing ? PUGL_VIEW_STYLE_RESIZING : 0U);
  }

  const NSWindowStyleMask styleMask = [view->impl->window styleMask];

  const bool isFullScreen   = styleMask & NSWindowStyleMaskFullScreen;
  const bool isMiniaturized = [view->impl->window isMiniaturized];
  const bool isZoomed       = [view->impl->window isZoomed];
  const bool isVisible      = [view->impl->window isVisible];
  const bool isMain = (view->impl->window && [view->impl->window isMainWindow]);

  return (isVisible ? PUGL_VIEW_STYLE_MAPPED : 0U) |
         (isFullScreen ? PUGL_VIEW_STYLE_FULLSCREEN : 0U) |
         (isMiniaturized ? PUGL_VIEW_STYLE_HIDDEN : 0U) |
         (isZoomed ? (PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE) : 0U) |
         (isResizing ? PUGL_VIEW_STYLE_RESIZING : 0U) |
         (isMain ? PUGL_VIEW_STYLE_ACTIVE : 0U);
}

static void
postEmptyEvent(PuglView* const view)
{
  NSEvent* const event =
    [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                       location:NSMakePoint(0, 0)
                  modifierFlags:(NSEventModifierFlags)0
                      timestamp:0
                   windowNumber:0
                        context:nil
                        subtype:0
                          data1:0
                          data2:0];
  if (event) {
    [view->world->impl->app postEvent:event atStart:YES];
  }
}

static PuglStatus
dispatchCurrentChildViewConfiguration(PuglView* const view)
{
  if (view->stage < PUGL_VIEW_STAGE_REALIZED) {
    return PUGL_SUCCESS;
  }

  const NSRect wrapperFramePt = [view->impl->wrapperView frame];
  const NSRect drawFramePt    = [view->impl->drawView frame];
  const NSRect wrapperFramePx = nsRectFromPoints(view, wrapperFramePt);
  const NSRect drawFramePx    = nsRectFromPoints(view, drawFramePt);

  const PuglConfigureEvent ev = {
    PUGL_CONFIGURE,
    0U,
    (PuglCoord)wrapperFramePx.origin.x,
    (PuglCoord)wrapperFramePx.origin.y,
    (PuglSpan)drawFramePx.size.width,
    (PuglSpan)drawFramePx.size.height,
    [viewScreen(view) backingScaleFactor],
    getCurrentViewStyleFlags(view),
  };

  PuglEvent configureEvent;
  configureEvent.configure = ev;

  // Commit native-derived state before user code so a reentrant show/hide sees
  // the current state, and do not touch the view after the callback returns.
  view->lastConfigure = ev;
  if (view->stage == PUGL_VIEW_STAGE_REALIZED) {
    view->stage = PUGL_VIEW_STAGE_CONFIGURED;
  }

  return view->eventFunc(view, &configureEvent);
}

@implementation PuglWindow {
@public
  PuglView* puglview;
}

- (id)initWithContentRect:(NSRect)contentRect
                styleMask:(NSWindowStyleMask)aStyle
                  backing:(NSBackingStoreType)bufferingType
                    defer:(BOOL)flag
{
  (void)flag;

  NSWindow* result = [super initWithContentRect:contentRect
                                      styleMask:aStyle
                                        backing:bufferingType
                                          defer:NO];

  [result setAcceptsMouseMovedEvents:YES];
  return (PuglWindow*)result;
}

- (PuglStatus)dispatchCurrentConfiguration
{
  if (!puglview || puglview->stage < PUGL_VIEW_STAGE_REALIZED) {
    return PUGL_SUCCESS;
  }

  const NSScreen* const screen = viewScreen(puglview);

  const NSRect screenFramePt = [screen frame];
  const NSRect screenFramePx = nsRectFromPoints(puglview, screenFramePt);
  const NSRect framePt       = [self frame];
  const NSRect contentPt     = [self contentRectForFrameRect:framePt];
  const NSRect contentPx     = nsRectFromPoints(puglview, contentPt);
  const double screenHeight  = screenFramePx.size.height;

  const PuglConfigureEvent ev = {
    PUGL_CONFIGURE,
    0U,
    (PuglCoord)contentPx.origin.x,
    (PuglCoord)(screenHeight - contentPx.origin.y - contentPx.size.height),
    (PuglSpan)contentPx.size.width,
    (PuglSpan)contentPx.size.height,
    [screen backingScaleFactor],
    getCurrentViewStyleFlags(puglview),
  };

  PuglEvent configureEvent;
  configureEvent.configure = ev;

  return puglDispatchEvent(puglview, &configureEvent);
}

- (BOOL)canBecomeKeyWindow
{
  return YES;
}

- (BOOL)canBecomeMainWindow
{
  return YES;
}

- (void)setIsVisible:(BOOL)flag
{
  [super setIsVisible:flag];

  if (puglview &&
      flag != (puglview->lastConfigure.style & PUGL_VIEW_STYLE_MAPPED)) {
    [self dispatchCurrentConfiguration];
  }
}

- (void)setIsZoomed:(BOOL)flag
{
  [super setIsZoomed:flag];
  if (!puglview) {
    return;
  }

  const bool wasZoomed = (puglview->lastConfigure.style &
                          (PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE));

  if (flag != wasZoomed) {
    [self dispatchCurrentConfiguration];
  }
}

@end

@implementation PuglWrapperView {
@public
  PuglView*                  puglview;
  NSTrackingArea*            trackingArea;
  NSMutableAttributedString* markedText;
  NSMutableDictionary*       userTimers;
  id<NSDraggingInfo>         dragSource;
  NSDragOperation            dragOperation;
  size_t                     acceptedDragTypeIndex;
  NSString*                  droppedUriList;
  NSWindow*                  observedWindow;
  PuglWorld*                 exposingWorld;
  PuglWorldState             exposingWorldState;
  unsigned                   exposeDepth;
  bool                       reshaped;
  bool                       embeddedFocused;
}

- (bool)isOpaque
{
  return true;
}

- (void)dispatchBlank
{
  if (!puglview) {
    return;
  }

  if (reshaped) {
    if (puglview->impl->window) {
      [puglview->impl->window dispatchCurrentConfiguration];
    } else {
      dispatchCurrentChildViewConfiguration(puglview);
    }
    reshaped = false;
    if (!puglview) {
      return;
    }
  }

  // Remember the world here, since the application may retire the view while
  // exposing, but dispatchFlush must still restore the world state.  A nested
  // expose keeps the state saved by the outermost one.
  if (!exposeDepth++) {
    exposingWorld        = puglview->world;
    exposingWorldState   = exposingWorld->state;
    exposingWorld->state = PUGL_WORLD_EXPOSING;
  }

  if ([[puglview->impl->drawView window] isVisible]) {
    puglDispatchSimpleEvent(puglview, PUGL_BLANK);
  }
}

- (void)dispatchExpose:(NSRect)rect type:(PuglEventType)type
{
  if (!puglview || ![[puglview->impl->drawView window] isVisible]) {
    return;
  }

  const double scaleFactor = [viewScreen(puglview) backingScaleFactor];
  const double viewY       = (double)puglview->lastConfigure.height -
                             ((rect.origin.y + rect.size.height) * scaleFactor);

  const PuglExposeEvent ev = {
    type,
    0U,
    (PuglCoord)(rect.origin.x * scaleFactor),
    (PuglCoord)viewY,
    (PuglSpan)(rect.size.width * scaleFactor),
    (PuglSpan)(rect.size.height * scaleFactor),
  };

  PuglEvent exposeEvent;
  exposeEvent.expose = ev;
  puglDispatchEvent(puglview, &exposeEvent);
}

- (void)dispatchFlush
{
  if (puglview && [[puglview->impl->drawView window] isVisible]) {
    puglDispatchSimpleEvent(puglview, PUGL_FLUSH);
  }

  if (exposeDepth && !--exposeDepth) {
    exposingWorld->state = exposingWorldState;
    exposingWorld        = NULL;
  }
}

- (NSSize)intrinsicContentSize
{
  if (!puglview || puglview->parent) {
    return NSMakeSize(NSViewNoIntrinsicMetric, NSViewNoIntrinsicMetric);
  }

  const PuglArea defaultSize = puglview->sizeHints[PUGL_DEFAULT_SIZE];

  return puglIsValidArea(defaultSize)
           ? sizePoints(puglview, defaultSize.width, defaultSize.height)
           : NSMakeSize(NSViewNoIntrinsicMetric, NSViewNoIntrinsicMetric);
}

- (BOOL)isFlipped
{
  return YES;
}

- (BOOL)puglPreserveEmbeddedFocus
{
  return NO;
}

- (void)puglSetEmbeddedFocus:(BOOL)focused
{
  if (!puglview || !puglview->parent ||
      puglview->stage < PUGL_VIEW_STAGE_REALIZED ||
      embeddedFocused == (bool)focused) {
    return;
  }

  if (observedWindow && observedWindow == [self window] &&
      [observedWindow isKeyWindow] && ![self isHiddenOrHasHiddenAncestor] &&
      [self puglPreserveEmbeddedFocus]) {
    return;
  }

  embeddedFocused = (bool)focused;

  PuglEvent event = {{focused ? PUGL_FOCUS_IN : PUGL_FOCUS_OUT, 0U}};
  event.focus.mode = PUGL_CROSSING_NORMAL;

  // Keep the native callback target alive if the event destroys/unrealizes
  // the Pugl view.  No Pugl state is accessed after application code returns.
  PuglView* const view = puglview;
  [self retain];
  puglDispatchEvent(view, &event);
  [self release];
}

- (void)puglWindowFocusChanged:(NSNotification*)notification
{
  NSWindow* const window = [self window];
  if ([notification object] == window) {
    [self puglSetEmbeddedFocus:
      [window isKeyWindow] && [window firstResponder] == self &&
      ![self isHiddenOrHasHiddenAncestor]];
  }
}

- (void)viewWillMoveToWindow:(NSWindow*)newWindow
{
  NSWindow* const previousWindow =
    observedWindow != newWindow ? observedWindow : nil;

  if (previousWindow) {
    NSNotificationCenter* const center = [NSNotificationCenter defaultCenter];
    [center removeObserver:self
                      name:NSWindowDidBecomeKeyNotification
                    object:previousWindow];
    [center removeObserver:self
                      name:NSWindowDidResignKeyNotification
                    object:previousWindow];
    observedWindow = nil;
  }

  [super viewWillMoveToWindow:newWindow];

  if (previousWindow) {
    if ([previousWindow firstResponder] == self) {
      [previousWindow makeFirstResponder:nil];
    } else {
      [self puglSetEmbeddedFocus:NO];
    }
  }
}

- (void)viewDidMoveToWindow
{
  [super viewDidMoveToWindow];

  NSWindow* const window = [self window];
  if (puglview && puglview->parent && window && observedWindow != window) {
    observedWindow = window;

    NSNotificationCenter* const center = [NSNotificationCenter defaultCenter];
    [center addObserver:self
               selector:@selector(puglWindowFocusChanged:)
                   name:NSWindowDidBecomeKeyNotification
                 object:window];
    [center addObserver:self
               selector:@selector(puglWindowFocusChanged:)
                   name:NSWindowDidResignKeyNotification
                 object:window];
  }
}

- (void)dealloc
{
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [markedText release];
  [userTimers release];
  [super dealloc];
}

- (BOOL)acceptsFirstResponder
{
  return YES;
}

- (BOOL)becomeFirstResponder
{
  const BOOL accepted = [super becomeFirstResponder];
  if (accepted) {
    [self puglSetEmbeddedFocus:
      [[self window] isKeyWindow] && ![self isHiddenOrHasHiddenAncestor]];
  }

  return accepted;
}

- (BOOL)resignFirstResponder
{
  const BOOL accepted = [super resignFirstResponder];
  if (accepted) {
    [self puglSetEmbeddedFocus:NO];
  }

  return accepted;
}

- (void)setReshaped
{
  reshaped = true;
}

- (void)screenDidChange:(NSNotification*)notification
{
  (void)notification;
  if (!puglview) {
    return;
  }

  const CGDirectDisplayID displayId  = screenDisplayID(viewScreen(puglview));
  CGDisplayModeRef        mode       = CGDisplayCopyDisplayMode(displayId);
  const double            rate       = CGDisplayModeGetRefreshRate(mode);
  puglview->hints[PUGL_REFRESH_RATE] = (int)rate;
  CGDisplayModeRelease(mode);

  // The application may retire the view when a limit resizes the window
  [self retain];
  puglReconfigure(puglview);
  if (puglview && puglview->impl->window) {
    [puglview->impl->window dispatchCurrentConfiguration];
  }
  [self release];
}

/* NSDraggingDestination */

- (NSPoint)dragLocation:(id<NSDraggingInfo>)sender
{
  const NSPoint location =
    [self convertPoint:[sender draggingLocation] fromView:nil];
  return nsPointFromPoints(puglview, location);
}

- (void)resetDragState
{
  dragSource            = nil;
  dragOperation         = NSDragOperationNone;
  acceptedDragTypeIndex = UINT32_MAX;
  droppedUriList        = nil;
}

/// Dispatch a drag offer and return the operation the application accepted
- (NSDragOperation)dispatchDragOffer:(const PuglEvent*)offerEvent
{
  // The application may retire and free this view while it handles the offer
  [self retain];
  puglDispatchEvent(puglview, offerEvent);

  if (!puglview) {
    [self resetDragState];
  }

  const NSDragOperation operation = dragOperation;
  [self release];
  return operation;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender
{
  [self resetDragState];
  if (!puglview) {
    return NSDragOperationNone;
  }

  dragSource = sender;

  const NSPoint            wloc  = [self dragLocation:sender];
  const PuglDataOfferEvent offer = {
    PUGL_DATA_OFFER,
    0,
    puglGetTime(puglview->world),
    wloc.x,
    wloc.y,
    PUGL_CLIPBOARD_DRAG,
  };

  PuglEvent offerEvent;
  offerEvent.offer = offer;
  return [self dispatchDragOffer:&offerEvent];
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender
{
  if (!puglview) {
    [self resetDragState];
    return NSDragOperationNone;
  }

  if (dragSource != sender) {
    [self resetDragState];
    dragSource = sender;
  }

  // Every update is a new offer decision.  Do not carry an acceptance from a
  // previous location into a region the application did not accept.
  dragOperation         = NSDragOperationNone;
  acceptedDragTypeIndex = UINT32_MAX;
  droppedUriList        = nil;

  const NSPoint            wloc  = [self dragLocation:sender];
  const PuglDataOfferEvent offer = {
    PUGL_DATA_OFFER,
    0,
    puglGetTime(puglview->world),
    wloc.x,
    wloc.y,
    PUGL_CLIPBOARD_DRAG,
  };

  PuglEvent offerEvent;
  offerEvent.offer = offer;
  return [self dispatchDragOffer:&offerEvent];
}

- (void)draggingExited:(id<NSDraggingInfo>)sender
{
  if (dragSource == sender) {
    [self resetDragState];
  }
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender
{
  if (dragSource != sender || dragOperation == NSDragOperationNone) {
    return NO;
  }

  const NSArray<NSPasteboardType>* const types =
    [[sender draggingPasteboard] types];
  return acceptedDragTypeIndex < [types count];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender
{
  if (!puglview || ![self prepareForDragOperation:sender]) {
    return NO;
  }

  NSPasteboard* const pasteboard = [sender draggingPasteboard];
  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  NSString* const uti = [types objectAtIndex:acceptedDragTypeIndex];

  droppedUriList = nil;
  if ([uti isEqualToString:@"public.file-url"] ||
      [uti isEqualToString:@"com.apple.pasteboard.promised-file-url"]) {
    NSMutableString* const uriList = [NSMutableString string];

    // Convert file URI items into a single text/uri-list before dispatching
    // PUGL_DATA so puglGetClipboard() can synchronously retrieve the payload.
    for (const NSPasteboardItem* item in [pasteboard pasteboardItems]) {
      NSString* const value = [item stringForType:uti];
      if (!value) {
        continue;
      }

      NSURL* const sourceUri = [NSURL URLWithString:value];
      if (!sourceUri || ![sourceUri isFileURL]) {
        continue;
      }

      // fileSystemRepresentation also resolves file reference URLs
      const char* const pathRep = [sourceUri fileSystemRepresentation];
      NSString* const   path =
        pathRep ? [NSString stringWithUTF8String:pathRep] : nil;
      if (!path) {
        continue;
      }

      NSString* const pathUri = [[NSURL fileURLWithPath:path] absoluteString];
      if (pathUri) {
        [uriList appendString:pathUri];
        [uriList appendString:@"\n"];
      }
    }

    droppedUriList = uriList;
  }

  const NSPoint wloc = [self dragLocation:sender];
  const PuglDataEvent data = {
    PUGL_DATA,
    0,
    puglGetTime(puglview->world),
    wloc.x,
    wloc.y,
    PUGL_CLIPBOARD_DRAG,
    (uint32_t)acceptedDragTypeIndex,
  };

  PuglEvent dataEvent;
  dataEvent.data = data;
  return puglDispatchEvent(puglview, &dataEvent) == PUGL_SUCCESS;
}

- (void)concludeDragOperation:(id<NSDraggingInfo>)sender
{
  if (!dragSource || dragSource == sender) {
    [self resetDragState];
  }
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender
{
  if (!dragSource || dragSource == sender) {
    [self resetDragState];
  }
}

static uint32_t
getModifiers(const NSEvent* const ev)
{
  const NSEventModifierFlags modifierFlags = [ev modifierFlags];

  return (((modifierFlags & NSEventModifierFlagShift) ? PUGL_MOD_SHIFT : 0) |
          ((modifierFlags & NSEventModifierFlagControl) ? PUGL_MOD_CTRL : 0) |
          ((modifierFlags & NSEventModifierFlagOption) ? PUGL_MOD_ALT : 0) |
          ((modifierFlags & NSEventModifierFlagCommand) ? PUGL_MOD_SUPER : 0) |
          ((modifierFlags & (1U << 16U)) ? PUGL_MOD_CAPS_LOCK : 0));
}

/// Return the characters of a key as if no modifier was pressed.
/// AppKit keeps Shift applied in charactersIgnoringModifiers, so read them from
/// a copy of the event without Shift.  Unlike charactersByApplyingModifiers,
/// this gives what a press without Shift gives for dead and function keys too.
static NSString*
unmodifiedCharacters(NSEvent* const ev)
{
  if ([ev modifierFlags] & NSEventModifierFlagShift) {
    const CGEventRef source = [ev CGEvent];
    const CGEventRef copy   = source ? CGEventCreateCopy(source) : NULL;
    if (copy) {
      CGEventSetFlags(
        copy,
        (CGEventFlags)((uint64_t)CGEventGetFlags(copy) &
                       ~(uint64_t)kCGEventFlagMaskShift));
      NSEvent* const plain = [NSEvent eventWithCGEvent:copy];
      CFRelease(copy);
      if (plain) {
        return [plain charactersIgnoringModifiers];
      }
    }
  }

  return [ev charactersIgnoringModifiers];
}

static PuglKey
keySymToSpecial(const NSEvent* const ev)
{
  NSString* chars = [ev charactersIgnoringModifiers];
  if ([chars length] == 1) {
    const unichar sym = [chars characterAtIndex:0];
    if (sym >= NSF1FunctionKey && sym <= NSF12FunctionKey) {
      return (PuglKey)(PUGL_KEY_F1 + (sym - NSF1FunctionKey));
    }

    switch (sym) {
    case NSDeleteCharacter:
      return PUGL_KEY_BACKSPACE;
    case NSDeleteFunctionKey:
      return PUGL_KEY_DELETE;
    case NSLeftArrowFunctionKey:
      return PUGL_KEY_LEFT;
    case NSUpArrowFunctionKey:
      return PUGL_KEY_UP;
    case NSRightArrowFunctionKey:
      return PUGL_KEY_RIGHT;
    case NSDownArrowFunctionKey:
      return PUGL_KEY_DOWN;
    case NSPageUpFunctionKey:
      return PUGL_KEY_PAGE_UP;
    case NSPageDownFunctionKey:
      return PUGL_KEY_PAGE_DOWN;
    case NSHomeFunctionKey:
      return PUGL_KEY_HOME;
    case NSEndFunctionKey:
      return PUGL_KEY_END;
    case NSInsertFunctionKey:
    case NSHelpFunctionKey:
      return PUGL_KEY_INSERT;
    case NSMenuFunctionKey:
      return PUGL_KEY_MENU;
    case NSScrollLockFunctionKey:
      return PUGL_KEY_SCROLL_LOCK;
    case NSClearLineFunctionKey:
      return PUGL_KEY_NUM_LOCK;
    case NSPrintScreenFunctionKey:
      return PUGL_KEY_PRINT_SCREEN;
    case NSPauseFunctionKey:
      return PUGL_KEY_PAUSE;
    default:
      break;
    }
    // SHIFT, CTRL, ALT, and SUPER are handled in [flagsChanged]
  }

  switch ([ev keyCode]) {
  case 0x41:
    return PUGL_KEY_PAD_DECIMAL;
  case 0x43:
    return PUGL_KEY_PAD_MULTIPLY;
  case 0x45:
    return PUGL_KEY_PAD_ADD;
  case 0x4B:
    return PUGL_KEY_PAD_DIVIDE;
  case 0x4C:
    return PUGL_KEY_PAD_ENTER;
  case 0x4E:
    return PUGL_KEY_PAD_SUBTRACT;
  case 0x51:
    return PUGL_KEY_PAD_EQUAL;
  case 0x52:
    return PUGL_KEY_PAD_0;
  case 0x53:
    return PUGL_KEY_PAD_1;
  case 0x54:
    return PUGL_KEY_PAD_2;
  case 0x55:
    return PUGL_KEY_PAD_3;
  case 0x56:
    return PUGL_KEY_PAD_4;
  case 0x57:
    return PUGL_KEY_PAD_5;
  case 0x58:
    return PUGL_KEY_PAD_6;
  case 0x59:
    return PUGL_KEY_PAD_7;
  case 0x5B:
    return PUGL_KEY_PAD_8;
  case 0x5C:
    return PUGL_KEY_PAD_9;
  default:
    break;
  }

  return PUGL_KEY_NONE;
}

- (void)updateTrackingAreas
{
  if (trackingArea != nil) {
    [self removeTrackingArea:trackingArea];
    [trackingArea release];
    trackingArea = nil;
  }

  // A retired wrapper doesn't track the pointer, so AppKit has no reason to
  // route further enter, exit, or move events to it
  if (puglview) {
    const NSTrackingAreaOptions opts =
      (NSTrackingAreaOptions)(NSTrackingMouseEnteredAndExited |
                              NSTrackingMouseMoved | NSTrackingActiveAlways);
    trackingArea = [[NSTrackingArea alloc] initWithRect:[self bounds]
                                                options:opts
                                                  owner:self
                                               userInfo:nil];
    [self addTrackingArea:trackingArea];
  }

  [super updateTrackingAreas];
}

- (NSPoint)eventLocation:(NSEvent*)event
{
  if (!puglview) {
    return NSZeroPoint;
  }

  return nsPointFromPoints(
    puglview, [self convertPoint:[event locationInWindow] fromView:nil]);
}

static void
handleCrossing(PuglWrapperView* view, NSEvent* event, const PuglEventType type)
{
  if (!view->puglview) {
    return;
  }

  const NSPoint           wloc = [view eventLocation:event];
  const NSPoint           rloc = [NSEvent mouseLocation];
  const PuglCrossingEvent ev   = {
    type,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(view->puglview) frame].size.height - rloc.y,
    getModifiers(event),
    PUGL_CROSSING_NORMAL,
  };

  PuglEvent crossingEvent;
  crossingEvent.crossing = ev;
  puglDispatchEvent(view->puglview, &crossingEvent);
}

- (void)mouseEntered:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  // The application may unrealize or free the view while handling the event
  [self retain];
  handleCrossing(self, event, PUGL_POINTER_IN);
  if (puglview) {
    [puglview->impl->cursor set];
    puglview->impl->mouseTracked = true;
  }
  [self release];
}

- (void)mouseExited:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  // The application may unrealize or free the view while handling the event
  [self retain];
  [[NSCursor arrowCursor] set];
  handleCrossing(self, event, PUGL_POINTER_OUT);
  if (puglview) {
    puglview->impl->mouseTracked = false;
  }
  [self release];
}

- (void)cursorUpdate:(NSEvent*)event
{
  (void)event;
  if (!puglview) {
    return;
  }

  [puglview->impl->cursor set];
}

- (void)mouseMoved:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const PuglMotionEvent ev   = {
    PUGL_MOTION,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(puglview) frame].size.height - rloc.y,
    getModifiers(event),
  };

  PuglEvent motionEvent;
  motionEvent.motion = ev;
  puglDispatchEvent(puglview, &motionEvent);
}

- (void)mouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)rightMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)otherMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)mouseDown:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  if (puglview->parent && ![self isHiddenOrHasHiddenAncestor]) {
    PuglView* const view = puglview;

    [self retain];
    [[self window] makeFirstResponder:self];

    const bool viewCanReceiveInput =
      puglview == view && puglview && puglview->impl &&
      puglview->impl->wrapperView == self &&
      ![self isHiddenOrHasHiddenAncestor];
    [self release];

    if (!viewCanReceiveInput) {
      return;
    }
  }

  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const PuglButtonEvent ev   = {
    PUGL_BUTTON_PRESS,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(puglview) frame].size.height - rloc.y,
    getModifiers(event),
    (uint32_t)[event buttonNumber],
  };

  PuglEvent pressEvent;
  pressEvent.button = ev;
  puglDispatchEvent(puglview, &pressEvent);
}

- (void)mouseUp:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const PuglButtonEvent ev   = {
    PUGL_BUTTON_RELEASE,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(puglview) frame].size.height - rloc.y,
    getModifiers(event),
    (uint32_t)[event buttonNumber],
  };

  PuglEvent releaseEvent;
  releaseEvent.button = ev;
  puglDispatchEvent(puglview, &releaseEvent);
}

- (void)rightMouseDown:(NSEvent*)event
{
  [self mouseDown:event];
}

- (void)rightMouseUp:(NSEvent*)event
{
  [self mouseUp:event];
}

- (void)otherMouseDown:(NSEvent*)event
{
  [self mouseDown:event];
}

- (void)otherMouseUp:(NSEvent*)event
{
  [self mouseUp:event];
}

- (void)scrollWheel:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];

  double dx = -[event scrollingDeltaX];
  double dy = [event scrollingDeltaY];
  if ([event hasPreciseScrollingDeltas]) {
    dx /= 20.0;
    dy /= 20.0;
  }

  const PuglScrollDirection dir =
    ((dx == 0.0 && dy > 0.0)
       ? PUGL_SCROLL_UP
       : ((dx == 0.0 && dy < 0.0)
            ? PUGL_SCROLL_DOWN
            : ((dy == 0.0 && dx > 0.0)
                 ? PUGL_SCROLL_RIGHT
                 : ((dy == 0.0 && dx < 0.0) ? PUGL_SCROLL_LEFT
                                            : PUGL_SCROLL_SMOOTH))));

  const PuglScrollEvent ev = {
    PUGL_SCROLL,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(puglview) frame].size.height - rloc.y,
    getModifiers(event),
    dir,
    dx,
    dy,
  };

  PuglEvent scrollEvent;
  scrollEvent.scroll = ev;
  puglDispatchEvent(puglview, &scrollEvent);
}

- (void)keyDown:(NSEvent*)event
{
  if (!puglview ||
      (puglview->hints[PUGL_IGNORE_KEY_REPEAT] && [event isARepeat])) {
    return;
  }

  const NSPoint   wloc  = [self eventLocation:event];
  const NSPoint   rloc  = [NSEvent mouseLocation];
  const PuglKey   spec  = keySymToSpecial(event);
  const NSString* chars = unmodifiedCharacters(event);
  const char*     str   = [[chars lowercaseString] UTF8String];
  const uint32_t  code  = (spec ? spec : puglDecodeUTF8((const uint8_t*)str));

  const PuglKeyEvent ev = {
    PUGL_KEY_PRESS,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(puglview) frame].size.height - rloc.y,
    puglFilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  PuglEvent pressEvent;
  pressEvent.key = ev;
  [self retain];
  puglDispatchEvent(puglview, &pressEvent);

  // Pugl preserves distinct keypad key symbols for host shortcuts. Cocoa still
  // needs the original event to insert a localized character into a focused
  // field.
  const bool keypadText =
    (spec >= PUGL_KEY_PAD_0 && spec <= PUGL_KEY_PAD_9) ||
    (spec >= PUGL_KEY_PAD_EQUAL && spec <= PUGL_KEY_PAD_DIVIDE);
  if (puglview &&
      (!spec || (keypadText &&
                 !([event modifierFlags] &
                   (NSEventModifierFlagCommand | NSEventModifierFlagControl)) &&
                 [self inputContext]))) {
    [self interpretKeyEvents:@[event]];
  }
  [self release];
}

- (void)keyUp:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint   wloc  = [self eventLocation:event];
  const NSPoint   rloc  = [NSEvent mouseLocation];
  const PuglKey   spec  = keySymToSpecial(event);
  const NSString* chars = unmodifiedCharacters(event);
  const char*     str   = [[chars lowercaseString] UTF8String];
  const uint32_t  code  = (spec ? spec : puglDecodeUTF8((const uint8_t*)str));

  const PuglKeyEvent ev = {
    PUGL_KEY_RELEASE,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [viewScreen(puglview) frame].size.height - rloc.y,
    puglFilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  PuglEvent releaseEvent;
  releaseEvent.key = ev;
  [self retain];
  puglDispatchEvent(puglview, &releaseEvent);
  [self release];
}

/* NSTextInputClient */

- (BOOL)hasMarkedText
{
  return [markedText length] > 0;
}

- (NSRange)markedRange
{
  return (([markedText length] > 0) ? NSMakeRange(0, [markedText length] - 1)
                                    : NSMakeRange(NSNotFound, 0));
}

- (NSRange)selectedRange
{
  return NSMakeRange(NSNotFound, 0);
}

- (void)setMarkedText:(id)string
        selectedRange:(NSRange)selected
     replacementRange:(NSRange)replacement
{
  (void)selected;
  (void)replacement;
  [markedText release];
  markedText =
    ([(NSObject*)string isKindOfClass:[NSAttributedString class]]
       ? [[NSMutableAttributedString alloc] initWithAttributedString:string]
       : [[NSMutableAttributedString alloc] initWithString:string]);
}

- (void)unmarkText
{
  [[markedText mutableString] setString:@""];
}

- (NSArray*)validAttributesForMarkedText
{
  return @[];
}

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range
                                               actualRange:
                                                 (NSRangePointer)actual
{
  (void)range;
  (void)actual;
  return nil;
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point
{
  (void)point;
  return 0;
}

- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actual
{
  (void)range;
  (void)actual;

  const NSRect frame = [self bounds];
  return NSMakeRect(frame.origin.x, frame.origin.y, 0.0, 0.0);
}

- (void)doCommandBySelector:(SEL)selector
{
  (void)selector;
}

- (void)insertText:(id)string replacementRange:(NSRange)replacement
{
  (void)replacement;

  if (!puglview) {
    return;
  }

  // IME and accessibility text can arrive outside keyboard event dispatch.
  // AppKit raises an exception if keyCode is queried on other event types.
  NSEvent* const  current = [NSApp currentEvent];
  NSEvent* const  event   = ([current type] == NSEventTypeKeyDown ||
                             [current type] == NSEventTypeKeyUp ||
                             [current type] == NSEventTypeFlagsChanged)
                              ? current
                              : nil;
  NSString* const characters =
    ([(NSObject*)string isKindOfClass:[NSAttributedString class]]
       ? [(NSAttributedString*)string string]
       : (NSString*)string);

  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];
  [self retain];
  // PUGL_TEXT carries one Unicode scalar. NSString indexes UTF-16 code units.
  const NSUInteger length = [characters length];
  for (NSUInteger i = 0; puglview && i < length;) {
    const unichar lead = [characters characterAtIndex:i];
    const BOOL    pair =
      CFStringIsSurrogateHighCharacter(lead) && i + 1U < length &&
      CFStringIsSurrogateLowCharacter([characters characterAtIndex:i + 1U]);
    const NSRange range = NSMakeRange(i, pair ? 2U : 1U);
    i += range.length;

    char       utf8[8] = {0};
    NSUInteger len     = 0;
    if (![characters getBytes:utf8
                    maxLength:sizeof(utf8)
                   usedLength:&len
                     encoding:NSUTF8StringEncoding
                      options:(NSStringEncodingConversionOptions)0
                        range:range
               remainingRange:nil] ||
        !len) {
      continue;
    }
    const uint32_t code = puglDecodeUTF8((const uint8_t*)utf8);

    PuglTextEvent ev = {
      PUGL_TEXT,
      0U,
      [event timestamp],
      wloc.x,
      wloc.y,
      rloc.x,
      [viewScreen(puglview) frame].size.height - rloc.y,
      getModifiers(event),
      [event keyCode],
      code,
      { 0, 0, 0, 0, 0, 0, 0, 0 },
    };

    memcpy(ev.string, utf8, len);

    PuglEvent textEvent;
    textEvent.text = ev;
    puglDispatchEvent(puglview, &textEvent);
  }
  [self release];
}

static bool
flagDiffers(const uint32_t lhs, const uint32_t rhs, const uint32_t mask)
{
  return (lhs & mask) != (rhs & mask);
}

- (void)flagsChanged:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const uint32_t mods    = getModifiers(event);
  PuglEventType  type    = PUGL_NOTHING;
  PuglKey        special = PUGL_KEY_NONE;

  const uint16_t keyCode = [event keyCode];
  if (flagDiffers(mods, puglview->impl->mods, PUGL_MOD_SHIFT)) {
    special = (keyCode == 0x3C) ? PUGL_KEY_SHIFT_R : PUGL_KEY_SHIFT_L;
    type    = (mods & PUGL_MOD_SHIFT) ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE;
  } else if (flagDiffers(mods, puglview->impl->mods, PUGL_MOD_CTRL)) {
    special = (keyCode == 0x3E) ? PUGL_KEY_CTRL_R : PUGL_KEY_CTRL_L;
    type    = (mods & PUGL_MOD_CTRL) ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE;
  } else if (flagDiffers(mods, puglview->impl->mods, PUGL_MOD_ALT)) {
    special = (keyCode == 0x3D) ? PUGL_KEY_ALT_R : PUGL_KEY_ALT_L;
    type    = (mods & PUGL_MOD_ALT) ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE;
  } else if (flagDiffers(mods, puglview->impl->mods, PUGL_MOD_SUPER)) {
    special = PUGL_KEY_SUPER_L; // Left and right command are identical
    type    = (mods & PUGL_MOD_SUPER) ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE;
  } else if (flagDiffers(mods, puglview->impl->mods, PUGL_MOD_CAPS_LOCK)) {
    special = PUGL_KEY_CAPS_LOCK;
    type =
      ([event type] == NSEventTypeKeyUp) ? PUGL_KEY_RELEASE : PUGL_KEY_PRESS;
  }

  [self retain];
  if (special != 0) {
    const NSPoint wloc = [self eventLocation:event];
    const NSPoint rloc = [NSEvent mouseLocation];

    const PuglKeyEvent ev = {type,
                             0U,
                             [event timestamp],
                             wloc.x,
                             wloc.y,
                             rloc.x,
                             [viewScreen(puglview) frame].size.height - rloc.y,
                             puglFilterMods(mods, special),
                             [event keyCode],
                             special};

    PuglEvent keyEvent;
    keyEvent.key = ev;
    puglDispatchEvent(puglview, &keyEvent);
  }

  if (puglview) {
    puglview->impl->mods = mods;
  }
  [self release];
}

- (BOOL)preservesContentInLiveResize
{
  return NO;
}

- (void)viewWillStartLiveResize
{
  if (!puglview) {
    return;
  }

  puglDispatchSimpleEvent(puglview, PUGL_LOOP_ENTER);
}

- (void)viewDidEndLiveResize
{
  if (!puglview) {
    return;
  }

  puglDispatchSimpleEvent(puglview, PUGL_LOOP_LEAVE);
}

- (void)timerTick:(NSTimer*)userTimer
{
  if (!puglview) {
    return;
  }

  const NSNumber*      userInfo = userTimer.userInfo;
  const PuglTimerEvent ev       = {PUGL_TIMER, 0U, userInfo.unsignedLongValue};

  PuglEvent timerEvent;
  timerEvent.timer = ev;
  puglDispatchEvent(puglview, &timerEvent);
}

@end

@interface PuglApplicationDelegate : NSObject<NSApplicationDelegate>

- (instancetype)initWithPuglWorld:(PuglWorld*)world;
- (void)dispatchAllViewConfigurations;
- (void)applicationDidBecomeActive:(NSNotification*)notification;
- (void)applicationDidResignActive:(NSNotification*)notification;

@end

@implementation PuglApplicationDelegate {
  PuglWorld* world;
}

- (instancetype)initWithPuglWorld:(PuglWorld*)puglWorld
{
  if ((self = [super init])) {
    world = puglWorld;
  }

  return self;
}

- (void)dispatchAllViewConfigurations
{
  for (size_t i = 0; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];
    if (view->impl->window) {
      [view->impl->window dispatchCurrentConfiguration];
    }
  }
}

- (void)applicationDidBecomeActive:(NSNotification*)notification
{
  [self dispatchAllViewConfigurations];
}

- (void)applicationDidResignActive:(NSNotification*)notification
{
  [self dispatchAllViewConfigurations];
}

@end

@interface PuglWindowDelegate : NSObject<NSWindowDelegate>

- (instancetype)initWithPuglWindow:(PuglWindow*)window;
- (void)beginLiveResize:(NSNotification*)notification;
- (void)endLiveResize:(NSNotification*)notification;

@end

@implementation PuglWindowDelegate {
  PuglWindow* window;
}

- (instancetype)initWithPuglWindow:(PuglWindow*)puglWindow
{
  if ((self = [super init])) {
    window = puglWindow;
  }

  return self;
}

- (void)beginLiveResize:(NSNotification*)notification
{
  (void)notification;
  if (!window->puglview) {
    return;
  }

  window->puglview->resizing = true;
  [window dispatchCurrentConfiguration];
}

- (void)endLiveResize:(NSNotification*)notification
{
  (void)notification;
  if (!window->puglview) {
    return;
  }

  window->puglview->resizing = false;
  [window dispatchCurrentConfiguration];
}

- (BOOL)windowShouldClose:(id)sender
{
  (void)sender;

  /* A close request from the user (the close button or Cmd-W) is only a
     request, as on other platforms: the application decides whether to close
     the view, which it does by unrealizing or freeing it. */
  if (window->puglview) {
    puglDispatchSimpleEvent(window->puglview, PUGL_CLOSE);
  }

  return NO;
}

- (void)windowWillClose:(NSNotification*)notification
{
  (void)notification;

  [window resignKeyWindow];

  /* The window is closing without a request, for example on application exit
     or puglSendEvent().  Pugl retires the view before closing the window
     itself, so this is never sent while the view is being torn down. */
  if (window->puglview) {
    puglDispatchSimpleEvent(window->puglview, PUGL_CLOSE);
  }
}

- (void)windowDidMove:(NSNotification*)notification
{
  (void)notification;

  [window dispatchCurrentConfiguration];
}

- (void)windowDidBecomeKey:(NSNotification*)notification
{
  (void)notification;

  if (!window->puglview) {
    return;
  }

  PuglEvent ev  = {{PUGL_FOCUS_IN, 0U}};
  ev.focus.mode = PUGL_CROSSING_NORMAL;
  puglDispatchEvent(window->puglview, &ev);
}

- (void)windowDidResignKey:(NSNotification*)notification
{
  (void)notification;

  if (!window->puglview) {
    return;
  }

  PuglEvent ev  = {{PUGL_FOCUS_OUT, 0U}};
  ev.focus.mode = PUGL_CROSSING_NORMAL;
  puglDispatchEvent(window->puglview, &ev);
}

- (void)windowWillStartLiveResize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidEndLiveResize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillMiniaturize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidMiniaturize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillDeminiaturize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidDeminiaturize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillEnterFullScreen:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillExitFullScreen:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidExitFullScreen:(NSNotification*)notification
{
  // The application may retire the view when it is configured
  PuglWindow* const puglWindow = [window retain];
  [self endLiveResize:notification];
  if (puglWindow->puglview) {
    // Apply the limits that were set in full screen
    puglApplySizeHint(puglWindow->puglview, PUGL_DEFAULT_SIZE);
  }
  [puglWindow release];
}

@end

PuglWorldInternals*
puglAllocWorldInternals(void)
{
  return (PuglWorldInternals*)calloc(1, sizeof(PuglWorldInternals));
}

PuglStatus
puglInitWorldInternals(PuglWorld* const     world,
                       const PuglWorldFlags PUGL_UNUSED(flags))
{
  PuglWorldInternals* const impl = world->impl;

  impl->app = [NSApplication sharedApplication];

  if (world->type == PUGL_PROGRAM) {
    impl->autoreleasePool = [[NSAutoreleasePool alloc] init];

    [impl->app setActivationPolicy:NSApplicationActivationPolicyRegular];

    PuglApplicationDelegate* const delegate =
      [[PuglApplicationDelegate alloc] initWithPuglWorld:world];
    [impl->app setDelegate:delegate];
    [delegate release];

    [impl->app finishLaunching];
  }

  return PUGL_SUCCESS;
}

void
puglFreeWorldInternals(PuglWorld* world)
{
  if (world->impl->autoreleasePool) {
    [world->impl->autoreleasePool drain];
  }

  free(world->impl);
}

PuglNativeWorld
puglGetNativeWorld(PuglWorld* world)
{
  return world->impl->app;
}

uint32_t
puglGetKeyCharacter(PuglWorld* const world,
                    const uint32_t   keycode,
                    const PuglMods   mods)
{
  (void)world;

  uint32_t character = 0U;
  @autoreleasepool {
    // Make the event that the system would send, which is never posted
    const CGEventRef source =
      keycode <= 0x7FU
        ? CGEventCreateKeyboardEvent(NULL, (CGKeyCode)keycode, true)
        : NULL;

    if (source) {
      const CGEventFlags flags =
        CGEventGetFlags(source) &
        (kCGEventFlagMaskSecondaryFn | kCGEventFlagMaskNumericPad);

      CGEventSetFlags(
        source,
        flags | ((mods & PUGL_MOD_SHIFT) ? kCGEventFlagMaskShift : 0U) |
          ((mods & PUGL_MOD_ALT) ? kCGEventFlagMaskAlternate : 0U));

      NSEvent* const event = [NSEvent eventWithCGEvent:source];
      CFRelease(source);

      // Modifier keys have an event of another type, without characters
      const NSString* const characters =
        [event type] == NSEventTypeKeyDown ? [event characters] : nil;

      const NSUInteger length = [characters length];
      if (length == 1U ||
          (length == 2U && CFStringIsSurrogateHighCharacter(
                             [characters characterAtIndex:0U]))) {
        character = puglFilterKeyCharacter(
          puglDecodeUTF8((const uint8_t*)[characters UTF8String]));
      }
    }
  }

  return character;
}

double
puglGetWorldScaleFactor(const PuglWorld* const world,
                        const PuglNativeView   parent,
                        const PuglPoint        position)
{
  (void)world;

  const NSScreen* const screen = parent ? [[(NSView*)parent window] screen]
                                 : puglIsValidPosition(position.x, position.y)
                                   ? pointScreen(position)
                                   : [NSScreen mainScreen];

  return [screen backingScaleFactor];
}

PuglInternals*
puglInitViewInternals(PuglWorld* PUGL_UNUSED(world))
{
  PuglInternals* impl = (PuglInternals*)calloc(1, sizeof(PuglInternals));

  impl->cursor = [NSCursor arrowCursor];

  return impl;
}

/// Return true if `a` is too small for the ratio, by a point in both directions
static bool
isBeyondAspect(const uint64_t a,
               const uint64_t b,
               const uint64_t aspectA,
               const uint64_t aspectB,
               const uint64_t point)
{
  return (a + point) * aspectB < b * aspectA &&
         a * aspectB + point * aspectA < b * aspectA;
}

/// Convert a size to another scale factor, minimum down and maximum up
static PuglArea
rescaledLimit(const PuglArea size, const double ratio, const bool isMaximum)
{
  const double width  = size.width * ratio;
  const double height = size.height * ratio;
  const double w      = isMaximum ? ceil(width) : floor(width);
  const double h      = isMaximum ? ceil(height) : floor(height);

  const PuglArea result = {(PuglSpan)MIN(MAX(w, 1.0), (double)INT16_MAX),
                           (PuglSpan)MIN(MAX(h, 1.0), (double)INT16_MAX)};
  return result;
}

/// Convert the size limits of a window that has moved to another scale factor
static void
updateLimitScales(PuglView* const view)
{
  PuglInternals* const impl  = view->impl;
  const double         scale = [viewScreen(view) backingScaleFactor];
  if (!impl->window || scale <= 0.0) {
    return; // There is no window, or it is on no screen
  }

  PuglArea* const minimum = &view->sizeHints[PUGL_MIN_SIZE];
  PuglArea* const maximum = &view->sizeHints[PUGL_MAX_SIZE];
  if (impl->minSizeScale > 0.0 && fabs(impl->minSizeScale - scale) > 1e-9 &&
      puglIsValidArea(*minimum)) {
    *minimum = rescaledLimit(*minimum, scale / impl->minSizeScale, false);
  }

  if (impl->maxSizeScale > 0.0 && fabs(impl->maxSizeScale - scale) > 1e-9 &&
      puglIsValidArea(*maximum)) {
    *maximum = rescaledLimit(*maximum, scale / impl->maxSizeScale, true);
  }

  impl->minSizeScale = scale;
  impl->maxSizeScale = scale;
}

/// Return the nearest size to `size` that respects the limits of a view
static PuglArea
limitedSize(const PuglView* const view, const PuglArea size)
{
  const PuglArea minimum = view->sizeHints[PUGL_MIN_SIZE];
  const PuglArea maximum = view->sizeHints[PUGL_MAX_SIZE];

  // Size limits of an embedded view are advice for its host
  if (view->parent ||
      (!puglIsValidArea(minimum) && !puglIsValidArea(maximum))) {
    return size;
  }

  unsigned width  = size.width;
  unsigned height = size.height;
  if (puglIsValidArea(maximum)) {
    width  = MIN(width, maximum.width);
    height = MIN(height, maximum.height);
  }
  width  = MAX(width, minimum.width);
  height = MAX(height, minimum.height);

  // Shrink to the aspect ratio, then grow along it if that is too small.
  // A size within a point of the ratio is kept, since AppKit rounds frames to
  // points, and changing it again after each configuration would never settle.
  const PuglArea fixed = view->sizeHints[PUGL_FIXED_ASPECT];
  const bool     isSet = puglIsValidArea(fixed);
  const PuglArea least = isSet ? fixed : view->sizeHints[PUGL_MIN_ASPECT];
  const PuglArea most  = isSet ? fixed : view->sizeHints[PUGL_MAX_ASPECT];
  const unsigned point = (unsigned)ceil([viewScreen(view) backingScaleFactor]);
  if (puglIsValidArea(least) &&
      isBeyondAspect(width, height, least.width, least.height, point)) {
    height = width * least.height / least.width;
    if (height < minimum.height) {
      height = minimum.height;
      width  = height * least.width / least.height;
    }
  } else if (puglIsValidArea(most) &&
             isBeyondAspect(height, width, most.height, most.width, point)) {
    width = height * most.width / most.height;
    if (width < minimum.width) {
      width  = minimum.width;
      height = width * most.height / most.width;
    }
  }

  const PuglArea result = {(PuglSpan)MIN(MAX(width, 1U), (unsigned)INT16_MAX),
                           (PuglSpan)MIN(MAX(height, 1U), (unsigned)INT16_MAX)};
  return result;
}

/// Set the size limits of the window, and resize it if it is outside them
static PuglStatus
applySizeLimits(PuglView* const view)
{
  if ([viewScreen(view) backingScaleFactor] <= 0.0) {
    return PUGL_SUCCESS; // Applied when the window is on a screen again
  }

  updateLimitScales(view);

  PuglWindow* const window  = view->impl->window;
  const PuglArea    minimum = view->sizeHints[PUGL_MIN_SIZE];
  const PuglArea    maximum = view->sizeHints[PUGL_MAX_SIZE];

  if (puglIsValidArea(minimum)) {
    const PuglArea area = limitedSize(view, minimum);
    [window setContentMinSize:sizePoints(view, area.width, area.height)];
  }

  if (puglIsValidArea(maximum)) {
    const PuglArea area = limitedSize(view, maximum);
    [window setContentMaxSize:sizePoints(view, area.width, area.height)];
  }

  // The system owns the size in full screen, see windowDidExitFullScreen
  if ([window styleMask] & NSWindowStyleMaskFullScreen) {
    return PUGL_SUCCESS;
  }

  NSRect         contentPt = [window contentRectForFrameRect:[window frame]];
  const NSRect   contentPx = nsRectFromPoints(view, contentPt);
  const PuglArea size      = {(PuglSpan)contentPx.size.width,
                              (PuglSpan)contentPx.size.height};
  const PuglArea limited   = limitedSize(view, size);
  if (limited.width == size.width && limited.height == size.height) {
    return PUGL_SUCCESS;
  }

  // Resize the window, keeping its top left corner where it is
  const NSSize limitedPt = sizePoints(view, limited.width, limited.height);
  contentPt.origin.y += contentPt.size.height - limitedPt.height;
  contentPt.size = limitedPt;

  // The application may retire the view when it is configured
  [window retain];
  [window setFrame:[window frameRectForContentRect:contentPt] display:NO];
  const PuglStatus st = [window dispatchCurrentConfiguration];
  [window release];
  return st;
}

static PuglStatus
applySizeHint(PuglView* const view, const PuglSizeHint hint)
{
  const PuglArea area = view->sizeHints[hint];
  if (!puglIsValidArea(area)) {
    return PUGL_FAILURE;
  }

  // Size limits of an embedded view are advice for its host, not constraints.
  if (!view->impl->wrapperView || view->parent) {
    return PUGL_SUCCESS;
  }

  switch (hint) {
  case PUGL_DEFAULT_SIZE:
  case PUGL_CURRENT_SIZE:
    break;

  case PUGL_MIN_SIZE:
  case PUGL_MAX_SIZE:
    // Applied below, or by puglRealize() if the window doesn't exist yet
    break;

  case PUGL_FIXED_ASPECT:
    [view->impl->wrapperView
      addConstraint:[NSLayoutConstraint
                      constraintWithItem:view->impl->wrapperView
                               attribute:NSLayoutAttributeHeight
                               relatedBy:NSLayoutRelationEqual
                                  toItem:view->impl->wrapperView
                               attribute:NSLayoutAttributeWidth
                              multiplier:(area.height / (CGFloat)area.width)
                                constant:0]];
    break;

  case PUGL_MIN_ASPECT:
    [view->impl->wrapperView
      addConstraint:[NSLayoutConstraint
                      constraintWithItem:view->impl->wrapperView
                               attribute:NSLayoutAttributeHeight
                               relatedBy:NSLayoutRelationLessThanOrEqual
                                  toItem:view->impl->wrapperView
                               attribute:NSLayoutAttributeWidth
                              multiplier:(area.height / (CGFloat)area.width)
                                constant:0]];
    break;

  case PUGL_MAX_ASPECT:
    [view->impl->wrapperView
      addConstraint:[NSLayoutConstraint
                      constraintWithItem:view->impl->wrapperView
                               attribute:NSLayoutAttributeWidth
                               relatedBy:NSLayoutRelationLessThanOrEqual
                                  toItem:view->impl->wrapperView
                               attribute:NSLayoutAttributeHeight
                              multiplier:(area.width / (CGFloat)area.height)
                                constant:0]];
    break;
  }

  // The limits of the window depend on its aspect ratio
  return view->impl->window ? applySizeLimits(view) : PUGL_SUCCESS;
}

PuglStatus
puglApplySizeHint(PuglView* const view, const PuglSizeHint hint)
{
  // A limit set by the application is for the scale factor of the window now,
  // or for the one that the window will have if it doesn't exist yet
  if (hint == PUGL_MIN_SIZE) {
    view->impl->minSizeScale = 0.0;
  } else if (hint == PUGL_MAX_SIZE) {
    view->impl->maxSizeScale = 0.0;
  }

  return applySizeHint(view, hint);
}

int
puglFetchViewHint(const PuglView* PUGL_UNUSED(view),
                  PuglViewHint    PUGL_UNUSED(hint))
{
  return PUGL_DONT_CARE;
}

PuglPoint
puglGetAncestorCenter(const PuglView* const view)
{
  const NSScreen* const screen = viewScreen(view);
  const NSRect          boundsPt =
    rectFromScreen(screen,
                   view->transientParent
                     ? [[(const NSView*)view->transientParent window] frame]
                     : [screen frame]);

  const NSRect    boundsPx = nsRectFromPoints(view, boundsPt);
  const PuglPoint center   = {
    (PuglCoord)(boundsPx.origin.x + (boundsPx.size.width / 2.0)),
    (PuglCoord)(boundsPx.origin.y + (boundsPx.size.height / 2.0))};
  return center;
}

static NSWindowStyleMask
getWindowStyleMask(const PuglView* const view)
{
  return (
    NSWindowStyleMask)(NSWindowStyleMaskClosable | NSWindowStyleMaskTitled |
                       NSWindowStyleMaskMiniaturizable |
                       (view->hints[PUGL_RESIZABLE] ? NSWindowStyleMaskResizable
                                                    : 0));
}

PuglStatus
puglRealize(PuglView* view)
{
  PuglInternals* impl = view->impl;
  PuglStatus     st   = PUGL_SUCCESS;

  // Ensure that we're unrealized
  if (impl->wrapperView) {
    return PUGL_FAILURE;
  }

  // Check that the basic required configuration has been done
  if ((st = puglPreRealize(view))) {
    return st;
  }

  // Get the initial size and position from the defaults or last configuration
  const PuglArea  size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  const PuglPoint pos  = puglGetInitialPosition(view, size);

  // Get the screen for the initial position and its scale factor
  const NSScreen* const screen      = pointScreen(pos);
  const double          scaleFactor = [screen backingScaleFactor];

  // Getting depth from the display mode seems tedious, just set usual values
  puglEnsureHint(view, PUGL_RED_BITS, 8);
  puglEnsureHint(view, PUGL_GREEN_BITS, 8);
  puglEnsureHint(view, PUGL_BLUE_BITS, 8);
  puglEnsureHint(view, PUGL_ALPHA_BITS, 0);

  // Try to get refresh rate from mode (usually fails)
  const CGDirectDisplayID displayId = screenDisplayID(screen);
  CGDisplayModeRef        mode      = CGDisplayCopyDisplayMode(displayId);
  const double            rate      = CGDisplayModeGetRefreshRate(mode);
  view->hints[PUGL_REFRESH_RATE]    = (int)rate;
  CGDisplayModeRelease(mode);
  if (view->hints[PUGL_REFRESH_RATE] == 0) {
    // Get refresh rate from a temporary display link
    CVDisplayLinkRef link = NULL;
    CVDisplayLinkCreateWithCGDisplay(displayId, &link);

    const CVTime p = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(link);
    const double r = p.timeScale / (double)p.timeValue;
    view->hints[PUGL_REFRESH_RATE] = (int)lrint(r);

    CVDisplayLinkRelease(link);
  }

  // Convert frame to points
  const NSRect framePx = NSMakeRect(pos.x, pos.y, size.width, size.height);
  const NSRect framePt = NSMakeRect(framePx.origin.x / scaleFactor,
                                    framePx.origin.y / scaleFactor,
                                    framePx.size.width / scaleFactor,
                                    framePx.size.height / scaleFactor);

  // Create wrapper view to handle input
  impl->wrapperView             = [PuglWrapperView alloc];
  impl->wrapperView->puglview   = view;
  impl->wrapperView->userTimers = [[NSMutableDictionary alloc] init];
  impl->wrapperView->markedText = [[NSMutableAttributedString alloc] init];
  impl->wrapperView->reshaped   = true;
  [impl->wrapperView initWithFrame:framePt];

  // Set wrapperView size constraints
  [impl->wrapperView
    setTranslatesAutoresizingMaskIntoConstraints:(view->parent ? YES : NO)];
  puglReconfigure(view);

  // Create draw view to be rendered to
  if ((st = view->backend->attach(view)) ||
      (st = view->backend->create(view))) {
    return st;
  }

  // Add draw view to wrapper view
  [impl->wrapperView addSubview:impl->drawView];
  [impl->wrapperView setHidden:NO];
  [impl->drawView setHidden:NO];

  if (view->parent) {
    NSView* pview = (NSView*)view->parent;

    // Realizing a child must not map it or steal focus from the host.
    [impl->wrapperView setHidden:YES];
    [pview addSubview:impl->wrapperView];
    [impl->drawView setHidden:NO];
  } else {
    PuglWindow* window =
      [[[PuglWindow alloc] initWithContentRect:rectToScreen(screen, framePt)
                                     styleMask:getWindowStyleMask(view)
                                       backing:NSBackingStoreBuffered
                                         defer:NO] retain];

    window->puglview = view;
    impl->window     = window;
    [window setContentSize:framePt.size];
    [window setAllowsConcurrentViewDrawing:NO];

    const char* const title = view->strings[PUGL_WINDOW_TITLE];
    if (title) {
      NSString* titleString =
        [[NSString alloc] initWithBytes:title
                                 length:strlen(title)
                               encoding:NSUTF8StringEncoding];

      [window setTitle:titleString];
      [titleString release];
    }

    PuglWindowDelegate* const delegate =
      [[PuglWindowDelegate alloc] initWithPuglWindow:window];
    [window setDelegate:delegate];
    [delegate release];

    // Set window frame
    const NSRect screenPt = rectToScreen(screen, framePt);
    const NSRect winFrame = [impl->window frameRectForContentRect:screenPt];
    [impl->window setFrame:winFrame display:NO];

    // Resize views and move them to (0, 0)
    const NSRect sizePx = {{0, 0}, {framePx.size.width, framePx.size.height}};
    const NSRect sizePt = [impl->drawView convertRectFromBacking:sizePx];
    [impl->wrapperView setFrame:sizePt];
    [impl->drawView setFrame:sizePt];

    puglSetTransientParent(view, view->transientParent);

    [window setContentView:impl->wrapperView];
    applySizeLimits(view);
    [view->world->impl->app activateIgnoringOtherApps:YES];
    [window makeFirstResponder:impl->wrapperView];
    [window makeKeyAndOrderFront:window];
    [impl->window setIsVisible:NO];
  }

  [[NSNotificationCenter defaultCenter]
    addObserver:impl->wrapperView
       selector:@selector(screenDidChange:)
           name:NSApplicationDidChangeScreenParametersNotification
         object:nil];

  [[NSNotificationCenter defaultCenter]
    addObserver:impl->wrapperView
       selector:@selector(screenDidChange:)
           name:NSWindowDidChangeScreenNotification
         object:nil];

  [impl->wrapperView updateTrackingAreas];

  impl->wrapperView->dragOperation         = NSDragOperationNone;
  impl->wrapperView->acceptedDragTypeIndex = UINT32_MAX;
  if (impl->registeredDropTypes) {
    [impl->wrapperView registerForDraggedTypes:view->impl->registeredDropTypes];
  }

  return puglDispatchSimpleEvent(view, PUGL_REALIZE);
}

/// Detach native objects from a view that is being unrealized or freed
static void
retireNativeView(PuglInternals* const impl)
{
  if (impl->wrapperView) {
    // Detaching invokes Cocoa responder callbacks.  Retire the native wrapper
    // first so they cannot dispatch to an unrealized or destroyed Pugl view.
    [[NSNotificationCenter defaultCenter]
      removeObserver:impl->wrapperView
                name:NSApplicationDidChangeScreenParametersNotification
              object:nil];
    [[NSNotificationCenter defaultCenter]
      removeObserver:impl->wrapperView
                name:NSWindowDidChangeScreenNotification
              object:nil];

    PuglWrapperView* const wrapper = impl->wrapperView;
    wrapper->puglview              = NULL;

    // AppKit can still route queued events to the wrapper after it leaves the
    // view hierarchy, so stop tracking the pointer and stop every user timer
    [wrapper updateTrackingAreas];
    for (NSTimer* const timer in [wrapper->userTimers allValues]) {
      [timer invalidate];
    }
    [wrapper->userTimers removeAllObjects];

    [wrapper removeFromSuperview];
  }

  if (impl->window) {
    // Closing the window below is teardown, not a close request
    impl->window->puglview = NULL;
    [impl->window close];
  }
}

PuglStatus
puglUnrealize(PuglView* const view)
{
  PuglInternals* const impl = view->impl;
  if (!impl || !impl->wrapperView) {
    return PUGL_FAILURE;
  }

  puglDispatchSimpleEvent(view, PUGL_UNREALIZE);

  if (view->backend) {
    view->backend->destroy(view);
    view->backend->detach(view);
  }

  retireNativeView(impl);

  if (impl->wrapperView) {
    [impl->wrapperView release];
    impl->wrapperView = NULL;
  }

  if (impl->window) {
    [impl->window release];
    impl->window = NULL;
  }

  memset(&view->lastConfigure, 0, sizeof(PuglConfigureEvent));
  return PUGL_SUCCESS;
}

PuglStatus
puglReconfigure(PuglView* const view)
{
  NSWindow* const window = view->impl->window;
  if (window) {
    // Only a full screen transition may change the full screen flag
    const NSWindowStyleMask fullScreen =
      [window styleMask] & NSWindowStyleMaskFullScreen;

    [window setStyleMask:getWindowStyleMask(view) | fullScreen];
  }

  for (unsigned i = 0U; i < PUGL_NUM_SIZE_HINTS; ++i) {
    applySizeHint(view, (PuglSizeHint)i);
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglShow(PuglView* view, const PuglShowCommand command)
{
  PuglInternals* impl = view->impl;
  PuglStatus     st   = impl->wrapperView ? PUGL_SUCCESS : puglRealize(view);
  if (st || !impl->wrapperView) {
    return st;
  }

  if (view->parent) {
    PuglWrapperView* const wrapper = impl->wrapperView;
    if ([wrapper isHidden]) {
      [wrapper retain];
      [wrapper setHidden:NO];

      // Native visibility callbacks can retire or hide the view again.
      PuglView* const liveView = wrapper->puglview;
      const bool viewStillVisible =
        liveView == view && liveView && liveView->impl &&
        liveView->impl->wrapperView == wrapper && ![wrapper isHidden];
      if (viewStillVisible) {
        [liveView->impl->drawView setNeedsDisplay:YES];
        (void)dispatchCurrentChildViewConfiguration(liveView);
      }

      [wrapper release];
    }

    return PUGL_SUCCESS;
  }

  NSWindow* const window = [impl->wrapperView window];
  if (![window isVisible]) {
    [window setIsVisible:YES];
    [impl->drawView setNeedsDisplay:YES];
  }

  switch (command) {
  case PUGL_SHOW_PASSIVE:
    break;
  case PUGL_SHOW_RAISE:
    [window orderFront:impl->wrapperView];
    break;
  case PUGL_SHOW_FORCE_RAISE:
    [window orderFrontRegardless];
    break;
  }

  postEmptyEvent(view);
  return PUGL_SUCCESS;
}

PuglStatus
puglHide(PuglView* view)
{
  PuglInternals* const impl = view->impl;

  if (view->parent) {
    PuglWrapperView* const wrapper = impl->wrapperView;

    if (wrapper && ![wrapper isHidden]) {
      [wrapper retain];
      [wrapper setHidden:YES];

      // Even setHidden can synchronously dispatch FOCUS_OUT and retire or
      // re-show this view.  Recover live state only from the retained wrapper.
      PuglView* liveView = wrapper->puglview;
      const bool viewCanConfigure =
        liveView == view && liveView && liveView->impl &&
        liveView->impl->wrapperView == wrapper && [wrapper isHidden];
      if (viewCanConfigure) {
        (void)dispatchCurrentChildViewConfiguration(liveView);
      }

      liveView = wrapper->puglview;
      const bool viewStillHidden =
        liveView == view && liveView && liveView->impl &&
        liveView->impl->wrapperView == wrapper && [wrapper isHidden];

      if (viewStillHidden) {
        NSWindow* const window = [wrapper window];
        if ([window firstResponder] == wrapper) {
          [window makeFirstResponder:nil];
        }
      }

      [wrapper release];
    } else {
      NSWindow* const window = [wrapper window];
      if ([window firstResponder] == wrapper) {
        [window makeFirstResponder:nil];
      }
    }
  } else {
    [impl->window setIsVisible:NO];
  }

  return PUGL_SUCCESS;
}

void
puglFreeViewInternals(PuglView* view)
{
  if (view) {
    if (view->backend) {
      view->backend->destroy(view);
      view->backend->detach(view);
    }

    if (view->impl) {
      retireNativeView(view->impl);

      if (view->impl->wrapperView) {
        [view->impl->wrapperView release];
      }

      if (view->impl->window) {
        [view->impl->window release];
      }

      [view->impl->registeredDropTypes release];
      free(view->impl);
    }
  }
}

PuglStatus
puglGrabFocus(PuglView* view)
{
  PuglWrapperView* const wrapper = view->impl->wrapperView;
  NSWindow* const        window  = [wrapper window];

  if (!wrapper || !window || [wrapper isHiddenOrHasHiddenAncestor] ||
      ![window isVisible]) {
    return PUGL_FAILURE;
  }

  [window makeKeyWindow];
  if (![window isKeyWindow]) {
    return PUGL_FAILURE;
  }

  return [window makeFirstResponder:wrapper] ? PUGL_SUCCESS : PUGL_FAILURE;
}

bool
puglHasFocus(const PuglView* view)
{
  PuglWrapperView* const wrapper = view->impl->wrapperView;
  NSWindow* const        window  = [wrapper window];

  return wrapper && window && [window isVisible] &&
         ![wrapper isHiddenOrHasHiddenAncestor] && [window isKeyWindow] &&
         [window firstResponder] == wrapper;
}

PuglStatus
puglStartTextInput(PuglView* view)
{
  (void)view;
  return PUGL_UNSUPPORTED;
}

PuglStatus
puglStopTextInput(PuglView* view)
{
  (void)view;
  return PUGL_UNSUPPORTED;
}

bool
puglIsTextInputActive(const PuglView* view)
{
  (void)view;
  return false;
}


static bool
styleIsMaximized(const PuglViewStyleFlags flags)
{
  return (flags & PUGL_VIEW_STYLE_TALL) && (flags & PUGL_VIEW_STYLE_WIDE);
}

PuglStatus
puglSetViewStyle(PuglView* const view, const PuglViewStyleFlags flags)
{
  NSWindow* const          window   = view->impl->window;
  const PuglViewStyleFlags oldFlags = puglGetViewStyle(view);
  if (!window) {
    return PUGL_FAILURE;
  }

  for (uint32_t mask = 1U; mask <= PUGL_MAX_VIEW_STYLE_FLAG; mask <<= 1U) {
    const bool oldValue = oldFlags & mask;
    const bool newValue = flags & mask;
    if (oldValue != newValue) {
      if (mask == PUGL_VIEW_STYLE_HIDDEN) {
        if (newValue) {
          [window miniaturize:window];
        } else {
          [window deminiaturize:window];
        }
      } else if (mask == PUGL_VIEW_STYLE_FULLSCREEN &&
                 newValue !=
                   ([window styleMask] & NSWindowStyleMaskFullScreen)) {
        [window toggleFullScreen:nil];
      } else if (mask == PUGL_VIEW_STYLE_DEMANDING && ![window isKeyWindow]) {
        [view->world->impl->app requestUserAttention:NSInformationalRequest];
      }
    }
  }

  // Handle maximization (MacOS doesn't have tall/wide styles)
  const bool oldMaximized = styleIsMaximized(oldFlags);
  const bool newMaximized = styleIsMaximized(flags);
  if (oldMaximized != newMaximized) {
    [window zoom:window];
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglStartTimer(PuglView* view, uintptr_t id, double timeout)
{
  puglStopTimer(view, id);

  NSNumber* idNumber = [NSNumber numberWithUnsignedLong:id];

  NSTimer* timer = [NSTimer timerWithTimeInterval:timeout
                                           target:view->impl->wrapperView
                                         selector:@selector(timerTick:)
                                         userInfo:idNumber
                                          repeats:YES];

  [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];

  view->impl->wrapperView->userTimers[idNumber] = timer;

  return PUGL_SUCCESS;
}

PuglStatus
puglStopTimer(PuglView* view, uintptr_t id)
{
  NSNumber* idNumber = [NSNumber numberWithUnsignedLong:id];
  NSTimer*  timer    = view->impl->wrapperView->userTimers[idNumber];

  if (timer) {
    [timer invalidate];
    [view->impl->wrapperView->userTimers removeObjectForKey:idNumber];
    return PUGL_SUCCESS;
  }

  return PUGL_UNKNOWN_ERROR;
}

PuglStatus
puglSendEvent(PuglView* view, const PuglEvent* event)
{
  if (!view->impl->window || view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_FAILURE;
  }

  if (event->type == PUGL_CLIENT) {
    PuglEvent copiedEvent = *event;

    CFRunLoopObserverRef observer = CFRunLoopObserverCreateWithHandler(
      NULL,
      kCFRunLoopBeforeSources,
      false,
      0,
      ^(CFRunLoopObserverRef ref, CFRunLoopActivity activity) {
        (void)ref;
        (void)activity;
        puglDispatchEvent(view, &copiedEvent);
      });

    CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
    CFRelease(observer);
    return PUGL_SUCCESS;
  }

  if (event->type == PUGL_CLOSE) {
    [view->impl->window close];
    return PUGL_SUCCESS;
  }

  return PUGL_UNSUPPORTED;
}

PuglStatus
puglUpdateWorld(PuglWorld* world, const double timeout)
{
  @autoreleasepool {
    /* Unfortunately nextEventMatchingMask will trigger redraws, so dispatch
       updates early to mark any regions for display before that.  This means
       that input events may arrive after update and before exposure unlike
       other platforms (so input latency will be worse), but as far as I can
       tell there's no way to process only input events on MacOS. */
    for (size_t i = 0; i < world->numViews; ++i) {
      PuglView* const view = world->views[i];
      puglDispatchSimpleEvent(view, PUGL_UPDATE);
      if ([[view->impl->drawView window] isVisible] &&
          view->hints[PUGL_CONTINUOUS]) {
        [view->impl->drawView setNeedsDisplay:YES];
      }
    }

    if (world->type == PUGL_PROGRAM) {
      NSDate* date =
        ((timeout < 0) ? [NSDate distantFuture]
                       : [NSDate dateWithTimeIntervalSinceNow:timeout]);

      for (NSEvent* ev = NULL;
           (ev = [world->impl->app nextEventMatchingMask:NSEventMaskAny
                                               untilDate:date
                                                  inMode:NSDefaultRunLoopMode
                                                 dequeue:YES]);) {
        [world->impl->app sendEvent:ev];

        if (timeout < 0) {
          // Now that we've got an event, mark the date to avoid looping forever
          date = [NSDate date];
        }
      }

      /* Despite the above, display if needed to prevent puglUpdate from racing
         faster than frames are displayed. */
      for (size_t i = 0; i < world->numViews; ++i) {
        [world->views[i]->impl->drawView displayIfNeeded];
      }
    }
  }

  return PUGL_SUCCESS;
}

double
puglGetTime(const PuglWorld* world)
{
  (void)world;

  // Use CLOCK_UPTIME_RAW for compatibility with event times
  const uint64_t ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

  return (double)ns / 1e9;
}

PuglStatus
puglObscureView(PuglView* view)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  [view->impl->drawView setNeedsDisplay:YES];
  postEmptyEvent(view);
  return PUGL_SUCCESS;
}

PuglStatus
puglObscureRegion(PuglView*      view,
                  const int      x,
                  const int      y,
                  const unsigned width,
                  const unsigned height)
{
  PuglStatus st = puglPreObscureRegion(view, x, y, width, height);
  if (st) {
    return st;
  }

  const PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  if (!x && !y && width >= size.width && height >= size.height) {
    [view->impl->drawView setNeedsDisplay:YES];
  } else {
    const int      cx     = MAX(0, x);
    const int      cy     = MAX(0, size.height - y - (int)height);
    const unsigned cw     = MIN(size.width, width);
    const unsigned ch     = MIN(size.height, height);
    const NSRect   rectPx = NSMakeRect(cx, cy, cw, ch);

    [view->impl->drawView setNeedsDisplayInRect:nsRectToPoints(view, rectPx)];
  }

  postEmptyEvent(view);
  return st;
}

PuglNativeView
puglGetNativeView(const PuglView* view)
{
  return (PuglNativeView)view->impl->wrapperView;
}

PuglStatus
puglApplyViewString(PuglView* const      view,
                    const PuglStringHint key,
                    const char* const    value)
{
  if (!view->impl->window) {
    return PUGL_SUCCESS;
  }

  if (key == PUGL_WINDOW_TITLE && view->impl->window) {
    NSString* const titleString =
      [[NSString alloc] initWithBytes:value
                               length:strlen(value)
                             encoding:NSUTF8StringEncoding];

    [view->impl->window setTitle:titleString];
    [titleString release];
    return PUGL_SUCCESS;
  }

  return PUGL_UNSUPPORTED;
}

double
puglGetScaleFactor(const PuglView* const view)
{
  return [viewScreen(view) backingScaleFactor];
}

PuglStatus
puglSetWindowPosition(PuglView* const view, const int x, const int y)
{
  PuglInternals* const impl = view->impl;

  const NSRect framePx =
    NSMakeRect(x, y, view->lastConfigure.width, view->lastConfigure.height);

  const NSRect framePt = nsRectToPoints(view, framePx);

  if (impl->window) {
    // Adjust top-level window frame
    const NSRect screenPt = rectToScreen(viewScreen(view), framePt);
    [impl->window setFrameOrigin:screenPt.origin];
    return PUGL_SUCCESS;
  }

  // Set wrapper view origin
  [impl->wrapperView setFrameOrigin:framePt.origin];

  // Schedule a configuration dispatch before the next child draw
  impl->wrapperView->reshaped = true;
  return PUGL_SUCCESS;
}

PuglStatus
puglSetWindowSize(PuglView* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  updateLimitScales(view);

  const PuglArea       area = {(PuglSpan)width, (PuglSpan)height};
  const PuglArea       size = limitedSize(view, area);
  PuglInternals* const impl = view->impl;

  // Set wrapper view size
  const double scaleFactor = [viewScreen(view) backingScaleFactor];
  const CGSize frameSizePt = {size.width / scaleFactor,
                              size.height / scaleFactor};
  [impl->wrapperView setFrameSize:frameSizePt];

  // Set draw view size
  const NSRect drawPx = NSMakeRect(0, 0, size.width, size.height);
  const NSRect drawPt = [impl->drawView convertRectFromBacking:drawPx];
  [impl->drawView setFrameSize:drawPt.size];

  if (impl->window) {
    const NSRect framePx = NSMakeRect(
      view->lastConfigure.x, view->lastConfigure.y, size.width, size.height);
    const NSRect framePt  = nsRectToPoints(view, framePx);
    const NSRect screenPt = rectToScreen(viewScreen(view), framePt);

    // Resize window to fit new content rect
    const NSRect winFrame = [impl->window frameRectForContentRect:screenPt];
    [impl->window setFrame:winFrame display:NO];
    [impl->window dispatchCurrentConfiguration];
    return PUGL_SUCCESS;
  }

  // Schedule a configuration dispatch before the next child draw
  impl->wrapperView->reshaped = true;
  return PUGL_SUCCESS;
}

PuglStatus
puglSetTransientParent(PuglView* view, PuglNativeView parent)
{
  if (view->parent) {
    return PUGL_FAILURE;
  }

  view->transientParent = parent;

  if (parent && view->impl->window) {
    NSWindow* parentWindow = [(NSView*)parent window];
    if (parentWindow) {
      [parentWindow addChildWindow:view->impl->window ordered:NSWindowAbove];
      return PUGL_SUCCESS;
    }
  }

  return PUGL_FAILURE;
}

static void
addRegisteredDropType(PuglView* const view, NSString* uti)
{
  if (!view->impl->registeredDropTypes) {
    view->impl->registeredDropTypes = [[NSMutableArray alloc] init];
  }

  [view->impl->registeredDropTypes addObject:uti];
}

PuglStatus
puglRegisterDropType(PuglView* const view, const char* const type)
{
  PuglWrapperView* const wrapper = view->impl->wrapperView;

  CFStringRef mimeType =
    CFStringCreateWithCString(NULL, type, kCFStringEncodingUTF8);

  // First register any types in the internal map that map to this MIME type
  bool registered = false;
  for (const Datatype* datatype = kDatatypes; datatype->mimeType; ++datatype) {
    if (!strcmp(type, datatype->mimeType)) {
      NSString* uti = [NSString stringWithUTF8String:datatype->uti];
      if (uti) {
        addRegisteredDropType(view, uti);
        registered = true;
      }
    }
  }

  // Try to get the UTI from the system
  if (!registered) {
    NSString* uti = utiForMimeType((__bridge NSString*)mimeType);
    if (uti) {
      addRegisteredDropType(view, uti);
    }
  }

  if (wrapper) {
    [wrapper registerForDraggedTypes:view->impl->registeredDropTypes];
  }

  CFRelease(mimeType);

  return PUGL_SUCCESS;
}

static NSPasteboard*
getPasteboard(const PuglView* const view, const PuglClipboard clipboard)
{
  if (clipboard == PUGL_CLIPBOARD_GENERAL) {
    return [NSPasteboard generalPasteboard];
  }

  PuglWrapperView* const wrapper = view->impl->wrapperView;
  if (clipboard == PUGL_CLIPBOARD_DRAG && wrapper && wrapper->dragSource) {
    return [wrapper->dragSource draggingPasteboard];
  }

  return NULL;
}

PuglStatus
puglPaste(PuglView* const view)
{
  const PuglDataOfferEvent offer = {
    PUGL_DATA_OFFER,
    0U,
    puglGetTime(view->world),
    0.0,
    0.0,
    PUGL_CLIPBOARD_GENERAL,
  };

  PuglEvent offerEvent;
  offerEvent.offer = offer;
  puglDispatchEvent(view, &offerEvent);
  return PUGL_SUCCESS;
}

uint32_t
puglGetNumClipboardTypes(const PuglView* const view,
                         const PuglClipboard   clipboard)
{
  NSPasteboard* const pasteboard = getPasteboard(view, clipboard);

  return pasteboard ? (uint32_t)[[pasteboard types] count] : 0U;
}

const char*
puglGetClipboardType(const PuglView* const view,
                     const PuglClipboard   clipboard,
                     const uint32_t        typeIndex)
{
  NSPasteboard* const pasteboard = getPasteboard(view, clipboard);
  if (!pasteboard) {
    return NULL;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return NULL;
  }

  NSString* const uti      = [types objectAtIndex:typeIndex];
  NSString* const mimeType = mimeTypeForUti(uti);

  // FIXME: lifetime?
  return mimeType ? [mimeType UTF8String] : [uti UTF8String];
}

static NSDragOperation
getDragOperation(const PuglDataAction action)
{
  switch (action) {
  case PUGL_DATA_ACTION_COPY:
    return NSDragOperationCopy;
  case PUGL_DATA_ACTION_LINK:
    return NSDragOperationLink;
  case PUGL_DATA_ACTION_MOVE:
    return NSDragOperationMove;
  case PUGL_DATA_ACTION_PRIVATE:
    break;
  }

  return NSDragOperationPrivate;
}

PuglStatus
puglAcceptOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const offer,
                const uint32_t                  typeIndex,
                const PuglDataAction            action,
                const int                       regionX,
                const int                       regionY,
                const unsigned                  regionWidth,
                const unsigned                  regionHeight)
{
  (void)regionWidth;
  (void)regionHeight;

  if (!offer) {
    return PUGL_BAD_PARAMETER;
  }

  PuglWrapperView* const wrapper    = view->impl->wrapperView;
  NSPasteboard* const    pasteboard = getPasteboard(view, offer->clipboard);
  if (!pasteboard) {
    return PUGL_BAD_PARAMETER;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return PUGL_BAD_PARAMETER;
  }

  if (offer->clipboard == PUGL_CLIPBOARD_DRAG) {
    if (!wrapper || !wrapper->dragSource) {
      return PUGL_BAD_PARAMETER;
    }

    // Accepting a drag offer only records the requested type/action.  The data
    // is delivered by performDragOperation: after the user actually drops it.
    wrapper->dragOperation         = getDragOperation(action);
    wrapper->acceptedDragTypeIndex = typeIndex;
    return PUGL_SUCCESS;
  }

  const double        now  = puglGetTime(view->world);
  const PuglDataEvent data = {PUGL_DATA,
                              0U,
                              now,
                              (double)regionX,
                              (double)regionY,
                              offer->clipboard,
                              typeIndex};

  PuglEvent dataEvent;
  dataEvent.data = data;
  puglDispatchEvent(view, &dataEvent);
  return PUGL_SUCCESS;
}

PuglStatus
puglRejectOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const offer,
                const int                       regionX,
                const int                       regionY,
                const unsigned                  regionWidth,
                const unsigned                  regionHeight)
{
  (void)regionX;
  (void)regionY;
  (void)regionWidth;
  (void)regionHeight;

  if (!offer) {
    return PUGL_BAD_PARAMETER;
  }

  if (offer->clipboard == PUGL_CLIPBOARD_DRAG) {
    PuglWrapperView* const wrapper = view->impl->wrapperView;
    if (!wrapper || !wrapper->dragSource) {
      return PUGL_BAD_PARAMETER;
    }

    wrapper->dragOperation         = NSDragOperationNone;
    wrapper->acceptedDragTypeIndex = UINT32_MAX;
    wrapper->droppedUriList        = nil;
    return PUGL_SUCCESS;
  }

  return getPasteboard(view, offer->clipboard) ? PUGL_SUCCESS
                                               : PUGL_BAD_PARAMETER;
}

const void*
puglGetClipboard(PuglView* const     view,
                 const PuglClipboard clipboard,
                 const uint32_t      typeIndex,
                 size_t* const       len)
{
  *len = 0;

  NSPasteboard* const pasteboard = getPasteboard(view, clipboard);
  if (!pasteboard) {
    return NULL;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return NULL;
  }

  NSString* const uti = [types objectAtIndex:typeIndex];
  if ([uti isEqualToString:@"public.file-url"] ||
      [uti isEqualToString:@"com.apple.pasteboard.promised-file-url"]) {
    NSString* const uriList = view->impl->wrapperView->droppedUriList;
    const char* const bytes = [uriList UTF8String];
    if (bytes) {
      *len = strlen(bytes);
      return bytes;
    }

    return NULL;
  }

  const NSData* const data = [pasteboard dataForType:uti];

  *len = [data length];
  return [data bytes];
}

static NSCursor*
extendedCursor(const SEL cursorSelector)
{
  if (cursorSelector && [NSCursor respondsToSelector:cursorSelector]) {
    const id object = [NSCursor performSelector:cursorSelector];
    if ([object isKindOfClass:[NSCursor class]]) {
      return (NSCursor*)object;
    }
  }

  return NULL;
}

static NSCursor*
getNsCursor(const PuglCursor cursor)
{
  switch (cursor) {
  case PUGL_CURSOR_ARROW:
    return [NSCursor arrowCursor];
  case PUGL_CURSOR_CARET:
    return [NSCursor IBeamCursor];
  case PUGL_CURSOR_CROSSHAIR:
    return [NSCursor crosshairCursor];
  case PUGL_CURSOR_HAND:
    return [NSCursor pointingHandCursor];
  case PUGL_CURSOR_NO:
    return [NSCursor operationNotAllowedCursor];
  case PUGL_CURSOR_LEFT_RIGHT:
    return [NSCursor resizeLeftRightCursor];
  case PUGL_CURSOR_UP_DOWN:
    return [NSCursor resizeUpDownCursor];
  case PUGL_CURSOR_UP_LEFT_DOWN_RIGHT:
    return extendedCursor(@selector(_windowResizeNorthWestSouthEastCursor));
  case PUGL_CURSOR_UP_RIGHT_DOWN_LEFT:
    return extendedCursor(@selector(_windowResizeNorthEastSouthWestCursor));
  case PUGL_CURSOR_ALL_SCROLL:
    return [NSCursor closedHandCursor];
  }

  return NULL;
}

PuglStatus
puglSetCursor(PuglView* view, PuglCursor cursor)
{
  PuglInternals* const impl = view->impl;
  NSCursor* const      cur  = getNsCursor(cursor);
  if (!cur) {
    return PUGL_FAILURE;
  }

  impl->cursor = cur;

  if (impl->mouseTracked) {
    [cur set];
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetClipboard(PuglView*           PUGL_UNUSED(view),
                 const PuglClipboard clipboard,
                 const char* const   type,
                 const void* const   data,
                 const size_t        len)
{
  if (clipboard == PUGL_CLIPBOARD_GENERAL) {
    NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
    NSString* const     mimeType   = [NSString stringWithUTF8String:type];
    NSString* const     uti        = utiForMimeType(mimeType);
    if (uti) {
      NSData* const blob = [NSData dataWithBytes:data length:len];

      [pasteboard declareTypes:[NSArray arrayWithObjects:uti, nil] owner:nil];

      if ([pasteboard setData:blob forType:uti]) {
        return PUGL_SUCCESS;
      }
    }
  }

  return PUGL_FAILURE;
}

// NOLINTEND(performance-no-int-to-ptr)
