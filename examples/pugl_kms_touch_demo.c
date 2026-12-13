// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  A demonstration of the KMS platform, drawn with the CPU (stub backend), or
  with OpenGL ES given the -g option.

  This draws, in logical coordinates, a frame around the view, a red corner at
  the top left, a green one at the top right, and a blue one at the bottom
  left, so the orientation of the display can be checked.  Each finger on the
  screen draws a disc (a square with OpenGL).

  With a mouse, each click draws a small cross where it happened, which the
  tip of the cursor should touch.  Keys F1 to F10 change the cursor shape, and
  Escape quits.  The latest input events, the typed text, the buttons and
  modifiers that are down, and the wheel position are shown on the screen,
  and every event is also printed.  The program quits after the given number
  of seconds (30 by default).

    pugl_kms_touch_demo [-g] [SECONDS]
*/

#include <puglutil/test_utils.h>

#include <pugl/kms.h>
#include <pugl/pugl.h>
#include <pugl/stub.h>

#ifdef PUGL_KMS_TOUCH_DEMO_GL
#  include <pugl/gl.h>
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CONTACTS 16U
#define LOG_LINES 12U
#define LINE_LENGTH 64U
#define FONT_SCALE 3

typedef struct {
  PuglPointerId id;
  double        x;
  double        y;
} Contact;

typedef struct {
  PuglWorld* world;
  PuglView*  view;
  Contact    contacts[MAX_CONTACTS];
  unsigned   numContacts;
  unsigned   frames;
  char       log[LOG_LINES][LINE_LENGTH];
  unsigned   logEnd; ///< Index of the line after the latest
  char       text[LINE_LENGTH];
  uint32_t   buttons; ///< Bit per button that is down
  PuglMods   mods;
  int        wheelX;
  int        wheelY;
  PuglCursor cursor;
  double     pointerX;
  double     pointerY;
  double     clickX;
  double     clickY;
  bool       clicked;
  bool       gl;
  bool       quit;
} PuglKmsTouchDemoApp;

// Drawing, with a function that fills rectangles (in logical coordinates)

typedef void (
  *FillFunc)(void* context, int x0, int y0, int x1, int y1, uint32_t color);

