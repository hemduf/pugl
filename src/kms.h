// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_KMS_H
#define PUGL_SRC_KMS_H

#include "attributes.h"
#include "types.h"

#include <pugl/kms.h>
#include <pugl/pugl.h>

#include <drm/drm_mode.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/// Maximum number of simultaneous contacts tracked per touch device
#define PUGL_KMS_MAX_SLOTS 16U

/// Kind of file descriptor watched by the world's epoll instance
typedef enum {
  PUGL_KMS_SOURCE_WAKE,  ///< Eventfd signalled when work is queued
  PUGL_KMS_SOURCE_DRM,   ///< DRM device (page flip events)
  PUGL_KMS_SOURCE_TOUCH, ///< Multitouch evdev device
  PUGL_KMS_SOURCE_TIMER, ///< Timerfd of a view timer
} PuglKmsSourceType;

/// Header of everything registered with epoll
typedef struct {
  PuglKmsSourceType type;
  int               fd;
} PuglKmsSource;

/// A multitouch slot (evdev protocol B)
typedef struct {
  int  trackingId; ///< Current tracking ID, or -1 if the slot is empty
  int  lastId;     ///< Tracking ID reported in the previous frame
  int  ignoredId;  ///< Cancelled or earlier contact, ignored until lifted
  int  x;          ///< Raw X position
  int  y;          ///< Raw Y position
  bool moved;      ///< Position changed since the previous frame
} PuglKmsSlot;

/// A multitouch input device
typedef struct {
  PuglKmsSource source;
  unsigned      index;
  int           minX;
  int           maxX;
  int           minY;
  int           maxY;
  unsigned      slot;     ///< Current slot, PUGL_KMS_MAX_SLOTS to ignore
  unsigned      numSlots; ///< Number of slots the device has
  bool          dropped;
  PuglKmsSlot   slots[PUGL_KMS_MAX_SLOTS];
} PuglKmsTouch;

/// A view timer, backed by a timerfd
typedef struct {
  PuglKmsSource source;
  PuglView*     view;
  uintptr_t     id;
} PuglKmsTimer;

/// An event queued by puglSendEvent()
typedef struct PuglKmsQueuedImpl PuglKmsQueued;

struct PuglKmsQueuedImpl {
  PuglKmsQueued* next;
  PuglView*      view;
  PuglEvent      event;
};

/// A damaged rectangle, as bounds (empty if x1 <= x0)
typedef struct {
  int x0;
  int y0;
  int x1;
  int y1;
} PuglKmsRect;

static inline bool
puglKmsRectIsEmpty(const PuglKmsRect rect)
{
  return rect.x1 <= rect.x0 || rect.y1 <= rect.y0;
}

/// Return the bounding rectangle of two rectangles (ignoring empty ones)
static inline PuglKmsRect
puglKmsRectUnion(const PuglKmsRect a, const PuglKmsRect b)
{
  if (puglKmsRectIsEmpty(a)) {
    return b;
  }

  if (puglKmsRectIsEmpty(b)) {
    return a;
  }

  const PuglKmsRect r = {a.x0 < b.x0 ? a.x0 : b.x0,
                         a.y0 < b.y0 ? a.y0 : b.y0,
                         a.x1 > b.x1 ? a.x1 : b.x1,
                         a.y1 > b.y1 ? a.y1 : b.y1};
  return r;
}

struct PuglWorldInternalsImpl {
  PuglKmsWorld  native;
  PuglKmsSource wake;
  PuglKmsSource drm;

  // Display output (unused when headless)
  bool                     headless;
  bool                     crtcSet;
  uint32_t                 connectorId;
  uint32_t                 crtcId;
  struct drm_mode_modeinfo mode;
  unsigned                 nativeWidth;  ///< Width of the display in pixels
  unsigned                 nativeHeight; ///< Height of the display in pixels
  unsigned                 rotation;     ///< 0, 90, 180, or 270
  unsigned                 width;        ///< Logical width (rotated)
  unsigned                 height;       ///< Logical height (rotated)
  unsigned                 refreshRate;
  double                   scaleFactor;

  // Input
  PuglKmsTouch** touches;
  size_t         numTouches;

  // Timers
  PuglKmsTimer** timers;
  size_t         numTimers;

  // Views
  PuglView* activeView;  ///< View on the display (the last shown)
  PuglView* flipView;    ///< View whose page flip is pending
  PuglView* scanoutView; ///< View whose framebuffer is on the display
  uint64_t  showCounter; ///< Serial number of the last puglShow()

  // Events
  PuglKmsQueued* queueHead;
  PuglKmsQueued* queueTail;

  // Touch pointers (shared, since there is only one screen)
  PuglPointerId primaryPointer;
  size_t        numContacts;

  // Process-wide clipboard
  PuglBlob clipboard;
  char*    clipboardType;
};

/// Called by the platform when a frame given to puglKmsPresent() is shown
typedef void (*PuglKmsFlipFunc)(PuglView* view);

struct PuglInternalsImpl {
  void*           surface;    ///< Graphics backend data
  PuglKmsFlipFunc flipDone;   ///< Graphics backend flip callback
  PuglKmsRect     damage;     ///< Region to expose at the next update
  uint64_t        showSerial; ///< When the view was last shown (stacking)
  bool            realized;
  bool            mapped;
  bool            flipPending;
  bool            textInput;
  bool            hasFocus;
  bool            offering;  ///< Dispatching a local clipboard data offer
  uint32_t        offerType; ///< Type index accepted from the offer
};

// Semi-public platform API used by graphics backends

/// Return the logical size of a view (rotated, as reported to the app)
PUGL_API PuglArea
puglKmsViewSize(const PuglView* view);

/**
   Show a framebuffer on the display.

   This sets the CRTC for the first frame, and schedules a page flip on the
   next vertical blank after that.  The view's `flipDone` callback is called
   when the frame is on screen, which may be before this returns.  When the
   world is headless, or the view is not on the display, `flipDone` is called
   immediately.
*/
PUGL_API PuglStatus
puglKmsPresent(PuglView* view, uint32_t fbId);

/// Wait for a pending page flip of `view`, and forget its framebuffer
PUGL_API void
puglKmsReleaseOutput(PuglView* view);

/// Map a point of the native display (top-left origin) to logical coordinates
PUGL_API void
puglKmsNativeToLogical(const PuglWorld* world,
                       double           nx,
                       double           ny,
                       double*          lx,
                       double*          ly);

/// Create an XRGB8888 framebuffer from a buffer object handle
PUGL_API PuglStatus
puglKmsAddFramebuffer(const PuglWorld* world,
                      uint32_t         width,
                      uint32_t         height,
                      uint32_t         handle,
                      uint32_t         pitch,
                      uint64_t         modifier,
                      uint32_t*        fbId);

/// Destroy a framebuffer created with puglKmsAddFramebuffer()
PUGL_API void
puglKmsRemoveFramebuffer(const PuglWorld* world, uint32_t fbId);

/// Wrapper for ioctl() that retries when interrupted
PUGL_API int
puglKmsIoctl(int fd, unsigned long request, void* arg);

#endif // PUGL_SRC_KMS_H
