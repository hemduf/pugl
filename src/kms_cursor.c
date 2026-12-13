// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Mouse cursor of the KMS platform.

  The cursor is shown on a cursor or overlay plane above the views, with
  atomic modesetting, so views never need to be redrawn when it moves.  The
  images are drawn here, in the logical orientation, and rotated for the
  native display.
*/

#include "kms.h"

#include "types.h"

#include <pugl/pugl.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/// Maximum width and height of cursor images in pixels
#define PUGL_KMS_CURSOR_MAX 64U

/// Size of the cursor designs (which are drawn in a square of this size)
#define PUGL_KMS_CURSOR_DESIGN 32.0

/// Preferred physical size of the cursor designs, in millimetres
#define PUGL_KMS_CURSOR_MM 8.0

/// Values of the "type" property of planes
#define PUGL_KMS_PLANE_TYPE_PRIMARY 1U
#define PUGL_KMS_PLANE_TYPE_CURSOR 2U

/// Opaque white and black in premultiplied ARGB
#define PUGL_KMS_CURSOR_WHITE 0xFFFFFFFFU
#define PUGL_KMS_CURSOR_BLACK 0xFF000000U

// Atomic commits

void
puglKmsAtomicAdd(PuglKmsAtomic* const request,
                 const uint32_t       object,
                 const uint32_t       prop,
                 const uint64_t       value)
{
  if (request->numProps >= PUGL_KMS_MAX_ATOMIC_PROPS) {
    return;
  }

  if (!request->numObjects ||
      request->objects[request->numObjects - 1U] != object) {
    if (request->numObjects >= PUGL_KMS_MAX_ATOMIC_OBJECTS) {
      return;
    }

    request->objects[request->numObjects] = object;
    request->counts[request->numObjects]  = 0U;
    ++request->numObjects;
  }

  request->props[request->numProps]  = prop;
  request->values[request->numProps] = value;
  ++request->numProps;
  ++request->counts[request->numObjects - 1U];
}

int
puglKmsAtomicCommit(const int                  fd,
                    const PuglKmsAtomic* const request,
                    const uint32_t             flags)
{
  struct drm_mode_atomic atomic = {0};
  atomic.flags                  = flags;
  atomic.count_objs             = request->numObjects;
  atomic.objs_ptr               = (uint64_t)(uintptr_t)request->objects;
  atomic.count_props_ptr        = (uint64_t)(uintptr_t)request->counts;
  atomic.props_ptr              = (uint64_t)(uintptr_t)request->props;
  atomic.prop_values_ptr        = (uint64_t)(uintptr_t)request->values;

  return puglKmsIoctl(fd, DRM_IOCTL_MODE_ATOMIC, &atomic);
}

// Planes

/// The properties of a DRM object
typedef struct {
  uint32_t  count;
  uint32_t* ids;
  uint64_t* values;
} PuglKmsProps;

static bool
loadProps(const int           fd,
          const uint32_t      objectId,
          const uint32_t      objectType,
          PuglKmsProps* const props)
{
  struct drm_mode_obj_get_properties request = {0};
  request.obj_id                             = objectId;
  request.obj_type                           = objectType;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &request)) {
    return false;
  }

  const uint32_t count = request.count_props;
  props->ids           = (uint32_t*)calloc(count + 1U, sizeof(uint32_t));
  props->values        = (uint64_t*)calloc(count + 1U, sizeof(uint64_t));
  if (!props->ids || !props->values) {
    return false;
  }

  request.props_ptr       = (uint64_t)(uintptr_t)props->ids;
  request.prop_values_ptr = (uint64_t)(uintptr_t)props->values;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &request)) {
    return false;
  }

  props->count = request.count_props < count ? request.count_props : count;
  return true;
}

static void
freeProps(PuglKmsProps* const props)
{
  free(props->ids);
  free(props->values);
}

/**
   Find a property of an object by name.

   @return True if the property was found, in which case `id` and `value` (if
   not null) are set.
*/
static bool
findProp(const int                 fd,
         const PuglKmsProps* const props,
         const char* const         name,
         uint32_t* const           id,
         uint64_t* const           value)
{
  for (uint32_t i = 0U; i < props->count; ++i) {
    struct drm_mode_get_property prop = {0};
    prop.prop_id                      = props->ids[i];
    if (!puglKmsIoctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &prop) &&
        !strncmp(prop.name, name, DRM_PROP_NAME_LEN)) {
      *id = props->ids[i];
      if (value) {
        *value = props->values[i];
      }
      return true;
    }
  }

  return false;
}

