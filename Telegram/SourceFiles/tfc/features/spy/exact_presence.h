#pragma once

#include "data/data_user.h"
#include "tfc/features/spy/exact_presence_store.h"

class QObject;

namespace TeleForge::Spy {

void RecordExactPresence(
	uint64 accountId,
	uint64 userId,
	const MTPUserStatus &status);

// Call on the main thread with a non-null context and callback. The callback
// runs on the main thread only while context is alive. Pending observations are
// sampled when the worker starts the read; later appends may not be included.
// An empty error means observation is the latest candidate by observedAt;
// equal timestamps prefer the newest pending/inserted item. fromPending is a
// snapshot, not a guarantee that the item is still unsaved at delivery.
void ReadLatestExactPresence(
	uint64 accountId,
	uint64 userId,
	QObject *context,
	std::function<void(ExactPresenceReadResult)> callback);

} // namespace TeleForge::Spy
