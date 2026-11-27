#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace TeleForge::Spy {

struct ExactPresenceObservation {
	std::int64_t accountId = 0;
	std::int64_t userId = 0;
	std::int64_t observedAt = 0;
	std::int64_t lastOnline = 0;
	bool online = false;
};

struct ExactPresenceReadResult {
	std::optional<ExactPresenceObservation> observation;
	// Nonempty means the observation, if present, is only a pending candidate.
	std::string error;
	bool fromPending = false;
};

class ExactPresenceStore final {
public:
	using ErrorHandler = std::function<void(const std::string &)>;
	ExactPresenceStore(std::string path, ErrorHandler error);
	~ExactPresenceStore();
	ExactPresenceStore(const ExactPresenceStore &) = delete;
	ExactPresenceStore &operator=(const ExactPresenceStore &) = delete;
	void append(ExactPresenceObservation observation);
	// Runs on the storage thread: do not access UI or destroy this store here.
	void readLatest(
		std::int64_t accountId,
		std::int64_t userId,
		std::function<void(ExactPresenceReadResult)> callback);

private:
	void run();
	std::string _path;
	ErrorHandler _error;
	std::mutex _mutex;
	std::condition_variable _wake;
	struct ReadRequest {
		std::int64_t accountId;
		std::int64_t userId;
		std::function<void(ExactPresenceReadResult)> callback;
	};
	std::deque<ExactPresenceObservation> _pending;
	std::map<
		std::pair<std::int64_t, std::int64_t>,
		std::map<std::int64_t, std::deque<ExactPresenceObservation>>> _pendingByPeer;
	std::deque<ReadRequest> _reads;
	bool _stopping = false;
	std::thread _thread;
};

} // namespace TeleForge::Spy
