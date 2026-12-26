// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#include "internal.h"
#include "ios.h"
#include "stub.h"

#include <pugl/stub.h>

#import <UIKit/UIKit.h>

@interface PuglStubView : UIView {
@public
  PuglView* puglview;
}
@end

@implementation PuglStubView

// UIView ignores setNeedsDisplay unless the class overrides drawRect:, which
// would make UIKit allocate a bitmap of the whole view.  The client draws
// elsewhere, so mark the layer directly, as the OpenGL view does.
- (void)setNeedsDisplay
{
  [super setNeedsDisplay];
  [self.layer setNeedsDisplay];
}

- (void)setNeedsDisplayInRect:(CGRect)rect
{
  [super setNeedsDisplayInRect:rect];
  [self.layer setNeedsDisplayInRect:rect];
}

- (void)displayLayer:(CALayer*)layer
{
  (void)layer;
  PuglWrapperView* const wrapper = (PuglWrapperView*)self.superview;
  [wrapper dispatchExpose:self.bounds];
}

@end

static PuglStatus
puglIosStubCreate(PuglView* view)
{
  PuglStubView* const drawView =
    [[PuglStubView alloc] initWithFrame:view->impl->wrapperView.bounds];
  if (!drawView) {
    return PUGL_NO_MEMORY;
  }

  drawView->puglview = view;
  view->impl->drawView = drawView;
  return PUGL_SUCCESS;
}

static void
puglIosStubDestroy(PuglView* view)
{
  PuglStubView* const drawView = (PuglStubView*)view->impl->drawView;
  if (!drawView) {
    return;
  }

  [drawView removeFromSuperview];
  drawView->puglview = NULL;
  [drawView release];
  view->impl->drawView = nil;
}

const PuglBackend*
puglStubBackend(void)
{
  static const PuglBackend backend = {
    puglStubAttach,
    puglStubDetach,
    puglIosStubCreate,
    puglIosStubDestroy,
    puglStubEnter,
    puglStubDamage,
    puglStubLeave,
    puglStubGetContext,
  };

  return &backend;
}
