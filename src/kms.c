// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Linux DRM/KMS platform.

  This platform draws directly on a display with DRM/KMS and reads input
  devices with evdev, without any window system.  It is meant for embedded
  devices with a single screen: one top-level view is shown at a time, full
  screen, and the last view shown is on top.  See <pugl/kms.h> for the
  environment variables that configure it.
*/

#include "kms.h"

#include "internal.h"
#include "platform.h"
#include "types.h"

#include <pugl/kms.h>
#include <pugl/pugl.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <linux/input.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

/// Maximum number of epoll events handled in one call of puglUpdate()
#define PUGL_KMS_MAX_EVENTS_PER_UPDATE 256U

/// Longest wait for a page flip before giving up on it, in milliseconds
#define PUGL_KMS_FLIP_TIMEOUT_MS 100

/// Number of evdev and DRM device nodes probed
#define PUGL_KMS_MAX_DEVICES 64U

static const PuglKmsRect emptyRect = {0, 0, 0, 0};

// Utilities

int
puglKmsIoctl(const int fd, const unsigned long request, void* const arg)
{
  int ret = 0;
  do {
    ret = ioctl(fd, request, arg);
  } while (ret == -1 && (errno == EINTR || errno == EAGAIN));

  return ret;
}

static bool
testBit(const unsigned long* const bits, const unsigned bit)
{
  const unsigned width = 8U * (unsigned)sizeof(unsigned long);
  return (bits[bit / width] >> (bit % width)) & 1UL;
}

static unsigned
envRotation(void)
{
  const char* const value = getenv("PUGL_KMS_ROTATION");
  if (value) {
    const long rotation = strtol(value, NULL, 10);
    if (rotation == 90 || rotation == 180 || rotation == 270) {
      return (unsigned)rotation;
    }
  }

  return 0U;
}

static double
envScale(void)
{
  const char* const value = getenv("PUGL_KMS_SCALE");
  if (value) {
    const double scale = strtod(value, NULL);
    if (scale > 0.0 && scale < 100.0) {
      return scale;
    }
  }

  return 1.0;
}

static void
signalWake(const PuglWorld* const world)
{
  const uint64_t one = 1U;
  if (write(world->impl->wake.fd, &one, sizeof(one)) < 0) {
    // The counter is already signalled, which is all that matters
  }
}

static PuglStatus
addSource(const PuglWorld* const world, PuglKmsSource* const source)
{
  struct epoll_event event = {EPOLLIN, {.ptr = source}};

  return epoll_ctl(
           world->impl->native.pollFd, EPOLL_CTL_ADD, source->fd, &event)
           ? PUGL_UNKNOWN_ERROR
           : PUGL_SUCCESS;
}

static void
removeSource(const PuglWorld* const world, PuglKmsSource* const source)
{
  struct epoll_event event = {EPOLLIN, {.ptr = source}};

  epoll_ctl(world->impl->native.pollFd, EPOLL_CTL_DEL, source->fd, &event);
}

// Display

static PuglStatus
getConnector(const int                        fd,
             const uint32_t                   connectorId,
             struct drm_mode_get_connector*   connector,
             struct drm_mode_modeinfo** const modes,
             uint32_t** const                 encoders)
{
  memset(connector, 0, sizeof(*connector));
  connector->connector_id = connectorId;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, connector)) {
    return PUGL_FAILURE;
  }

  const uint32_t numModes    = connector->count_modes;
  const uint32_t numEncoders = connector->count_encoders;

  *modes = (struct drm_mode_modeinfo*)calloc(numModes + 1U,
                                             sizeof(struct drm_mode_modeinfo));
  *encoders = (uint32_t*)calloc(numEncoders + 1U, sizeof(uint32_t));
  if (!*modes || !*encoders) {
    return PUGL_NO_MEMORY;
  }

  connector->modes_ptr       = (uint64_t)(uintptr_t)*modes;
  connector->encoders_ptr    = (uint64_t)(uintptr_t)*encoders;
  connector->count_props     = 0U;
  connector->props_ptr       = 0U;
  connector->prop_values_ptr = 0U;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, connector)) {
    return PUGL_FAILURE;
  }

  // The kernel reports the full counts, but only fills what fits
  if (connector->count_modes > numModes) {
    connector->count_modes = numModes;
  }

  if (connector->count_encoders > numEncoders) {
    connector->count_encoders = numEncoders;
  }

  return PUGL_SUCCESS;
}

static uint32_t
findCrtc(const int                            fd,
         const struct drm_mode_get_connector* connector,
         const uint32_t* const                encoders,
         const uint32_t* const                crtcs,
         const uint32_t                       numCrtcs)
{
  struct drm_mode_get_encoder encoder = {0};

  // Prefer the CRTC that already drives this connector
  if (connector->encoder_id) {
    encoder.encoder_id = connector->encoder_id;
    if (!puglKmsIoctl(fd, DRM_IOCTL_MODE_GETENCODER, &encoder) &&
        encoder.crtc_id) {
      return encoder.crtc_id;
    }
  }

  // Otherwise, take the first CRTC that one of the encoders can drive
  for (uint32_t e = 0U; e < connector->count_encoders; ++e) {
    memset(&encoder, 0, sizeof(encoder));
    encoder.encoder_id = encoders[e];
    if (puglKmsIoctl(fd, DRM_IOCTL_MODE_GETENCODER, &encoder)) {
      continue;
    }

    for (uint32_t c = 0U; c < numCrtcs && c < 32U; ++c) {
      if (encoder.possible_crtcs & (1U << c)) {
        return crtcs[c];
      }
    }
  }

  return 0U;
}

/// Choose the first connected connector with a mode and a usable CRTC
static PuglStatus
chooseOutput(PuglWorldInternals* const             impl,
             const struct drm_mode_card_res* const res,
             const uint32_t* const                 crtcs,
             const uint32_t                        numCrtcs,
             const uint32_t* const                 conns,
             const uint32_t                        numConns)
{
  const int                 fd       = impl->drm.fd;
  PuglStatus                st       = PUGL_FAILURE;
  struct drm_mode_modeinfo* modes    = NULL;
  uint32_t*                 connEncs = NULL;

  for (uint32_t i = 0U; st && i < numConns && i < res->count_connectors; ++i) {
    struct drm_mode_get_connector conn = {0};

    free(modes);
    free(connEncs);
    modes    = NULL;
    connEncs = NULL;
    if (getConnector(fd, conns[i], &conn, &modes, &connEncs) ||
        conn.connection != 1U || !conn.count_modes) {
      continue;
    }

    const uint32_t crtcId =
      findCrtc(fd,
               &conn,
               connEncs,
               crtcs,
               numCrtcs < res->count_crtcs ? numCrtcs : res->count_crtcs);
    if (!crtcId) {
      continue;
    }

    // Use the preferred mode, or the first one
    uint32_t chosen = 0U;
    for (uint32_t m = 0U; m < conn.count_modes; ++m) {
      if (modes[m].type & DRM_MODE_TYPE_PREFERRED) {
        chosen = m;
        break;
      }
    }

    impl->connectorId  = conns[i];
    impl->crtcId       = crtcId;
    impl->mode         = modes[chosen];
    impl->nativeWidth  = modes[chosen].hdisplay;
    impl->nativeHeight = modes[chosen].vdisplay;
    impl->refreshRate  = modes[chosen].vrefresh;
    st                 = PUGL_SUCCESS;
  }

  free(modes);
  free(connEncs);
  return st;
}

