#pragma once

#include "base/basic_types.h"


namespace Window {
class SessionController;
} // namespace Window

// The archive search window: type words (any form of a word matches, the last
// word may be partial) and see the deleted and edited messages TeleForge kept,
// best match first. Opening a result jumps to the chat; for a deleted message it
// opens the chat's deleted-messages list. Search runs off the UI thread.
void ShowArchiveSearch(not_null<Window::SessionController*> controller);
