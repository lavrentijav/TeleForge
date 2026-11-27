#pragma once

#include "base/basic_types.h"
#include "tfc/features/archive/archive_module.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace TeleForge::Archive {

// The only entry points the rest of the app uses to remember messages. Each
// hook writes the local cache that the history UI reads; the local journal
// (triggers on that cache) then feeds Archive::Module, which delivers to the
// selected cloud connector. Nothing outside this module should write the
// EditedMessage / DeletedMessage tables directly.

// A message was edited by its author; keep the previous revision.
void captureEdit(not_null<HistoryItem*> item);
// A message is about to be deleted; keep its revision history.
void captureBeforeDelete(not_null<HistoryItem*> item);
// A message was deleted and should stay visible locally.
void captureDeleted(not_null<HistoryItem*> item);

// Supplies the module configuration (account, tenant, key, destination) at the
// moment an event is captured; empty when archiving is off or the key is not
// set yet. Registered once by the sync layer.
using ConfigProvider = std::function<std::optional<Config>()>;
void setConfigProvider(ConfigProvider provider);

// Telegram tells us a contact came online or went offline with an exact time.
// observedAt is this device's clock in Unix seconds; lastOnline is the server's
// "was online" time for an offline event (0 for online).
void capturePresence(
	std::uint64_t accountId,
	std::uint64_t userId,
	bool online,
	std::int64_t lastOnline,
	std::int64_t observedAt);
// A user's name or username changed (or was first seen).
void captureProfile(
	std::uint64_t accountId,
	std::uint64_t userId,
	std::string firstName,
	std::string lastName,
	std::string username,
	std::int64_t observedAt);

// Anything else Telegram told us about a user (see Cloud::FactKind). Repeats of
// the same fact (same kind, chat and message, same value) are dropped here, so
// hooks may call this on every refresh of the data.
void captureFact(
	std::uint64_t accountId,
	std::uint64_t userId,
	Cloud::ArchiveFact fact,
	std::int64_t observedAt);

// Subscribes once per session to every change that has to reach the cloud (new,
// edited and deleted messages) and schedules a debounced upload for it.
void attach(not_null<Main::Session*> session);

} // namespace TeleForge::Archive