/// Find a connected output on the DRM device and choose its mode
static PuglStatus
findOutput(PuglWorldInternals* const impl)
{
  const int                fd  = impl->drm.fd;
  struct drm_mode_card_res res = {0};

  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) || !res.count_crtcs ||
      !res.count_connectors) {
    return PUGL_FAILURE;
  }

  const uint32_t  numCrtcs = res.count_crtcs;
  const uint32_t  numConns = res.count_connectors;
  const uint32_t  numEncs  = res.count_encoders;
  uint32_t* const crtcs    = (uint32_t*)calloc(numCrtcs, sizeof(uint32_t));
  uint32_t* const conns    = (uint32_t*)calloc(numConns, sizeof(uint32_t));
  uint32_t* const encs     = (uint32_t*)calloc(numEncs + 1U, sizeof(uint32_t));
  PuglStatus      st       = PUGL_NO_MEMORY;

  if (crtcs && conns && encs) {
    res.count_fbs        = 0U;
    res.fb_id_ptr        = 0U;
    res.crtc_id_ptr      = (uint64_t)(uintptr_t)crtcs;
    res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
    res.encoder_id_ptr   = (uint64_t)(uintptr_t)encs;

    st = puglKmsIoctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)
           ? PUGL_FAILURE
           : chooseOutput(impl, &res, crtcs, numCrtcs, conns, numConns);
  }

  free(encs);
  free(conns);
  free(crtcs);
  return st;
}

/// Open a DRM device with a connected output and become its master
static PuglStatus
openDisplay(PuglWorldInternals* const impl, const char* const path)
{
  if (path) {
    impl->drm.fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (impl->drm.fd < 0) {
      return PUGL_BACKEND_FAILED;
    }

    if (!findOutput(impl)) {
      return PUGL_SUCCESS;
    }

    close(impl->drm.fd);
    impl->drm.fd = -1;
    return PUGL_BACKEND_FAILED;
  }

  for (unsigned i = 0U; i < PUGL_KMS_MAX_DEVICES; ++i) {
    char name[32] = {0};
    snprintf(name, sizeof(name), "/dev/dri/card%u", i);

    const int fd = open(name, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      if (errno == ENOENT && i > 8U) {
        break;
      }
      continue;
    }

    impl->drm.fd = fd;
    if (!findOutput(impl)) {
      return PUGL_SUCCESS;
    }

    close(fd);
    impl->drm.fd = -1;
  }

  return PUGL_BACKEND_FAILED;
}

void
puglKmsNativeToLogical(const PuglWorld* const world,
                       const double           nx,
                       const double           ny,
                       double* const          lx,
                       double* const          ly)
{
  const PuglWorldInternals* const impl = world->impl;
  const double                    nw   = (double)impl->nativeWidth;
  const double                    nh   = (double)impl->nativeHeight;

  switch (impl->rotation) {
  case 90:
    *lx = ny;
    *ly = nw - nx;
    break;
  case 180:
    *lx = nw - nx;
    *ly = nh - ny;
    break;
  case 270:
    *lx = nh - ny;
    *ly = nx;
    break;
  default:
    *lx = nx;
    *ly = ny;
    break;
  }
}

PuglStatus
puglKmsAddFramebuffer(const PuglWorld* const world,
                      const uint32_t         width,
                      const uint32_t         height,
                      const uint32_t         handle,
                      const uint32_t         pitch,
                      const uint64_t         modifier,
                      uint32_t* const        fbId)
{
  struct drm_mode_fb_cmd2 cmd = {0};
  cmd.width                   = width;
  cmd.height                  = height;
  cmd.pixel_format            = DRM_FORMAT_XRGB8888;
  cmd.handles[0]              = handle;
  cmd.pitches[0]              = pitch;
  if (modifier != DRM_FORMAT_MOD_INVALID && modifier != DRM_FORMAT_MOD_LINEAR) {
    cmd.flags       = DRM_MODE_FB_MODIFIERS;
    cmd.modifier[0] = modifier;
  }

  if (puglKmsIoctl(world->impl->drm.fd, DRM_IOCTL_MODE_ADDFB2, &cmd)) {
    return PUGL_FAILURE;
  }

  *fbId = cmd.fb_id;
  return PUGL_SUCCESS;
}

void
puglKmsRemoveFramebuffer(const PuglWorld* const world, uint32_t fbId)
{
  if (fbId) {
    puglKmsIoctl(world->impl->drm.fd, DRM_IOCTL_MODE_RMFB, &fbId);
  }
}

static void
completeFlip(PuglWorld* const world)
{
  PuglView* const view = world->impl->flipView;
  if (view) {
    world->impl->flipView   = NULL;
    view->impl->flipPending = false;
    if (view->impl->flipDone) {
      view->impl->flipDone(view);
    }
  }
}

static void
handleDrmEvents(PuglWorld* const world)
{
  uint8_t       buffer[1024] = {0};
  const ssize_t len = read(world->impl->drm.fd, buffer, sizeof(buffer));

  for (ssize_t offset = 0; offset + (ssize_t)sizeof(struct drm_event) <= len;) {
    struct drm_event header = {0, 0};
    memcpy(&header, buffer + offset, sizeof(header));
    if (header.length < sizeof(header)) {
      break;
    }

    if (header.type == DRM_EVENT_FLIP_COMPLETE) {
      completeFlip(world);
    }

    offset += (ssize_t)header.length;
  }
}

/// Wait until any pending page flip has completed
static void
waitFlip(PuglWorld* const world)
{
  while (world->impl->flipView) {
    struct pollfd pfd = {world->impl->drm.fd, POLLIN, 0};
    const int     ret = poll(&pfd, 1, PUGL_KMS_FLIP_TIMEOUT_MS);
    if (ret < 0 && errno == EINTR) {
      continue;
    }

    if (ret <= 0) {
      completeFlip(world); // Lost, avoid blocking forever
      break;
    }

    handleDrmEvents(world);
  }
}

PuglStatus
puglKmsPresent(PuglView* const view, const uint32_t fbId)
{
  PuglWorld* const          world = view->world;
  PuglWorldInternals* const impl  = world->impl;

  if (impl->headless || view != impl->activeView || !fbId) {
    if (view->impl->flipDone) {
      view->impl->flipDone(view);
    }
    return PUGL_SUCCESS;
  }

  // There is only one CRTC, so only one flip at a time
  waitFlip(world);

  if (!impl->crtcSet) {
    uint32_t             connectorId = impl->connectorId;
    struct drm_mode_crtc crtc        = {0};
    crtc.set_connectors_ptr          = (uint64_t)(uintptr_t)&connectorId;
    crtc.count_connectors            = 1U;
    crtc.crtc_id                     = impl->crtcId;
    crtc.fb_id                       = fbId;
    crtc.mode_valid                  = 1U;
    crtc.mode                        = impl->mode;
    if (puglKmsIoctl(impl->drm.fd, DRM_IOCTL_MODE_SETCRTC, &crtc)) {
      return PUGL_FAILURE; // Probably not the DRM master
    }

    impl->crtcSet     = true;
    impl->scanoutView = view;
    if (view->impl->flipDone) {
      view->impl->flipDone(view);
    }
    return PUGL_SUCCESS;
  }

  struct drm_mode_crtc_page_flip flip = {0};
  flip.crtc_id                        = impl->crtcId;
  flip.fb_id                          = fbId;
  flip.flags                          = DRM_MODE_PAGE_FLIP_EVENT;
  flip.user_data                      = (uint64_t)(uintptr_t)view;
  if (puglKmsIoctl(impl->drm.fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip)) {
    return PUGL_FAILURE;
  }

  impl->flipView          = view;
  impl->scanoutView       = view;
  view->impl->flipPending = true;
  return PUGL_SUCCESS;
}

