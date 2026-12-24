// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#ifndef PUGL_KMS_H
#define PUGL_KMS_H

#include <pugl/attributes.h>
#include <pugl/pugl.h>

#include <stddef.h>
#include <stdint.h>

PUGL_BEGIN_DECLS

/**
   @defgroup pugl_kms Linux KMS
   Types specific to the Linux DRM/KMS platform.

   The KMS platform draws directly on a display with DRM/KMS and reads input
   devices with evdev, without any window system.  It shows one top-level view
   at a time, full screen.  It is configured with environment variables:

   - `PUGL_KMS_DEVICE`: DRM card to use (for example `/dev/dri/card0`), or
     `none` for a headless world without any display.  By default, the first
     card with a connected output.  A world created with
     #PUGL_KMS_WORLD_HEADLESS is headless whatever this is.

   - `PUGL_KMS_ROTATION`: 0, 90, 180, or 270.  Clockwise rotation, in degrees,
     of the logical view relative to the native display.  Input is transformed
     the same way.

   - `PUGL_KMS_SCALE`: scale factor reported to views (1.0 by default).

   - `PUGL_KMS_INPUT`: `0` to ignore input devices, or `1` to use them even in
     a headless world.  By default, they are used only with a display.

   Input devices are touch screens, keyboards, and mice, which are also found
   when they are plugged in later (by USB or Bluetooth, for example).  The
   keyboard layout is set with the usual XKB variables, like
   `XKB_DEFAULT_LAYOUT` (for example `fr`), and dead keys follow the compose
   sequences of the locale.  Keyboards and mice are grabbed, so a console on
   the display doesn't receive their input as well.  The mouse cursor is shown
   on a hardware plane, when the display has one that is free.

   Keyboards need xkbcommon.  In a build without it (the `xkbcommon` option
   disabled, or `src/kms_keyboard_none.c` compiled instead of
   `src/kms_keyboard.c`), keyboards are ignored: they aren't grabbed, their
   keys send no events, and there are no modifiers.  Touch screens and mice
   work as usual.

   In a headless world, views keep the size they are given, nothing is shown,
   and only the stub backend can draw.

   @ingroup pugl
   @{
*/

/**
   World flags specific to the KMS platform.

   These may be combined with #PuglWorldFlag values in the flags given to
   puglNewWorld().
*/
typedef enum {
  /**
     Create a headless world, without any display.

     This is like setting `PUGL_KMS_DEVICE` to `none`, but only for this
     world, and without changing the environment.  No DRM device is opened,
     even if one exists, and input devices are used only if `PUGL_KMS_INPUT`
     is `1`.  The world still has a poll file descriptor, timers, and views
     with the stub backend.
  */
  PUGL_KMS_WORLD_HEADLESS = 1U << 16U,
} PuglKmsWorldFlag;

/**
   The native world of the KMS platform, from puglGetNativeWorld().

   The poll file descriptor becomes readable when puglUpdate() has work to do,
   so applications can integrate Pugl into their own event loops.
*/
typedef struct {
  int drmFd;  ///< DRM device, or -1 if headless
  int pollFd; ///< Readable when there are events to process (epoll)
} PuglKmsWorld;

/**
   A 32-bit XRGB image that the stub backend shows on the display.

   With the stub backend, the application draws with the CPU into this image,
   from puglKmsGetImage().  It is in logical (rotated) coordinates and keeps
   its contents between exposures: only the exposed region needs to be drawn.
   Each pixel is a native-endian `uint32_t` with the value `0x00RRGGBB`.
*/
typedef struct {
  uint32_t* pixels; ///< First pixel of the top row
  size_t    stride; ///< Distance between rows, in pixels
  PuglSpan  width;  ///< Width in pixels
  PuglSpan  height; ///< Height in pixels
} PuglKmsImage;

/**
   Return the image to draw into with the stub backend.

   This is valid while the view is realized with the stub backend, and returns
   null otherwise.  Draw into the image while handling a #PUGL_EXPOSE event:
   the exposed region is shown once the event is handled.  The image may be
   reallocated when the view is resized, so fetch it again on every exposure.
*/
PUGL_API const PuglKmsImage*
puglKmsGetImage(PuglView* view);

/**
   @}
*/

PUGL_END_DECLS

#endif // PUGL_KMS_H
