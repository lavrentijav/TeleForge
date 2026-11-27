// Copyright @Radolyn, 2026
#pragma once

#include "base/basic_types.h"

namespace Main {
class Session;
} // namespace Main

namespace TeleForge::Sync {

/// Keeps a dedicated PostgreSQL connection open with `LISTEN tf_sync` and
/// pings it with `SELECT 1` every 10 seconds. Notifications only carry
/// "tenant:seq", so the reaction is always the same cheap freshness check.
///
/// Call from the main thread; the actual connection lives in a worker thread.
void StartWatcher(not_null<Main::Session*> session);

/// Stops the worker thread (joins it). Safe to call when not started.
void StopWatcher();

/// Convenience for settings changes: stop, re-read the configuration, start.
void RestartWatcher(not_null<Main::Session*> session);

} // namespace TeleForge::Sync