void
puglKmsReleaseOutput(PuglView* const view)
{
  PuglWorldInternals* const impl = view->world->impl;

  if (impl->flipView == view) {
    waitFlip(view->world);
  }

  if (impl->scanoutView == view) {
    // Removing the framebuffer on screen turns the CRTC off
    impl->scanoutView = NULL;
    impl->crtcSet     = false;
  }
}

// Input

static void
loadTouchState(PuglKmsTouch* touch);

static PuglKmsTouch*
openTouch(const char* const path, const unsigned index)
{
  const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return NULL;
  }

  unsigned long        props[(INPUT_PROP_CNT + 63) / 64] = {0};
  unsigned long        absBits[(ABS_CNT + 63) / 64]      = {0};
  struct input_absinfo xInfo                             = {0};
  struct input_absinfo yInfo                             = {0};

  if (puglKmsIoctl(fd, EVIOCGPROP(sizeof(props)), props) < 0 ||
      puglKmsIoctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) < 0 ||
      !testBit(props, INPUT_PROP_DIRECT) || !testBit(absBits, ABS_MT_SLOT) ||
      !testBit(absBits, ABS_MT_TRACKING_ID) ||
      !testBit(absBits, ABS_MT_POSITION_X) ||
      !testBit(absBits, ABS_MT_POSITION_Y) ||
      puglKmsIoctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &xInfo) < 0 ||
      puglKmsIoctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &yInfo) < 0 ||
      xInfo.maximum <= xInfo.minimum || yInfo.maximum <= yInfo.minimum) {
    close(fd);
    return NULL;
  }

  // Use the same clock as puglGetTime() for event times
  int clockId = CLOCK_MONOTONIC;
  puglKmsIoctl(fd, EVIOCSCLOCKID, &clockId);

  PuglKmsTouch* const touch = (PuglKmsTouch*)calloc(1, sizeof(PuglKmsTouch));
  if (!touch) {
    close(fd);
    return NULL;
  }

  touch->source.type = PUGL_KMS_SOURCE_TOUCH;
  touch->source.fd   = fd;
  touch->index       = index;
  touch->minX        = xInfo.minimum;
  touch->maxX        = xInfo.maximum;
  touch->minY        = yInfo.minimum;
  touch->maxY        = yInfo.maximum;
  touch->numSlots    = PUGL_KMS_MAX_SLOTS;
  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    touch->slots[s].trackingId = -1;
    touch->slots[s].lastId     = -1;
    touch->slots[s].ignoredId  = -1;
  }

  // Start from the device's state, ignoring contacts that began before
  loadTouchState(touch);
  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    touch->slots[s].ignoredId = touch->slots[s].trackingId;
    touch->slots[s].moved     = false;
  }

  return touch;
}

/**
   Return true if sysfs shows that an input device is not a direct device.

   This avoids opening devices that are not touch screens, which may belong to
   another program.  If sysfs can't tell, the device is opened and checked.
*/
static bool
isIndirectInput(const unsigned index)
{
  char path[64] = {0};
  snprintf(
    path, sizeof(path), "/sys/class/input/event%u/device/properties", index);

  FILE* const file = fopen(path, "re");
  if (!file) {
    return false;
  }

  unsigned long props = 0U;
  const int     n     = fscanf(file, "%lx", &props);
  fclose(file);

  return n == 1 && !(props & (1UL << INPUT_PROP_DIRECT));
}

static void
openInputs(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;

  for (unsigned i = 0U; i < PUGL_KMS_MAX_DEVICES; ++i) {
    if (isIndirectInput(i)) {
      continue;
    }

    char path[32] = {0};
    snprintf(path, sizeof(path), "/dev/input/event%u", i);

    PuglKmsTouch* const touch = openTouch(path, (unsigned)impl->numTouches);
    if (!touch) {
      continue;
    }

    PuglKmsTouch** const touches = (PuglKmsTouch**)realloc(
      impl->touches, (impl->numTouches + 1U) * sizeof(PuglKmsTouch*));
    if (!touches || addSource(world, &touch->source)) {
      close(touch->source.fd);
      free(touch);
      if (touches) {
        impl->touches = touches;
      }
      continue;
    }

    impl->touches                     = touches;
    impl->touches[impl->numTouches++] = touch;
  }
}

static PuglPointerId
contactId(const PuglKmsTouch* const touch, const int trackingId)
{
  return ((PuglPointerId)(touch->index + 1U) << 16U) |
         ((PuglPointerId)trackingId & 0xFFFFU);
}

static void
contactPosition(const PuglWorld* const    world,
                const PuglKmsTouch* const touch,
                const PuglKmsSlot* const  slot,
                double* const             x,
                double* const             y)
{
  const PuglWorldInternals* const impl = world->impl;

  const double nx = (double)(slot->x - touch->minX) * impl->nativeWidth /
                    (double)(touch->maxX - touch->minX + 1);
  const double ny = (double)(slot->y - touch->minY) * impl->nativeHeight /
                    (double)(touch->maxY - touch->minY + 1);

  puglKmsNativeToLogical(world, nx, ny, x, y);
}

static void
dispatchEmulatedMouse(PuglView* const     view,
                      const PuglEventType type,
                      const double        time,
                      const double        x,
                      const double        y)
{
  PuglEvent event = {{PUGL_NOTHING, 0U}};

  if (type == PUGL_BUTTON_PRESS || type == PUGL_BUTTON_RELEASE) {
    event.button = (PuglButtonEvent){type, 0U, time, x, y, x, y, 0U, 0U};
  } else if (type == PUGL_MOTION) {
    event.motion = (PuglMotionEvent){PUGL_MOTION, 0U, time, x, y, x, y, 0U};
  } else {
    event.crossing =
      (PuglCrossingEvent){type, 0U, time, x, y, x, y, 0U, PUGL_CROSSING_NORMAL};
  }

  puglDispatchEvent(view, &event);
}

/// Dispatch a contact change, with mouse events for the primary contact
static void
dispatchContact(PuglWorld* const    world,
                const PuglEventType type,
                const PuglPointerId id,
                const double        time,
                const double        x,
                const double        y)
{
  PuglWorldInternals* const impl = world->impl;

  if (type == PUGL_POINTER_DOWN) {
    if (!impl->numContacts++) {
      impl->primaryPointer = id;
    }
  }

  const bool primary = id == impl->primaryPointer;

  if (type == PUGL_POINTER_UP || type == PUGL_POINTER_CANCEL) {
    if (impl->numContacts) {
      --impl->numContacts;
    }

    if (primary) {
      impl->primaryPointer = PUGL_POINTER_ID_NONE;
    }
  }

  PuglView* const view = impl->activeView;
  if (!view || view->stage < PUGL_VIEW_STAGE_CONFIGURED) {
    return;
  }

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.pointer   = (PuglPointerEvent){
    type,
    0U,
    time,
    x,
    y,
    0U,
    id,
    PUGL_POINTER_TOUCH,
    primary ? (PuglPointerFlags)PUGL_POINTER_IS_PRIMARY : 0U,
    (double)NAN,
    (double)NAN,
    (double)NAN,
  };

  puglDispatchEvent(view, &event);

  if (primary && view == impl->activeView) {
    if (type == PUGL_POINTER_DOWN) {
      dispatchEmulatedMouse(view, PUGL_POINTER_IN, time, x, y);
      dispatchEmulatedMouse(view, PUGL_BUTTON_PRESS, time, x, y);
    } else if (type == PUGL_POINTER_MOVE) {
      dispatchEmulatedMouse(view, PUGL_MOTION, time, x, y);
    } else {
      dispatchEmulatedMouse(view, PUGL_BUTTON_RELEASE, time, x, y);
      dispatchEmulatedMouse(view, PUGL_POINTER_OUT, time, x, y);
    }
  }
}

