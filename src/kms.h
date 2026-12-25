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

/// Maximum number of planes considered for the cursor
#define PUGL_KMS_MAX_CURSOR_PLANES 8U

/// Number of `unsigned long` needed for a bit array of `n` bits
#define PUGL_KMS_LONGS(n) \
  (((n) + (8U * sizeof(unsigned long)) - 1U) / (8U * sizeof(unsigned long)))

/// Kind of file descriptor watched by the world's epoll instance
typedef enum {
  PUGL_KMS_SOURCE_WAKE,    ///< Eventfd signalled when work is queued
  PUGL_KMS_SOURCE_DRM,     ///< DRM device (page flip events)
  PUGL_KMS_SOURCE_INPUT,   ///< Evdev input device
  PUGL_KMS_SOURCE_HOTPLUG, ///< Inotify watch of the input device directory
  PUGL_KMS_SOURCE_TIMER,   ///< Timerfd of a view timer
} PuglKmsSourceType;

/// What an input device is used as (one device may be several)
typedef enum {
  PUGL_KMS_INPUT_TOUCH    = 1U << 0U, ///< Multitouch screen
  PUGL_KMS_INPUT_KEYBOARD = 1U << 1U, ///< Keyboard with letter keys
  PUGL_KMS_INPUT_MOUSE    = 1U << 2U, ///< Relative pointer with buttons
} PuglKmsInputKind;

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

/// An evdev input device
typedef struct {
  PuglKmsSource source;
  unsigned      number;  ///< Device node number (N in /dev/input/eventN)
  unsigned      kinds;   ///< Bitwise OR of PuglKmsInputKind flags
  bool          dropped; ///< Events were lost, discarding up to the next frame

  // Touch screen
  int         minX;
  int         maxX;
  int         minY;
  int         maxY;
  unsigned    slot;     ///< Current slot, PUGL_KMS_MAX_SLOTS to ignore
  unsigned    numSlots; ///< Number of slots the device has
  PuglKmsSlot slots[PUGL_KMS_MAX_SLOTS];

  // Mouse motion accumulated until the end of the frame
  int dx;
  int dy;
  int wheelX;
  int wheelY;
} PuglKmsInput;

/// Keyboard state shared by all keyboards (defined by the keyboard source)
typedef struct PuglKmsKeyboardImpl PuglKmsKeyboard;

/// Properties of a plane that are set in atomic commits
typedef enum {
  PUGL_KMS_PROP_FB_ID,
  PUGL_KMS_PROP_CRTC_ID,
  PUGL_KMS_PROP_SRC_X,
  PUGL_KMS_PROP_SRC_Y,
  PUGL_KMS_PROP_SRC_W,
  PUGL_KMS_PROP_SRC_H,
  PUGL_KMS_PROP_CRTC_X,
  PUGL_KMS_PROP_CRTC_Y,
  PUGL_KMS_PROP_CRTC_W,
  PUGL_KMS_PROP_CRTC_H,
} PuglKmsPlaneProp;

#define PUGL_KMS_NUM_PLANE_PROPS 10U

/// Maximum number of objects in an atomic commit
#define PUGL_KMS_MAX_ATOMIC_OBJECTS 4U

/// Maximum number of property values in an atomic commit
#define PUGL_KMS_MAX_ATOMIC_PROPS 32U

/// An atomic commit being built
typedef struct {
  uint32_t objects[PUGL_KMS_MAX_ATOMIC_OBJECTS];
  uint32_t counts[PUGL_KMS_MAX_ATOMIC_OBJECTS];
  uint32_t props[PUGL_KMS_MAX_ATOMIC_PROPS];
  uint64_t values[PUGL_KMS_MAX_ATOMIC_PROPS];
  uint32_t numObjects;
  uint32_t numProps;
} PuglKmsAtomic;

/// A plane and the IDs of its properties
typedef struct {
  uint32_t id;
  uint32_t props[PUGL_KMS_NUM_PLANE_PROPS];
} PuglKmsPlane;

