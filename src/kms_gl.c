// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  OpenGL backend for the KMS platform: GBM, EGL, and OpenGL ES (or desktop
  OpenGL where the driver supports it).

  GBM allocates the display buffers, EGL renders into them, and each finished
  frame is shown with a page flip.  When the display is rotated, the view draws
  into a framebuffer object of the logical size, which is bound in place of the
  default framebuffer, and a final pass copies it, rotated, onto the display.
*/

#define EGL_NO_X11
#define PUGL_NO_INCLUDE_GL_H

#include "attributes.h"
#include "kms.h"
#include "stub.h"
#include "types.h"

#include <pugl/gl.h>
#include <pugl/pugl.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <drm/drm_fourcc.h>
#include <gbm.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef EGL_OPENGL_ES3_BIT
#  define EGL_OPENGL_ES3_BIT 0x00000040
#endif

typedef struct {
  const PuglWorld* world;
  uint32_t         fbId;
} PuglKmsGlFramebuffer;

typedef struct {
  struct gbm_device*  gbm;
  struct gbm_surface* gbmSurface;
  struct gbm_bo*      front;   ///< Buffer on screen
  struct gbm_bo*      pending; ///< Buffer waiting for a page flip
  EGLDisplay          display;
  EGLConfig           config;
  EGLContext          context;
  EGLSurface          surface;

  // Rotation: the view draws into `fbo`, which is copied onto the display
  bool   rotated;
  GLuint fbo;
  GLuint colorTexture;
  GLuint depthStencil;
  GLuint program;
  GLuint vao;
} PuglKmsGlSurface;

static const char* const vertexBody =
  "uniform int rotation;\n"
  "out vec2 uv;\n"
  "void main() {\n"
  "  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0,\n"
  "                gl_VertexID == 2 ? 3.0 : -1.0);\n"
  "  vec2 n = p * 0.5 + 0.5;\n"
  "  uv = rotation == 90    ? vec2(1.0 - n.y, n.x)\n"
  "       : rotation == 180 ? vec2(1.0 - n.x, 1.0 - n.y)\n"
  "       : rotation == 270 ? vec2(n.y, 1.0 - n.x)\n"
  "                         : n;\n"
  "  gl_Position = vec4(p, 0.0, 1.0);\n"
  "}\n";

static const char* const fragmentBody =
  "uniform sampler2D image;\n"
  "in vec2 uv;\n"
  "out vec4 color;\n"
  "void main() {\n"
  "  color = vec4(texture(image, uv).rgb, 1.0);\n"
  "}\n";

static int
hintValue(const int value)
{
  return value == PUGL_DONT_CARE ? EGL_DONT_CARE : value;
}

static bool
isDesktop(const PuglView* const view)
{
  return view->hints[PUGL_CONTEXT_API] == PUGL_OPENGL_API;
}

static PuglStatus
puglKmsGlAttach(PuglView* const view)
{
  PuglKmsGlSurface* const surface =
    (PuglKmsGlSurface*)calloc(1, sizeof(PuglKmsGlSurface));
  if (!surface) {
    return PUGL_NO_MEMORY;
  }

  surface->display    = EGL_NO_DISPLAY;
  surface->context    = EGL_NO_CONTEXT;
  surface->surface    = EGL_NO_SURFACE;
  view->impl->surface = surface;
  return PUGL_SUCCESS;
}

static void
puglKmsGlDetach(PuglView* const view)
{
  free(view->impl->surface);
  view->impl->surface = NULL;
}