/// Cancel every active contact of a touch device
static void
cancelContacts(PuglWorld* const world, PuglKmsTouch* const touch)
{
  const double time = puglGetTime(world);

  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    PuglKmsSlot* const slot = &touch->slots[s];
    if (slot->lastId >= 0) {
      double x = 0.0;
      double y = 0.0;
      contactPosition(world, touch, slot, &x, &y);
      const int id    = slot->lastId;
      slot->lastId    = -1;
      slot->ignoredId = id; // The finger may stay down, but is done here
      dispatchContact(
        world, PUGL_POINTER_CANCEL, contactId(touch, id), time, x, y);
    }
  }
}

/// Return the index of a slot, or PUGL_KMS_MAX_SLOTS to ignore it
static unsigned
slotIndex(const int value)
{
  return (value < 0 || (unsigned)value >= PUGL_KMS_MAX_SLOTS)
           ? PUGL_KMS_MAX_SLOTS
           : (unsigned)value;
}

/// Set one multitouch axis of a slot
static void
setSlotValue(PuglKmsSlot* const slot, const unsigned code, const int value)
{
  switch (code) {
  case ABS_MT_TRACKING_ID:
    slot->trackingId = value;
    break;
  case ABS_MT_POSITION_X:
    slot->x     = value;
    slot->moved = true;
    break;
  case ABS_MT_POSITION_Y:
    slot->y     = value;
    slot->moved = true;
    break;
  default:
    break;
  }
}

/// Load the state of all slots and the current slot from the device
static void
loadTouchState(PuglKmsTouch* const touch)
{
  struct input_absinfo slotInfo = {0, 0, 0, 0, 0, 0};
  if (puglKmsIoctl(touch->source.fd, EVIOCGABS(ABS_MT_SLOT), &slotInfo) < 0) {
    return;
  }

  touch->numSlots = (slotInfo.maximum < 0) ? 1U
                    : ((unsigned)slotInfo.maximum >= PUGL_KMS_MAX_SLOTS)
                      ? PUGL_KMS_MAX_SLOTS
                      : (unsigned)slotInfo.maximum + 1U;

  touch->slot = slotIndex(slotInfo.value);

  struct {
    uint32_t code;
    int32_t  values[PUGL_KMS_MAX_SLOTS];
  } request = {0, {0}};

  static const uint32_t codes[] = {
    ABS_MT_TRACKING_ID, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};

  for (unsigned c = 0U; c < 3U; ++c) {
    // The kernel fills only the slots the device has, so others stay empty
    request.code = codes[c];
    for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
      request.values[s] = (codes[c] == ABS_MT_TRACKING_ID) ? -1 : 0;
    }

    const size_t size =
      sizeof(request.code) + (touch->numSlots * sizeof(request.values[0]));
    if (puglKmsIoctl(touch->source.fd, EVIOCGMTSLOTS(size), &request) < 0) {
      continue;
    }

    for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
      PuglKmsSlot* const slot  = &touch->slots[s];
      const int          value = s < touch->numSlots ? request.values[s] : -1;
      setSlotValue(slot, codes[c], value);
    }
  }
}

/// Dispatch the changes of a complete touch frame (after SYN_REPORT)
static void
touchFrame(PuglWorld* const world, PuglKmsTouch* const touch, const double time)
{
  // Ended contacts first, so a reused slot reports up before down
  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    PuglKmsSlot* const slot = &touch->slots[s];
    if (slot->lastId >= 0 && slot->trackingId != slot->lastId) {
      double x = 0.0;
      double y = 0.0;
      contactPosition(world, touch, slot, &x, &y);

      // Update first, since the handler may cancel contacts by switching view
      const int id = slot->lastId;
      slot->lastId = -1;
      dispatchContact(world, PUGL_POINTER_UP, contactId(touch, id), time, x, y);
    }
  }

  for (unsigned s = 0U; s < PUGL_KMS_MAX_SLOTS; ++s) {
    PuglKmsSlot* const slot  = &touch->slots[s];
    const bool         moved = slot->moved;

    slot->moved = false;
    if (slot->trackingId != slot->ignoredId) {
      slot->ignoredId = -1; // The ignored contact has ended
    }

    if (slot->trackingId < 0 || slot->trackingId == slot->ignoredId) {
      continue;
    }

    double x = 0.0;
    double y = 0.0;
    contactPosition(world, touch, slot, &x, &y);

    const PuglPointerId id = contactId(touch, slot->trackingId);
    if (slot->trackingId != slot->lastId) {
      slot->lastId = slot->trackingId; // First, as for an ended contact
      dispatchContact(world, PUGL_POINTER_DOWN, id, time, x, y);
    } else if (moved) {
      dispatchContact(world, PUGL_POINTER_MOVE, id, time, x, y);
    }
  }
}

static void
handleTouch(PuglWorld* const world, PuglKmsTouch* const touch)
{
  struct input_event events[64];

  for (;;) {
    const ssize_t len = read(touch->source.fd, events, sizeof(events));
    if (len < (ssize_t)sizeof(struct input_event)) {
      break;
    }

    const size_t count = (size_t)len / sizeof(struct input_event);
    for (size_t i = 0U; i < count; ++i) {
      const struct input_event* const ev = &events[i];

      if (touch->dropped) {
        // Discard everything up to the next report, then resynchronize
        if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
          touch->dropped = false;
          loadTouchState(touch);
          touchFrame(world, touch, puglGetTime(world));
        }
        continue;
      }

      if (ev->type == EV_ABS && ev->code == ABS_MT_SLOT) {
        touch->slot = slotIndex(ev->value);
      } else if (ev->type == EV_ABS && touch->slot < PUGL_KMS_MAX_SLOTS) {
        setSlotValue(&touch->slots[touch->slot], ev->code, ev->value);
      } else if (ev->type == EV_SYN) {
        if (ev->code == SYN_DROPPED) {
          touch->dropped = true;
        } else if (ev->code == SYN_REPORT) {
          const double time =
            (double)ev->input_event_sec + ((double)ev->input_event_usec / 1e6);
          touchFrame(world, touch, time);
        }
      }
    }
  }
}

// World

PuglWorldInternals*
puglAllocWorldInternals(void)
{
  return (PuglWorldInternals*)calloc(1, sizeof(PuglWorldInternals));
}

PuglStatus
puglInitWorldInternals(PuglWorld* const     world,
                       const PuglWorldFlags PUGL_UNUSED(flags))
{
  PuglWorldInternals* const impl   = world->impl;
  const char* const         device = getenv("PUGL_KMS_DEVICE");
  PuglStatus                st     = PUGL_SUCCESS;

  impl->native.drmFd  = -1;
  impl->native.pollFd = -1;
  impl->drm.type      = PUGL_KMS_SOURCE_DRM;
  impl->drm.fd        = -1;
  impl->wake.type     = PUGL_KMS_SOURCE_WAKE;
  impl->wake.fd       = -1;
  impl->rotation      = envRotation();
  impl->scaleFactor   = envScale();
  impl->headless      = device && !strcmp(device, "none");

  if ((impl->native.pollFd = epoll_create1(EPOLL_CLOEXEC)) < 0 ||
      (impl->wake.fd = eventfd(0U, EFD_NONBLOCK | EFD_CLOEXEC)) < 0 ||
      (st = addSource(world, &impl->wake))) {
    puglFreeWorldInternals(world);
    return st ? st : PUGL_UNKNOWN_ERROR;
  }

  if (impl->headless) {
    impl->rotation = 0U;
    return PUGL_SUCCESS;
  }

  // Open the display and become its master (fails if another program has it)
  if ((st = openDisplay(impl, device)) ||
      puglKmsIoctl(impl->drm.fd, DRM_IOCTL_SET_MASTER, NULL) < 0 ||
      (st = addSource(world, &impl->drm))) {
    puglFreeWorldInternals(world);
    return st ? st : PUGL_BACKEND_FAILED;
  }

  impl->native.drmFd = impl->drm.fd;
  if (impl->rotation == 90U || impl->rotation == 270U) {
    impl->width  = impl->nativeHeight;
    impl->height = impl->nativeWidth;
  } else {
    impl->width  = impl->nativeWidth;
    impl->height = impl->nativeHeight;
  }

  openInputs(world);
  return PUGL_SUCCESS;
}