/// A cursor image buffer
typedef struct {
  uint32_t  handle; ///< Dumb buffer handle
  uint32_t  fbId;
  uint32_t* pixels; ///< Mapped pixels
  size_t    size;   ///< Size of the mapping in bytes
  uint32_t  pitch;  ///< Distance between rows in bytes
  int       hotX;   ///< Hot spot of the image (native orientation)
  int       hotY;   ///< Hot spot of the image (native orientation)
} PuglKmsCursorBuffer;

/**
   The mouse cursor, shown on a plane above the views.

   The cursor is updated with atomic commits, which are combined with the page
   flips of views, so there is only ever one commit in flight.
*/
typedef struct {
  PuglKmsPlane        primary; ///< Primary plane of the CRTC (for page flips)
  PuglKmsPlane        planes[PUGL_KMS_MAX_CURSOR_PLANES]; ///< Candidates
  size_t              numPlanes;
  size_t              plane; ///< Index of the plane in use
  PuglKmsCursorBuffer buffers[2];
  unsigned            front;   ///< Index of the buffer with the current image
  unsigned            size;    ///< Width and height of the image in pixels
  PuglCursor          shape;   ///< Shape to show
  PuglCursor          drawn;   ///< Shape drawn in the front buffer
  bool                ready;   ///< Buffers created and plane tested
  bool                failed;  ///< The cursor can't be shown
  bool                visible; ///< The cursor should be shown
  bool                shown;   ///< The plane shows the cursor
  bool                showing; ///< The commit in progress shows the cursor
  bool                dirty;   ///< Plane needs to be updated
} PuglKmsCursor;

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

/// Map a point from a native area to a rotated logical one
static inline void
puglKmsRotatePoint(const unsigned rotation,
                   const double   nativeWidth,
                   const double   nativeHeight,
                   const double   nx,
                   const double   ny,
                   double* const  lx,
                   double* const  ly)
{
  switch (rotation) {
  case 90:
    *lx = ny;
    *ly = nativeWidth - nx;
    break;
  case 180:
    *lx = nativeWidth - nx;
    *ly = nativeHeight - ny;
    break;
  case 270:
    *lx = nativeHeight - ny;
    *ly = nx;
    break;
  default:
    *lx = nx;
    *ly = ny;
    break;
  }
}

