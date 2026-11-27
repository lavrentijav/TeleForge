// Copyright @Radolyn, 2026

#pragma once

#include "base/basic_types.h"
#include "base/weak_ptr.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace TeleForge::Ai {

using TaskId = quint64;

// One thread for the slow AI work (HTTP embeddings, llama_decode, document
// rerank). Tasks must not touch Storage::Db(), Core::App() or a Main::Session:
// they receive value snapshots and hand results back with crl::on_main.
class Worker final : public base::has_weak_ptr {
public:
	static Worker &Instance();

	TaskId Post(Fn<void(TaskId)> body);

	// A newer task with the same key cancels the pending older one, so a burst
	// of incoming messages builds one context instead of one per message.
	TaskId PostCoalesced(quint64 key, Fn<void(TaskId)> body);

	[[nodiscard]] bool Cancelled(TaskId id) const;

	// Invalidates nothing but drains and joins; call before freeing llama.
	void Shutdown();

private:
	struct Task {
		TaskId id = 0;
		quint64 key = 0;
		Fn<void(TaskId)> body;
	};

	Worker() = default;
	~Worker();

	void start();
	void loop();
	void forgetKey(const Task &task);

	mutable std::mutex _mutex;
	std::condition_variable _wake;
	std::deque<Task> _queue;
	std::unordered_map<quint64, TaskId> _pendingByKey;
	std::unordered_set<TaskId> _cancelled;
	TaskId _nextId = 1;
	bool _stop = false;
	bool _started = false;
	std::thread _thread;
};

[[nodiscard]] quint64 ContextKey(long long chatId);

} // namespace TeleForge::Ai