PuglNativeWorld
puglGetNativeWorld(PuglWorld* const world)
{
  return &world->impl->native;
}

double
puglGetWorldScaleFactor(const PuglWorld* const world,
                        const PuglNativeView   PUGL_UNUSED(parent),
                        const PuglPoint        PUGL_UNUSED(position))
{
  return world->impl->scaleFactor;
}

void
puglFreeWorldInternals(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;
  if (!impl) {
    return;
  }

  for (size_t i = 0U; i < impl->numTimers; ++i) {
    close(impl->timers[i]->source.fd);
    free(impl->timers[i]);
  }

  for (size_t i = 0U; i < impl->numTouches; ++i) {
    close(impl->touches[i]->source.fd);
    free(impl->touches[i]);
  }

  while (impl->queueHead) {
    PuglKmsQueued* const next = impl->queueHead->next;
    free(impl->queueHead);
    impl->queueHead = next;
  }

  if (impl->drm.fd >= 0) {
    puglKmsIoctl(impl->drm.fd, DRM_IOCTL_DROP_MASTER, NULL);
    close(impl->drm.fd);
  }

  if (impl->wake.fd >= 0) {
    close(impl->wake.fd);
  }

  if (impl->native.pollFd >= 0) {
    close(impl->native.pollFd);
  }

  free(impl->timers);
  free(impl->touches);
  free(impl->clipboard.data);
  free(impl->clipboardType);
  free(impl);
  world->impl = NULL;
}

PuglNanoseconds
puglGetNanoseconds(const PuglWorld* const PUGL_UNUSED(world))
{
  struct timespec ts = {0, 0};
  return clock_gettime(CLOCK_MONOTONIC, &ts)
           ? 0
           : ((1000000000L * ts.tv_sec) + ts.tv_nsec);
}

double
puglGetTime(const PuglWorld* const world)
{
  const PuglNanoseconds nanoseconds = puglGetNanoseconds(world);

  return (double)nanoseconds / 1e9;
}

// Views

PuglInternals*
puglInitViewInternals(PuglWorld* const PUGL_UNUSED(world))
{
  return (PuglInternals*)calloc(1, sizeof(PuglInternals));
}

PuglArea
puglKmsViewSize(const PuglView* const view)
{
  const PuglWorldInternals* const impl = view->world->impl;

  // Views fill the display, or, when headless, take the size they are given
  PuglArea size = {(PuglSpan)impl->width, (PuglSpan)impl->height};
  if (impl->headless) {
    size = view->sizeHints[PUGL_CURRENT_SIZE];
    if (!puglIsValidArea(size)) {
      size.width  = view->lastConfigure.width;
      size.height = view->lastConfigure.height;
      if (!puglIsValidArea(size)) {
        size = view->sizeHints[PUGL_DEFAULT_SIZE];
      }
    }
  }

  return size;
}

static void
damageAll(PuglView* const view)
{
  const PuglArea    size = puglKmsViewSize(view);
  const PuglKmsRect all  = {0, 0, (int)size.width, (int)size.height};

  view->impl->damage = all;
}

/**
   Return true if a view is visible.

   On a display, only the active view, which covers the screen, is visible.
   Headless views are like windows: every one that is shown is visible.
*/
static bool
isVisible(const PuglView* const view)
{
  const PuglWorldInternals* const impl = view->world->impl;

  return view->impl->realized &&
         (impl->headless ? view->impl->mapped : impl->activeView == view);
}

static PuglViewStyleFlags
currentStyle(const PuglView* const view)
{
  const PuglWorldInternals* const impl = view->world->impl;

  if (!isVisible(view)) {
    return 0U;
  }

  PuglViewStyleFlags style = PUGL_VIEW_STYLE_MAPPED;
  if (impl->activeView == view) {
    style |= PUGL_VIEW_STYLE_ACTIVE;
  }

  if (!impl->headless) {
    style |= PUGL_VIEW_STYLE_FULLSCREEN;
  }

  return style;
}

static PuglStatus
dispatchConfigure(PuglView* const view)
{
  const PuglArea size  = puglKmsViewSize(view);
  PuglEvent      event = {{PUGL_NOTHING, 0U}};

  event.configure = (PuglConfigureEvent){PUGL_CONFIGURE,
                                         0U,
                                         0,
                                         0,
                                         size.width,
                                         size.height,
                                         view->world->impl->scaleFactor,
                                         currentStyle(view)};

  return puglDispatchEvent(view, &event);
}

static void
dispatchFocus(PuglView* const view, const PuglEventType type)
{
  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.focus     = (PuglFocusEvent){type, 0U, PUGL_CROSSING_NORMAL};
  puglDispatchEvent(view, &event);
}

/// The most recently shown view that should be visible, other than `except`
static PuglView*
topView(const PuglWorld* const world, const PuglView* const except)
{
  PuglView* top = NULL;
  for (size_t i = 0U; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];
    if (view != except && view->impl->realized && view->impl->mapped &&
        (!top || view->impl->showSerial > top->impl->showSerial)) {
      top = view;
    }
  }

  return top;
}

/// Put `next` on the display (or nothing if null)
static void
activate(PuglWorld* const world, PuglView* const next)
{
  PuglWorldInternals* const impl = world->impl;
  PuglView* const           prev = impl->activeView;

  if (prev == next) {
    if (next) {
      dispatchConfigure(next);
    }
    return;
  }

  if (prev) {
    // Contacts on the previous view will never end there
    for (size_t i = 0U; i < impl->numTouches; ++i) {
      cancelContacts(world, impl->touches[i]);
    }
  }

  impl->activeView = next;

  if (prev && prev->impl->realized) {
    if (prev->impl->hasFocus) {
      prev->impl->hasFocus = false;
      dispatchFocus(prev, PUGL_FOCUS_OUT);
    }
    dispatchConfigure(prev);
  }

  if (next) {
    dispatchConfigure(next);
    next->impl->hasFocus = true;
    dispatchFocus(next, PUGL_FOCUS_IN);
    damageAll(next);
  }

  signalWake(world);
}

PuglStatus
puglRealize(PuglView* const view)
{
  PuglInternals* const impl  = view->impl;
  PuglWorld* const     world = view->world;
  PuglStatus           st    = PUGL_SUCCESS;

  if (impl->realized) {
    return PUGL_FAILURE;
  }

  if ((st = puglPreRealize(view))) {
    return st;
  }

  // Embedding in another view is not supported, there is only one screen
  if (view->parent) {
    return PUGL_UNSUPPORTED;
  }

  puglEnsureHint(view, PUGL_RESIZABLE, PUGL_FALSE);
  puglEnsureHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_FALSE);

  // Display buffers are XRGB8888 (the OpenGL backend reports its own)
  puglEnsureHint(view, PUGL_RED_BITS, 8);
  puglEnsureHint(view, PUGL_GREEN_BITS, 8);
  puglEnsureHint(view, PUGL_BLUE_BITS, 8);
  puglEnsureHint(view, PUGL_ALPHA_BITS, 0);
  if (!world->impl->headless && world->impl->refreshRate) {
    view->hints[PUGL_REFRESH_RATE] = (int)world->impl->refreshRate;
  }

  if (!world->impl->headless) {
    view->lastConfigure.width  = (PuglSpan)world->impl->width;
    view->lastConfigure.height = (PuglSpan)world->impl->height;
  }

  if ((st = view->backend->attach(view))) {
    view->backend->detach(view);
    return st;
  }

  if ((st = view->backend->create(view))) {
    view->backend->destroy(view);
    view->backend->detach(view);
    return st;
  }

  impl->realized = true;
  impl->damage   = emptyRect;

  st = puglDispatchSimpleEvent(view, PUGL_REALIZE);
  if (!st) {
    st = dispatchConfigure(view);
  }

  return st;
}