/// Choose an EGL configuration that scans out as XRGB8888
static PuglStatus
chooseConfig(PuglView* const view, PuglKmsGlSurface* const surface)
{
  const bool desktop   = isDesktop(view);
  const int  esVersion = view->hints[PUGL_CONTEXT_VERSION_MAJOR];
  const bool rotated   = surface->rotated;

  // With rotation, depth, stencil, and samples belong to the FBO
  const EGLint attrs[] = {
    EGL_SURFACE_TYPE,
    EGL_WINDOW_BIT,
    EGL_RENDERABLE_TYPE,
    desktop            ? EGL_OPENGL_BIT
    : (esVersion >= 3) ? EGL_OPENGL_ES3_BIT
                       : EGL_OPENGL_ES2_BIT,
    EGL_RED_SIZE,
    hintValue(view->hints[PUGL_RED_BITS]),
    EGL_GREEN_SIZE,
    hintValue(view->hints[PUGL_GREEN_BITS]),
    EGL_BLUE_SIZE,
    hintValue(view->hints[PUGL_BLUE_BITS]),
    EGL_ALPHA_SIZE,
    0,
    EGL_DEPTH_SIZE,
    rotated ? 0 : hintValue(view->hints[PUGL_DEPTH_BITS]),
    EGL_STENCIL_SIZE,
    rotated ? 0 : hintValue(view->hints[PUGL_STENCIL_BITS]),
    EGL_SAMPLE_BUFFERS,
    rotated ? 0 : hintValue(view->hints[PUGL_SAMPLE_BUFFERS]),
    EGL_SAMPLES,
    rotated ? 0 : hintValue(view->hints[PUGL_SAMPLES]),
    EGL_NONE,
  };

  EGLint numConfigs = 0;
  if (!eglChooseConfig(surface->display, attrs, NULL, 0, &numConfigs) ||
      numConfigs <= 0) {
    return PUGL_SET_FORMAT_FAILED;
  }

  EGLConfig* const configs =
    (EGLConfig*)calloc((size_t)numConfigs, sizeof(EGLConfig));
  if (!configs) {
    return PUGL_NO_MEMORY;
  }

  eglChooseConfig(surface->display, attrs, configs, numConfigs, &numConfigs);

  PuglStatus st = PUGL_SET_FORMAT_FAILED;
  for (EGLint i = 0; i < numConfigs; ++i) {
    EGLint visual = 0;
    if (eglGetConfigAttrib(
          surface->display, configs[i], EGL_NATIVE_VISUAL_ID, &visual) &&
        (uint32_t)visual == GBM_FORMAT_XRGB8888) {
      surface->config = configs[i];
      st              = PUGL_SUCCESS;
      break;
    }
  }

  free(configs);
  if (st) {
    return st;
  }

  // Report the actual configuration in the view hints
  static const EGLint attribs[] = {EGL_RED_SIZE,
                                   EGL_GREEN_SIZE,
                                   EGL_BLUE_SIZE,
                                   EGL_ALPHA_SIZE,
                                   EGL_DEPTH_SIZE,
                                   EGL_STENCIL_SIZE,
                                   EGL_SAMPLE_BUFFERS,
                                   EGL_SAMPLES};

  static const PuglViewHint hints[] = {PUGL_RED_BITS,
                                       PUGL_GREEN_BITS,
                                       PUGL_BLUE_BITS,
                                       PUGL_ALPHA_BITS,
                                       PUGL_DEPTH_BITS,
                                       PUGL_STENCIL_BITS,
                                       PUGL_SAMPLE_BUFFERS,
                                       PUGL_SAMPLES};

  for (unsigned i = 0U; i < sizeof(hints) / sizeof(hints[0]); ++i) {
    if (rotated &&
        (hints[i] == PUGL_DEPTH_BITS || hints[i] == PUGL_STENCIL_BITS)) {
      continue; // Provided by the FBO
    }

    EGLint value = 0;
    eglGetConfigAttrib(surface->display, surface->config, attribs[i], &value);
    view->hints[hints[i]] = value;
  }

  view->hints[PUGL_DOUBLE_BUFFER] = PUGL_TRUE;
  view->hints[PUGL_SWAP_INTERVAL] = 1; // Page flips wait for vertical blank
  return PUGL_SUCCESS;
}

