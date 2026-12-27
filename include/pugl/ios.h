// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

#ifndef PUGL_IOS_H
#define PUGL_IOS_H

#include <pugl/attributes.h>
#include <pugl/pugl.h>

#import <UIKit/UIKit.h>

/*
   Objective-C class names are process-global, even when Pugl is statically
   linked into a plug-in bundle.  Consumers that may coexist with another
   embedded copy of Pugl must define PUGL_OBJC_CLASS_PREFIX to a consumer-unique
   identifier (for example, MyPluginPugl) to avoid runtime class collisions.
*/
#ifndef PUGL_OBJC_CLASS_PREFIX
#  error "PUGL_OBJC_CLASS_PREFIX must be a consumer-unique Objective-C class prefix"
#endif

#define PUGL_OBJC_JOIN_INNER(a, b) a##b
#define PUGL_OBJC_JOIN(a, b) PUGL_OBJC_JOIN_INNER(a, b)
#define PuglTextInputView PUGL_OBJC_JOIN(PUGL_OBJC_CLASS_PREFIX, TextInputView)

PUGL_BEGIN_DECLS

/**
   @defgroup pugl_ios iOS
   Types specific to the iOS platform.

   This header needs an Objective-C compiler, and the same
   `PUGL_OBJC_CLASS_PREFIX` as the sources of Pugl.

   @ingroup pugl
   @{
*/

/**
   The view that takes the text of the software keyboard.

   It is a subview of the native view, without a size.  It is the first
   responder while text input is active, see puglIsTextInputActive().  Pugl sends
   the text as #PUGL_TEXT events, a deletion as a #PUGL_TEXT_EDIT event, and the
   keys of a hardware keyboard as key events.

   An application can make a subclass, and give it to puglSetTextInputClass(),
   to add a protocol such as `UITextInput`.  The subclass can replace the
   methods of `UIKeyInput`.  It must call `super` in `becomeFirstResponder` and
   `resignFirstResponder`, which carry the focus of the view.

   In `pressesBegan:withEvent:` and `pressesEnded:withEvent:`, `super` sends the
   key events of a press, and UIKit gets nothing.  To give a press to UIKit, for
   an input method, call the same method of the next responder of the native
   view: the native view itself would send the key events too.  A press that
   began without `super` must also end without it.  Pugl does nothing with a
   cancelled press, so a subclass that needs the release of the key calls
   `pressesEnded:withEvent:` of `super` in `pressesCancelled:withEvent:`.

   Class names are global in a process, also the one of the subclass: it needs a
   prefix of its own in each plug-in.
*/
PUGL_API
@interface PuglTextInputView : UIView <UIKeyInput> {
@public
  PuglView* puglview; ///< Null before and after the Pugl view is realized
}
@end

/**
   Set the class of the text input view that puglRealize() makes.

   @param view The view, which must not be realized.

   @param textInputClass A subclass of #PuglTextInputView, or #PuglTextInputView
   itself, or `Nil` for the default.

   @return #PUGL_BAD_PARAMETER if `view` is null or if the class is another
   one, or #PUGL_FAILURE if the view is realized.
*/
PUGL_API PuglStatus
puglSetTextInputClass(PuglView* view, Class textInputClass);

/**
   @}
*/

PUGL_END_DECLS

#endif // PUGL_IOS_H