PuglStatus
puglUnrealize(PuglView* const view)
{
  PuglInternals* const impl  = view->impl;
  PuglWorld* const     world = view->world;

  if (!impl || !impl->realized) {
    return PUGL_FAILURE;
  }

  impl->mapped = false;
  if (world->impl->activeView == view) {
    activate(world, topView(world, view));
  }

  puglDispatchSimpleEvent(view, PUGL_UNREALIZE);

  // Let any frame in flight finish before the backend frees its buffers
  puglKmsReleaseOutput(view);
  if (view->backend) {
    view->backend->destroy(view);
    view->backend->detach(view);
  }

  impl->realized    = false;
  impl->flipPending = false;
  impl->damage      = emptyRect;
  memset(&view->lastConfigure, 0, sizeof(PuglConfigureEvent));
  return PUGL_SUCCESS;
}

PuglStatus
puglShow(PuglView* const view, const PuglShowCommand PUGL_UNUSED(command))
{
  PuglStatus st = view->impl->realized ? PUGL_SUCCESS : puglRealize(view);
  if (st) {
    return st;
  }

  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  view->impl->mapped     = true;
  view->impl->showSerial = ++view->world->impl->showCounter;
  activate(view->world, view);
  return PUGL_SUCCESS;
}

PuglStatus
puglHide(PuglView* const view)
{
  PuglWorld* const world = view->world;
  if (world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  if (!view->impl->realized) {
    return PUGL_SUCCESS;
  }

  view->impl->mapped = false;
  if (world->impl->activeView == view) {
    activate(world, topView(world, view));
  } else if (world->impl->headless) {
    dispatchConfigure(view); // A visible headless view is hidden
  }

  return PUGL_SUCCESS;
}

void
puglFreeViewInternals(PuglView* const view)
{
  if (!view || !view->impl) {
    return;
  }

  PuglWorldInternals* const impl = view->world->impl;

  puglUnrealize(view);

  // Stop timers of this view
  for (size_t i = 0U; i < impl->numTimers;) {
    if (impl->timers[i]->view == view) {
      puglStopTimer(view, impl->timers[i]->id);
    } else {
      ++i;
    }
  }

  // Drop events queued for this view
  PuglKmsQueued** link = &impl->queueHead;
  impl->queueTail      = NULL;
  while (*link) {
    PuglKmsQueued* const node = *link;
    if (node->view == view) {
      *link = node->next;
      free(node);
    } else {
      impl->queueTail = node;
      link            = &node->next;
    }
  }

  free(view->impl);
  view->impl = NULL;
}

PuglStatus
puglSetViewStyle(PuglView* const          PUGL_UNUSED(view),
                 const PuglViewStyleFlags PUGL_UNUSED(flags))
{
  return PUGL_SUCCESS; // Views are always full screen
}

PuglStatus
puglApplySizeHint(PuglView* const    PUGL_UNUSED(view),
                  const PuglSizeHint PUGL_UNUSED(hint))
{
  return PUGL_SUCCESS;
}

int
puglFetchViewHint(const PuglView* const view, const PuglViewHint hint)
{
  if (hint == PUGL_REFRESH_RATE && !view->world->impl->headless &&
      view->world->impl->refreshRate) {
    return (int)view->world->impl->refreshRate;
  }

  return PUGL_DONT_CARE;
}

PuglPoint
puglGetAncestorCenter(const PuglView* const view)
{
  const PuglWorldInternals* const impl   = view->world->impl;
  const PuglPoint                 center = {(PuglCoord)(impl->width / 2U),
                                            (PuglCoord)(impl->height / 2U)};
  return center;
}

PuglStatus
puglSetWindowPosition(PuglView* const PUGL_UNUSED(view),
                      const int       PUGL_UNUSED(x),
                      const int       PUGL_UNUSED(y))
{
  return PUGL_SUCCESS; // Views are always at the origin
}

PuglStatus
puglSetWindowSize(PuglView* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  if (!view->world->impl->headless) {
    return PUGL_SUCCESS; // Views always fill the display
  }

  if (!puglIsValidSize(width, height)) {
    return PUGL_BAD_PARAMETER;
  }

  // Headless views simply take the requested size
  view->sizeHints[PUGL_CURRENT_SIZE].width  = (PuglSpan)width;
  view->sizeHints[PUGL_CURRENT_SIZE].height = (PuglSpan)height;
  if (view->impl->realized && view->stage != PUGL_VIEW_STAGE_CONFIGURING) {
    const PuglStatus st = dispatchConfigure(view);
    damageAll(view);
    signalWake(view->world);
    return st;
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetTransientParent(PuglView* const view, const PuglNativeView parent)
{
  view->transientParent = parent;
  return PUGL_SUCCESS;
}

PuglNativeView
puglGetNativeView(const PuglView* const view)
{
  return view->impl && view->impl->realized
           ? (PuglNativeView)(uintptr_t)view->impl
           : (PuglNativeView)0U;
}

PuglStatus
puglApplyViewString(PuglView* const      PUGL_UNUSED(view),
                    const PuglStringHint PUGL_UNUSED(key),
                    const char* const    PUGL_UNUSED(value))
{
  return PUGL_SUCCESS;
}

double
puglGetScaleFactor(const PuglView* const view)
{
  return view->world->impl->scaleFactor;
}

PuglStatus
puglGrabFocus(PuglView* const view)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  if (!view->impl->realized || !view->impl->mapped) {
    return PUGL_FAILURE;
  }

  activate(view->world, view);
  return PUGL_SUCCESS;
}

bool
puglHasFocus(const PuglView* const view)
{
  return view->impl && view->impl->hasFocus;
}

PuglStatus
puglStartTextInput(PuglView* const PUGL_UNUSED(view))
{
  return PUGL_UNSUPPORTED;
}

PuglStatus
puglStopTextInput(PuglView* const PUGL_UNUSED(view))
{
  return PUGL_UNSUPPORTED;
}

bool
puglIsTextInputActive(const PuglView* const PUGL_UNUSED(view))
{
  return false;
}

PuglStatus
puglSetCursor(PuglView* const PUGL_UNUSED(view), const PuglCursor cursor)
{
  return ((unsigned)cursor > (unsigned)PUGL_CURSOR_ALL_SCROLL)
           ? PUGL_BAD_PARAMETER
           : PUGL_UNSUPPORTED; // There is no pointer to show
}

// Timers

static PuglKmsTimer*
findTimer(const PuglWorld* const world,
          const PuglView* const  view,
          const uintptr_t        id,
          size_t* const          index)
{
  const PuglWorldInternals* const impl = world->impl;
  for (size_t i = 0U; i < impl->numTimers; ++i) {
    if (impl->timers[i]->view == view && impl->timers[i]->id == id) {
      if (index) {
        *index = i;
      }
      return impl->timers[i];
    }
  }

  return NULL;
}

PuglStatus
puglStartTimer(PuglView* const view, const uintptr_t id, const double timeout)
{
  PuglWorld* const          world = view->world;
  PuglWorldInternals* const impl  = world->impl;

  if (!(timeout > 0.0)) {
    return PUGL_BAD_PARAMETER;
  }

  PuglKmsTimer* timer = findTimer(world, view, id, NULL);
  if (!timer) {
    PuglKmsTimer** const timers = (PuglKmsTimer**)realloc(
      impl->timers, (impl->numTimers + 1U) * sizeof(PuglKmsTimer*));
    if (!timers) {
      return PUGL_NO_MEMORY;
    }

    impl->timers = timers;
    if (!(timer = (PuglKmsTimer*)calloc(1, sizeof(PuglKmsTimer)))) {
      return PUGL_NO_MEMORY;
    }

    timer->source.type = PUGL_KMS_SOURCE_TIMER;
    timer->source.fd =
      timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    timer->view = view;
    timer->id   = id;
    if (timer->source.fd < 0 || addSource(world, &timer->source)) {
      if (timer->source.fd >= 0) {
        close(timer->source.fd);
      }
      free(timer);
      return PUGL_UNKNOWN_ERROR;
    }

    impl->timers[impl->numTimers++] = timer;
  }

  const time_t sec  = (time_t)timeout;
  long         nsec = (long)((timeout - (double)sec) * 1e9);
  if (!sec && !nsec) {
    nsec = 1L;
  }

  const struct itimerspec spec = {{sec, nsec}, {sec, nsec}};
  return timerfd_settime(timer->source.fd, 0, &spec, NULL) ? PUGL_UNKNOWN_ERROR
                                                           : PUGL_SUCCESS;
}

PuglStatus
puglStopTimer(PuglView* const view, const uintptr_t id)
{
  PuglWorld* const          world = view->world;
  PuglWorldInternals* const impl  = world->impl;
  size_t                    index = 0U;
  PuglKmsTimer* const       timer = findTimer(world, view, id, &index);
  if (!timer) {
    return PUGL_FAILURE;
  }

  removeSource(world, &timer->source);
  close(timer->source.fd);
  free(timer);

  memmove(impl->timers + index,
          impl->timers + index + 1U,
          (impl->numTimers - index - 1U) * sizeof(PuglKmsTimer*));
  --impl->numTimers;
  return PUGL_SUCCESS;
}

static void
handleTimer(PuglKmsTimer* const timer)
{
  uint64_t expirations = 0U;
  if (read(timer->source.fd, &expirations, sizeof(expirations)) !=
        (ssize_t)sizeof(expirations) ||
      !expirations) {
    return;
  }

  PuglEvent event = {{PUGL_TIMER, 0U}};
  event.timer.id  = timer->id;
  puglDispatchEvent(timer->view, &event);
}

// Events

static PuglStatus
queueEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglWorldInternals* const impl = view->world->impl;
  PuglKmsQueued* const node = (PuglKmsQueued*)calloc(1, sizeof(PuglKmsQueued));
  if (!node) {
    return PUGL_NO_MEMORY;
  }

  node->view  = view;
  node->event = *event;
  if (impl->queueTail) {
    impl->queueTail->next = node;
  } else {
    impl->queueHead = node;
  }

  impl->queueTail = node;
  signalWake(view->world);
  return PUGL_SUCCESS;
}

static void
addDamage(PuglView* const view, const PuglKmsRect rect)
{
  const PuglArea    size    = puglKmsViewSize(view);
  const PuglKmsRect clipped = {
    rect.x0<0 ? 0 : rect.x0,
            rect.y0<0 ? 0 : rect.y0, rect.x1>(int) size.width ? (int)size.width
                                                              : rect.x1,
            rect.y1>(int) size.height
      ? (int)size.height
      : rect.y1};

  if (!puglKmsRectIsEmpty(clipped)) {
    view->impl->damage = puglKmsRectUnion(view->impl->damage, clipped);
  }
}

/// Dispatch the events that were queued before this was called
static void
dispatchQueuedEvents(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;
  PuglKmsQueued* const      last = impl->queueTail;

  while (impl->queueHead) {
    PuglKmsQueued* const node = impl->queueHead;
    impl->queueHead           = node->next;
    if (!impl->queueHead) {
      impl->queueTail = NULL;
    }

    PuglView* const view = node->view;
    if (node->event.type == PUGL_EXPOSE) {
      const PuglExposeEvent* const e = &node->event.expose;
      const PuglKmsRect r = {e->x, e->y, e->x + e->width, e->y + e->height};
      addDamage(view, r);
    } else if (node->event.type == PUGL_DATA_OFFER) {
      view->impl->offering = true;
      puglDispatchEvent(view, &node->event);
      view->impl->offering = false;
    } else {
      puglDispatchEvent(view, &node->event);
    }

    const bool wasLast = node == last;
    free(node);
    if (wasLast) {
      break;
    }
  }
}

PuglStatus
puglSendEvent(PuglView* const view, const PuglEvent* const event)
{
  if (!view->impl->realized || view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_FAILURE;
  }

  if (event->type == PUGL_CLOSE || event->type == PUGL_CLIENT ||
      event->type == PUGL_EXPOSE) {
    return queueEvent(view, event);
  }

  return PUGL_UNSUPPORTED;
}

PuglStatus
puglObscureView(PuglView* const view)
{
  const PuglArea size = puglKmsViewSize(view);
  return puglObscureRegion(view, 0, 0, size.width, size.height);
}

PuglStatus
puglObscureRegion(PuglView* const view,
                  const int       x,
                  const int       y,
                  const unsigned  width,
                  const unsigned  height)
{
  const PuglStatus st = puglPreObscureRegion(view, x, y, width, height);
  if (st) {
    return st;
  }

  if (!view->impl->realized) {
    return PUGL_FAILURE;
  }

  const PuglKmsRect rect = {x, y, x + (int)width, y + (int)height};
  addDamage(view, rect);
  signalWake(view->world);
  return PUGL_SUCCESS;
}

/// Return true if a view can be drawn now
static bool
canExposeView(const PuglView* const view)
{
  const PuglWorldInternals* const impl = view->world->impl;

  return isVisible(view) && (impl->headless || !impl->flipView) &&
         view->stage == PUGL_VIEW_STAGE_CONFIGURED &&
         (view->hints[PUGL_CONTINUOUS] ||
          !puglKmsRectIsEmpty(view->impl->damage));
}

/// Return true if any view can be drawn now
static bool
canExpose(const PuglWorld* const world)
{
  for (size_t i = 0U; i < world->numViews; ++i) {
    if (canExposeView(world->views[i])) {
      return true;
    }
  }

  return false;
}

static bool
hasPendingWork(const PuglWorld* const world)
{
  return world->impl->queueHead || canExpose(world);
}

static PuglStatus
exposeView(PuglView* const view)
{
  PuglWorld* const world = view->world;
  PuglStatus       st    = PUGL_SUCCESS;

  if (view->hints[PUGL_CONTINUOUS]) {
    damageAll(view);
  }

  const PuglKmsRect    damage   = view->impl->damage;
  const PuglWorldState oldState = world->state;

  view->impl->damage = emptyRect;
  world->state       = PUGL_WORLD_EXPOSING;

  if (!(st = puglDispatchSimpleEvent(view, PUGL_BLANK))) {
    PuglEvent event = {{PUGL_NOTHING, 0U}};
    event.damage    = (PuglDamageEvent){PUGL_DAMAGE,
                                        0U,
                                        (PuglCoord)damage.x0,
                                        (PuglCoord)damage.y0,
                                        (PuglSpan)(damage.x1 - damage.x0),
                                        (PuglSpan)(damage.y1 - damage.y0)};
    puglDispatchEvent(view, &event);

    event.expose = (PuglExposeEvent){PUGL_EXPOSE,
                                     0U,
                                     (PuglCoord)damage.x0,
                                     (PuglCoord)damage.y0,
                                     (PuglSpan)(damage.x1 - damage.x0),
                                     (PuglSpan)(damage.y1 - damage.y0)};
    puglDispatchEvent(view, &event);
    st = puglDispatchSimpleEvent(view, PUGL_FLUSH);
  }

  world->state = oldState;
  return st;
}

static PuglStatus
flushExposures(PuglWorld* const world)
{
  PuglStatus st = PUGL_SUCCESS;

  // Send update events so the application can trigger redraws
  for (size_t i = 0U; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];
    if (isVisible(view)) {
      puglDispatchSimpleEvent(view, PUGL_UPDATE);
    }
  }

  // Draw every visible view that needs it (only one on a display)
  for (size_t i = 0U; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];
    if (canExposeView(view)) {
      const PuglStatus vst = exposeView(view);
      st                   = st ? st : vst;
    }
  }

  return st;
}

