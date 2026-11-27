// Copyright @Radolyn, 2026

#include "tfc/features/teleforge/teleforge_ai_worker.h"

#include <utility>

namespace TeleForge::Ai {

Worker &Worker::Instance() {
	static auto instance = Worker();
	return instance;
}

Worker::~Worker() {
	Shutdown();
}

void Worker::start() {
	if (_started) {
		return;
	}
	_started = true;
	_thread = std::thread([this] { loop(); });
}

TaskId Worker::Post(Fn<void(TaskId)> body) {
	auto lock = std::unique_lock(_mutex);
	const auto id = _nextId++;
	_queue.push_back(Task{ .id = id, .key = 0, .body = std::move(body) });
	start();
	lock.unlock();
	_wake.notify_one();
	return id;
}

TaskId Worker::PostCoalesced(quint64 key, Fn<void(TaskId)> body) {
	auto lock = std::unique_lock(_mutex);
	if (const auto i = _pendingByKey.find(key); i != end(_pendingByKey)) {
		_cancelled.emplace(i->second);
		_pendingByKey.erase(i);
	}
	const auto id = _nextId++;
	_pendingByKey.emplace(key, id);
	_queue.push_back(Task{ .id = id, .key = key, .body = std::move(body) });
	start();
	lock.unlock();
	_wake.notify_one();
	return id;
}

bool Worker::Cancelled(TaskId id) const {
	auto lock = std::unique_lock(_mutex);
	return _cancelled.contains(id);
}

void Worker::forgetKey(const Task &task) {
	if (!task.key) {
		return;
	}
	auto lock = std::unique_lock(_mutex);
	if (const auto i = _pendingByKey.find(task.key); i != end(_pendingByKey)) {
		if (i->second == task.id) {
			_pendingByKey.erase(i);
		}
	}
}

void Worker::loop() {
	for (;;) {
		auto task = Task();
		{
			auto lock = std::unique_lock(_mutex);
			_wake.wait(lock, [&] { return _stop || !_queue.empty(); });
			if (_queue.empty()) {
				return;
			}
			task = std::move(_queue.front());
			_queue.pop_front();
		}
		if (Cancelled(task.id)) {
			forgetKey(task);
			continue;
		}
		task.body(task.id);
		forgetKey(task);
	}
}

void Worker::Shutdown() {
	{
		auto lock = std::unique_lock(_mutex);
		_stop = true;
		_queue.clear();
		_pendingByKey.clear();
	}
	_wake.notify_all();
	if (_thread.joinable()) {
		_thread.join();
	}
}

quint64 ContextKey(long long chatId) {
	return quint64(chatId) * 0x9E3779B97F4A7C15ull;
}

} // namespace TeleForge::Ai