static PuglStatus
createContext(PuglView* const view, PuglKmsGlSurface* const surface)
{
  const bool desktop = isDesktop(view);
  const int  major   = view->hints[PUGL_CONTEXT_VERSION_MAJOR];
  const int  minor   = view->hints[PUGL_CONTEXT_VERSION_MINOR];
  const bool profile = desktop && (major > 3 || (major == 3 && minor >= 2));

  const EGLint attrs[] = {
    EGL_CONTEXT_MAJOR_VERSION,
    major,
    EGL_CONTEXT_MINOR_VERSION,
    minor,
    EGL_CONTEXT_OPENGL_DEBUG,
    view->hints[PUGL_CONTEXT_DEBUG] ? EGL_TRUE : EGL_FALSE,
    profile ? EGL_CONTEXT_OPENGL_PROFILE_MASK : EGL_NONE,
    (view->hints[PUGL_CONTEXT_PROFILE] == PUGL_OPENGL_COMPATIBILITY_PROFILE)
      ? EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT
      : EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
    EGL_NONE,
  };

  surface->context =
    eglCreateContext(surface->display, surface->config, EGL_NO_CONTEXT, attrs);

  return surface->context != EGL_NO_CONTEXT ? PUGL_SUCCESS
                                            : PUGL_CREATE_CONTEXT_FAILED;
}

static GLuint
compileShader(const GLenum type, const bool es, const char* const body)
{
  const char* const sources[] = {
    es ? "#version 300 es\nprecision highp float;\nprecision highp int;\n"
       : "#version 140\n",
    body,
  };

  const GLuint shader = glCreateShader(type);
  glShaderSource(shader, 2, sources, NULL);
  glCompileShader(shader);

  GLint ok = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    glDeleteShader(shader);
    return 0U;
  }

  return shader;
}

/// Return the major version of the current context, and whether it is ES
static int
contextVersion(bool* const es)
{
  static const char esPrefix[] = "OpenGL ES ";

  const char* version = (const char*)glGetString(GL_VERSION);
  if (!version) {
    return 0;
  }

  *es = !strncmp(version, esPrefix, sizeof(esPrefix) - 1U);
  if (*es) {
    version += sizeof(esPrefix) - 1U;
  }

  return (version[0] >= '0' && version[0] <= '9') ? version[0] - '0' : 0;
}