static void
handleSource(PuglWorld* const world, void* const data)
{
  // Every source is the first member of its owner, so they share an address
  PuglKmsSource* const source = (PuglKmsSource*)data;

  switch (source->type) {
  case PUGL_KMS_SOURCE_WAKE: {
    uint64_t count = 0U;
    if (read(source->fd, &count, sizeof(count)) < 0) {
      // Already drained
    }
    break;
  }
  case PUGL_KMS_SOURCE_DRM:
    handleDrmEvents(world);
    break;
  case PUGL_KMS_SOURCE_TOUCH:
    handleTouch(world, (PuglKmsTouch*)data);
    break;
  case PUGL_KMS_SOURCE_TIMER:
    handleTimer((PuglKmsTimer*)data);
    break;
  }
}

/// Wait up to `timeoutMs` for events (-1: forever), then dispatch them
static PuglStatus
dispatchEvents(PuglWorld* const world, int timeoutMs)
{
  const int pollFd = world->impl->native.pollFd;

  /* Handle one ready source at a time, so that an event handler that stops a
     timer or frees a view can never leave a stale source to handle next.
     Epoll is level-triggered, so sources that are still ready come back. */
  for (unsigned n = 0U; n < PUGL_KMS_MAX_EVENTS_PER_UPDATE; ++n) {
    struct epoll_event event = {0U, {NULL}};
    const int          ret   = epoll_wait(pollFd, &event, 1, timeoutMs);
    if (ret < 0) {
      return errno == EINTR ? PUGL_SUCCESS : PUGL_UNKNOWN_ERROR;
    }

    if (!ret) {
      break;
    }

    handleSource(world, event.data.ptr);
    timeoutMs = 0;
  }

  dispatchQueuedEvents(world);
  return PUGL_SUCCESS;
}

