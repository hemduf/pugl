// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#include "emscripten_platform.h"

#include "emscripten_events.h"
#include "internal.h"
#include "platform.h"
#include "types.h"

#include <pugl/pugl.h>

#include <emscripten.h>
#include <emscripten/html5.h>

#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct PuglBrowserTimerImpl PuglBrowserTimer;
typedef struct PuglBrowserPasteRequestImpl PuglBrowserPasteRequest;
typedef struct PuglBrowserDropRegistrationImpl PuglBrowserDropRegistration;

struct PuglBrowserTimerImpl {
  PuglBrowserTimer* next;
  PuglView*         view;
  uintptr_t         id;
  long              intervalId;
};

struct PuglBrowserPasteRequestImpl {
  PuglBrowserPasteRequest* next;
  PuglView*                view;
  uintptr_t                token;
  unsigned char*           data;
  size_t                   len;
};

struct PuglBrowserDropRegistrationImpl {
  PuglBrowserDropRegistration* next;
  PuglView*                    view;
  uintptr_t                    token;
  unsigned char*               data;
  size_t                       len;
  bool                         installed;
  bool                         accepted;
};

typedef struct {
  char*          type;
  unsigned char* data;
  size_t         len;
} PuglBrowserClipboard;

static const char              puglBrowserTextType[] = "text/plain";
static PuglBrowserTimer*        puglBrowserTimers        = NULL;
static PuglBrowserPasteRequest* puglBrowserPasteRequests = NULL;
static PuglBrowserDropRegistration* puglBrowserDropRegistrations = NULL;
static PuglBrowserClipboard     puglBrowserClipboard     = {NULL, NULL, 0U};
static unsigned char*           puglBrowserDragData      = NULL;
static size_t                   puglBrowserDragLen       = 0U;
static PuglView*                puglBrowserDragView      = NULL;
static uintptr_t                puglNextDomViewId        = 1U;
static uintptr_t                puglNextPasteToken       = 1U;
static uintptr_t                puglNextDropToken        = 1U;
static PuglView*                puglBrowserOfferView     = NULL;
static const PuglDataOfferEvent* puglBrowserOffer        = NULL;
static bool                     puglBrowserOfferHandled  = false;

#if defined(__GNUC__)
#  define PUGL_BROWSER_EXPORT __attribute__((visibility("default")))
#else
#  define PUGL_BROWSER_EXPORT
#endif

static PuglCoord
puglClampCoord(int value);

EM_JS(int, puglBrowserWriteClipboardText, (const char* text), {
  if (typeof navigator === 'undefined' || !navigator.clipboard ||
      typeof navigator.clipboard.writeText !== 'function') {
    return 0;
  }

  const value = UTF8ToString(text);
  const body = typeof document !== 'undefined' ? document.body : null;
  if (body) {
    body.dataset.puglClipboardWrite = 'pending';
  }

  navigator.clipboard.writeText(value).then(
    () => {
      if (body) {
        body.dataset.puglClipboardWrite = 'success';
      }
    },
    () => {
      if (body) {
        body.dataset.puglClipboardWrite = 'denied';
      }
    });

  return 1;
});

EM_JS(int, puglBrowserReadClipboardText, (uintptr_t token), {
  if (typeof navigator === 'undefined' || !navigator.clipboard ||
      typeof navigator.clipboard.readText !== 'function') {
    return 0;
  }

  const begin = Module['_puglEmscriptenPasteBegin'];
  const end = Module['_puglEmscriptenPasteEnd'];
  if (typeof begin !== 'function' || typeof end !== 'function') {
    return 0;
  }

  const body = typeof document !== 'undefined' ? document.body : null;
  if (body) {
    body.dataset.puglClipboardRead = 'pending';
  }

  navigator.clipboard.readText().then(
    (text) => {
      const bytes = new TextEncoder().encode(String(text));
      const pointer = begin(token, bytes.length);
      if (!pointer) {
        end(token, 0);
        if (body) {
          body.dataset.puglClipboardRead = 'failed';
        }
        return;
      }

      HEAPU8.set(bytes, pointer);
      const delivered = end(token, 1);
      if (body) {
        body.dataset.puglClipboardRead = delivered ? 'success' : 'failed';
      }
    },
    () => {
      end(token, 0);
      if (body) {
        body.dataset.puglClipboardRead = 'denied';
      }
    });

  return 1;
});

EM_JS(int,
      puglBrowserInstallDrop,
      (const char* selector, uintptr_t token), {
  const element = document.querySelector(UTF8ToString(selector));
  if (!element || element.__puglDrop) {
    return 0;
  }

  const offer = Module['_puglEmscriptenDragOffer'];
  const begin = Module['_puglEmscriptenDropBegin'];
  const end = Module['_puglEmscriptenDropEnd'];
  if (typeof offer !== 'function' || typeof begin !== 'function' ||
      typeof end !== 'function') {
    return 0;
  }

  const hasText = (event) => {
    const transfer = event.dataTransfer;
    return !!transfer && Array.from(transfer.types || []).includes('text/plain');
  };

  const position = (event) => {
    const rect = element.getBoundingClientRect();
    const ratio = window.devicePixelRatio > 0 ? window.devicePixelRatio : 1;
    return [Math.round((event.clientX - rect.left) * ratio),
            Math.round((event.clientY - rect.top) * ratio)];
  };

  const handlers = {};
  handlers.offer = (event) => {
    if (!hasText(event)) {
      return;
    }

    const [x, y] = position(event);
    if (offer(token, x, y)) {
      event.preventDefault();
      if (event.dataTransfer) {
        event.dataTransfer.dropEffect = 'copy';
      }
    }
  };

  handlers.drop = (event) => {
    if (!hasText(event)) {
      return;
    }

    const [x, y] = position(event);
    const text = event.dataTransfer.getData('text/plain');
    const bytes = new TextEncoder().encode(String(text));
    const pointer = begin(token, bytes.length, x, y);
    if (!pointer) {
      end(token, 0, x, y);
      return;
    }

    HEAPU8.set(bytes, pointer);
    if (end(token, 1, x, y)) {
      event.preventDefault();
    }
  };

  element.addEventListener('dragenter', handlers.offer, false);
  element.addEventListener('dragover', handlers.offer, false);
  element.addEventListener('drop', handlers.drop, false);
  element.__puglDrop = handlers;
  return 1;
});

EM_JS(void, puglBrowserUninstallDrop, (const char* selector), {
  const element = document.querySelector(UTF8ToString(selector));
  const handlers = element ? element.__puglDrop : null;
  if (!element || !handlers) {
    return;
  }

  element.removeEventListener('dragenter', handlers.offer, false);
  element.removeEventListener('dragover', handlers.offer, false);
  element.removeEventListener('drop', handlers.drop, false);
  delete element.__puglDrop;
});

EM_JS(int, puglBrowserSetCursor, (const char* selector, int cursor), {
  const element = document.querySelector(UTF8ToString(selector));
  if (!element) {
    return 0;
  }

  const cursors = [
    'default',
    'text',
    'crosshair',
    'pointer',
    'not-allowed',
    'ew-resize',
    'ns-resize',
    'nwse-resize',
    'nesw-resize',
    'all-scroll',
  ];

  if (cursor < 0 || cursor >= cursors.length) {
    return 0;
  }

  element.style.cursor = cursors[cursor];
  return 1;
});


