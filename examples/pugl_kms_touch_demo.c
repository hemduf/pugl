// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  A demonstration of the KMS platform, drawn with the CPU (stub backend), or
  with OpenGL ES given the -g option.

  This draws, in logical coordinates, a frame around the view, a red corner at
  the top left, a green one at the top right, and a blue one at the bottom
  left, so the orientation of the display can be checked.  Each finger on the
  screen draws a disc (a square with OpenGL), and every contact is printed.

  With a mouse, each click draws a small cross where it happened, which the
  tip of the cursor should touch.  Keys F1 to F10 change the cursor shape.
  Keys and text from keyboards are printed, and Escape quits.  The program
  also quits after the given number of seconds (30 by default).

    pugl_kms_touch_demo [-g] [SECONDS]
*/

#include <puglutil/test_utils.h>

#include <pugl/kms.h>
#include <pugl/pugl.h>
#include <pugl/stub.h>

#ifdef PUGL_KMS_TOUCH_DEMO_GL
#  include <pugl/gl.h>
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CONTACTS 16U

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
  double     clickX;
  double     clickY;
  bool       clicked;
  bool       gl;
  bool       quit;
} PuglKmsTouchDemoApp;

#ifdef PUGL_KMS_TOUCH_DEMO_GL

/// Fill a rectangle given in logical coordinates (from the top left)
static void
glFillRect(const PuglArea size,
           const int      x0,
           const int      y0,
           const int      x1,
           const int      y1,
           const uint32_t color)
{
  // OpenGL windows have their origin at the bottom left
  glScissor(x0, (int)size.height - y1, x1 - x0, y1 - y0);
  glClearColor((float)((color >> 16U) & 0xFFU) / 255.0f,
               (float)((color >> 8U) & 0xFFU) / 255.0f,
               (float)(color & 0xFFU) / 255.0f,
               1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
}

static void
drawGl(PuglKmsTouchDemoApp* const app)
{
  const PuglArea size = puglGetSizeHint(app->view, PUGL_CURRENT_SIZE);
  const int      w    = (int)size.width;
  const int      h    = (int)size.height;
  const int      c    = (h < w ? h : w) / 8; // Corner size

  glViewport(0, 0, w, h);
  glEnable(GL_SCISSOR_TEST);
  glFillRect(size, 0, 0, w, h, 0x00202028U);
  glFillRect(size, 0, 0, w, 4, 0x00FFFFFFU);
  glFillRect(size, 0, h - 4, w, h, 0x00FFFFFFU);
  glFillRect(size, 0, 0, 4, h, 0x00FFFFFFU);
  glFillRect(size, w - 4, 0, w, h, 0x00FFFFFFU);
  glFillRect(size, 8, 8, 8 + c, 8 + c, 0x00E04040U);         // Top left
  glFillRect(size, w - 8 - c, 8, w - 8, 8 + c, 0x0040C040U); // Top right
  glFillRect(size, 8, h - 8 - c, 8 + c, h - 8, 0x004060E0U); // Bottom left

  for (unsigned i = 0U; i < app->numContacts; ++i) {
    const int x = (int)app->contacts[i].x;
    const int y = (int)app->contacts[i].y;
    glFillRect(size, x - 40, y - 40, x + 40, y + 40, 0x00F0F0F0U);
    glFillRect(size, x - 5, y - 5, x + 5, y + 5, 0x00E04040U);
  }

  if (app->clicked) {
    const int x = (int)app->clickX;
    const int y = (int)app->clickY;
    glFillRect(size, x - 12, y, x + 13, y + 1, 0x00FFD040U);
    glFillRect(size, x, y - 12, x + 1, y + 13, 0x00FFD040U);
  }

  glDisable(GL_SCISSOR_TEST);
  ++app->frames;
}

#endif

static void
fillRect(const PuglKmsImage* const image,
         const int                 x0,
         const int                 y0,
         const int                 x1,
         const int                 y1,
         const uint32_t            color)
{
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

  const int w = (int)image->width;
  const int h = (int)image->height;
  const int c = (h < w ? h : w) / 8; // Corner size

  fillRect(image, 0, 0, w, h, 0x00202028U);
  fillRect(image, 0, 0, w, 4, 0x00FFFFFFU);
  fillRect(image, 0, h - 4, w, h, 0x00FFFFFFU);
  fillRect(image, 0, 0, 4, h, 0x00FFFFFFU);
  fillRect(image, w - 4, 0, w, h, 0x00FFFFFFU);
  fillRect(image, 8, 8, 8 + c, 8 + c, 0x00E04040U);         // Top left
  fillRect(image, w - 8 - c, 8, w - 8, 8 + c, 0x0040C040U); // Top right
  fillRect(image, 8, h - 8 - c, 8 + c, h - 8, 0x004060E0U); // Bottom left

  for (unsigned i = 0U; i < app->numContacts; ++i) {
    const Contact* const contact = &app->contacts[i];
    fillDisc(image, contact->x, contact->y, 48.0, 0x00F0F0F0U);
    fillDisc(image, contact->x, contact->y, 6.0, 0x00E04040U);
  }

  if (app->clicked) {
    const int x = (int)app->clickX;
    const int y = (int)app->clickY;
    fillRect(image, x - 12, y, x + 13, y + 1, 0x00FFD040U);
    fillRect(image, x, y - 12, x + 1, y + 13, 0x00FFD040U);
  }

  ++app->frames;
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
    printf("%s %08X at %.1f %.1f%s (%u down)\n",
           event->type == PUGL_POINTER_DOWN ? "down  "
           : event->type == PUGL_POINTER_UP ? "up    "
                                            : "cancel",
           (unsigned)event->id,
           event->x,
           event->y,
           (event->pointerFlags & PUGL_POINTER_IS_PRIMARY) ? " primary" : "",
           app->numContacts);
    fflush(stdout);
  }

  puglObscureView(app->view);
}