static bool
findPlaneProps(const int                 fd,
               const PuglKmsProps* const props,
               PuglKmsPlane* const       plane)
{
  static const char* const names[PUGL_KMS_NUM_PLANE_PROPS] = {
    "FB_ID",
    "CRTC_ID",
    "SRC_X",
    "SRC_Y",
    "SRC_W",
    "SRC_H",
    "CRTC_X",
    "CRTC_Y",
    "CRTC_W",
    "CRTC_H",
  };

  for (unsigned p = 0U; p < PUGL_KMS_NUM_PLANE_PROPS; ++p) {
    if (!findProp(fd, props, names[p], &plane->props[p], NULL)) {
      return false;
    }
  }

  return true;
}

static bool
supportsFormat(const int fd, const uint32_t planeId, const uint32_t format)
{
  struct drm_mode_get_plane plane = {0};
  plane.plane_id                  = planeId;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_GETPLANE, &plane)) {
    return false;
  }

  const uint32_t  count   = plane.count_format_types;
  uint32_t* const formats = (uint32_t*)calloc(count + 1U, sizeof(uint32_t));
  bool            found   = false;
  if (formats) {
    plane.format_type_ptr = (uint64_t)(uintptr_t)formats;
    if (!puglKmsIoctl(fd, DRM_IOCTL_MODE_GETPLANE, &plane)) {
      for (uint32_t i = 0U; i < count && i < plane.count_format_types; ++i) {
        found = found || formats[i] == format;
      }
    }
  }

  free(formats);
  return found;
}

/// A plane that could show the cursor, with its preference
typedef struct {
  PuglKmsPlane plane;
  uint64_t     rank;
} PuglKmsCandidate;

static int
compareCandidates(const void* const a, const void* const b)
{
  const uint64_t rankA = ((const PuglKmsCandidate*)a)->rank;
  const uint64_t rankB = ((const PuglKmsCandidate*)b)->rank;

  return (rankA < rankB) ? 1 : (rankA > rankB) ? -1 : 0;
}

/// Consider a plane as the primary plane or as a cursor plane
static void
considerPlane(PuglWorldInternals* const impl,
              const uint32_t            planeId,
              PuglKmsCandidate* const   candidates,
              size_t* const             numCandidates)
{
  const int                 fd     = impl->drm.fd;
  struct drm_mode_get_plane plane  = {0};
  PuglKmsProps              props  = {0U, NULL, NULL};
  PuglKmsPlane              found  = {planeId, {0U}};
  uint32_t                  propId = 0U;
  uint64_t                  type   = 0U;
  uint64_t                  zpos   = 0U;

  plane.plane_id = planeId;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_GETPLANE, &plane) ||
      !(plane.possible_crtcs & (1U << impl->crtcIndex)) ||
      !loadProps(fd, planeId, DRM_MODE_OBJECT_PLANE, &props) ||
      !findProp(fd, &props, "type", &propId, &type) ||
      !findPlaneProps(fd, &props, &found)) {
    freeProps(&props);
    return;
  }

  findProp(fd, &props, "zpos", &propId, &zpos);
  freeProps(&props);

  if (type == PUGL_KMS_PLANE_TYPE_PRIMARY) {
    // Prefer the primary plane that is already on the CRTC
    if (!impl->cursor.primary.id || plane.crtc_id == impl->crtcId) {
      impl->cursor.primary = found;
    }
  } else if (!plane.fb_id && *numCandidates < PUGL_KMS_MAX_CURSOR_PLANES &&
             supportsFormat(fd, planeId, DRM_FORMAT_ARGB8888)) {
    // Prefer cursor planes, then the highest planes
    const uint64_t isCursor = (type == PUGL_KMS_PLANE_TYPE_CURSOR) ? 1U : 0U;
    candidates[*numCandidates].plane = found;
    candidates[*numCandidates].rank =
      (isCursor << 63U) | ((zpos & 0x7FFFFFFFU) << 32U) | planeId;
    ++*numCandidates;
  }
}