EM_JS(int,
      puglBrowserInstallFullscreen,
      (const char* selector, uintptr_t token), {
  if (typeof document === 'undefined') {
    return 0;
  }

  const element = document.querySelector(UTF8ToString(selector));
  if (!element || element.__puglFullscreen) {
    return 0;
  }

  const changed = Module['_puglEmscriptenFullscreenChanged'];
  if (typeof changed !== 'function') {
    return 0;
  }

  const handler = () => {
    changed(token, document.fullscreenElement === element ? 1 : 0);
  };

  document.addEventListener('fullscreenchange', handler, false);
  element.__puglFullscreen = handler;
  return 1;
});

EM_JS(void, puglBrowserUninstallFullscreen, (const char* selector), {
  if (typeof document === 'undefined') {
    return;
  }

  const element = document.querySelector(UTF8ToString(selector));
  const handler = element ? element.__puglFullscreen : null;
  if (!element || !handler) {
    return;
  }

  document.removeEventListener('fullscreenchange', handler, false);
  delete element.__puglFullscreen;
});

EM_JS(int, puglBrowserSetFullscreen, (const char* selector, int fullscreen), {
  if (typeof document === 'undefined') {
    return 0;
  }

  const element = document.querySelector(UTF8ToString(selector));
  if (!element) {
    return 0;
  }

  if (fullscreen) {
    if (document.fullscreenElement === element) {
      return 1;
    }

    if (document.fullscreenElement) {
      return 0;
    }

    if (document.fullscreenEnabled === false ||
        typeof element.requestFullscreen !== 'function') {
      return -1;
    }

    try {
      const result = element.requestFullscreen();
      if (result && typeof result.catch === 'function') {
        result.catch(() => {});
      }
      return 1;
    } catch (_) {
      return 0;
    }
  }

  if (document.fullscreenElement !== element) {
    return 1;
  }

  if (typeof document.exitFullscreen !== 'function') {
    return -1;
  }

  try {
    const result = document.exitFullscreen();
    if (result && typeof result.catch === 'function') {
      result.catch(() => {});
    }
    return 1;
  } catch (_) {
    return 0;
  }
});

static PuglBrowserTimer*
puglFindBrowserTimer(PuglView* const view, const uintptr_t id)
{
  for (PuglBrowserTimer* timer = puglBrowserTimers; timer; timer = timer->next) {
    if (timer->view == view && timer->id == id) {
      return timer;
    }
  }

  return NULL;
}

static PuglBrowserPasteRequest*
puglFindBrowserPasteRequest(const uintptr_t token)
{
  for (PuglBrowserPasteRequest* request = puglBrowserPasteRequests; request;
       request = request->next) {
    if (request->token == token) {
      return request;
    }
  }

  return NULL;
}

static PuglBrowserPasteRequest*
puglFindBrowserPasteRequestForView(const PuglView* const view)
{
  for (PuglBrowserPasteRequest* request = puglBrowserPasteRequests; request;
       request = request->next) {
    if (request->view == view) {
      return request;
    }
  }

  return NULL;
}

static PuglBrowserDropRegistration*
puglFindBrowserDropRegistration(const PuglView* const view)
{
  for (PuglBrowserDropRegistration* registration = puglBrowserDropRegistrations;
       registration;
       registration = registration->next) {
    if (registration->view == view) {
      return registration;
    }
  }

  return NULL;
}

static PuglBrowserDropRegistration*
puglFindBrowserDropRegistrationByToken(const uintptr_t token)
{
  for (PuglBrowserDropRegistration* registration = puglBrowserDropRegistrations;
       registration;
       registration = registration->next) {
    if (registration->token == token) {
      return registration;
    }
  }

  return NULL;
}

static void
puglRemoveBrowserPasteRequest(PuglBrowserPasteRequest* const request)
{
  PuglBrowserPasteRequest** link = &puglBrowserPasteRequests;
  while (*link && *link != request) {
    link = &(*link)->next;
  }

  if (*link) {
    *link = request->next;
  }

  request->next = NULL;
}

static void
puglClearBrowserPasteRequests(PuglView* const view)
{
  PuglBrowserPasteRequest** link = &puglBrowserPasteRequests;
  while (*link) {
    PuglBrowserPasteRequest* const request = *link;
    if (request->view == view) {
      *link = request->next;
      free(request->data);
      request->data  = NULL;
      request->view  = NULL;
      request->token = 0U;
      free(request);
    } else {
      link = &request->next;
    }
  }
}

static void
puglBrowserTimerCallback(void* const data)
{
  PuglBrowserTimer* const timer = (PuglBrowserTimer*)data;
  PuglView* const         view  = timer ? timer->view : NULL;
  if (!view || !view->impl || !view->impl->id) {
    return;
  }

  PuglEvent event  = {0};
  event.timer.type = PUGL_TIMER;
  event.timer.id   = timer->id;
  (void)puglDispatchEvent(view, &event);
}

static void
puglClearBrowserTimers(PuglView* const view)
{
  PuglBrowserTimer** link = &puglBrowserTimers;
  while (*link) {
    PuglBrowserTimer* const timer = *link;
    if (timer->view == view) {
      *link = timer->next;
      emscripten_clear_interval(timer->intervalId);
      free(timer);
    } else {
      link = &timer->next;
    }
  }
}

static PuglStatus
puglInstallBrowserDrop(PuglView* const view)
{
  PuglBrowserDropRegistration* const registration =
    puglFindBrowserDropRegistration(view);
  if (!registration || registration->installed) {
    return PUGL_SUCCESS;
  }

  if (!view || !view->impl || !view->impl->id ||
      !puglBrowserInstallDrop(view->impl->canvasSelector, registration->token)) {
    return PUGL_REGISTRATION_FAILED;
  }

  registration->installed = true;
  return PUGL_SUCCESS;
}

static void
puglUninstallBrowserDrop(PuglView* const view)
{
  PuglBrowserDropRegistration* const registration =
    puglFindBrowserDropRegistration(view);
  if (!registration) {
    return;
  }

  if (registration->installed && view && view->impl && view->impl->id) {
    puglBrowserUninstallDrop(view->impl->canvasSelector);
  }

  registration->installed = false;
  registration->accepted  = false;
  free(registration->data);
  registration->data = NULL;
  registration->len  = 0U;

  if (puglBrowserDragView == view) {
    free(puglBrowserDragData);
    puglBrowserDragData = NULL;
    puglBrowserDragLen  = 0U;
    puglBrowserDragView = NULL;
  }
}

static void
puglFreeBrowserDropRegistration(PuglView* const view)
{
  puglUninstallBrowserDrop(view);

  PuglBrowserDropRegistration** link = &puglBrowserDropRegistrations;
  while (*link) {
    PuglBrowserDropRegistration* const registration = *link;
    if (registration->view == view) {
      *link = registration->next;
      registration->view = NULL;
      free(registration);
      return;
    }
    link = &registration->next;
  }
}