/// Set up the framebuffer object and the pass that rotates it (in context)
static PuglStatus
createRotation(PuglView* const view, PuglKmsGlSurface* const surface)
{
  const PuglWorldInternals* const impl = view->world->impl;

  bool      es      = false;
  const int version = contextVersion(&es);
  if (version < 3) {
    return PUGL_CREATE_CONTEXT_FAILED; // The rotation pass needs GL(ES) 3
  }

  // Color texture, at the logical size
  glGenTextures(1, &surface->colorTexture);
  glBindTexture(GL_TEXTURE_2D, surface->colorTexture);
  glTexImage2D(GL_TEXTURE_2D,
               0,
               GL_RGBA8,
               (GLsizei)impl->width,
               (GLsizei)impl->height,
               0,
               GL_RGBA,
               GL_UNSIGNED_BYTE,
               NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);

  glGenFramebuffers(1, &surface->fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, surface->fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,
                         GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D,
                         surface->colorTexture,
                         0);

  // Depth and stencil, as requested
  const int depthBits   = view->hints[PUGL_DEPTH_BITS];
  const int stencilBits = view->hints[PUGL_STENCIL_BITS];
  if (depthBits > 0 || stencilBits > 0) {
    glGenRenderbuffers(1, &surface->depthStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, surface->depthStencil);
    glRenderbufferStorage(GL_RENDERBUFFER,
                          stencilBits > 0 ? GL_DEPTH24_STENCIL8
                                          : GL_DEPTH_COMPONENT24,
                          (GLsizei)impl->width,
                          (GLsizei)impl->height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER,
                              stencilBits > 0 ? GL_DEPTH_STENCIL_ATTACHMENT
                                              : GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER,
                              surface->depthStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    view->hints[PUGL_DEPTH_BITS]   = 24;
    view->hints[PUGL_STENCIL_BITS] = stencilBits > 0 ? 8 : 0;
  } else {
    view->hints[PUGL_DEPTH_BITS]   = 0;
    view->hints[PUGL_STENCIL_BITS] = 0;
  }

  view->hints[PUGL_SAMPLE_BUFFERS] = 0; // Not supported with rotation
  view->hints[PUGL_SAMPLES]        = 0;

  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (status != GL_FRAMEBUFFER_COMPLETE) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  // The rotation pass: one triangle covering the display
  const GLuint vertex   = compileShader(GL_VERTEX_SHADER, es, vertexBody);
  const GLuint fragment = compileShader(GL_FRAGMENT_SHADER, es, fragmentBody);
  if (!vertex || !fragment) {
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  surface->program = glCreateProgram();
  glAttachShader(surface->program, vertex);
  glAttachShader(surface->program, fragment);
  glLinkProgram(surface->program);
  glDeleteShader(vertex);
  glDeleteShader(fragment);

  GLint linked = GL_FALSE;
  glGetProgramiv(surface->program, GL_LINK_STATUS, &linked);
  if (!linked) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  GLint program = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glUseProgram(surface->program);
  glUniform1i(glGetUniformLocation(surface->program, "rotation"),
              (GLint)impl->rotation);
  glUniform1i(glGetUniformLocation(surface->program, "image"), 0);
  glUseProgram((GLuint)program);

  glGenVertexArrays(1, &surface->vao);

  // Start with a viewport of the view's size, not the display's
  glViewport(0, 0, (GLsizei)impl->width, (GLsizei)impl->height);
  return PUGL_SUCCESS;
}

/// Copy the view's framebuffer object, rotated, onto the display
static void
drawRotation(const PuglWorldInternals* const impl,
             const PuglKmsGlSurface* const   surface)
{
  // Save the state that this pass changes
  GLint     framebuffer   = 0;
  GLint     program       = 0;
  GLint     vertexArray   = 0;
  GLint     activeTexture = 0;
  GLint     texture       = 0;
  GLint     viewport[4]   = {0, 0, 0, 0};
  GLboolean colorMask[4]  = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

  static const GLenum caps[] = {
    GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_SCISSOR_TEST, GL_STENCIL_TEST};
  GLboolean enabled[sizeof(caps) / sizeof(caps[0])] = {GL_FALSE};

  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertexArray);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
  for (unsigned i = 0U; i < sizeof(caps) / sizeof(caps[0]); ++i) {
    enabled[i] = glIsEnabled(caps[i]);
    glDisable(caps[i]);
  }

  // Draw
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, (GLsizei)impl->nativeWidth, (GLsizei)impl->nativeHeight);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glUseProgram(surface->program);
  glBindVertexArray(surface->vao);
  glBindTexture(GL_TEXTURE_2D, surface->colorTexture);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  // Restore
  for (unsigned i = 0U; i < sizeof(caps) / sizeof(caps[0]); ++i) {
    if (enabled[i]) {
      glEnable(caps[i]);
    }
  }

  glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  glBindTexture(GL_TEXTURE_2D, (GLuint)texture);
  glActiveTexture((GLenum)activeTexture);
  glBindVertexArray((GLuint)vertexArray);
  glUseProgram((GLuint)program);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)framebuffer);
}

static void
destroyFramebuffer(struct gbm_bo* const PUGL_UNUSED(bo), void* const data)
{
  PuglKmsGlFramebuffer* const fb = (PuglKmsGlFramebuffer*)data;
  puglKmsRemoveFramebuffer(fb->world, fb->fbId);
  free(fb);
}