void
puglKmsInitCursor(PuglWorld* const world)
{
  PuglWorldInternals* const     impl = world->impl;
  const int                     fd   = impl->drm.fd;
  struct drm_set_client_cap     cap  = {DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1U};
  struct drm_mode_get_plane_res res  = {0};
  PuglKmsCandidate candidates[PUGL_KMS_MAX_CURSOR_PLANES] = {{{0U, {0U}}, 0U}};
  size_t           numCandidates                          = 0U;

  if (puglKmsIoctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap)) {
    return;
  }

  cap.capability = DRM_CLIENT_CAP_ATOMIC;
  if (puglKmsIoctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap) ||
      puglKmsIoctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &res) ||
      !res.count_planes) {
    return;
  }

  const uint32_t  count  = res.count_planes;
  uint32_t* const planes = (uint32_t*)calloc(count, sizeof(uint32_t));
  if (planes) {
    res.plane_id_ptr = (uint64_t)(uintptr_t)planes;
    if (!puglKmsIoctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &res)) {
      for (uint32_t i = 0U; i < count && i < res.count_planes; ++i) {
        considerPlane(impl, planes[i], candidates, &numCandidates);
      }
    }
  }

  free(planes);

  qsort(candidates, numCandidates, sizeof(PuglKmsCandidate), compareCandidates);
  for (size_t i = 0U; i < numCandidates; ++i) {
    impl->cursor.planes[i] = candidates[i].plane;
  }

  impl->cursor.numPlanes = numCandidates;
  impl->cursor.shape     = PUGL_CURSOR_ARROW;
  impl->atomic           = impl->cursor.primary.id && numCandidates;
}

// Images

typedef struct {
  float x;
  float y;
} PuglKmsVertex;

static const PuglKmsVertex arrowShape[] = {
  {1.0f, 1.0f},
  {1.0f, 22.0f},
  {6.0f, 17.0f},
  {10.0f, 26.0f},
  {13.0f, 25.0f},
  {9.0f, 16.0f},
  {16.0f, 16.0f},
};

static const PuglKmsVertex doubleArrowShape[] = {
  {2.0f, 16.0f},
  {9.0f, 9.0f},
  {9.0f, 14.0f},
  {23.0f, 14.0f},
  {23.0f, 9.0f},
  {30.0f, 16.0f},
  {23.0f, 23.0f},
  {23.0f, 18.0f},
  {9.0f, 18.0f},
  {9.0f, 23.0f},
};

/// Return true if a point is in a polygon (by the even-odd rule)
static bool
inPolygon(const PuglKmsVertex* const vertices,
          const size_t               numVertices,
          const double               x,
          const double               y)
{
  bool inside = false;
  for (size_t i = 0U, j = numVertices - 1U; i < numVertices; j = i++) {
    const double xi = (double)vertices[i].x;
    const double yi = (double)vertices[i].y;
    const double xj = (double)vertices[j].x;
    const double yj = (double)vertices[j].y;
    if (((yi > y) != (yj > y)) &&
        (x < ((xj - xi) * (y - yi) / (yj - yi)) + xi)) {
      inside = !inside;
    }
  }

  return inside;
}

static bool
inRect(const double x0,
       const double y0,
       const double x1,
       const double y1,
       const double x,
       const double y)
{
  return x >= x0 && x < x1 && y >= y0 && y < y1;
}

static bool
inHorizontalArrow(const double x, const double y)
{
  return inPolygon(doubleArrowShape, 10U, x, y);
}

/// Return true if a point of the cursor design (32x32) is in the cursor
static bool
inCursor(const PuglCursor shape, const double x, const double y)
{
  const double c  = PUGL_KMS_CURSOR_DESIGN / 2.0;
  const double dx = x - c;
  const double dy = y - c;
  const double k  = sqrt(0.5);

  switch (shape) {
  case PUGL_CURSOR_ARROW:
    break;
  case PUGL_CURSOR_CARET:
    return inRect(15, 5, 17, 27, x, y) || inRect(11, 3, 21, 5, x, y) ||
           inRect(11, 27, 21, 29, x, y);
  case PUGL_CURSOR_CROSSHAIR:
    return inRect(15, 3, 17, 29, x, y) || inRect(3, 15, 29, 17, x, y);
  case PUGL_CURSOR_HAND:
    return inRect(10, 2, 14, 16, x, y) || inRect(14, 10, 24, 16, x, y) ||
           inRect(7, 15, 24, 27, x, y) || inRect(4, 14, 8, 21, x, y);
  case PUGL_CURSOR_NO: {
    const double r = sqrt((dx * dx) + (dy * dy));
    const double d = fabs(dx - dy) * k; // Distance to the diagonal
    return (r >= 8.0 && r < 11.0) || (r < 9.0 && d < 1.5);
  }
  case PUGL_CURSOR_LEFT_RIGHT:
    return inHorizontalArrow(x, y);
  case PUGL_CURSOR_UP_DOWN:
    return inHorizontalArrow(y, x);
  case PUGL_CURSOR_UP_LEFT_DOWN_RIGHT:
    return inHorizontalArrow(c + ((dx + dy) * k), c + ((dy - dx) * k));
  case PUGL_CURSOR_UP_RIGHT_DOWN_LEFT:
    return inHorizontalArrow(c + ((dx - dy) * k), c + ((dx + dy) * k));
  case PUGL_CURSOR_ALL_SCROLL:
    return inHorizontalArrow(x, y) || inHorizontalArrow(y, x);
  }

  return inPolygon(arrowShape, 7U, x, y);
}