EMSCRIPTEN_KEEPALIVE PUGL_BROWSER_EXPORT uintptr_t
puglEmscriptenPasteBegin(const uintptr_t token, const size_t len)
{
  PuglBrowserPasteRequest* const request = puglFindBrowserPasteRequest(token);
  PuglView* const view = request ? request->view : NULL;
  if (!request || !view || !view->impl || !view->impl->id) {
    return 0U;
  }

  unsigned char* const data = (unsigned char*)malloc(len + 1U);
  if (!data) {
    return 0U;
  }

  free(request->data);
  request->data = data;
  request->len  = len;
  return (uintptr_t)data;
}

EMSCRIPTEN_KEEPALIVE PUGL_BROWSER_EXPORT int
puglEmscriptenPasteEnd(const uintptr_t token, const int success)
{
  PuglBrowserPasteRequest* const request = puglFindBrowserPasteRequest(token);
  if (!request) {
    return 0;
  }

  PuglView* const      view = request->view;
  unsigned char* const data = request->data;
  const size_t         len  = request->len;
  request->data              = NULL;
  request->view              = NULL;
  puglRemoveBrowserPasteRequest(request);
  free(request);

  if (!success || !data || !view || !view->impl || !view->impl->id) {
    free(data);
    return success ? 0 : 1;
  }

  data[len] = '\0';
  char* const newType = (char*)malloc(sizeof(puglBrowserTextType));
  if (!newType) {
    free(data);
    return 0;
  }

  memcpy(newType, puglBrowserTextType, sizeof(puglBrowserTextType));
  free(puglBrowserClipboard.type);
  free(puglBrowserClipboard.data);
  puglBrowserClipboard.type = newType;
  puglBrowserClipboard.data = data;
  puglBrowserClipboard.len  = len;

  PuglEvent event         = {0};
  event.offer.type        = PUGL_DATA_OFFER;
  event.offer.time        = puglGetTime(view->world);
  event.offer.x           = view->impl->pointerX;
  event.offer.y           = view->impl->pointerY;
  event.offer.clipboard   = PUGL_CLIPBOARD_GENERAL;

  puglBrowserOfferView    = view;
  puglBrowserOffer        = &event.offer;
  puglBrowserOfferHandled = false;
  const PuglStatus st     = puglDispatchEvent(view, &event);
  puglBrowserOfferView    = NULL;
  puglBrowserOffer        = NULL;
  puglBrowserOfferHandled = false;
  return st == PUGL_SUCCESS;
}

EMSCRIPTEN_KEEPALIVE PUGL_BROWSER_EXPORT int
puglEmscriptenDragOffer(const uintptr_t token, const int x, const int y)
{
  PuglBrowserDropRegistration* const registration =
    puglFindBrowserDropRegistrationByToken(token);
  PuglView* const view = registration ? registration->view : NULL;
  if (!registration || !view || !view->impl || !view->impl->id) {
    return 0;
  }

  registration->accepted = false;

  PuglEvent event         = {0};
  event.offer.type        = PUGL_DATA_OFFER;
  event.offer.time        = puglGetTime(view->world);
  event.offer.x           = puglClampCoord(x);
  event.offer.y           = puglClampCoord(y);
  event.offer.clipboard   = PUGL_CLIPBOARD_DRAG;

  puglBrowserOfferView    = view;
  puglBrowserOffer        = &event.offer;
  puglBrowserOfferHandled = false;
  const PuglStatus st     = puglDispatchEvent(view, &event);
  puglBrowserOfferView    = NULL;
  puglBrowserOffer        = NULL;
  puglBrowserOfferHandled = false;
  return st == PUGL_SUCCESS && registration->accepted;
}

EMSCRIPTEN_KEEPALIVE PUGL_BROWSER_EXPORT uintptr_t
puglEmscriptenDropBegin(const uintptr_t token,
                        const size_t    len,
                        const int       x,
                        const int       y)
{
  (void)x;
  (void)y;

  PuglBrowserDropRegistration* const registration =
    puglFindBrowserDropRegistrationByToken(token);
  PuglView* const view = registration ? registration->view : NULL;
  if (!registration || !registration->accepted || !view || !view->impl ||
      !view->impl->id) {
    return 0U;
  }

  unsigned char* const data = (unsigned char*)malloc(len + 1U);
  if (!data) {
    return 0U;
  }

  free(registration->data);
  registration->data = data;
  registration->len  = len;
  return (uintptr_t)data;
}

EMSCRIPTEN_KEEPALIVE PUGL_BROWSER_EXPORT int
puglEmscriptenDropEnd(const uintptr_t token,
                      const int       success,
                      const int       x,
                      const int       y)
{
  PuglBrowserDropRegistration* const registration =
    puglFindBrowserDropRegistrationByToken(token);
  if (!registration) {
    return 0;
  }

  PuglView* const      view = registration->view;
  unsigned char* const data = registration->data;
  const size_t         len  = registration->len;
  registration->data        = NULL;
  registration->len         = 0U;

  if (!success || !registration->accepted || !data || !view || !view->impl ||
      !view->impl->id) {
    free(data);
    registration->accepted = false;
    return success ? 0 : 1;
  }

  data[len] = '\0';
  free(puglBrowserDragData);
  puglBrowserDragData = data;
  puglBrowserDragLen  = len;
  puglBrowserDragView = view;
  registration->accepted = false;

  PuglEvent event      = {0};
  event.data.type      = PUGL_DATA;
  event.data.time      = puglGetTime(view->world);
  event.data.x         = puglClampCoord(x);
  event.data.y         = puglClampCoord(y);
  event.data.clipboard = PUGL_CLIPBOARD_DRAG;
  event.data.typeIndex = 0U;
  return puglDispatchEvent(view, &event) == PUGL_SUCCESS;
}

static PuglCoord
puglClampCoord(const int value)
{
  return (PuglCoord)(value < INT16_MIN   ? INT16_MIN
                     : value > INT16_MAX ? INT16_MAX
                                         : value);
}

static bool
puglCreateDomView(const PuglView* const view,
                  const PuglPoint       position,
                  const PuglArea        size)
{
  char script[1280] = {0};
  snprintf(script,
           sizeof(script),
           "(()=>{if(typeof document==='undefined'||!document.body)return 0;"
           "const id='pugl-view-%" PRIuPTR "';"
           "if(document.getElementById(id))return 0;"
           "const p='%" PRIuPTR "';"
           "const host=p!=='0'?document.querySelector('[data-pugl-native-view=\"'+p+'\"]'):document.body;"
           "if(!host)return 0;"
           "const e=document.createElement('canvas');"
           "e.id=id;e.dataset.puglView='%" PRIuPTR "';e.tabIndex=0;"
           "e.style.boxSizing='border-box';e.style.display='none';"
           "const r=(typeof window!=='undefined'&&window.devicePixelRatio>0)"
           "?window.devicePixelRatio:1;"
           "e.style.position='absolute';e.style.left=(%d/r)+'px';"
           "e.style.top=(%d/r)+'px';"
           "e.style.width=(%u/r)+'px';e.style.height=(%u/r)+'px';"
           "e.style.outline='none';"
           "if(%d){e.style.resize='both';e.style.overflow='hidden';}"
           "e.width=Math.max(1,%u);"
           "e.height=Math.max(1,%u);"
           "host.appendChild(e);return 1;})()",
           view->impl->id,
           (uintptr_t)view->parent,
           view->impl->id,
           position.x,
           position.y,
           size.width,
           size.height,
           view->hints[PUGL_RESIZABLE] == PUGL_TRUE,
           size.width,
           size.height);
  return emscripten_run_script_int(script) != 0;
}