/// Return the KMS framebuffer of a GBM buffer, creating it the first time
static uint32_t
framebufferFor(const PuglWorld* const world, struct gbm_bo* const bo)
{
  const PuglKmsGlFramebuffer* const existing =
    (const PuglKmsGlFramebuffer*)gbm_bo_get_user_data(bo);
  if (existing) {
    return existing->fbId;
  }

  PuglKmsGlFramebuffer* const fb =
    (PuglKmsGlFramebuffer*)calloc(1, sizeof(PuglKmsGlFramebuffer));
  if (!fb) {
    return 0U;
  }

  fb->world = world;
  if (puglKmsAddFramebuffer(world,
                            gbm_bo_get_width(bo),
                            gbm_bo_get_height(bo),
                            gbm_bo_get_handle(bo).u32,
                            gbm_bo_get_stride(bo),
                            gbm_bo_get_modifier(bo),
                            &fb->fbId)) {
    free(fb);
    return 0U;
  }

  gbm_bo_set_user_data(bo, fb, destroyFramebuffer);
  return fb->fbId;
}

static void
puglKmsGlFlipDone(PuglView* const view)
{
  PuglKmsGlSurface* const surface = (PuglKmsGlSurface*)view->impl->surface;
  if (surface && surface->pending) {
    if (surface->front) {
      gbm_surface_release_buffer(surface->gbmSurface, surface->front);
    }

    surface->front   = surface->pending;
    surface->pending = NULL;
  }
}

PUGL_WARN_UNUSED_RESULT static PuglStatus
puglKmsGlEnter(PuglView* const view, const bool PUGL_UNUSED(expose))
{
  PuglKmsGlSurface* const surface = (PuglKmsGlSurface*)view->impl->surface;
  if (!surface || surface->context == EGL_NO_CONTEXT) {
    return PUGL_FAILURE;
  }

  if (!eglMakeCurrent(surface->display,
                      surface->surface,
                      surface->surface,
                      surface->context)) {
    return PUGL_FAILURE;
  }

  // The view's framebuffer object stands in for the default framebuffer
  if (surface->rotated && surface->fbo) {
    glBindFramebuffer(GL_FRAMEBUFFER, surface->fbo);
  }

  return PUGL_SUCCESS;
}

PUGL_WARN_UNUSED_RESULT static PuglStatus
puglKmsGlLeave(PuglView* const view, const bool expose)
{
  PuglKmsGlSurface* const surface = (PuglKmsGlSurface*)view->impl->surface;
  PuglStatus              st      = PUGL_SUCCESS;
  if (!surface) {
    return PUGL_FAILURE;
  }

  if (expose) {
    if (surface->rotated) {
      drawRotation(view->world->impl, surface);
    }

    eglSwapBuffers(surface->display, surface->surface);

    struct gbm_bo* const bo =
      gbm_surface_lock_front_buffer(surface->gbmSurface);
    const uint32_t fbId = bo ? framebufferFor(view->world, bo) : 0U;
    if (!bo || !fbId) {
      if (bo) {
        gbm_surface_release_buffer(surface->gbmSurface, bo);
      }
      st = PUGL_FAILURE;
    } else {
      surface->pending = bo;
      if ((st = puglKmsPresent(view, fbId))) {
        surface->pending = NULL;
        gbm_surface_release_buffer(surface->gbmSurface, bo);
      }
    }
  }

  eglMakeCurrent(
    surface->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  return st;
}

static PuglStatus
puglKmsGlCreate(PuglView* const view)
{
  PuglWorldInternals* const impl    = view->world->impl;
  PuglKmsGlSurface* const   surface = (PuglKmsGlSurface*)view->impl->surface;
  PuglStatus                st      = PUGL_SUCCESS;

  if (!surface || impl->headless) {
    return PUGL_CREATE_CONTEXT_FAILED; // Needs a display
  }

  surface->rotated     = impl->rotation != 0U;
  view->impl->flipDone = puglKmsGlFlipDone;

  // GBM device and surface on the display device, at its native size
  if (!(surface->gbm = gbm_create_device(impl->drm.fd)) ||
      !(surface->gbmSurface =
          gbm_surface_create(surface->gbm,
                             impl->nativeWidth,
                             impl->nativeHeight,
                             GBM_FORMAT_XRGB8888,
                             GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING))) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  // EGL display, configuration, context, and window surface
  EGLint major = 0;
  EGLint minor = 0;
  surface->display =
    eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, surface->gbm, NULL);
  if (surface->display == EGL_NO_DISPLAY ||
      !eglInitialize(surface->display, &major, &minor)) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  // Desktop OpenGL (the default) where the driver has it, otherwise OpenGL ES
  if (!isDesktop(view) || !eglBindAPI(EGL_OPENGL_API) ||
      chooseConfig(view, surface) || createContext(view, surface)) {
    if (isDesktop(view)) {
      view->hints[PUGL_CONTEXT_API]           = PUGL_OPENGL_ES_API;
      view->hints[PUGL_CONTEXT_VERSION_MAJOR] = 3;
      view->hints[PUGL_CONTEXT_VERSION_MINOR] = 0;
    }

    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
      return PUGL_CREATE_CONTEXT_FAILED;
    }

    if ((st = chooseConfig(view, surface)) ||
        (st = createContext(view, surface))) {
      return st;
    }
  }

  surface->surface = eglCreatePlatformWindowSurface(
    surface->display, surface->config, surface->gbmSurface, NULL);
  if (surface->surface == EGL_NO_SURFACE) {
    return PUGL_CREATE_CONTEXT_FAILED;
  }

  if (surface->rotated) {
    if (!eglMakeCurrent(surface->display,
                        surface->surface,
                        surface->surface,
                        surface->context)) {
      return PUGL_CREATE_CONTEXT_FAILED;
    }

    st = createRotation(view, surface);
    eglMakeCurrent(
      surface->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }

  return st;
}