PuglStatus
puglUpdateWorld(PuglWorld* const world, const double timeout)
{
  PuglStatus st0 = PUGL_SUCCESS;
  PuglStatus st1 = PUGL_SUCCESS;

  if (timeout < 0.0) {
    st0 = dispatchEvents(world, hasPendingWork(world) ? 0 : -1);
  } else if (timeout <= 0.001) {
    st0 = dispatchEvents(world, 0);
  } else {
    const PuglNanoseconds endNs =
      puglGetNanoseconds(world) + (PuglNanoseconds)(timeout * 1e9);

    for (PuglNanoseconds t = puglGetNanoseconds(world); !st0 && t < endNs;
         t                 = puglGetNanoseconds(world)) {
      if (hasPendingWork(world)) {
        st0 = dispatchEvents(world, 0);
        break; // Draw promptly rather than waiting out the timeout
      }

      const PuglNanoseconds remainingMs = ((endNs - t) + 999999) / 1000000;
      st0 = dispatchEvents(world, (int)remainingMs);
    }
  }

  st1 = flushExposures(world);
  return st0 ? st0 : st1;
}

// Clipboard (within the process only)

const void*
puglGetClipboard(PuglView* const     view,
                 const PuglClipboard clipboard,
                 const uint32_t      typeIndex,
                 size_t* const       len)
{
  const PuglWorldInternals* const impl = view->world->impl;
  if (clipboard != PUGL_CLIPBOARD_GENERAL || typeIndex ||
      !impl->clipboardType) {
    *len = 0U;
    return NULL;
  }

  *len = impl->clipboard.len;
  return impl->clipboard.data;
}

PuglStatus
puglSetClipboard(PuglView* const     view,
                 const PuglClipboard clipboard,
                 const char* const   type,
                 const void* const   data,
                 const size_t        len)
{
  PuglWorldInternals* const impl = view->world->impl;
  if (clipboard != PUGL_CLIPBOARD_GENERAL) {
    return PUGL_UNSUPPORTED;
  }

  if (!type) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglStatus st = puglSetBlob(&impl->clipboard, data, len);
  return st ? st : puglSetString(&impl->clipboardType, type);
}

uint32_t
puglGetNumClipboardTypes(const PuglView* const view,
                         const PuglClipboard   clipboard)
{
  return (clipboard == PUGL_CLIPBOARD_GENERAL &&
          view->world->impl->clipboardType)
           ? 1U
           : 0U;
}

const char*
puglGetClipboardType(const PuglView* const view,
                     const PuglClipboard   clipboard,
                     const uint32_t        typeIndex)
{
  return (clipboard == PUGL_CLIPBOARD_GENERAL && !typeIndex)
           ? view->world->impl->clipboardType
           : NULL;
}

PuglStatus
puglPaste(PuglView* const view)
{
  if (!view->world->impl->clipboardType) {
    return PUGL_FAILURE;
  }

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.offer     = (PuglDataOfferEvent){PUGL_DATA_OFFER,
                                         0U,
                                         puglGetTime(view->world),
                                         0.0,
                                         0.0,
                                         PUGL_CLIPBOARD_GENERAL};

  return queueEvent(view, &event);
}

PuglStatus
puglAcceptOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const offer,
                const uint32_t                  typeIndex,
                const PuglDataAction            PUGL_UNUSED(action),
                const int                       PUGL_UNUSED(regionX),
                const int                       PUGL_UNUSED(regionY),
                const unsigned                  PUGL_UNUSED(regionWidth),
                const unsigned                  PUGL_UNUSED(regionHeight))
{
  if (offer->clipboard != PUGL_CLIPBOARD_GENERAL || typeIndex ||
      !view->world->impl->clipboardType) {
    return PUGL_FAILURE;
  }

  view->impl->offerType = typeIndex;

  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.data      = (PuglDataEvent){PUGL_DATA,
                                    0U,
                                    offer->time,
                                    offer->x,
                                    offer->y,
                                    PUGL_CLIPBOARD_GENERAL,
                                    typeIndex};

  return queueEvent(view, &event);
}

PuglStatus
puglRejectOffer(PuglView* const                 PUGL_UNUSED(view),
                const PuglDataOfferEvent* const PUGL_UNUSED(offer),
                const int                       PUGL_UNUSED(regionX),
                const int                       PUGL_UNUSED(regionY),
                const unsigned                  PUGL_UNUSED(regionWidth),
                const unsigned                  PUGL_UNUSED(regionHeight))
{
  return PUGL_SUCCESS;
}

PuglStatus
puglRegisterDropType(PuglView* const   PUGL_UNUSED(view),
                     const char* const PUGL_UNUSED(type))
{
  return PUGL_SUCCESS; // There is no drag and drop
}