/// Return the hot spot of a cursor design
static void
cursorHotSpot(const PuglCursor shape, double* const x, double* const y)
{
  if (shape == PUGL_CURSOR_ARROW) {
    *x = 1.0;
    *y = 1.0;
  } else if (shape == PUGL_CURSOR_HAND) {
    *x = 12.0;
    *y = 2.0;
  } else {
    *x = PUGL_KMS_CURSOR_DESIGN / 2.0;
    *y = PUGL_KMS_CURSOR_DESIGN / 2.0;
  }
}

/// Draw a cursor, white with a black outline, into a buffer
static void
drawCursor(const PuglWorldInternals* const impl,
           PuglKmsCursorBuffer* const      buffer,
           const PuglCursor                shape)
{
  const unsigned size     = impl->cursor.size;
  const unsigned rotation = impl->rotation;
  const double   unit     = (double)size / PUGL_KMS_CURSOR_DESIGN;
  const size_t   stride   = buffer->pitch / sizeof(uint32_t);
  bool           mask[PUGL_KMS_CURSOR_MAX][PUGL_KMS_CURSOR_MAX];

  // Find the pixels in the shape, in the native orientation
  for (unsigned y = 0U; y < size; ++y) {
    for (unsigned x = 0U; x < size; ++x) {
      double lx = 0.0;
      double ly = 0.0;
      puglKmsRotatePoint(rotation, size, size, x + 0.5, y + 0.5, &lx, &ly);
      mask[y][x] = inCursor(shape, lx / unit, ly / unit);
    }
  }

  // Fill the shape with white, and the pixels around it with black
  memset(buffer->pixels, 0, buffer->size);
  for (unsigned y = 0U; y < size; ++y) {
    for (unsigned x = 0U; x < size; ++x) {
      bool edge = false;
      for (unsigned v = y ? y - 1U : 0U; v <= y + 1U && v < size; ++v) {
        for (unsigned u = x ? x - 1U : 0U; u <= x + 1U && u < size; ++u) {
          edge = edge || mask[v][u];
        }
      }

      buffer->pixels[(y * stride) + x] = mask[y][x] ? PUGL_KMS_CURSOR_WHITE
                                         : edge     ? PUGL_KMS_CURSOR_BLACK
                                                    : 0U;
    }
  }

  // Rotate the hot spot like the image
  double hx = 0.0;
  double hy = 0.0;
  double nx = 0.0;
  double ny = 0.0;
  cursorHotSpot(shape, &hx, &hy);
  puglKmsUnrotatePoint(
    rotation, size, size, (hx * unit) + 0.5, (hy * unit) + 0.5, &nx, &ny);

  const double maxHot = size - 1.0;
  nx                  = nx < maxHot ? nx : maxHot;
  ny                  = ny < maxHot ? ny : maxHot;
  buffer->hotX        = (int)nx;
  buffer->hotY        = (int)ny;
}

// Buffers

static bool
createBuffer(const int fd, PuglKmsCursorBuffer* const buffer)
{
  struct drm_mode_create_dumb create = {0};
  create.width                       = PUGL_KMS_CURSOR_MAX;
  create.height                      = PUGL_KMS_CURSOR_MAX;
  create.bpp                         = 32U;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create)) {
    return false;
  }

  buffer->handle = create.handle;
  buffer->pitch  = create.pitch;
  buffer->size   = (size_t)create.size;

  struct drm_mode_fb_cmd2 fb = {0};
  fb.width                   = PUGL_KMS_CURSOR_MAX;
  fb.height                  = PUGL_KMS_CURSOR_MAX;
  fb.pixel_format            = DRM_FORMAT_ARGB8888;
  fb.handles[0]              = create.handle;
  fb.pitches[0]              = create.pitch;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb)) {
    return false;
  }

  buffer->fbId = fb.fb_id;

  struct drm_mode_map_dumb map = {0};
  map.handle                   = create.handle;
  if (puglKmsIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) {
    return false;
  }

  void* const pixels = mmap(NULL,
                            buffer->size,
                            PROT_READ | PROT_WRITE,
                            MAP_SHARED,
                            fd,
                            (off_t)map.offset);
  if (pixels == MAP_FAILED) {
    return false;
  }

  buffer->pixels = (uint32_t*)pixels;
  return true;
}