static void
puglDestroyDomView(const uintptr_t id)
{
  char script[256] = {0};
  snprintf(script,
           sizeof(script),
           "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
           "');if(e)e.remove();})()",
           id);
  emscripten_run_script(script);
}

static void
puglSetDomVisible(const uintptr_t id, const bool visible)
{
  char script[256] = {0};
  snprintf(script,
           sizeof(script),
           "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
           "');if(e)e.style.display='%s';})()",
           id,
           visible ? "block" : "none");
  emscripten_run_script(script);
}

static void
puglSetDomGeometry(const PuglView* const view,
                   const PuglPoint       position,
                   const unsigned        width,
                   const unsigned        height)
{
  char script[768] = {0};
  snprintf(script,
           sizeof(script),
           "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
           "');if(!e)return;"
           "const r=(typeof window!=='undefined'&&window.devicePixelRatio>0)"
           "?window.devicePixelRatio:1;"
           "e.style.left=(%d/r)+'px';e.style.top=(%d/r)+'px';"
           "e.style.width=(%u/r)+'px';e.style.height=(%u/r)+'px';"
           "e.width=Math.max(1,%u);"
           "e.height=Math.max(1,%u);})()",
           view->impl->id,
           position.x,
           position.y,
           width,
           height,
           width,
           height);
  emscripten_run_script(script);
}

static bool
puglSetDomSizeConstraint(const PuglView* const view,
                         const PuglSizeHint    hint,
                         const PuglArea        area)
{
  const char* const prefix = hint == PUGL_MIN_SIZE ? "min" : "max";
  char              script[512] = {0};

  if (puglIsValidArea(area)) {
    snprintf(script,
             sizeof(script),
             "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
             "');if(!e)return 0;"
             "const r=(typeof window!=='undefined'&&window.devicePixelRatio>0)"
             "?window.devicePixelRatio:1;"
             "e.style.%sWidth=(%u/r)+'px';"
             "e.style.%sHeight=(%u/r)+'px';return 1;})()",
             view->impl->id,
             prefix,
             area.width,
             prefix,
             area.height);
  } else {
    snprintf(script,
             sizeof(script),
             "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
             "');if(!e)return 0;e.style.%sWidth='';"
             "e.style.%sHeight='';return 1;})()",
             view->impl->id,
             prefix,
             prefix);
  }

  return emscripten_run_script_int(script) != 0;
}

static bool
puglSetDomAspectRatio(const PuglView* const view, const PuglArea area)
{
  char script[512] = {0};

  if (puglIsValidArea(area)) {
    snprintf(script,
             sizeof(script),
             "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
             "');if(!e)return 0;e.style.aspectRatio='%u / %u';return 1;})()",
             view->impl->id,
             area.width,
             area.height);
  } else {
    snprintf(script,
             sizeof(script),
             "(()=>{const e=document.getElementById('pugl-view-%" PRIuPTR
             "');if(!e)return 0;e.style.aspectRatio='';return 1;})()",
             view->impl->id);
  }

  return emscripten_run_script_int(script) != 0;
}

static int
puglGetBrowserDimension(const char* const name)
{
  char script[128] = {0};
  snprintf(script,
           sizeof(script),
           "typeof window==='undefined'?0:"
           "Math.round(window.%s*(window.devicePixelRatio>0?"
           "window.devicePixelRatio:1)/2)",
           name);
  return emscripten_run_script_int(script);
}

static PuglStatus
puglDispatchConfigure(PuglView* const view, const PuglViewStyleFlags style)
{
  const PuglArea  size  = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  const PuglPoint point = puglGetInitialPosition(view, size);
  PuglEvent       event = {0};

  event.configure.type   = PUGL_CONFIGURE;
  event.configure.flags  = 0U;
  event.configure.x      = point.x;
  event.configure.y      = point.y;
  event.configure.width  = size.width;
  event.configure.height = size.height;
  event.configure.scale  = puglGetScaleFactor(view);
  event.configure.style  = style;

  return puglDispatchEvent(view, &event);
}

static PuglStatus
puglDispatchStyleConfigure(PuglView* const view,
                           const PuglViewStyleFlags style)
{
  PuglEvent event = {0};
  if (view->lastConfigure.type == PUGL_CONFIGURE) {
    event.configure = view->lastConfigure;
  } else {
    const PuglArea  size  = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
    const PuglPoint point = puglGetInitialPosition(view, size);
    event.configure.x      = point.x;
    event.configure.y      = point.y;
    event.configure.width  = size.width;
    event.configure.height = size.height;
  }

  event.configure.type  = PUGL_CONFIGURE;
  event.configure.flags = 0U;
  event.configure.scale = puglGetScaleFactor(view);
  event.configure.style = style;
  return puglDispatchEvent(view, &event);
}

EMSCRIPTEN_KEEPALIVE PUGL_BROWSER_EXPORT void
puglEmscriptenFullscreenChanged(const uintptr_t token, const int fullscreen)
{
  PuglView* const view = (PuglView*)token;
  if (!view || !view->impl || !view->impl->id) {
    return;
  }

  const PuglViewStyleFlags oldStyle =
    view->lastConfigure.type == PUGL_CONFIGURE
      ? view->lastConfigure.style
      : (view->impl->mapped ? PUGL_VIEW_STYLE_MAPPED
                            : PUGL_VIEW_STYLE_HIDDEN);
  const PuglViewStyleFlags newStyle =
    fullscreen ? oldStyle | PUGL_VIEW_STYLE_FULLSCREEN
               : oldStyle & ~PUGL_VIEW_STYLE_FULLSCREEN;
  if (newStyle != oldStyle) {
    (void)puglDispatchStyleConfigure(view, newStyle);
  }
}

static void
puglMergeExpose(PuglExposeEvent* const       pending,
                const PuglExposeEvent* const event)
{
  if (pending->type != PUGL_EXPOSE) {
    *pending = *event;
    return;
  }

  const int left   = event->x < pending->x ? event->x : pending->x;
  const int top    = event->y < pending->y ? event->y : pending->y;
  const int right0 = pending->x + pending->width;
  const int right1 = event->x + event->width;
  const int bottom0 = pending->y + pending->height;
  const int bottom1 = event->y + event->height;
  const int right  = right1 > right0 ? right1 : right0;
  const int bottom = bottom1 > bottom0 ? bottom1 : bottom0;

  pending->x      = (PuglCoord)left;
  pending->y      = (PuglCoord)top;
  pending->width  = (PuglSpan)(right - left);
  pending->height = (PuglSpan)(bottom - top);
}

PuglWorldInternals*
puglAllocWorldInternals(void)
{
  return (PuglWorldInternals*)calloc(1U, sizeof(PuglWorldInternals));
}

