// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Stub backend for the KMS platform: drawing with the CPU.

  The application draws into a persistent logical image (see puglKmsGetImage()
  in <pugl/kms.h>).  When a frame is done, the changed region is copied, rotated
  as configured, into one of two dumb buffers that are shown by page flip.
*/

#include "kms.h"
#include "stub.h"
#include "types.h"

#include <pugl/kms.h>
#include <pugl/pugl.h>
#include <pugl/stub.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define PUGL_KMS_NUM_BUFFERS 2

typedef struct {
  uint32_t*   map;
  uint64_t    size;
  uint32_t    handle;
  uint32_t    pitch;
  uint32_t    fbId;
  PuglKmsRect stale; ///< Logical region that this buffer does not show yet
} PuglKmsDumbBuffer;

typedef struct {
  PuglKmsImage      image;
  PuglKmsDumbBuffer buffers[PUGL_KMS_NUM_BUFFERS];
  PuglKmsRect       drawn;   ///< Region drawn during the current exposure
  int               front;   ///< Buffer on screen, or -1
  int               pending; ///< Buffer waiting for a page flip, or -1
} PuglKmsStubSurface;

static bool
rectIsEmpty(const PuglKmsRect rect)
{
  return rect.x1 <= rect.x0 || rect.y1 <= rect.y0;
}

static PuglKmsRect
rectUnion(const PuglKmsRect a, const PuglKmsRect b)
{
  if (rectIsEmpty(a)) {
    return b;
  }

  if (rectIsEmpty(b)) {
    return a;
  }

  const PuglKmsRect r = {a.x0 < b.x0 ? a.x0 : b.x0,
                         a.y0 < b.y0 ? a.y0 : b.y0,
                         a.x1 > b.x1 ? a.x1 : b.x1,
                         a.y1 > b.y1 ? a.y1 : b.y1};
  return r;
}

static void
destroyBuffer(const PuglWorld* const world, PuglKmsDumbBuffer* const buffer)
{
  puglKmsRemoveFramebuffer(world, buffer->fbId);

  if (buffer->map) {
    munmap(buffer->map, (size_t)buffer->size);
  }

  if (buffer->handle) {
    struct drm_mode_destroy_dumb destroy = {buffer->handle};
    puglKmsIoctl(world->impl->drm.fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
  }

  memset(buffer, 0, sizeof(*buffer));
}

static PuglStatus
createBuffer(const PuglWorld* const world, PuglKmsDumbBuffer* const buffer)
{
  const PuglWorldInternals* const impl = world->impl;
  const int                       fd   = impl->drm.fd;

  struct drm_mode_create_dumb create = {0};
  create.width                       = impl->nativeWidth;
  create.height                      = impl->nativeHeight;
  create.bpp                         = 32U;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create)) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  buffer->handle = create.handle;
  buffer->pitch  = create.pitch;
  buffer->size   = create.size;

  struct drm_mode_map_dumb map = {0};
  map.handle                   = create.handle;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  void* const pixels = mmap(NULL,
                            (size_t)create.size,
                            PROT_READ | PROT_WRITE,
                            MAP_SHARED,
                            fd,
                            (off_t)map.offset);
  if (pixels == MAP_FAILED) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  buffer->map = (uint32_t*)pixels;
  memset(buffer->map, 0, (size_t)create.size);

  if (puglKmsAddFramebuffer(world,
                            impl->nativeWidth,
                            impl->nativeHeight,
                            create.handle,
                            create.pitch,
                            DRM_FORMAT_MOD_LINEAR,
                            &buffer->fbId)) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  return PUGL_SUCCESS;
}

/// Ensure that the logical image has the current size of the view
static PuglStatus
resizeImage(PuglView* const view, PuglKmsStubSurface* const surface)
{
  const PuglArea size = puglKmsViewSize(view);
  PuglKmsImage*  image = &surface->image;
  if (image->pixels && image->width == size.width &&
      image->height == size.height) {
    return PUGL_SUCCESS;
  }

  uint32_t* const pixels =
    (uint32_t*)calloc((size_t)size.width * size.height, sizeof(uint32_t));
  if (!pixels) {
    return PUGL_NO_MEMORY;
  }

  free(image->pixels);
  image->pixels = pixels;
  image->stride = size.width;
  image->width  = size.width;
  image->height = size.height;

  const PuglKmsRect all = {0, 0, (int)size.width, (int)size.height};
  for (unsigned b = 0U; b < PUGL_KMS_NUM_BUFFERS; ++b) {
    surface->buffers[b].stale = all;
  }

  return PUGL_SUCCESS;
}

static void
puglKmsStubFlipDone(PuglView* const view)
{
  PuglKmsStubSurface* const surface = (PuglKmsStubSurface*)view->impl->surface;
  if (surface && surface->pending >= 0) {
    surface->front   = surface->pending;
    surface->pending = -1;
  }
}

static PuglStatus
puglKmsStubCreate(PuglView* const view)
{
  PuglWorld* const          world = view->world;
  PuglKmsStubSurface* const surface =
    (PuglKmsStubSurface*)calloc(1, sizeof(PuglKmsStubSurface));
  if (!surface) {
    return PUGL_NO_MEMORY;
  }

  surface->front      = -1;
  surface->pending    = -1;
  view->impl->surface = surface;
  view->impl->flipDone = puglKmsStubFlipDone;

  PuglStatus st = resizeImage(view, surface);
  if (!st && !world->impl->headless) {
    for (unsigned b = 0U; !st && b < PUGL_KMS_NUM_BUFFERS; ++b) {
      st = createBuffer(world, &surface->buffers[b]);
    }
  }

  return st;
}

