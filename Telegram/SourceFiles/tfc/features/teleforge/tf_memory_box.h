// Copyright @Radolyn, 2026
#pragma once

#include "base/basic_types.h"

namespace Window {
class SessionController;
} // namespace Window

namespace TeleForge::MemoryUi {

/// Lists what the AI remembers, with a jump to the message a fact came from.
/// Reading happens from SQLite on the UI thread; the table is small (facts,
/// not messages), so there is no worker round-trip here.
void ShowMemoryBox(not_null<Window::SessionController*> controller);

} // namespace TeleForge::MemoryUi
