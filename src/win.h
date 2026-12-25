// Copyright 2012-2026 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_WIN_H
#define PUGL_SRC_WIN_H

#include "internal.h"

#include <pugl/pugl.h>

#include <windows.h>

#include <stdbool.h>
#include <stdint.h>

typedef PIXELFORMATDESCRIPTOR PuglWinPFD;

struct PuglWorldInternalsImpl {
  double   timerFrequency;
  HKL      keyLayout;             ///< Layout of keyCharacters, or null
  uint32_t keyCharacters[128][4]; ///< By scan code and level, see win.c
};

struct PuglInternalsImpl {
  PuglWinPFD      pfd;
  int             pfId;
  HWND            hwnd;
  HCURSOR         cursor;
  HDC             hdc;
  HMONITOR        monitor;
  WINDOWPLACEMENT oldPlacement;
  PAINTSTRUCT     paint;
  PuglBlob        clipboard;
  char*           droppedUris;
  size_t          droppedUrisLen;
  PuglSurface*    surface;
  double          scaleFactor;
  bool            mapped;
  bool            flashing;
  bool            mouseTracked;
  bool            minimized;
  bool            maximized;
  bool            fullscreen;
  bool            dropOfferActive;
  bool            dropAccepted;
  bool            activated;
  wchar_t         highSurrogate; ///< First half of a character being received
};

PUGL_API PuglWinPFD
puglWinGetPixelFormatDescriptor(const PuglHints hints);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinCreateWindow(PuglView* view, const char* title, HWND* hwnd, HDC* hdc);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinAttach(PuglView* view);

PUGL_API void
puglWinDetach(PuglView* view);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinEnter(PuglView* view, bool expose);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinLeave(PuglView* view, bool expose);

#endif // PUGL_SRC_WIN_H