static void
puglKmsStubDestroy(PuglView* const view)
{
  PuglKmsStubSurface* const surface = (PuglKmsStubSurface*)view->impl->surface;
  if (!surface) {
    return;
  }

  if (!view->world->impl->headless) {
    for (unsigned b = 0U; b < PUGL_KMS_NUM_BUFFERS; ++b) {
      destroyBuffer(view->world, &surface->buffers[b]);
    }
  }

  free(surface->image.pixels);
  free(surface);
  view->impl->surface  = NULL;
  view->impl->flipDone = NULL;
}

static PuglStatus
puglKmsStubEnter(PuglView* const view, const bool expose)
{
  PuglKmsStubSurface* const surface = (PuglKmsStubSurface*)view->impl->surface;
  if (!surface) {
    return PUGL_FAILURE;
  }

  if (expose) {
    surface->drawn.x0 = surface->drawn.x1 = 0;
    return resizeImage(view, surface);
  }

  return PUGL_SUCCESS;
}

static PuglStatus
puglKmsStubExpose(PuglView* const view, const PuglDamageEvent* const damage)
{
  PuglKmsStubSurface* const surface = (PuglKmsStubSurface*)view->impl->surface;
  const PuglKmsRect         rect    = {damage->x,
                                       damage->y,
                                       damage->x + (int)damage->width,
                                       damage->y + (int)damage->height};

  surface->drawn = rectUnion(surface->drawn, rect);
  return PUGL_SUCCESS;
}

/// Copy a logical region of the image, rotated, into a native buffer
static void
copyRotated(const PuglWorldInternals* const impl,
            const PuglKmsImage* const       image,
            PuglKmsDumbBuffer* const        buffer,
            const PuglKmsRect               r)
{
  const int    nw     = (int)impl->nativeWidth;
  const int    nh     = (int)impl->nativeHeight;
  const size_t stride = buffer->pitch / sizeof(uint32_t);

  // The native rectangle that shows `r`
  PuglKmsRect n = r;
  switch (impl->rotation) {
  case 90:
    n = (PuglKmsRect){nw - r.y1, r.x0, nw - r.y0, r.x1};
    break;
  case 180:
    n = (PuglKmsRect){nw - r.x1, nh - r.y1, nw - r.x0, nh - r.y0};
    break;
  case 270:
    n = (PuglKmsRect){r.y0, nh - r.x1, r.y1, nh - r.x0};
    break;
  default:
    break;
  }

  // Write the buffer (likely write-combined) in order, row by row
  for (int py = n.y0; py < n.y1; ++py) {
    uint32_t* const dst = buffer->map + ((size_t)py * stride);

    switch (impl->rotation) {
    case 90:
      for (int px = n.x0; px < n.x1; ++px) {
        dst[px] = image->pixels[((size_t)(nw - 1 - px) * image->stride) +
                                (size_t)py];
      }
      break;
    case 180:
      for (int px = n.x0; px < n.x1; ++px) {
        dst[px] = image->pixels[((size_t)(nh - 1 - py) * image->stride) +
                                (size_t)(nw - 1 - px)];
      }
      break;
    case 270:
      for (int px = n.x0; px < n.x1; ++px) {
        dst[px] = image->pixels[((size_t)px * image->stride) +
                                (size_t)(nh - 1 - py)];
      }
      break;
    default:
      memcpy(dst + n.x0,
             image->pixels + ((size_t)py * image->stride) + (size_t)n.x0,
             (size_t)(n.x1 - n.x0) * sizeof(uint32_t));
      break;
    }
  }
}

static PuglStatus
puglKmsStubLeave(PuglView* const view, const bool expose)
{
  PuglWorldInternals* const impl    = view->world->impl;
  PuglKmsStubSurface* const surface = (PuglKmsStubSurface*)view->impl->surface;
  if (!expose || !surface) {
    return PUGL_SUCCESS;
  }

  if (impl->headless) {
    return puglKmsPresent(view, 0U);
  }

  // Every buffer now lags behind by what was just drawn
  for (unsigned b = 0U; b < PUGL_KMS_NUM_BUFFERS; ++b) {
    surface->buffers[b].stale =
      rectUnion(surface->buffers[b].stale, surface->drawn);
  }

  // Draw into the buffer that is not on screen
  const int                back   = (surface->front == 0) ? 1 : 0;
  PuglKmsDumbBuffer* const buffer = &surface->buffers[back];
  if (!rectIsEmpty(buffer->stale)) {
    copyRotated(impl, &surface->image, buffer, buffer->stale);
    buffer->stale.x0 = buffer->stale.x1 = 0;
  }

  surface->pending = back;
  const PuglStatus st = puglKmsPresent(view, buffer->fbId);
  if (st) {
    surface->pending = -1;
  }

  return st;
}

static void*
puglKmsStubGetContext(PuglView* const view)
{
  (void)view;
  return NULL;
}

const PuglKmsImage*
puglKmsGetImage(PuglView* const view)
{
  const PuglKmsStubSurface* const surface =
    (view && view->impl && view->backend == puglStubBackend())
      ? (const PuglKmsStubSurface*)view->impl->surface
      : NULL;

  return (surface && surface->image.pixels) ? &surface->image : NULL;
}

const PuglBackend*
puglStubBackend(void)
{
  static const PuglBackend backend = {
    puglStubAttach,
    puglStubDetach,
    puglKmsStubCreate,
    puglKmsStubDestroy,
    puglKmsStubEnter,
    puglKmsStubExpose,
    puglKmsStubLeave,
    puglKmsStubGetContext,
  };

  return &backend;
}