static void
puglKmsGlDestroy(PuglView* const view)
{
  PuglKmsGlSurface* const surface = (PuglKmsGlSurface*)view->impl->surface;
  if (!surface) {
    return;
  }

  view->impl->flipDone = NULL;

  if (surface->context != EGL_NO_CONTEXT) {
    if (surface->rotated && eglMakeCurrent(surface->display,
                                           surface->surface,
                                           surface->surface,
                                           surface->context)) {
      glDeleteVertexArrays(1, &surface->vao);
      glDeleteProgram(surface->program);
      glDeleteRenderbuffers(1, &surface->depthStencil);
      glDeleteFramebuffers(1, &surface->fbo);
      glDeleteTextures(1, &surface->colorTexture);
    }

    eglMakeCurrent(
      surface->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }

  if (surface->gbmSurface) {
    if (surface->pending) {
      gbm_surface_release_buffer(surface->gbmSurface, surface->pending);
    }
    if (surface->front) {
      gbm_surface_release_buffer(surface->gbmSurface, surface->front);
    }
  }

  if (surface->surface != EGL_NO_SURFACE) {
    eglDestroySurface(surface->display, surface->surface);
  }

  if (surface->context != EGL_NO_CONTEXT) {
    eglDestroyContext(surface->display, surface->context);
  }

  if (surface->display != EGL_NO_DISPLAY) {
    eglTerminate(surface->display);
  }

  if (surface->gbmSurface) {
    gbm_surface_destroy(surface->gbmSurface);
  }

  if (surface->gbm) {
    gbm_device_destroy(surface->gbm);
  }

  memset(surface, 0, sizeof(*surface));
  surface->display = EGL_NO_DISPLAY;
  surface->context = EGL_NO_CONTEXT;
  surface->surface = EGL_NO_SURFACE;
}

PuglGlFunc
puglGetProcAddress(const char* const name)
{
  return (PuglGlFunc)eglGetProcAddress(name);
}

PuglStatus
puglEnterContext(PuglView* const view)
{
  return view->backend->enter(view, false);
}

PuglStatus
puglLeaveContext(PuglView* const view)
{
  return view->backend->leave(view, false);
}

const PuglBackend*
puglGlBackend(void)
{
  static const PuglBackend backend = {puglKmsGlAttach,
                                      puglKmsGlDetach,
                                      puglKmsGlCreate,
                                      puglKmsGlDestroy,
                                      puglKmsGlEnter,
                                      puglStubDamage,
                                      puglKmsGlLeave,
                                      puglStubGetContext};

  return &backend;
}