PuglStatus
puglInitWorldInternals(PuglWorld* const world, const PuglWorldFlags flags)
{
  (void)flags;

  PuglWorldInternals* const impl = world->impl;

  impl->nextViewId  = 1U;
  impl->scaleFactor = emscripten_get_device_pixel_ratio();
  if (impl->scaleFactor <= 0.0) {
    impl->scaleFactor = 1.0;
  }

  return PUGL_SUCCESS;
}

void
puglFreeWorldInternals(PuglWorld* const world)
{
  if (world) {
    free(world->impl);
  }
}

void*
puglGetNativeWorld(PuglWorld* const world)
{
  return world ? world->impl : NULL;
}

uint32_t
puglGetKeyCharacter(PuglWorld* const world,
                    const uint32_t   keycode,
                    const PuglMods   mods)
{
  (void)world;
  (void)keycode;
  (void)mods;

  // The platform only gives the characters of the keys that are pressed
  return 0U;
}

double
puglGetWorldScaleFactor(const PuglWorld* const world,
                        const PuglNativeView   parent,
                        const PuglPoint        position)
{
  (void)parent;
  (void)position;

  // The device pixel ratio is the same for every element in a document
  const double ratio = emscripten_get_device_pixel_ratio();
  return ratio > 0.0 ? ratio : world->impl->scaleFactor;
}

PuglInternals*
puglInitViewInternals(PuglWorld* const world)
{
  (void)world;
  return (PuglInternals*)calloc(1U, sizeof(PuglInternals));
}

void
puglFreeViewInternals(PuglView* const view)
{
  if (view && view->impl) {
    if (view->impl->id) {
      (void)puglUnrealize(view);
    }

    puglClearBrowserTimers(view);
    puglClearBrowserPasteRequests(view);
    puglFreeBrowserDropRegistration(view);
    puglEmscriptenFreeInput(view);
    free(view->impl);
  }
}

int
puglFetchViewHint(const PuglView* const view, const PuglViewHint hint)
{
  (void)view;
  (void)hint;
  return PUGL_DONT_CARE;
}

PuglPoint
puglGetAncestorCenter(const PuglView* const view)
{
  (void)view;
  const PuglPoint center = {
    puglClampCoord(puglGetBrowserDimension("innerWidth")),
    puglClampCoord(puglGetBrowserDimension("innerHeight"))};
  return center;
}

PuglStatus
puglApplySizeHint(PuglView* const view, const PuglSizeHint hint)
{
  if (!view || !view->impl) {
    return PUGL_BAD_PARAMETER;
  }

  if (hint == PUGL_MIN_ASPECT || hint == PUGL_MAX_ASPECT) {
    return PUGL_UNSUPPORTED;
  }

  if (hint != PUGL_MIN_SIZE && hint != PUGL_MAX_SIZE &&
      hint != PUGL_FIXED_ASPECT) {
    return PUGL_SUCCESS;
  }

  if (!view->impl->id) {
    return PUGL_SUCCESS;
  }

  if (hint == PUGL_FIXED_ASPECT) {
    return puglSetDomAspectRatio(view, view->sizeHints[hint]) ? PUGL_SUCCESS
                                                              : PUGL_FAILURE;
  }

  return puglSetDomSizeConstraint(view, hint, view->sizeHints[hint])
           ? PUGL_SUCCESS
           : PUGL_FAILURE;
}

PuglStatus
puglRealize(PuglView* const view)
{
  PuglInternals* const impl = view ? view->impl : NULL;
  if (!impl || impl->id) {
    return PUGL_FAILURE;
  }

  PuglStatus st = puglPreRealize(view);
  if (st) {
    return st;
  }

  if ((st = view->backend->attach(view))) {
    view->backend->detach(view);
    return st;
  }

  const PuglArea  size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  const PuglPoint pos  = puglGetInitialPosition(view, size);

  impl->id = puglNextDomViewId++;
  if (!impl->id) {
    impl->id = puglNextDomViewId++;
  }

  snprintf(impl->canvasSelector,
           sizeof(impl->canvasSelector),
           "#pugl-view-%" PRIuPTR,
           impl->id);

  if (!puglCreateDomView(view, pos, size)) {
    view->backend->detach(view);
    impl->id = 0U;
    return PUGL_REALIZE_FAILED;
  }

  if ((st = puglApplySizeHint(view, PUGL_MIN_SIZE)) ||
      (st = puglApplySizeHint(view, PUGL_MAX_SIZE)) ||
      (st = puglApplySizeHint(view, PUGL_FIXED_ASPECT))) {
    view->backend->detach(view);
    puglDestroyDomView(impl->id);
    impl->id = 0U;
    return st;
  }

  if ((st = view->backend->create(view))) {
    view->backend->detach(view);
    puglDestroyDomView(impl->id);
    impl->id = 0U;
    return st;
  }

  if ((st = puglEmscriptenRegisterInput(view))) {
    view->backend->destroy(view);
    view->backend->detach(view);
    puglDestroyDomView(impl->id);
    impl->id = 0U;
    return st;
  }

  if (!puglBrowserInstallFullscreen(impl->canvasSelector, (uintptr_t)view)) {
    puglEmscriptenUnregisterInput(view);
    view->backend->destroy(view);
    view->backend->detach(view);
    puglDestroyDomView(impl->id);
    impl->id = 0U;
    return PUGL_REGISTRATION_FAILED;
  }

  if ((st = puglInstallBrowserDrop(view))) {
    puglBrowserUninstallFullscreen(impl->canvasSelector);
    puglEmscriptenUnregisterInput(view);
    view->backend->destroy(view);
    view->backend->detach(view);
    puglDestroyDomView(impl->id);
    impl->id = 0U;
    return st;
  }

  st = puglDispatchSimpleEvent(view, PUGL_REALIZE);
  if (st) {
    puglUninstallBrowserDrop(view);
    puglBrowserUninstallFullscreen(impl->canvasSelector);
    puglEmscriptenUnregisterInput(view);
    view->backend->destroy(view);
    view->backend->detach(view);
    puglDestroyDomView(impl->id);
    impl->id = 0U;
  }

  return st;
}

PuglStatus
puglUnrealize(PuglView* const view)
{
  PuglInternals* const impl = view ? view->impl : NULL;
  if (!impl || !impl->id) {
    return PUGL_FAILURE;
  }

  const uintptr_t id = impl->id;
  const PuglStatus st = puglDispatchSimpleEvent(view, PUGL_UNREALIZE);
  puglClearBrowserTimers(view);
  puglClearBrowserPasteRequests(view);
  puglUninstallBrowserDrop(view);
  puglBrowserUninstallFullscreen(impl->canvasSelector);
  puglEmscriptenUnregisterInput(view);
  view->backend->destroy(view);
  view->backend->detach(view);
  puglDestroyDomView(id);

  impl->id                = 0U;
  impl->mapped            = false;
  impl->canvasSelector[0] = '\0';
  memset(&impl->pendingExpose, 0, sizeof(impl->pendingExpose));
  memset(&view->lastConfigure, 0, sizeof(view->lastConfigure));
  return st;
}

