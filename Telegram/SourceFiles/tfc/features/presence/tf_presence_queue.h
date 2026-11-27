// Copyright @Radolyn, 2026
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace TeleForge::Presence {

class ActionQueue final {
public:
	using Id = std::uint64_t;
	using Completion = std::function<void(bool)>;
	using Run = std::function<void(Completion)>;

	enum class Status { Prompt, Waiting, Running, Failed };

	struct Entry {
		std::string key;
		int action = 0;
		Run run;
		Status status = Status::Prompt;
		Id attempt = 0;
	};

	[[nodiscard]] Id add(std::string key, int action, Run run) {
		if (!run) {
			return 0;
		}
		for (const auto &[id, entry] : _entries) {
			if (entry.action == action && entry.key == key) {
				return 0;
			}
		}
		const auto id = ++_lastId;
		_entries.emplace(id, Entry{ std::move(key), action, std::move(run) });
		return id;
	}

	bool defer(Id id) {
		const auto i = _entries.find(id);
		if (i == _entries.end() || i->second.status != Status::Prompt) {
			return false;
		}
		i->second.status = Status::Waiting;
		return true;
	}

	bool remove(Id id, Status expected, Id attempt = 0) {
		const auto i = _entries.find(id);
		if (i == _entries.end() || i->second.status != expected
			|| expected == Status::Running
			|| i->second.attempt != attempt) {
			return false;
		}
		_entries.erase(i);
		return true;
	}

	[[nodiscard]] Run start(Id id, Status expected, Id previousAttempt, Id &attempt) {
		const auto i = _entries.find(id);
		if (i == _entries.end() || i->second.status != expected
			|| expected == Status::Running
			|| i->second.attempt != previousAttempt) {
			return {};
		}
		i->second.status = Status::Running;
		attempt = ++i->second.attempt;
		return i->second.run;
	}

	bool complete(Id id, Id attempt, bool success) {
		const auto i = _entries.find(id);
		if (i == _entries.end() || i->second.status != Status::Running
			|| i->second.attempt != attempt) {
			return false;
		}
		if (success) {
			_entries.erase(i);
		} else {
			i->second.status = Status::Failed;
		}
		return true;
	}

	[[nodiscard]] const std::map<Id, Entry> &entries() const {
		return _entries;
	}

private:
	std::map<Id, Entry> _entries;
	Id _lastId = 0;
};

} // namespace TeleForge::Presence
