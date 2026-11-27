#include "tfc/features/archive/archive_module.h"

#include "tfc/features/sync/teleforge_cloud_drain.h"
#include "tfc/features/sync/teleforge_journal_cloud_bridge.h"

#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string_view>

namespace TeleForge::Archive {
namespace {

bool Exists(const std::string &path) {
	return std::filesystem::exists(std::filesystem::u8path(path));
}

std::string EventsQueuePath(const Config &config) {
	return config.journalPath + ".archive-" + config.tenant + "-" + config.destination + ".events.outbox";
}

} // namespace

Module::Module(Config config, ConnectorFactory factory)
: _config(std::move(config))
, _factory(std::move(factory)) {
}

bool Module::enqueue(const Cloud::ProfileArchiveEvent &event) noexcept {
	try {
		if (_config.key.size() != 32 || event.accountId != _config.accountId) return false;
		auto entry = Cloud::SealProfileArchiveEvent(
			_config.key, _config.tenant, Cloud::Outbox::NewId(), event);
		if (!entry) return false;
		const auto queue = EventsQueuePath(_config);
		auto outbox = Exists(queue)
			? Cloud::Outbox::Open(queue)
			: Cloud::Outbox::Create(queue);
		outbox.enqueue(*entry);
		return true;
	} catch (...) {
		return false;
	}
}

UploadResult Module::upload(int limit) noexcept {
	auto result = UploadResult();
	try {
		if (_config.key.size() != 32) {
			throw std::runtime_error("archive passphrase key is unavailable");
		}
		if (!_factory) throw std::logic_error("archive module has no connector factory");
		const auto base = _config.journalPath + ".archive-" + _config.tenant;
		const auto stage = base + ".stage";
		const auto queue = base + "-" + _config.destination + ".outbox";
		auto bridge = Exists(stage)
			? Cloud::JournalCloudBridge::Open(stage)
			: Cloud::JournalCloudBridge::Create(stage);
		auto outbox = Exists(queue)
			? Cloud::Outbox::Open(queue)
			: Cloud::Outbox::Create(queue);
		const auto connector = _factory();
		if (!connector) throw std::runtime_error("archive destination is unavailable");
		Cloud::CloudDrain drain(outbox, _config.tenant, *connector);
		result.sent = bridge.uploadBatch(_config.journalPath, outbox, drain,
			std::string_view(_config.key), _config.tenant, _config.accountId,
			_config.destination, limit);
		result.more = (result.sent == limit);
		const auto events = EventsQueuePath(_config);
		if (Exists(events)) {
			auto eventsOutbox = Cloud::Outbox::Open(events);
			Cloud::CloudDrain eventsDrain(eventsOutbox, _config.tenant, *connector);
			const auto delivered = eventsDrain.drain(limit);
			result.sent += delivered;
			result.more = result.more || (delivered == limit);
		}
		result.ok = true;
	} catch (const std::exception &e) {
		result.error = e.what();
	} catch (...) {
		result.error = "unknown archive error";
	}
	return result;
}

} // namespace TeleForge::Archive