static void
onKey(PuglKmsTouchDemoApp* const app, const PuglKeyEvent* const event)
{
  printf("%s keycode %u key 0x%04X mods 0x%X\n",
         event->type == PUGL_KEY_PRESS ? "press  " : "release",
         (unsigned)event->keycode,
         (unsigned)event->key,
         (unsigned)event->state);
  fflush(stdout);

  if (event->type != PUGL_KEY_PRESS) {
    return;
  }

  if (event->key == PUGL_KEY_ESCAPE) {
    app->quit = true;
  } else if (event->key >= PUGL_KEY_F1 && event->key <= PUGL_KEY_F10) {
    const PuglCursor cursor = (PuglCursor)(event->key - PUGL_KEY_F1);
    const PuglStatus st     = puglSetCursor(app->view, cursor);
    printf("cursor %u: %s\n", (unsigned)cursor, puglStrerror(st));
    fflush(stdout);
  }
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
    printf("text \"%s\" U+%04X\n",
           event->text.string,
           (unsigned)event->text.character);
    fflush(stdout);
    break;
  case PUGL_POINTER_IN:
  case PUGL_POINTER_OUT:
    printf("pointer %s at %.0f %.0f\n",
           event->type == PUGL_POINTER_IN ? "in " : "out",
           event->crossing.x,
           event->crossing.y);
    fflush(stdout);
    break;
  case PUGL_BUTTON_PRESS:
  case PUGL_BUTTON_RELEASE:
    printf("button %u %s at %.0f %.0f mods 0x%X\n",
           event->button.button,
           event->type == PUGL_BUTTON_PRESS ? "press" : "release",
           event->button.x,
           event->button.y,
           (unsigned)event->button.state);
    fflush(stdout);
    if (event->type == PUGL_BUTTON_PRESS) {
      app->clickX  = event->button.x;
      app->clickY  = event->button.y;
      app->clicked = true;
      puglObscureView(view);
    }
    break;
  case PUGL_SCROLL:
    printf("scroll %.0f %.0f at %.0f %.0f\n",
           event->scroll.dx,
           event->scroll.dy,
           event->scroll.x,
           event->scroll.y);
    fflush(stdout);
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
  PuglKmsTouchDemoApp app = {
    NULL, NULL, {{0U, 0.0, 0.0}}, 0U, 0U, 0.0, 0.0, false, false, false};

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