static void
destroyBuffer(const int fd, PuglKmsCursorBuffer* const buffer)
{
  if (buffer->pixels) {
    munmap(buffer->pixels, buffer->size);
  }

  if (buffer->fbId) {
    puglKmsIoctl(fd, DRM_IOCTL_MODE_RMFB, &buffer->fbId);
  }

  if (buffer->handle) {
    struct drm_mode_destroy_dumb destroy = {buffer->handle};
    puglKmsIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
  }

  memset(buffer, 0, sizeof(PuglKmsCursorBuffer));
}

/// Return the size of the cursor images, about 8 mm if the size is known
static unsigned
cursorSize(const PuglWorldInternals* const impl)
{
  double size = PUGL_KMS_CURSOR_DESIGN * impl->scaleFactor;
  if (impl->mmWidth) {
    const double pixelsPerMm = (double)impl->nativeWidth / impl->mmWidth;
    size                     = fmax(size, PUGL_KMS_CURSOR_MM * pixelsPerMm);
  }

  const double rounded = round(size);
  return rounded < 16.0                  ? 16U
         : rounded > PUGL_KMS_CURSOR_MAX ? PUGL_KMS_CURSOR_MAX
                                         : (unsigned)rounded;
}

// Commits

static void
addPlane(const PuglWorldInternals* const impl,
         PuglKmsAtomic* const            request,
         const bool                      visible)
{
  const PuglKmsCursor* const cursor = &impl->cursor;
  const PuglKmsPlane* const  plane  = &cursor->planes[cursor->plane];
  const uint32_t* const      props  = plane->props;

  if (!visible) {
    puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_FB_ID], 0U);
    puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_CRTC_ID], 0U);
    return;
  }

  const PuglKmsCursorBuffer* const buffer = &cursor->buffers[cursor->front];
  const uint64_t                   size   = cursor->size;

  // Place the hot spot on the centre of the pointer's pixel
  double nx = 0.0;
  double ny = 0.0;
  puglKmsUnrotatePoint(impl->rotation,
                       impl->nativeWidth,
                       impl->nativeHeight,
                       impl->pointerX + 0.5,
                       impl->pointerY + 0.5,
                       &nx,
                       &ny);

  // Pixel coordinates (the plane may hang off the edges, which is clipped)
  const double  px = floor(nx);
  const double  py = floor(ny);
  const int64_t x  = (int64_t)px - buffer->hotX;
  const int64_t y  = (int64_t)py - buffer->hotY;

  puglKmsAtomicAdd(
    request, plane->id, props[PUGL_KMS_PROP_FB_ID], buffer->fbId);
  puglKmsAtomicAdd(
    request, plane->id, props[PUGL_KMS_PROP_CRTC_ID], impl->crtcId);
  puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_SRC_X], 0U);
  puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_SRC_Y], 0U);
  puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_SRC_W], size << 16U);
  puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_SRC_H], size << 16U);
  puglKmsAtomicAdd(
    request, plane->id, props[PUGL_KMS_PROP_CRTC_X], (uint64_t)x);
  puglKmsAtomicAdd(
    request, plane->id, props[PUGL_KMS_PROP_CRTC_Y], (uint64_t)y);
  puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_CRTC_W], size);
  puglKmsAtomicAdd(request, plane->id, props[PUGL_KMS_PROP_CRTC_H], size);
}

/// Create the buffers and choose a plane the first time the cursor is shown
static bool
prepareCursor(PuglWorldInternals* const impl)
{
  PuglKmsCursor* const cursor = &impl->cursor;
  const int            fd     = impl->drm.fd;

  if (cursor->ready || cursor->failed) {
    return cursor->ready;
  }

  cursor->failed = true;
  cursor->size   = cursorSize(impl);
  if (!createBuffer(fd, &cursor->buffers[0]) ||
      !createBuffer(fd, &cursor->buffers[1])) {
    return false;
  }

  drawCursor(impl, &cursor->buffers[0], cursor->shape);
  cursor->front = 0U;
  cursor->drawn = cursor->shape;

  // Use the first plane that the driver accepts
  for (size_t i = 0U; i < cursor->numPlanes; ++i) {
    PuglKmsAtomic request = {{0U}, {0U}, {0U}, {0U}, 0U, 0U};
    cursor->plane         = i;
    addPlane(impl, &request, true);
    if (!puglKmsAtomicCommit(fd, &request, DRM_MODE_ATOMIC_TEST_ONLY)) {
      cursor->failed = false;
      cursor->ready  = true;
      return true;
    }
  }

  return false;
}

