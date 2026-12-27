.. default-domain:: c
.. highlight:: c

***************
Handling Events
***************

Events are sent to views in situations that might need handling, such as user input being available or the graphics needing to be drawn.
This is the main way that application code interacts with the user and window system.

Events are sent as a :union:`PuglEvent` to the callback function set with :func:`puglSetEventFunc`.
The ``type`` field defines the type of the event and which field is active.
There are many :enum:`event types <PuglEventType>`, but visible applications must handle at least :enumerator:`PUGL_CONFIGURE <PuglEventType.PUGL_CONFIGURE>`
and :enumerator:`PUGL_EXPOSE <PuglEventType.PUGL_EXPOSE>`.

For example, a basic event handler might look something like this:

.. code-block:: c

   static PuglStatus
   onEvent(PuglView* view, const PuglEvent* event)
   {
     MyApp* app = (MyApp*)puglGetHandle(view);

     switch (event->type) {
     case PUGL_REALIZE:
       return setupGraphics(app);
     case PUGL_UNREALIZE:
       return teardownGraphics(app);
     case PUGL_CONFIGURE:
       return resize(app, event->configure.width, event->configure.height);
     case PUGL_EXPOSE:
       return draw(app, view);
     case PUGL_CLOSE:
       return quit(app);
     case PUGL_BUTTON_PRESS:
        return onButtonPress(app, view, event->button);
     default:
       break;
     }

     return PUGL_SUCCESS;
   }

Drawing
=======

Drawing is only performed in response to an exposure (:struct:`PuglExposeEvent`), allowing portable code to make efficient use of the graphics system.
The graphics context is only available for this and perhaps a few other events, depending on the backend in use.

Cairo
-----

A Cairo context (`cairo_t <https://cairographics.org/manual/cairo-cairo-t.html>`_) is created for each exposure, and can be accessed with :func:`puglGetContext` during its handling.
The returned pointer is only valid until the end of the exposure.

OpenGL
------

The OpenGL context is only active while handling realization (:enumerator:`PUGL_REALIZE`, :enumerator:`PUGL_UNREALIZE`) and exposure (:enumerator:`PUGL_BLANK`, :enumerator:`PUGL_EXPOSE`), and can only be used for drawing during exposure.
Note that it's *not* active while handling configuration (:enumerator:`PUGL_CONFIGURE`), so the application must store the configuration and apply it to the graphics context on the next exposure.
The OpenGL context is implicit state, so :func:`puglGetContext` always returns null.

Vulkan
------

With Vulkan, the graphics context is managed by the application, so :func:`puglGetContext` always returns null.
The application must render and submit a frame when handling an exposure.

Requesting Redrawing
====================

A view or a region of it can be scheduled for redrawing with :func:`puglObscureView` or :func:`puglObscureRegion`.
This is usually done during an update (:enumerator:`PUGL_UPDATE`), but a view can be obscured at any time except during exposure.

After a view is obscured, an exposure (:struct:`PuglExposeEvent`) will be dispatched when it's time to draw the updated contents.
Note however that exposures are always mediated by the window system, there's no direct correspondence between them and any earlier obscure calls.

To redraw continuously, set the :enumerator:`PUGL_CONTINUOUS` hint, and synchronized exposures will automatically be dispatched for every frame without needing to explicitly obscure the view.


Raw Pointer Contacts
====================

Touch and pen input is represented by :struct:`PuglPointerEvent`.
Each active contact has a non-zero :type:`PuglPointerId` that remains stable
from :enumerator:`PUGL_POINTER_DOWN <PuglEventType.PUGL_POINTER_DOWN>` until
:enumerator:`PUGL_POINTER_UP <PuglEventType.PUGL_POINTER_UP>` or
:enumerator:`PUGL_POINTER_CANCEL <PuglEventType.PUGL_POINTER_CANCEL>`.

Backends send one event per changed contact, so no allocation is required to
represent multi-pointer input.  Gesture interpretation such as tap, drag,
pinch, or rotation is intentionally left to higher-level toolkits.

A cancelled contact must not be treated as a normal release.  Applications
should discard any transient interaction state associated with that pointer ID.

At most 16 contacts are active at the same time, per view on iOS and per touch
device on Linux KMS.
One more is ignored until it lifts, and the active ones are not changed.

On iOS, active contacts are cancelled before the view is hidden or unrealized.
They are also cancelled when the interface turns,
at the latest when one of the fingers moves or lifts, or when another one lands.
A new size without a turn keeps them.
Freeing a view that is still realized sends no events.


Text Input
==========

Physical keyboard input and text editing are separate concepts.

:struct:`PuglKeyEvent` represents physical key transitions and should be used
for shortcuts or direct key handling.  :struct:`PuglTextEvent` represents
committed Unicode text and may have no corresponding physical key code.

Applications that want native text entry explicitly start a text-input session
with :func:`puglStartTextInput` after the view already has logical keyboard
focus.  :func:`puglStopTextInput` ends that session without requiring an
application to synthesize focus changes.

:enumerator:`PUGL_TEXT_EDIT <PuglEventType.PUGL_TEXT_EDIT>` represents
semantic editing operations such as backward deletion.  It is intentionally
not a hardware key event: the application owns document, selection, and
grapheme semantics.

The Phase 1 text-input API only represents committed text and simple semantic
editing.  Marked/composition text and full IME document queries require a
separate bidirectional text-document contract.
