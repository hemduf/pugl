// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

// Tests Cocoa keyboard callbacks and temporary embedded responder handoffs.

#undef NDEBUG

#include <pugl/pugl.h>
#include <pugl/stub.h>

#import <Cocoa/Cocoa.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static void
check(const bool condition, const char* const expression, const unsigned line)
{
  if (!condition) {
    fprintf(stderr, "test_mac_keyboard.m:%u: %s\n", line, expression);
    exit(EXIT_FAILURE);
  }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

@interface NSView (PuglKeyboardTestFocusHook)
- (BOOL)puglPreserveEmbeddedFocus;
@end

@interface PuglKeyboardTestApplication : NSApplication {
@public
  NSEvent* puglTestCurrentEvent;
}
@end

@implementation PuglKeyboardTestApplication
- (NSEvent*)currentEvent
{
  return puglTestCurrentEvent;
}
@end

@interface PuglKeyboardTestWindow : NSWindow {
@public
  BOOL puglTestKeyWindow;
}
@end

@implementation PuglKeyboardTestWindow
- (BOOL)isKeyWindow
{
  return puglTestKeyWindow;
}
@end

@interface PuglKeyboardTestParent : NSView
@end

@implementation PuglKeyboardTestParent
- (BOOL)acceptsFirstResponder
{
  return YES;
}
@end

typedef struct {
  PuglView*          view;
  PuglEventType      retireOn;
  bool               unrealizeOnly;
  unsigned           presses;
  unsigned           releases;
  unsigned           text;
  unsigned           focusIn;
  unsigned           focusOut;
  unsigned           interpretations;
  unsigned           deallocations;
  bool               preserveFocus;
  NSWindow*          window;
  NSView*            parent;
  NSAutoreleasePool* callbackPool;
  PuglTextEvent      lastText;
  PuglKeyEvent       lastKey;
} TestState;

static const char stateKey = 0;
static Class      wrapperClass;

static TestState*
wrapperState(id const wrapper)
{
  return (TestState*)[(NSValue*)objc_getAssociatedObject(wrapper, &stateKey)
    pointerValue];
}

static BOOL
preserveEmbeddedFocus(id const self, SEL const selector)
{
  (void)selector;
  TestState* const   state     = wrapperState(self);
  NSWindow* const    window    = [(NSView*)self window];
  NSResponder* const responder = [window firstResponder];
  return state->preserveFocus && window == state->window &&
         [(NSView*)self superview] == state->parent && [window isKeyWindow] &&
         ![(NSView*)self isHiddenOrHasHiddenAncestor] &&
         (responder == self || responder == state->parent);
}

static void
interpretKeyEvents(id const self, SEL const selector, NSArray* const events)
{
  (void)selector;
  (void)events;
  ++wrapperState(self)->interpretations;
}

static void
deallocateWrapper(id const self, SEL const selector)
{
  ++wrapperState(self)->deallocations;
  struct objc_super superclass = {self, class_getSuperclass(wrapperClass)};
  ((void (*)(struct objc_super*, SEL))objc_msgSendSuper)(&superclass, selector);
}

static void
observeWrapper(NSView* const wrapper, TestState* const state)
{
  if (!wrapperClass) {
    Class const baseClass = object_getClass(wrapper);
    wrapperClass =
      objc_allocateClassPair(baseClass, "PuglKeyboardTestWrapper", 0U);
    CHECK(wrapperClass);
    CHECK(class_addMethod(wrapperClass,
                          @selector(puglPreserveEmbeddedFocus),
                          (IMP)preserveEmbeddedFocus,
                          method_getTypeEncoding(class_getInstanceMethod(
                            baseClass, @selector(puglPreserveEmbeddedFocus)))));
    CHECK(class_addMethod(wrapperClass,
                          @selector(interpretKeyEvents:),
                          (IMP)interpretKeyEvents,
                          "v@:@"));
    CHECK(class_addMethod(
      wrapperClass, @selector(dealloc), (IMP)deallocateWrapper, "v@:"));
    objc_registerClassPair(wrapperClass);
  }

  objc_setAssociatedObject(wrapper,
                           &stateKey,
                           [NSValue valueWithPointer:state],
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  object_setClass(wrapper, wrapperClass);
}

static PuglStatus
onEvent(PuglView* const view, const PuglEvent* const event)
{
  TestState* const state = (TestState*)puglGetHandle(view);
  switch (event->type) {
  case PUGL_KEY_PRESS:
    ++state->presses;
    state->lastKey = event->key;
    break;
  case PUGL_KEY_RELEASE:
    ++state->releases;
    state->lastKey = event->key;
    break;
  case PUGL_TEXT:
    ++state->text;
    state->lastText = event->text;
    break;
  case PUGL_FOCUS_IN:
    ++state->focusIn;
    break;
  case PUGL_FOCUS_OUT:
    ++state->focusOut;
    break;
  default:
    break;
  }

  if (state->retireOn == event->type) {
    state->retireOn = PUGL_NOTHING;
    if (state->unrealizeOnly) {
      CHECK(!puglUnrealize(view));
    } else {
      state->view = NULL;
      puglFreeView(view);
    }

    // Release AppKit's temporary references while application code is still
    // on the callback stack.  The native method must keep its target alive.
    NSAutoreleasePool* const pool = state->callbackPool;
    state->callbackPool           = nil;
    [pool drain];
    CHECK(state->deallocations == 0U);
  }

  return PUGL_SUCCESS;
}

static NSView*
newEmbeddedView(PuglWorld* const world,
                NSView* const    parent,
                TestState* const state)
{
  state->view   = puglNewView(world);
  state->parent = parent;
  state->window = [parent window];
  CHECK(state->view);
  CHECK(!puglSetBackend(state->view, puglStubBackend()));
  puglSetHandle(state->view, state);
  CHECK(!puglSetEventFunc(state->view, onEvent));
  CHECK(!puglSetParent(state->view, (PuglNativeView)parent));
  CHECK(!puglSetSizeHint(state->view, PUGL_DEFAULT_SIZE, 160U, 100U));
  CHECK(!puglRealize(state->view));
  CHECK(!puglShow(state->view, PUGL_SHOW_PASSIVE));

  NSView* const native = (NSView*)puglGetNativeView(state->view);
  CHECK(native);
  CHECK(![native puglPreserveEmbeddedFocus]);
  observeWrapper(native, state);
  return native;
}

static NSEvent*
keyEvent(NSWindow* const window, const NSEventType type)
{
  return
    [NSEvent keyEventWithType:type
                         location:NSZeroPoint
                    modifierFlags:(type == NSEventTypeFlagsChanged
                                     ? NSEventModifierFlagShift
                                     : 0U)
                        timestamp:1.0
                     windowNumber:[window windowNumber]
                          context:nil
                       characters:@"a"
      charactersIgnoringModifiers:@"a"
                        isARepeat:NO
                          keyCode:(type == NSEventTypeFlagsChanged ? 56U : 0U)];
}

// Virtual key codes from HIToolbox Events.h
enum {
  keyCodeKeypad5      = 0x57,
  keyCodeKeypadDivide = 0x4B,
  keyCodeLeftArrow    = 0x7B,
};

static NSEvent*
keypadEvent(NSWindow* const            window,
            const NSEventModifierFlags modifiers,
            NSString* const            characters,
            const unsigned short       keyCode)
{
  return [NSEvent keyEventWithType:NSEventTypeKeyDown
                          location:NSZeroPoint
                     modifierFlags:(NSEventModifierFlagNumericPad | modifiers)
                         timestamp:3.0
                      windowNumber:[window windowNumber]
                           context:nil
                        characters:characters
       charactersIgnoringModifiers:characters
                         isARepeat:NO
                           keyCode:keyCode];
}

// Keypad keys keep their distinct Pugl key, and still insert their character
// into a focused text input unless a command shortcut modifier is held.
static void
testKeypadText(PuglWorld* const world, NSView* const parent)
{
  TestState       state  = {0};
  NSView* const   native = newEmbeddedView(world, parent, &state);
  NSWindow* const window = [parent window];
  CHECK([window makeFirstResponder:native]);
  CHECK([native inputContext]);

  [native keyDown:keypadEvent(window, 0U, @"5", keyCodeKeypad5)];
  CHECK(state.presses == 1U);
  CHECK(state.interpretations == 1U);

  [native keyDown:keypadEvent(window, 0U, @"/", keyCodeKeypadDivide)];
  CHECK(state.presses == 2U);
  CHECK(state.interpretations == 2U);

  [native keyDown:keypadEvent(
                    window, NSEventModifierFlagCommand, @"5", keyCodeKeypad5)];
  [native keyDown:keypadEvent(
                    window, NSEventModifierFlagControl, @"5", keyCodeKeypad5)];
  CHECK(state.presses == 4U);
  CHECK(state.interpretations == 2U);

  // Other special keys are still not interpreted as text.
  const unichar left = NSLeftArrowFunctionKey;
  [native keyDown:keypadEvent(window,
                              0U,
                              [NSString stringWithCharacters:&left length:1U],
                              keyCodeLeftArrow)];
  CHECK(state.presses == 5U);
  CHECK(state.interpretations == 2U);

  CHECK([window makeFirstResponder:parent]);
  puglFreeView(state.view);
}

// An event as the system makes it, so AppKit gives its characters from the
// current layout, whatever it is.  It is never posted.
static NSEvent*
layoutEvent(const NSEventType          type,
            const NSEventModifierFlags modifiers,
            const unsigned short       keyCode)
{
  const CGEventRef source =
    CGEventCreateKeyboardEvent(NULL, keyCode, type == NSEventTypeKeyDown);
  CHECK(source);

  const CGEventFlags keyFlags =
    CGEventGetFlags(source) &
    (kCGEventFlagMaskSecondaryFn | kCGEventFlagMaskNumericPad);
  CGEventSetFlags(source, keyFlags | (CGEventFlags)modifiers);

  NSEvent* const event = [NSEvent eventWithCGEvent:source];
  CFRelease(source);
  CHECK(event);
  return event;
}

// The key is the unshifted character, so it is the same with and without Shift,
// and a release has the key of its press when Shift is released first.
static void
testShiftedKeys(PuglWorld* const world, NSView* const parent)
{
  TestState     state      = {0};
  NSView* const native     = newEmbeddedView(world, parent, &state);
  unsigned      nDifferent = 0U;

  // Every key except the modifiers, with the dead keys and the function keys
  for (unsigned short code = 0U; code <= 0x7FU; ++code) {
    if (code >= 0x36U && code <= 0x3FU) {
      continue;
    }

    NSEvent* const plain = layoutEvent(NSEventTypeKeyDown, 0U, code);
    NSEvent* const shifted =
      layoutEvent(NSEventTypeKeyDown, NSEventModifierFlagShift, code);

    [native keyDown:plain];
    const uint32_t key = state.lastKey.key;
    CHECK(!key == ![[plain charactersIgnoringModifiers] length]);

    [native keyDown:shifted];
    CHECK(state.lastKey.key == key);
    CHECK(state.lastKey.state & PUGL_MOD_SHIFT);
    [native keyUp:layoutEvent(NSEventTypeKeyUp, 0U, code)];
    CHECK(state.lastKey.key == key);
    [native
      keyUp:layoutEvent(NSEventTypeKeyUp, NSEventModifierFlagShift, code)];
    CHECK(state.lastKey.key == key);

    nDifferent += ![[[plain characters] lowercaseString]
      isEqualToString:[[shifted characters] lowercaseString]];
  }

  // Digits and punctuation, at least, have another character with Shift
  CHECK(nDifferent >= 10U);
  puglFreeView(state.view);
}

// Return the character of an event if there is exactly one, or zero
static uint32_t
singleCharacter(NSEvent* const event)
{
  NSString* const characters = [event characters];
  if ([characters length] != 1U) {
    return 0U;
  }

  const unichar c = [characters characterAtIndex:0U];
  return (c < 0x20U || (c >= 0x7FU && c < 0xA0U) ||
          (c >= 0xE000U && c <= 0xF8FFU))
           ? 0U
           : c;
}

// Any key can be asked for what it writes, at any time, and this gives what the
// events of the key have.
static void
testKeyCharacters(PuglWorld* const world, NSView* const parent)
{
  TestState     state    = {0};
  NSView* const native   = newEmbeddedView(world, parent, &state);
  unsigned      nLetters = 0U;
  unsigned      nDigits  = 0U;
  unsigned      nShifted = 0U;
  unsigned      nOption  = 0U;

  const uint32_t first = puglGetKeyCharacter(world, 0U, 0U);
  CHECK(first);

  for (unsigned short code = 0U; code <= 0x7FU; ++code) {
    const uint32_t plain   = puglGetKeyCharacter(world, code, 0U);
    const uint32_t shifted = puglGetKeyCharacter(world, code, PUGL_MOD_SHIFT);
    const uint32_t option  = puglGetKeyCharacter(world, code, PUGL_MOD_ALT);

    // The others change nothing
    CHECK(puglGetKeyCharacter(
            world, code, PUGL_MOD_CTRL | PUGL_MOD_SUPER | PUGL_MOD_CAPS_LOCK) ==
          plain);

    if (code >= 0x36U && code <= 0x3FU) {
      CHECK(!plain && !shifted && !option);
      continue;
    }

    NSEvent* const press = layoutEvent(NSEventTypeKeyDown, 0U, code);
    CHECK(plain == singleCharacter(press));
    CHECK(shifted == singleCharacter(layoutEvent(
                       NSEventTypeKeyDown, NSEventModifierFlagShift, code)));
    CHECK(option == singleCharacter(layoutEvent(
                      NSEventTypeKeyDown, NSEventModifierFlagOption, code)));

    // The key of an event is the character that it writes without modifiers
    [native keyDown:press];
    const uint32_t key = state.lastKey.key;
    CHECK(state.lastKey.keycode == code);
    if (plain > 0x20U && !(key >= 0xE000U && key <= 0xF8FFU)) {
      CHECK(key == plain);

      [native keyDown:layoutEvent(
                        NSEventTypeKeyDown, NSEventModifierFlagCapsLock, code)];
      CHECK(state.lastKey.key == plain);
    }

    // Asking for a dead key doesn't change the next character
    CHECK(puglGetKeyCharacter(world, 0U, 0U) == first);

    nLetters += plain >= 'a' && plain <= 'z' && shifted == plain - 'a' + 'A';
    nDigits +=
      (plain >= '0' && plain <= '9') || (shifted >= '0' && shifted <= '9');
    nShifted += plain && shifted && plain != shifted;
    nOption += option && option != plain;
  }

  // The keypad has digits in any case, and any layout has more with shift
  CHECK(nDigits >= 10U);
  CHECK(nShifted >= 10U);
  printf("%u letters, %u digits, %u with shift, %u with option\n",
         nLetters,
         nDigits,
         nShifted,
         nOption);

  // Special keys, and codes that no key has
  CHECK(!puglGetKeyCharacter(world, keyCodeLeftArrow, 0U));
  CHECK(!puglGetKeyCharacter(world, 0x24U, 0U)); // Return
  CHECK(!puglGetKeyCharacter(world, 0x80U, 0U));
  CHECK(!puglGetKeyCharacter(world, 0x10000U, 0U));
  CHECK(!puglGetKeyCharacter(world, UINT32_MAX, 0U));
  CHECK(puglGetKeyCharacter(world, 0x31U, 0U) == ' ');
  CHECK(puglGetKeyCharacter(world, keyCodeKeypad5, 0U) == '5');

  puglFreeView(state.view);
}

// A character outside the Basic Multilingual Plane is one UTF-16 surrogate
// pair, but one Unicode scalar and one text event.
static void
testSupplementaryText(PuglWorld* const world, NSView* const parent)
{
  TestState     state  = {0};
  NSView* const native = newEmbeddedView(world, parent, &state);

  [(id<NSTextInputClient>)native insertText:@"\U0001F600"
                           replacementRange:NSMakeRange(NSNotFound, 0)];
  CHECK(state.text == 1U);
  CHECK(state.lastText.character == 0x1F600U);
  CHECK(state.lastText.string[0] == (char)0xF0);
  CHECK(state.lastText.string[1] == (char)0x9F);
  CHECK(state.lastText.string[2] == (char)0x98);
  CHECK(state.lastText.string[3] == (char)0x80);
  CHECK(state.lastText.string[4] == '\0');

  [(id<NSTextInputClient>)native insertText:@"\u00E9\U0001F600z"
                           replacementRange:NSMakeRange(NSNotFound, 0)];
  CHECK(state.text == 4U);
  CHECK(state.lastText.character == 'z');
  CHECK(state.lastText.string[0] == 'z');
  CHECK(state.lastText.string[1] == '\0');

  puglFreeView(state.view);
}

static void
testRetirement(PuglWorld* const  world,
               NSView* const     parent,
               const NSEventType type,
               const bool        unrealizeOnly)
{
  TestState state = {0};
  state.retireOn = type == NSEventTypeKeyUp ? PUGL_KEY_RELEASE : PUGL_KEY_PRESS;
  state.unrealizeOnly = unrealizeOnly;
  state.callbackPool  = [NSAutoreleasePool new];

  NSView* const  native = newEmbeddedView(world, parent, &state);
  NSEvent* const event  = [keyEvent([parent window], type) retain];
  if (type == NSEventTypeKeyDown) {
    [native keyDown:event];
  } else if (type == NSEventTypeKeyUp) {
    [native keyUp:event];
  } else {
    [native flagsChanged:event];
  }

  [event release];
  CHECK(!state.callbackPool);

  CHECK(state.presses + state.releases == 1U);
  CHECK(state.interpretations == 0U);
  CHECK(state.deallocations == 1U);
  CHECK(unrealizeOnly ? state.view != NULL : state.view == NULL);
  if (state.view) {
    puglFreeView(state.view);
  }
}

static void
testTextRetirement(PuglWorld* const world,
                   NSView* const    parent,
                   const bool       unrealizeOnly)
{
  TestState state      = {0};
  state.retireOn       = PUGL_TEXT;
  state.unrealizeOnly  = unrealizeOnly;
  state.callbackPool   = [NSAutoreleasePool new];
  NSView* const native = newEmbeddedView(world, parent, &state);
  [(id<NSTextInputClient>)native insertText:@"ab"
                           replacementRange:NSMakeRange(NSNotFound, 0)];

  CHECK(!state.callbackPool);
  CHECK(state.text == 1U);
  CHECK(state.deallocations == 1U);
  CHECK(unrealizeOnly ? state.view != NULL : state.view == NULL);
  if (state.view) {
    puglFreeView(state.view);
  }
}

int
main(void)
{
  NSAutoreleasePool* const           pool = [NSAutoreleasePool new];
  PuglKeyboardTestApplication* const app  = (PuglKeyboardTestApplication*)
    [PuglKeyboardTestApplication sharedApplication];
  PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0U);
  CHECK(world);

  const NSRect    frame = NSMakeRect(0.0, 0.0, 320.0, 200.0);
  NSWindow* const window =
    [[PuglKeyboardTestWindow alloc] initWithContentRect:frame
                                              styleMask:NSWindowStyleMaskTitled
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
  ((PuglKeyboardTestWindow*)window)->puglTestKeyWindow = YES;
  NSView* const parent = [[PuglKeyboardTestParent alloc] initWithFrame:frame];
  [window setContentView:parent];
  [window setIsVisible:YES];

  // Text insertion need not originate from a native keyboard event.
  TestState     textState  = {0};
  NSView* const textNative = newEmbeddedView(world, parent, &textState);
  app->puglTestCurrentEvent =
    [NSEvent otherEventWithType:NSEventTypeAppKitDefined
                       location:NSZeroPoint
                  modifierFlags:0U
                      timestamp:2.0
                   windowNumber:[window windowNumber]
                        context:nil
                        subtype:0
                          data1:0
                          data2:0];
  [(id<NSTextInputClient>)textNative insertText:@"a"
                               replacementRange:NSMakeRange(NSNotFound, 0)];
  CHECK(textState.text == 1U);
  CHECK(textState.lastText.character == 'a');
  CHECK(textState.lastText.keycode == 0U);
  CHECK(textState.lastText.state == 0U);

  app->puglTestCurrentEvent = nil;
  [(id<NSTextInputClient>)textNative insertText:@"b"
                               replacementRange:NSMakeRange(NSNotFound, 0)];
  CHECK(textState.text == 2U);
  CHECK(textState.lastText.character == 'b');
  puglFreeView(textState.view);

  // Every keyboard callback can synchronously free or unrealize its own view.
  const NSEventType eventTypes[] = {
    NSEventTypeKeyDown, NSEventTypeKeyUp, NSEventTypeFlagsChanged};
  for (size_t i = 0U; i < sizeof(eventTypes) / sizeof(eventTypes[0]); ++i) {
    testRetirement(world, parent, eventTypes[i], false);
    testRetirement(world, parent, eventTypes[i], true);
  }
  testTextRetirement(world, parent, false);
  testTextRetirement(world, parent, true);
  testKeypadText(world, parent);
  testSupplementaryText(world, parent);
  testShiftedKeys(world, parent);
  testKeyCharacters(world, parent);

  // Multi-character insertion stops when the first text callback retires the
  // view.  A retained, retired wrapper safely ignores subsequent native input.
  for (unsigned unrealize = 0U; unrealize < 2U; ++unrealize) {
    TestState state      = {0};
    state.retireOn       = PUGL_TEXT;
    state.unrealizeOnly  = unrealize != 0U;
    state.callbackPool   = [NSAutoreleasePool new];
    NSView* const native = [newEmbeddedView(world, parent, &state) retain];
    [(id<NSTextInputClient>)native insertText:@"ab"
                             replacementRange:NSMakeRange(NSNotFound, 0)];
    CHECK(!state.callbackPool);
    CHECK(state.text == 1U);
    [native keyDown:keyEvent(window, NSEventTypeKeyDown)];
    [native keyUp:keyEvent(window, NSEventTypeKeyUp)];
    [native flagsChanged:keyEvent(window, NSEventTypeFlagsChanged)];
    [(id<NSTextInputClient>)native insertText:@"c"
                             replacementRange:NSMakeRange(NSNotFound, 0)];
    CHECK(state.text == 1U);
    CHECK(state.presses == 0U);
    CHECK(state.releases == 0U);
    [native release];
    CHECK(state.deallocations == 1U);
    if (state.view) {
      puglFreeView(state.view);
    }
  }

  // An opt-in subclass can preserve focus while briefly dispatching through
  // the parent responder, without a synthetic focus out/in pair.
  TestState     focusState  = {0};
  NSView* const focusNative = newEmbeddedView(world, parent, &focusState);
  CHECK([window makeFirstResponder:focusNative]);
  CHECK(focusState.focusIn == 1U);
  focusState.preserveFocus = true;
  CHECK([window makeFirstResponder:parent]);
  CHECK(focusState.focusOut == 0U);
  CHECK([window makeFirstResponder:focusNative]);
  focusState.preserveFocus = false;
  CHECK(focusState.focusIn == 1U);
  CHECK(focusState.focusOut == 0U);

  // A real borrowed-window focus transition is never suppressed by the hook.
  focusState.preserveFocus                             = true;
  ((PuglKeyboardTestWindow*)window)->puglTestKeyWindow = NO;
  [[NSNotificationCenter defaultCenter]
    postNotificationName:NSWindowDidResignKeyNotification
                  object:window];
  CHECK(focusState.focusOut == 1U);
  ((PuglKeyboardTestWindow*)window)->puglTestKeyWindow = YES;
  focusState.preserveFocus                             = false;
  [[NSNotificationCenter defaultCenter]
    postNotificationName:NSWindowDidBecomeKeyNotification
                  object:window];
  CHECK(focusState.focusIn == 2U);

  // Hide and detach still report genuine focus loss during a handoff.
  focusState.preserveFocus = true;
  CHECK(!puglHide(focusState.view));
  CHECK(focusState.focusOut == 2U);
  CHECK(!puglShow(focusState.view, PUGL_SHOW_PASSIVE));
  focusState.preserveFocus = false;
  CHECK([window makeFirstResponder:focusNative]);
  CHECK(focusState.focusIn == 3U);
  focusState.preserveFocus = true;
  [focusNative removeFromSuperview];
  CHECK(focusState.focusOut == 3U);
  puglFreeView(focusState.view);

  puglFreeWorld(world);
  [window orderOut:nil];
  [parent release];
  [window release];
  [pool drain];
  return 0;
}