/// Map a point from a rotated logical area to a native one
static inline void
puglKmsUnrotatePoint(const unsigned rotation,
                     const double   nativeWidth,
                     const double   nativeHeight,
                     const double   lx,
                     const double   ly,
                     double* const  nx,
                     double* const  ny)
{
  switch (rotation) {
  case 90:
    *nx = nativeWidth - ly;
    *ny = lx;
    break;
  case 180:
    *nx = nativeWidth - lx;
    *ny = nativeHeight - ly;
    break;
  case 270:
    *nx = ly;
    *ny = nativeHeight - lx;
    break;
  default:
    *nx = lx;
    *ny = ly;
    break;
  }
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
  uint32_t                 crtcIndex;
  struct drm_mode_modeinfo mode;
  unsigned                 nativeWidth;  ///< Width of the display in pixels
  unsigned                 nativeHeight; ///< Height of the display in pixels
  unsigned                 rotation;     ///< 0, 90, 180, or 270
  unsigned                 width;        ///< Logical width (rotated)
  unsigned                 height;       ///< Logical height (rotated)
  unsigned                 refreshRate;
  unsigned                 mmWidth; ///< Physical width of the display
  double                   scaleFactor;
  bool                     atomic;        ///< Atomic modesetting is enabled
  bool                     commitPending; ///< Waiting for a flip event

  // Input
  PuglKmsSource    hotplug;
  PuglKmsInput**   inputs;
  size_t           numInputs;
  size_t           numMice;
  PuglKmsKeyboard* keyboard; ///< Null until the first keyboard is found
  PuglKmsCursor    cursor;
  PuglView*        pointerView; ///< View the mouse pointer is in
  double           pointerX;    ///< Logical position of the mouse pointer
  double           pointerY;    ///< Logical position of the mouse pointer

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
  PuglCursor      cursor;    ///< Cursor shown over the view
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

/// Map a point of the logical view to the native display
PUGL_API void
puglKmsLogicalToNative(const PuglWorld* world,
                       double           lx,
                       double           ly,
                       double*          nx,
                       double*          ny);

/// Wrapper for ioctl() that retries when interrupted
PUGL_API int
puglKmsIoctl(int fd, unsigned long request, void* arg);

// Platform internals shared between the platform's source files

/// Return true if the bit `bit` is set in a bit array from evdev or DRM
bool
puglKmsTestBit(const unsigned long* bits, unsigned bit);

/// Open the input devices, and watch for new ones
void
puglKmsOpenInputs(PuglWorld* world);

/// Close all input devices and free the keyboard state
void
puglKmsCloseInputs(PuglWorld* world);

/// Handle readable input device or hot-plug watch
void
puglKmsHandleInput(PuglWorld* world, PuglKmsSource* source);

/// Cancel touches and release the pointer when the active view changes
void
puglKmsLeaveView(PuglWorld* world, PuglView* view);

/// Return the view that receives input, if it is ready for events
PuglView*
puglKmsInputView(const PuglWorld* world);

/// Return true if an evdev key code is a keyboard key, not a button
bool
puglKmsIsKeyboardKey(unsigned code);

/*
  Keyboard, in kms_keyboard.c with xkbcommon, or in kms_keyboard_none.c,
  which ignores keyboards, in a build without it.
*/

/// Load the keymap, once, and return false if keyboards can't be used
bool
puglKmsInitKeyboard(PuglWorld* world);

/// Free the keyboard state
void
puglKmsFreeKeyboard(PuglWorld* world);

/// Return the current keyboard modifiers
PuglMods
puglKmsKeyboardMods(const PuglWorld* world);

/// Return the character that a key writes with only these modifiers, or zero
uint32_t
puglKmsKeyCharacter(const PuglWorld* world, uint32_t keycode, PuglMods mods);

/// Rebuild the keyboard state from the keys that are down on all keyboards
void
puglKmsResetKeyboard(PuglWorld* world);

/// Handle a key event (value 0 for release, 1 for press, and 2 for repeat)
void
puglKmsHandleKey(PuglWorld* world, unsigned code, int value, double time);

/// Find the planes to show the cursor on (does nothing if unsupported)
void
puglKmsInitCursor(PuglWorld* world);

/// Take the cursor off the display now (before the CRTC is turned off)
void
puglKmsDetachCursor(PuglWorld* world);

/// Hide the cursor and free its buffers
void
puglKmsFreeCursor(PuglWorld* world);

/// Set the cursor shape and visibility to show next, at the pointer position
void
puglKmsUpdateCursor(PuglWorld* world, PuglCursor shape, bool visible);

/// Add the properties of a changed cursor to an atomic commit
void
puglKmsAddCursorProps(PuglWorld* world, PuglKmsAtomic* request);

/// Add a property value to an atomic commit (objects must be added in order)
void
puglKmsAtomicAdd(PuglKmsAtomic* request,
                 uint32_t       object,
                 uint32_t       prop,
                 uint64_t       value);

/// Send an atomic commit, with a flip event if it isn't a test
int
puglKmsAtomicCommit(int fd, const PuglKmsAtomic* request, uint32_t flags);

/// Record whether a commit with cursor properties succeeded
void
puglKmsCursorCommitted(PuglWorld* world, bool success);

/// Stop showing the cursor after a failed commit, and remove it in `request`
void
puglKmsAbandonCursor(PuglWorld* world, PuglKmsAtomic* request);

/// Commit a changed cursor now if nothing is in flight
void
puglKmsFlushCursor(PuglWorld* world);

#endif // PUGL_SRC_KMS_H
