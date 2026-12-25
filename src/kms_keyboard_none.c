// Copyright 2026 Pugl contributors
// SPDX-License-Identifier: ISC

/*
  Keyboards of the KMS platform, for a build without xkbcommon.

  This replaces kms_keyboard.c.  No keymap can be loaded, so keyboards are
  ignored: they aren't opened (unless the device is also a touch screen or a
  mouse), their keys send no events, and there are never any modifiers.
*/

#include "kms.h"

#include "attributes.h"

#include <pugl/pugl.h>

#include <stdbool.h>

bool
puglKmsInitKeyboard(PuglWorld* const PUGL_UNUSED(world))
{
  return false;
}

void
puglKmsFreeKeyboard(PuglWorld* const PUGL_UNUSED(world))
{}

PuglMods
puglKmsKeyboardMods(const PuglWorld* const PUGL_UNUSED(world))
{
  return 0U;
}

uint32_t
puglKmsKeyCharacter(const PuglWorld* const PUGL_UNUSED(world),
                    const uint32_t         PUGL_UNUSED(keycode),
                    const PuglMods         PUGL_UNUSED(mods))
{
  return 0U;
}

void
puglKmsResetKeyboard(PuglWorld* const PUGL_UNUSED(world))
{}

void
puglKmsHandleKey(PuglWorld* const PUGL_UNUSED(world),
                 const unsigned   PUGL_UNUSED(code),
                 const int        PUGL_UNUSED(value),
                 const double     PUGL_UNUSED(time))
{}