void
puglKmsUpdateCursor(PuglWorld* const world,
                    const PuglCursor shape,
                    const bool       visible)
{
  PuglWorldInternals* const impl   = world->impl;
  PuglKmsCursor* const      cursor = &impl->cursor;

  if (!impl->atomic || cursor->failed) {
    return;
  }

  // The image is drawn when it is committed, once the other buffer is free
  cursor->dirty   = cursor->dirty || visible || cursor->shown;
  cursor->shape   = shape;
  cursor->visible = visible;
}

void
puglKmsAddCursorProps(PuglWorld* const world, PuglKmsAtomic* const request)
{
  PuglWorldInternals* const impl   = world->impl;
  PuglKmsCursor* const      cursor = &impl->cursor;

  if (!cursor->dirty || !impl->crtcSet) {
    return;
  }

  const bool visible = cursor->visible && prepareCursor(impl);
  if (visible && cursor->drawn != cursor->shape) {
    // Nothing is in flight, so the buffer that isn't shown is free
    const unsigned back = cursor->front ^ 1U;
    drawCursor(impl, &cursor->buffers[back], cursor->shape);
    cursor->front = back;
    cursor->drawn = cursor->shape;
  }

  if (visible || cursor->shown) {
    addPlane(impl, request, visible);
  }

  cursor->showing = visible;
  cursor->dirty   = false;
}

void
puglKmsCursorCommitted(PuglWorld* const world, const bool success)
{
  PuglKmsCursor* const cursor = &world->impl->cursor;

  if (success) {
    cursor->shown = cursor->showing;
  } else {
    cursor->dirty = true; // Try again with the next commit
  }
}

void
puglKmsAbandonCursor(PuglWorld* const world, PuglKmsAtomic* const request)
{
  PuglWorldInternals* const impl   = world->impl;
  PuglKmsCursor* const      cursor = &impl->cursor;

  cursor->failed  = true;
  cursor->showing = false;
  cursor->dirty   = false;
  addPlane(impl, request, false);
}

void
puglKmsFlushCursor(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;
  const uint32_t flags = DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT;

  if (!impl->atomic || !impl->cursor.dirty || !impl->crtcSet ||
      impl->commitPending) {
    return;
  }

  PuglKmsAtomic request = {{0U}, {0U}, {0U}, {0U}, 0U, 0U};
  puglKmsAddCursorProps(world, &request);
  if (!request.numProps) {
    return;
  }

  int ret = puglKmsAtomicCommit(impl->drm.fd, &request, flags);
  if (ret && errno == EBUSY) {
    puglKmsCursorCommitted(world, false); // A flip is still in progress
    return;
  }

  if (ret) {
    // Give up on the cursor (rather than retry every update), and remove it
    const PuglKmsAtomic empty = {{0U}, {0U}, {0U}, {0U}, 0U, 0U};
    request                   = empty;
    puglKmsAbandonCursor(world, &request);
    ret = puglKmsAtomicCommit(impl->drm.fd, &request, flags);
  }

  puglKmsCursorCommitted(world, !ret);
  impl->commitPending = !ret;
}

/// Take the cursor off the display now (before the CRTC is turned off)
void
puglKmsDetachCursor(PuglWorld* const world)
{
  PuglWorldInternals* const impl   = world->impl;
  PuglKmsCursor* const      cursor = &impl->cursor;

  if (cursor->shown) {
    PuglKmsAtomic request = {{0U}, {0U}, {0U}, {0U}, 0U, 0U};
    addPlane(impl, &request, false);
    puglKmsAtomicCommit(impl->drm.fd, &request, 0U);
    cursor->shown = false;
    cursor->dirty = cursor->visible;
  }
}

void
puglKmsFreeCursor(PuglWorld* const world)
{
  PuglWorldInternals* const impl = world->impl;

  puglKmsDetachCursor(world);
  destroyBuffer(impl->drm.fd, &impl->cursor.buffers[0]);
  destroyBuffer(impl->drm.fd, &impl->cursor.buffers[1]);
  impl->cursor.ready = false;
}