PuglStatus
puglShow(PuglView* const view, const PuglShowCommand command)
{
  PuglInternals* const impl = view ? view->impl : NULL;
  if (!impl) {
    return PUGL_BAD_PARAMETER;
  }

  PuglStatus st = impl->id ? PUGL_SUCCESS : puglRealize(view);
  if (st) {
    return st;
  }

  if (!impl->mapped) {
    impl->mapped = true;
    puglSetDomVisible(impl->id, true);
    st = puglDispatchConfigure(view, PUGL_VIEW_STYLE_MAPPED);
    if (!st) {
      st = puglObscureView(view);
    }
  }

  if (st) {
    return st;
  }

  return command == PUGL_SHOW_PASSIVE ? PUGL_SUCCESS : PUGL_FAILURE;
}

PuglStatus
puglHide(PuglView* const view)
{
  PuglInternals* const impl = view ? view->impl : NULL;
  if (!impl || !impl->id) {
    return PUGL_FAILURE;
  }

  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  if (impl->mapped) {
    if (puglGetViewStyle(view) & PUGL_VIEW_STYLE_FULLSCREEN) {
      const int fullscreenStatus =
        puglBrowserSetFullscreen(impl->canvasSelector, 0);
      if (fullscreenStatus <= 0) {
        return fullscreenStatus < 0 ? PUGL_UNSUPPORTED : PUGL_FAILURE;
      }
    }

    impl->mapped = false;
    puglSetDomVisible(impl->id, false);
    return puglDispatchConfigure(view, PUGL_VIEW_STYLE_HIDDEN);
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetViewStyle(PuglView* const view, const PuglViewStyleFlags flags)
{
  const PuglViewStyleFlags supported = PUGL_VIEW_STYLE_MAPPED |
                                       PUGL_VIEW_STYLE_HIDDEN |
                                       PUGL_VIEW_STYLE_FULLSCREEN;

  if (!view || !view->impl) {
    return PUGL_BAD_PARAMETER;
  }

  if (flags & ~supported) {
    return PUGL_UNSUPPORTED;
  }

  if ((flags & PUGL_VIEW_STYLE_HIDDEN) &&
      (flags & PUGL_VIEW_STYLE_FULLSCREEN)) {
    return PUGL_BAD_PARAMETER;
  }

  PuglStatus st = PUGL_SUCCESS;
  if (flags & PUGL_VIEW_STYLE_HIDDEN) {
    st = puglHide(view);
  } else if (flags &
             (PUGL_VIEW_STYLE_MAPPED | PUGL_VIEW_STYLE_FULLSCREEN)) {
    st = puglShow(view, PUGL_SHOW_PASSIVE);
  }

  if (st) {
    return st;
  }

  const bool wantFullscreen =
    (flags & PUGL_VIEW_STYLE_FULLSCREEN) != 0U;
  const bool haveFullscreen =
    (puglGetViewStyle(view) & PUGL_VIEW_STYLE_FULLSCREEN) != 0U;
  if (wantFullscreen == haveFullscreen) {
    return PUGL_SUCCESS;
  }

  if (!view->impl->id) {
    return PUGL_FAILURE;
  }

  const int result = puglBrowserSetFullscreen(
    view->impl->canvasSelector, wantFullscreen ? 1 : 0);
  return result > 0 ? PUGL_SUCCESS
         : result < 0 ? PUGL_UNSUPPORTED
                      : PUGL_FAILURE;
}

PuglStatus
puglGrabFocus(PuglView* const view)
{
  return puglEmscriptenGrabFocus(view);
}

bool
puglHasFocus(const PuglView* const view)
{
  return puglEmscriptenHasFocus(view);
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


PuglStatus
puglStartTimer(PuglView* const view, const uintptr_t id, const double timeout)
{
  if (!view || !view->impl || !view->impl->id || timeout <= 0.0) {
    return PUGL_BAD_PARAMETER;
  }

  PuglBrowserTimer* timer = puglFindBrowserTimer(view, id);
  if (timer) {
    const long intervalId =
      emscripten_set_interval(puglBrowserTimerCallback, timeout * 1000.0, timer);
    if (intervalId <= 0) {
      return PUGL_UNKNOWN_ERROR;
    }

    emscripten_clear_interval(timer->intervalId);
    timer->intervalId = intervalId;
    return PUGL_SUCCESS;
  }

  timer = (PuglBrowserTimer*)calloc(1U, sizeof(PuglBrowserTimer));
  if (!timer) {
    return PUGL_NO_MEMORY;
  }

  timer->view = view;
  timer->id   = id;

  const long intervalId =
    emscripten_set_interval(puglBrowserTimerCallback, timeout * 1000.0, timer);
  if (intervalId <= 0) {
    free(timer);
    return PUGL_UNKNOWN_ERROR;
  }

  timer->intervalId = intervalId;
  timer->next       = puglBrowserTimers;
  puglBrowserTimers = timer;
  return PUGL_SUCCESS;
}

PuglStatus
puglStopTimer(PuglView* const view, const uintptr_t id)
{
  if (!view) {
    return PUGL_BAD_PARAMETER;
  }

  PuglBrowserTimer** link = &puglBrowserTimers;
  while (*link) {
    PuglBrowserTimer* const timer = *link;
    if (timer->view == view && timer->id == id) {
      *link = timer->next;
      emscripten_clear_interval(timer->intervalId);
      free(timer);
      return PUGL_SUCCESS;
    }
    link = &timer->next;
  }

  return PUGL_FAILURE;
}

PuglStatus
puglSendEvent(PuglView* const view, const PuglEvent* const event)
{
  if (!view || !event || !view->impl->id) {
    return PUGL_BAD_PARAMETER;
  }

  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  if (event->type == PUGL_CLIENT) {
    return puglDispatchEvent(view, event);
  }

  if (event->type == PUGL_EXPOSE) {
    return puglObscureRegion(view,
                             event->expose.x,
                             event->expose.y,
                             event->expose.width,
                             event->expose.height);
  }

  return PUGL_UNSUPPORTED;
}

static bool
puglIsExposable(const PuglView* const view)
{
  return view && view->impl->id && view->impl->mapped;
}

/// Expose the pending damage of a view (in the EXPOSING world state)
static PuglStatus
puglExposeView(PuglView* const view)
{
  PuglInternals* const impl = view->impl;

  if (view->hints[PUGL_CONTINUOUS]) {
    const PuglArea        size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
    const PuglExposeEvent all  = {
      PUGL_EXPOSE, 0U, 0, 0, size.width, size.height};

    puglMergeExpose(&impl->pendingExpose.expose, &all);
  }

  if (impl->pendingExpose.type != PUGL_EXPOSE ||
      view->stage != PUGL_VIEW_STAGE_CONFIGURED) {
    return PUGL_SUCCESS;
  }

  const PuglStatus blankSt = puglDispatchSimpleEvent(view, PUGL_BLANK);
  if (view->stage != PUGL_VIEW_STAGE_BLANKED) {
    return blankSt; // Failed to enter the drawing context, keep the damage
  }

  // The browser tracks no damage region, so there is only one damage rectangle
  const PuglExposeEvent bounds = impl->pendingExpose.expose;
  const PuglEvent       damage = {.damage = {PUGL_DAMAGE,
                                             0U,
                                             bounds.x,
                                             bounds.y,
                                             bounds.width,
                                             bounds.height}};

  memset(&impl->pendingExpose, 0, sizeof(impl->pendingExpose));
  puglDispatchEvent(view, &damage);

  // Dispatch expose for the bounding box of all damage
  const PuglEvent expose = {.expose = bounds};
  puglDispatchEvent(view, &expose);

  const PuglStatus flushSt = puglDispatchSimpleEvent(view, PUGL_FLUSH);
  return blankSt ? blankSt : flushSt;
}

PuglStatus
puglUpdateWorld(PuglWorld* const world, const double timeout)
{
  (void)timeout; // Never block the browser main thread

  // Send update events so the application can trigger redraws
  for (size_t i = 0U; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];
    if (puglIsExposable(view)) {
      puglDispatchSimpleEvent(view, PUGL_UPDATE);
    }
  }

  // Expose any dirty views
  PuglStatus           st       = PUGL_SUCCESS;
  const PuglWorldState oldState = world->state;
  world->state                  = PUGL_WORLD_EXPOSING;
  for (size_t i = 0U; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];
    if (puglIsExposable(view)) {
      const PuglStatus viewSt = puglExposeView(view);
      st                      = st ? st : viewSt;
    }
  }

  world->state = oldState;
  return st;
}

PuglNanoseconds
puglGetNanoseconds(const PuglWorld* const world)
{
  (void)world;

  // Monotonic milliseconds since the page's time origin (performance.now())
  return (PuglNanoseconds)(emscripten_get_now() * 1e6);
}

double
puglGetTime(const PuglWorld* const world)
{
  const double now = (double)puglGetNanoseconds(world) / 1e9;
  return world ? now - world->startTime : now;
}

PuglStatus
puglObscureView(PuglView* const view)
{
  if (!view) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  return puglObscureRegion(view, 0, 0, size.width, size.height);
}

PuglStatus
puglObscureRegion(PuglView* const view,
                  const int       x,
                  const int       y,
                  const unsigned  width,
                  const unsigned  height)
{
  if (!view) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglStatus st = puglPreObscureRegion(view, x, y, width, height);
  if (st) {
    return st;
  }

  if (!view->impl->id || !puglIsValidPosition(x, y) ||
      !puglIsValidSize(width, height)) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglArea area = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
  const int64_t left64 = x < 0 ? 0 : x;
  const int64_t top64 = y < 0 ? 0 : y;
  const int64_t right64 = (int64_t)x + (int64_t)width;
  const int64_t bottom64 = (int64_t)y + (int64_t)height;
  const int64_t right = right64 < 0
                          ? 0
                          : right64 > area.width ? area.width : right64;
  const int64_t bottom = bottom64 < 0
                           ? 0
                           : bottom64 > area.height ? area.height : bottom64;

  if (left64 >= right || top64 >= bottom) {
    return PUGL_SUCCESS;
  }

  const PuglExposeEvent event = {
    PUGL_EXPOSE,
    0U,
    (PuglCoord)left64,
    (PuglCoord)top64,
    (PuglSpan)(right - left64),
    (PuglSpan)(bottom - top64),
  };

  puglMergeExpose(&view->impl->pendingExpose.expose, &event);
  return PUGL_SUCCESS;
}

PuglNativeView
puglGetNativeView(const PuglView* const view)
{
  return view && view->impl ? (PuglNativeView)view->impl->id : 0U;
}

PuglStatus
puglApplyViewString(PuglView* const      view,
                    const PuglStringHint key,
                    const char* const    value)
{
  (void)view;

  switch (key) {
  case PUGL_APPLICATION_NAME:
  case PUGL_CLASS_NAME:
    return PUGL_UNSUPPORTED;
  case PUGL_WINDOW_TITLE:
    emscripten_set_window_title((char*)(value ? value : ""));
    return PUGL_SUCCESS;
  }

  return PUGL_UNSUPPORTED;
}

double
puglGetScaleFactor(const PuglView* const view)
{
  return puglGetWorldScaleFactor(view->world, view->parent, (PuglPoint){0, 0});
}

PuglStatus
puglSetWindowPosition(PuglView* const view, const int x, const int y)
{
  (void)view;
  (void)x;
  (void)y;
  return PUGL_UNSUPPORTED;
}

PuglStatus
puglSetWindowSize(PuglView* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  if (!view || !view->impl->id || !puglIsValidSize(width, height)) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglPoint position =
    view->lastConfigure.type == PUGL_CONFIGURE
      ? (PuglPoint){view->lastConfigure.x, view->lastConfigure.y}
      : puglGetInitialPosition(
          view, (PuglArea){(PuglSpan)width, (PuglSpan)height});

  puglSetDomGeometry(view, position, width, height);

  if (view->lastConfigure.type == PUGL_CONFIGURE) {
    PuglEvent event         = {0};
    event.configure        = view->lastConfigure;
    event.configure.width  = (PuglSpan)width;
    event.configure.height = (PuglSpan)height;
    event.configure.scale  = puglGetScaleFactor(view);
    const PuglStatus st    = puglDispatchEvent(view, &event);
    return st ? st : puglObscureView(view);
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetTransientParent(PuglView* const view, const PuglNativeView parent)
{
  if (!view) {
    return PUGL_BAD_PARAMETER;
  }

  if (view->parent) {
    return PUGL_FAILURE;
  }

  if (parent) {
    return PUGL_UNSUPPORTED;
  }

  view->transientParent = 0U;
  return PUGL_SUCCESS;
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
  if (!view || !offer || !view->impl || !view->impl->id ||
      !puglIsValidPosition(regionX, regionY) ||
      !puglIsValidSize(regionWidth, regionHeight) ||
      action > PUGL_DATA_ACTION_PRIVATE || typeIndex != 0U ||
      (offer->clipboard != PUGL_CLIPBOARD_GENERAL &&
       offer->clipboard != PUGL_CLIPBOARD_DRAG)) {
    return PUGL_BAD_PARAMETER;
  }

  if (view != puglBrowserOfferView || offer != puglBrowserOffer ||
      puglBrowserOfferHandled) {
    return PUGL_BAD_CALL;
  }

  if (offer->clipboard == PUGL_CLIPBOARD_DRAG) {
    if (action != PUGL_DATA_ACTION_COPY) {
      return PUGL_UNSUPPORTED;
    }

    PuglBrowserDropRegistration* const registration =
      puglFindBrowserDropRegistration(view);
    if (!registration) {
      return PUGL_BAD_CALL;
    }

    puglBrowserOfferHandled = true;
    registration->accepted = true;
    return PUGL_SUCCESS;
  }

  if (!puglBrowserClipboard.type) {
    return PUGL_BAD_CALL;
  }

  puglBrowserOfferHandled = true;
  PuglEvent event         = {0};
  event.data.type         = PUGL_DATA;
  event.data.time         = offer->time;
  event.data.x            = offer->x;
  event.data.y            = offer->y;
  event.data.clipboard    = offer->clipboard;
  event.data.typeIndex    = typeIndex;
  return puglDispatchEvent(view, &event);
}

PuglStatus
puglRejectOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const offer,
                const int                       regionX,
                const int                       regionY,
                const unsigned                  regionWidth,
                const unsigned                  regionHeight)
{
  if (!view || !offer || !view->impl || !view->impl->id ||
      !puglIsValidPosition(regionX, regionY) ||
      !puglIsValidSize(regionWidth, regionHeight) ||
      (offer->clipboard != PUGL_CLIPBOARD_GENERAL &&
       offer->clipboard != PUGL_CLIPBOARD_DRAG)) {
    return PUGL_BAD_PARAMETER;
  }

  if (view != puglBrowserOfferView || offer != puglBrowserOffer ||
      puglBrowserOfferHandled) {
    return PUGL_BAD_CALL;
  }

  puglBrowserOfferHandled = true;
  if (offer->clipboard == PUGL_CLIPBOARD_DRAG) {
    PuglBrowserDropRegistration* const registration =
      puglFindBrowserDropRegistration(view);
    if (registration) {
      registration->accepted = false;
    }
  }
  return PUGL_SUCCESS;
}

PuglStatus
puglPaste(PuglView* const view)
{
  if (!view || !view->impl || !view->impl->id) {
    return PUGL_BAD_PARAMETER;
  }

  if (puglFindBrowserPasteRequestForView(view)) {
    return PUGL_FAILURE;
  }

  PuglBrowserPasteRequest* const request =
    (PuglBrowserPasteRequest*)calloc(1U, sizeof(PuglBrowserPasteRequest));
  if (!request) {
    return PUGL_NO_MEMORY;
  }

  uintptr_t token = puglNextPasteToken++;
  if (!token) {
    token = puglNextPasteToken++;
  }

  request->view  = view;
  request->token = token;
  request->next  = puglBrowserPasteRequests;
  puglBrowserPasteRequests = request;

  if (!puglBrowserReadClipboardText(token)) {
    puglRemoveBrowserPasteRequest(request);
    free(request);
    return PUGL_UNSUPPORTED;
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglRegisterDropType(PuglView* const view, const char* const type)
{
  if (!view || !view->impl) {
    return PUGL_BAD_PARAMETER;
  }

  const char* const normalizedType = type ? type : puglBrowserTextType;
  if (strcmp(normalizedType, puglBrowserTextType)) {
    return PUGL_UNSUPPORTED;
  }

  if (puglFindBrowserDropRegistration(view)) {
    return PUGL_SUCCESS;
  }

  PuglBrowserDropRegistration* const registration =
    (PuglBrowserDropRegistration*)calloc(1U,
                                         sizeof(PuglBrowserDropRegistration));
  if (!registration) {
    return PUGL_NO_MEMORY;
  }

  uintptr_t token = puglNextDropToken++;
  if (!token) {
    token = puglNextDropToken++;
  }

  registration->view  = view;
  registration->token = token;
  registration->next  = puglBrowserDropRegistrations;
  puglBrowserDropRegistrations = registration;

  if (view->impl->id) {
    const PuglStatus st = puglInstallBrowserDrop(view);
    if (st) {
      puglFreeBrowserDropRegistration(view);
      return st;
    }
  }

  return PUGL_SUCCESS;
}

uint32_t
puglGetNumClipboardTypes(const PuglView* const view,
                         const PuglClipboard   clipboard)
{
  if (clipboard == PUGL_CLIPBOARD_GENERAL) {
    return puglBrowserClipboard.type ? 1U : 0U;
  }

  return clipboard == PUGL_CLIPBOARD_DRAG && view == puglBrowserOfferView &&
             puglBrowserOffer &&
             puglBrowserOffer->clipboard == PUGL_CLIPBOARD_DRAG
           ? 1U
           : 0U;
}

const char*
puglGetClipboardType(const PuglView* const view,
                     const PuglClipboard   clipboard,
                     const uint32_t        typeIndex)
{
  if (typeIndex != 0U) {
    return NULL;
  }

  if (clipboard == PUGL_CLIPBOARD_GENERAL) {
    return puglBrowserClipboard.type;
  }

  return clipboard == PUGL_CLIPBOARD_DRAG && view == puglBrowserOfferView &&
             puglBrowserOffer &&
             puglBrowserOffer->clipboard == PUGL_CLIPBOARD_DRAG
           ? puglBrowserTextType
           : NULL;
}

PuglStatus
puglSetClipboard(PuglView* const     view,
                 const PuglClipboard clipboard,
                 const char* const   type,
                 const void* const   data,
                 const size_t        len)
{
  if (!view || !view->impl || !view->impl->id || (!data && len)) {
    return PUGL_BAD_PARAMETER;
  }

  const char* const normalizedType = type ? type : puglBrowserTextType;
  if (clipboard != PUGL_CLIPBOARD_GENERAL ||
      strcmp(normalizedType, puglBrowserTextType)) {
    return PUGL_UNSUPPORTED;
  }

  const size_t typeLen = strlen(normalizedType);
  char* const newType = (char*)malloc(typeLen + 1U);
  unsigned char* const newData = (unsigned char*)malloc(len + 1U);
  if (!newType || !newData) {
    free(newType);
    free(newData);
    return PUGL_NO_MEMORY;
  }

  memcpy(newType, normalizedType, typeLen + 1U);
  if (len) {
    memcpy(newData, data, len);
  }
  newData[len] = '\0';

  if (!puglBrowserWriteClipboardText((const char*)newData)) {
    free(newType);
    free(newData);
    return PUGL_UNSUPPORTED;
  }

  free(puglBrowserClipboard.type);
  free(puglBrowserClipboard.data);
  puglBrowserClipboard.type = newType;
  puglBrowserClipboard.data = newData;
  puglBrowserClipboard.len  = len;
  return PUGL_SUCCESS;
}

const void*
puglGetClipboard(PuglView* const     view,
                 const PuglClipboard clipboard,
                 const uint32_t      typeIndex,
                 size_t* const       len)
{
  if (len) {
    *len = 0U;
  }

  if (typeIndex != 0U) {
    return NULL;
  }

  if (clipboard == PUGL_CLIPBOARD_GENERAL) {
    if (!puglBrowserClipboard.data) {
      return NULL;
    }

    if (len) {
      *len = puglBrowserClipboard.len;
    }
    return puglBrowserClipboard.data;
  }

  if (clipboard != PUGL_CLIPBOARD_DRAG || puglBrowserDragView != view ||
      !puglBrowserDragData) {
    return NULL;
  }

  if (len) {
    *len = puglBrowserDragLen;
  }
  return puglBrowserDragData;
}

PuglStatus
puglSetCursor(PuglView* const view, const PuglCursor cursor)
{
  if (!view || !view->impl || (unsigned)cursor >= PUGL_NUM_CURSORS) {
    return PUGL_BAD_PARAMETER;
  }

  if (!view->impl->id) {
    return PUGL_FAILURE;
  }

  return puglBrowserSetCursor(view->impl->canvasSelector, (int)cursor)
           ? PUGL_SUCCESS
           : PUGL_FAILURE;
}