/// A 5x7 font for ASCII 32 to 126, as columns from the left (bit 0 at the top)
static const uint8_t font[95][5] = {
  {0x00, 0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x5F, 0x00, 0x00},
  {0x00, 0x07, 0x00, 0x07, 0x00}, {0x14, 0x7F, 0x14, 0x7F, 0x14},
  {0x24, 0x2A, 0x7F, 0x2A, 0x12}, {0x23, 0x13, 0x08, 0x64, 0x62},
  {0x36, 0x49, 0x55, 0x22, 0x50}, {0x00, 0x05, 0x03, 0x00, 0x00},
  {0x00, 0x1C, 0x22, 0x41, 0x00}, {0x00, 0x41, 0x22, 0x1C, 0x00},
  {0x08, 0x2A, 0x1C, 0x2A, 0x08}, {0x08, 0x08, 0x3E, 0x08, 0x08},
  {0x00, 0x50, 0x30, 0x00, 0x00}, {0x08, 0x08, 0x08, 0x08, 0x08},
  {0x00, 0x60, 0x60, 0x00, 0x00}, {0x20, 0x10, 0x08, 0x04, 0x02},
  {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00},
  {0x42, 0x61, 0x51, 0x49, 0x46}, {0x21, 0x41, 0x45, 0x4B, 0x31},
  {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
  {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03},
  {0x36, 0x49, 0x49, 0x49, 0x36}, {0x06, 0x49, 0x49, 0x29, 0x1E},
  {0x00, 0x36, 0x36, 0x00, 0x00}, {0x00, 0x56, 0x36, 0x00, 0x00},
  {0x08, 0x14, 0x22, 0x41, 0x00}, {0x14, 0x14, 0x14, 0x14, 0x14},
  {0x00, 0x41, 0x22, 0x14, 0x08}, {0x02, 0x01, 0x51, 0x09, 0x06},
  {0x32, 0x49, 0x79, 0x41, 0x3E}, {0x7E, 0x11, 0x11, 0x11, 0x7E},
  {0x7F, 0x49, 0x49, 0x49, 0x36}, {0x3E, 0x41, 0x41, 0x41, 0x22},
  {0x7F, 0x41, 0x41, 0x22, 0x1C}, {0x7F, 0x49, 0x49, 0x49, 0x41},
  {0x7F, 0x09, 0x09, 0x01, 0x01}, {0x3E, 0x41, 0x41, 0x51, 0x32},
  {0x7F, 0x08, 0x08, 0x08, 0x7F}, {0x00, 0x41, 0x7F, 0x41, 0x00},
  {0x20, 0x40, 0x41, 0x3F, 0x01}, {0x7F, 0x08, 0x14, 0x22, 0x41},
  {0x7F, 0x40, 0x40, 0x40, 0x40}, {0x7F, 0x02, 0x04, 0x02, 0x7F},
  {0x7F, 0x04, 0x08, 0x10, 0x7F}, {0x3E, 0x41, 0x41, 0x41, 0x3E},
  {0x7F, 0x09, 0x09, 0x09, 0x06}, {0x3E, 0x41, 0x51, 0x21, 0x5E},
  {0x7F, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31},
  {0x01, 0x01, 0x7F, 0x01, 0x01}, {0x3F, 0x40, 0x40, 0x40, 0x3F},
  {0x1F, 0x20, 0x40, 0x20, 0x1F}, {0x7F, 0x20, 0x18, 0x20, 0x7F},
  {0x63, 0x14, 0x08, 0x14, 0x63}, {0x03, 0x04, 0x78, 0x04, 0x03},
  {0x61, 0x51, 0x49, 0x45, 0x43}, {0x00, 0x7F, 0x41, 0x41, 0x00},
  {0x02, 0x04, 0x08, 0x10, 0x20}, {0x00, 0x41, 0x41, 0x7F, 0x00},
  {0x04, 0x02, 0x01, 0x02, 0x04}, {0x40, 0x40, 0x40, 0x40, 0x40},
  {0x00, 0x01, 0x02, 0x04, 0x00}, {0x20, 0x54, 0x54, 0x54, 0x78},
  {0x7F, 0x48, 0x44, 0x44, 0x38}, {0x38, 0x44, 0x44, 0x44, 0x20},
  {0x38, 0x44, 0x44, 0x48, 0x7F}, {0x38, 0x54, 0x54, 0x54, 0x18},
  {0x08, 0x7E, 0x09, 0x01, 0x02}, {0x08, 0x14, 0x54, 0x54, 0x3C},
  {0x7F, 0x08, 0x04, 0x04, 0x78}, {0x00, 0x44, 0x7D, 0x40, 0x00},
  {0x20, 0x40, 0x44, 0x3D, 0x00}, {0x00, 0x7F, 0x10, 0x28, 0x44},
  {0x00, 0x41, 0x7F, 0x40, 0x00}, {0x7C, 0x04, 0x18, 0x04, 0x78},
  {0x7C, 0x08, 0x04, 0x04, 0x78}, {0x38, 0x44, 0x44, 0x44, 0x38},
  {0x7C, 0x14, 0x14, 0x14, 0x08}, {0x08, 0x14, 0x14, 0x18, 0x7C},
  {0x7C, 0x08, 0x04, 0x04, 0x08}, {0x48, 0x54, 0x54, 0x54, 0x20},
  {0x04, 0x3F, 0x44, 0x40, 0x20}, {0x3C, 0x40, 0x40, 0x20, 0x7C},
  {0x1C, 0x20, 0x40, 0x20, 0x1C}, {0x3C, 0x40, 0x30, 0x40, 0x3C},
  {0x44, 0x28, 0x10, 0x28, 0x44}, {0x0C, 0x50, 0x50, 0x50, 0x3C},
  {0x44, 0x64, 0x54, 0x4C, 0x44}, {0x00, 0x08, 0x36, 0x41, 0x00},
  {0x00, 0x00, 0x7F, 0x00, 0x00}, {0x00, 0x41, 0x36, 0x08, 0x00},
  {0x02, 0x01, 0x02, 0x04, 0x02},
};

static const char* const cursorNames[] = {
  "arrow",
  "caret",
  "crosshair",
  "hand",
  "no",
  "left-right",
  "up-down",
  "up-left-down-right",
  "up-right-down-left",
  "all-scroll",
};

/// Draw ASCII text (others as '?'), with vertical runs of the glyph columns
static void
drawText(const FillFunc    fill,
         void* const       context,
         int               x,
         const int         y,
         const uint32_t    color,
         const char* const text)
{
  for (const char* c = text; *c; ++c, x += 6 * FONT_SCALE) {
    const unsigned code  = (unsigned char)*c;
    const unsigned glyph = (code >= 32U && code < 127U) ? code - 32U : 31U;
    for (int col = 0; col < 5; ++col) {
      const unsigned bits = font[glyph][col];
      for (int row = 0; row < 7;) {
        if (!(bits & (1U << (unsigned)row))) {
          ++row;
          continue;
        }

        const int top = row;
        while (row < 7 && (bits & (1U << (unsigned)row))) {
          ++row;
        }

        fill(context,
             x + (col * FONT_SCALE),
             y + (top * FONT_SCALE),
             x + ((col + 1) * FONT_SCALE),
             y + (row * FONT_SCALE),
             color);
      }
    }
  }
}

static void
drawScene(const PuglKmsTouchDemoApp* const app,
          const FillFunc                   fill,
          void* const                      context,
          const int                        w,
          const int                        h,
          const bool                       squares)
{
  const int      c                        = (h < w ? h : w) / 8; // Corner size
  const int      line                     = 10 * FONT_SCALE;
  const int      left                     = 24 + c;
  const uint32_t dim                      = 0x00A0A0B0U;
  const uint32_t bright                   = 0x00F0F0F0U;
  const uint32_t yellow                   = 0x00FFD040U;
  char           status[LINE_LENGTH * 2U] = {0};

  fill(context, 0, 0, w, h, 0x00202028U);
  fill(context, 0, 0, w, 4, 0x00FFFFFFU);
  fill(context, 0, h - 4, w, h, 0x00FFFFFFU);
  fill(context, 0, 0, 4, h, 0x00FFFFFFU);
  fill(context, w - 4, 0, w, h, 0x00FFFFFFU);
  fill(context, 8, 8, 8 + c, 8 + c, 0x00E04040U);         // Top left
  fill(context, w - 8 - c, 8, w - 8, 8 + c, 0x0040C040U); // Top right
  fill(context, 8, h - 8 - c, 8 + c, h - 8, 0x004060E0U); // Bottom left

  // Status: pointer, buttons, modifiers, wheel, and cursor shape
  snprintf(status,
           sizeof(status),
           "Pointer %4.0f %4.0f   Buttons %c%c%c%c%c   Wheel %d %d",
           app->pointerX,
           app->pointerY,
           (app->buttons & 1U) ? 'L' : '-',
           (app->buttons & 4U) ? 'M' : '-',
           (app->buttons & 2U) ? 'R' : '-',
           (app->buttons & 8U) ? '4' : '-',
           (app->buttons & 16U) ? '5' : '-',
           app->wheelX,
           app->wheelY);
  drawText(fill, context, left, 16, bright, status);

  snprintf(status,
           sizeof(status),
           "Mods %s%s%s%s%s%s   Cursor (F1-F10) %s",
           (app->mods & PUGL_MOD_SHIFT) ? "Shift " : "",
           (app->mods & PUGL_MOD_CTRL) ? "Ctrl " : "",
           (app->mods & PUGL_MOD_ALT) ? "Alt " : "",
           (app->mods & PUGL_MOD_SUPER) ? "Super " : "",
           (app->mods & PUGL_MOD_CAPS_LOCK) ? "Caps " : "",
           (app->mods & PUGL_MOD_NUM_LOCK) ? "Num " : "",
           cursorNames[app->cursor]);
  drawText(fill, context, left, 16 + line, bright, status);

  // Typed text, with a caret
  snprintf(status, sizeof(status), "Text: %s_", app->text);
  drawText(fill, context, left, 16 + (2 * line), yellow, status);

  // Latest events, the newest at the bottom
  for (unsigned i = 0U; i < LOG_LINES; ++i) {
    const char* const entry = app->log[(app->logEnd + i) % LOG_LINES];
    drawText(fill,
             context,
             left,
             16 + ((4 + (int)i) * line),
             i + 1U == LOG_LINES ? bright : dim,
             entry);
  }

  for (unsigned i = 0U; squares && i < app->numContacts; ++i) {
    const int x = (int)app->contacts[i].x;
    const int y = (int)app->contacts[i].y;
    fill(context, x - 40, y - 40, x + 40, y + 40, 0x00F0F0F0U);
    fill(context, x - 5, y - 5, x + 5, y + 5, 0x00E04040U);
  }

  if (app->clicked) {
    const int x = (int)app->clickX;
    const int y = (int)app->clickY;
    fill(context, x - 12, y, x + 13, y + 1, yellow);
    fill(context, x, y - 12, x + 1, y + 13, yellow);
  }
}

#ifdef PUGL_KMS_TOUCH_DEMO_GL

/// Fill a rectangle given in logical coordinates (from the top left)
static void
glFillRect(void* const    context,
           const int      x0,
           const int      y0,
           const int      x1,
           const int      y1,
           const uint32_t color)
{
  const PuglArea* const size = (const PuglArea*)context;

  // OpenGL windows have their origin at the bottom left
  glScissor(x0, (int)size->height - y1, x1 - x0, y1 - y0);
  glClearColor((float)((color >> 16U) & 0xFFU) / 255.0f,
               (float)((color >> 8U) & 0xFFU) / 255.0f,
               (float)(color & 0xFFU) / 255.0f,
               1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
}

static void
drawGl(PuglKmsTouchDemoApp* const app)
{
  PuglArea  size = puglGetSizeHint(app->view, PUGL_CURRENT_SIZE);
  const int w    = (int)size.width;
  const int h    = (int)size.height;

  glViewport(0, 0, w, h);
  glEnable(GL_SCISSOR_TEST);
  drawScene(app, glFillRect, &size, w, h, true);
  glDisable(GL_SCISSOR_TEST);
  ++app->frames;
}

#endif

static void
fillRect(void* const    context,
         const int      x0,
         const int      y0,
         const int      x1,
         const int      y1,
         const uint32_t color)
{
  const PuglKmsImage* const image = (const PuglKmsImage*)context;

  for (int y = y0 < 0 ? 0 : y0; y < y1 && y < (int)image->height; ++y) {
    uint32_t* const row = image->pixels + ((size_t)y * image->stride);
    for (int x = x0 < 0 ? 0 : x0; x < x1 && x < (int)image->width; ++x) {
      row[x] = color;
    }
  }
}

static void
fillDisc(const PuglKmsImage* const image,
         const double              cx,
         const double              cy,
         const double              radius,
         const uint32_t            color)
{
  const int x0 = (int)(cx - radius);
  const int y0 = (int)(cy - radius);
  const int x1 = (int)(cx + radius) + 1;
  const int y1 = (int)(cy + radius) + 1;

  for (int y = y0 < 0 ? 0 : y0; y < y1 && y < (int)image->height; ++y) {
    uint32_t* const row = image->pixels + ((size_t)y * image->stride);
    for (int x = x0 < 0 ? 0 : x0; x < x1 && x < (int)image->width; ++x) {
      const double dx = (double)x - cx;
      const double dy = (double)y - cy;
      if ((dx * dx) + (dy * dy) <= radius * radius) {
        row[x] = color;
      }
    }
  }
}

static void
draw(PuglKmsTouchDemoApp* const app)
{
  const PuglKmsImage* const image = puglKmsGetImage(app->view);
  if (!image) {
    return;
  }

  drawScene(app,
            fillRect,
            (void*)(uintptr_t)image,
            (int)image->width,
            (int)image->height,
            false);

  for (unsigned i = 0U; i < app->numContacts; ++i) {
    const Contact* const contact = &app->contacts[i];
    fillDisc(image, contact->x, contact->y, 48.0, 0x00F0F0F0U);
    fillDisc(image, contact->x, contact->y, 6.0, 0x00E04040U);
  }

  ++app->frames;
}

// Events

/// Print a line, and add it to the log shown on the screen
PUGL_LOG_FUNC(2, 3)
static void
logEvent(PuglKmsTouchDemoApp* const app, const char* const format, ...)
{
  char* const line = app->log[app->logEnd];
  va_list     args;

  va_start(args, format);
  vsnprintf(line, LINE_LENGTH, format, args);
  va_end(args);

  app->logEnd = (app->logEnd + 1U) % LOG_LINES;
  printf("%s\n", line);
  fflush(stdout);
  puglObscureView(app->view);
}

static Contact*
findContact(PuglKmsTouchDemoApp* const app, const PuglPointerId id)
{
  for (unsigned i = 0U; i < app->numContacts; ++i) {
    if (app->contacts[i].id == id) {
      return &app->contacts[i];
    }
  }

  return NULL;
}

static void
onPointer(PuglKmsTouchDemoApp* const app, const PuglPointerEvent* const event)
{
  Contact* contact = findContact(app, event->id);

  if (event->type == PUGL_POINTER_DOWN && !contact &&
      app->numContacts < MAX_CONTACTS) {
    contact     = &app->contacts[app->numContacts++];
    contact->id = event->id;
  }

  if (!contact) {
    return;
  }

  contact->x = event->x;
  contact->y = event->y;

  // Ended contacts are removed before printing how many remain
  const bool ended =
    event->type == PUGL_POINTER_UP || event->type == PUGL_POINTER_CANCEL;
  if (ended) {
    *contact = app->contacts[--app->numContacts];
  }

  if (event->type != PUGL_POINTER_MOVE) {
    logEvent(app,
             "Touch %s %08X at %.0f %.0f%s (%u down)",
             event->type == PUGL_POINTER_DOWN ? "down"
             : event->type == PUGL_POINTER_UP ? "up"
                                              : "cancel",
             (unsigned)event->id,
             event->x,
             event->y,
             (event->pointerFlags & PUGL_POINTER_IS_PRIMARY) ? " primary" : "",
             app->numContacts);
  }

  puglObscureView(app->view);
}

static void
onKey(PuglKmsTouchDemoApp* const app, const PuglKeyEvent* const event)
{
  const bool press = event->type == PUGL_KEY_PRESS;

  app->mods = event->state;
  logEvent(app,
           "Key %s code %u key 0x%04X%s%c%s mods 0x%X",
           press ? "press" : "release",
           (unsigned)event->keycode,
           (unsigned)event->key,
           (event->key >= 0x20U && event->key < 0x7FU) ? " '" : "",
           (event->key >= 0x20U && event->key < 0x7FU) ? (char)event->key : ' ',
           (event->key >= 0x20U && event->key < 0x7FU) ? "'" : "",
           (unsigned)event->state);

  if (!press) {
    return;
  }

  if (event->key == PUGL_KEY_ESCAPE) {
    app->quit = true;
  } else if (event->key == PUGL_KEY_BACKSPACE) {
    const size_t len = strlen(app->text);
    if (len) {
      app->text[len - 1U] = '\0';
    }
  } else if (event->key >= PUGL_KEY_F1 && event->key <= PUGL_KEY_F10) {
    const PuglCursor cursor = (PuglCursor)(event->key - PUGL_KEY_F1);
    const PuglStatus st     = puglSetCursor(app->view, cursor);
    if (!st) {
      app->cursor = cursor;
    }

    logEvent(app, "Cursor %s: %s", cursorNames[cursor], puglStrerror(st));
  }
}

static void
onText(PuglKmsTouchDemoApp* const app, const PuglTextEvent* const event)
{
  logEvent(app,
           "Text U+%04X %s",
           (unsigned)event->character,
           event->character < 0x80U ? event->string : "(not ASCII)");

  // Keep the latest characters that the font can show
  size_t len = strlen(app->text);
  if (len + 2U >= LINE_LENGTH - 8U) {
    memmove(app->text, app->text + 1, len);
    --len;
  }

  app->text[len]      = event->character < 0x80U ? event->string[0] : '?';
  app->text[len + 1U] = '\0';
}

static void
onButton(PuglKmsTouchDemoApp* const app, const PuglButtonEvent* const event)
{
  const bool     press = event->type == PUGL_BUTTON_PRESS;
  const uint32_t bit   = (event->button < 32U) ? (1U << event->button) : 0U;

  app->mods     = event->state;
  app->buttons  = press ? (app->buttons | bit) : (app->buttons & ~bit);
  app->pointerX = event->x;
  app->pointerY = event->y;
  if (press) {
    app->clickX  = event->x;
    app->clickY  = event->y;
    app->clicked = true;
  }

  logEvent(app,
           "Button %u %s at %.0f %.0f mods 0x%X",
           event->button,
           press ? "press" : "release",
           event->x,
           event->y,
           (unsigned)event->state);
}

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglKmsTouchDemoApp* const app = (PuglKmsTouchDemoApp*)puglGetHandle(view);

  switch (event->type) {
  case PUGL_CONFIGURE:
    printf("configure %ux%u scale %.2f style 0x%X\n",
           (unsigned)event->configure.width,
           (unsigned)event->configure.height,
           event->configure.scale,
           (unsigned)event->configure.style);
    fflush(stdout);
    break;
  case PUGL_EXPOSE:
#ifdef PUGL_KMS_TOUCH_DEMO_GL
    if (app->gl) {
      drawGl(app);
      break;
    }
#endif
    draw(app);
    break;
  case PUGL_POINTER_DOWN:
  case PUGL_POINTER_MOVE:
  case PUGL_POINTER_UP:
  case PUGL_POINTER_CANCEL:
    onPointer(app, &event->pointer);
    break;
  case PUGL_KEY_PRESS:
  case PUGL_KEY_RELEASE:
    onKey(app, &event->key);
    break;
  case PUGL_TEXT:
    onText(app, &event->text);
    break;
  case PUGL_POINTER_IN:
  case PUGL_POINTER_OUT:
    logEvent(app,
             "Pointer %s at %.0f %.0f",
             event->type == PUGL_POINTER_IN ? "in" : "out",
             event->crossing.x,
             event->crossing.y);
    break;
  case PUGL_BUTTON_PRESS:
  case PUGL_BUTTON_RELEASE:
    onButton(app, &event->button);
    break;
  case PUGL_MOTION:
    app->pointerX = event->motion.x;
    app->pointerY = event->motion.y;
    app->mods     = event->motion.state;
    puglObscureView(view);
    break;
  case PUGL_SCROLL:
    app->wheelX += (int)event->scroll.dx;
    app->wheelY += (int)event->scroll.dy;
    logEvent(app,
             "Scroll %s %.0f %.0f at %.0f %.0f",
             event->scroll.direction == PUGL_SCROLL_UP     ? "up"
             : event->scroll.direction == PUGL_SCROLL_DOWN ? "down"
             : event->scroll.direction == PUGL_SCROLL_LEFT ? "left"
                                                           : "right",
             event->scroll.dx,
             event->scroll.dy,
             event->scroll.x,
             event->scroll.y);
    break;
  case PUGL_TIMER:
  case PUGL_CLOSE:
    app->quit = true;
    break;
  default:
    break;
  }

  return PUGL_SUCCESS;
}

int
main(int argc, char** argv)
{
  static PuglKmsTouchDemoApp app;

  int a = 1;
  if (a < argc && !strcmp(argv[a], "-g")) {
#ifdef PUGL_KMS_TOUCH_DEMO_GL
    app.gl = true;
    ++a;
#else
    return logError("Built without OpenGL\n");
#endif
  }

  const double seconds = a < argc ? strtod(argv[a], NULL) : 30.0;
  PuglStatus   st      = PUGL_SUCCESS;

  if (!(app.world = puglNewWorld(PUGL_PROGRAM, 0))) {
    return logError("Failed to create world (is the display in use?)\n");
  }

  app.view = puglNewView(app.world);
  puglSetWorldString(app.world, PUGL_CLASS_NAME, "PuglKmsTouchDemo");
  puglSetSizeHint(app.view, PUGL_DEFAULT_SIZE, 640, 400);
#ifdef PUGL_KMS_TOUCH_DEMO_GL
  if (app.gl) {
    puglSetBackend(app.view, puglGlBackend());
    puglSetViewHint(app.view, PUGL_CONTEXT_API, PUGL_OPENGL_ES_API);
    puglSetViewHint(app.view, PUGL_CONTEXT_VERSION_MAJOR, 3);
  } else
#endif
  {
    puglSetBackend(app.view, puglStubBackend());
  }

  puglSetHandle(app.view, &app);
  puglSetEventFunc(app.view, onEvent);

  if ((st = puglShow(app.view, PUGL_SHOW_RAISE))) {
    return logError("Failed to show view (%s)\n", puglStrerror(st));
  }

  if (seconds > 0.0) {
    puglStartTimer(app.view, 1U, seconds);
  }

  const double start = puglGetTime(app.world);
  while (!app.quit) {
    puglUpdate(app.world, -1.0);
  }

  printf("%u frames in %.1f s\n", app.frames, puglGetTime(app.world) - start);
  puglFreeView(app.view);
  puglFreeWorld(app.world);
  return 0;
}
