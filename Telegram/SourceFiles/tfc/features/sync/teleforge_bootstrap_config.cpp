#include "tfc/features/sync/teleforge_bootstrap_config.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace TeleForge::Sync::BootstrapConfig {
namespace {

constexpr auto kMagic = std::string_view("TFCONF\x01", 7);
constexpr size_t kMaxString = 4096;
constexpr size_t kMaxSize = 7 + 1 + 1 + 4 * (4 + kMaxString) + 2 + 1 + 8 + 4;

bool ValidString(std::string_view value, size_t max, bool empty = false) {
	return (empty || !value.empty()) && value.size() <= max
		&& std::none_of(value.begin(), value.end(), [](unsigned char ch) {
			return ch < 0x20 || ch == 0x7f;
		});
}

void Put(std::string &out, uint64_t value, int size) {
	for (auto i = size - 1; i >= 0; --i) {
		out.push_back(char((value >> (i * 8)) & 0xff));
	}
}

void PutString(std::string &out, const std::string &value) {
	Put(out, value.size(), 4);
	out.append(value);
}

class Reader {
public:
	explicit Reader(std::string_view data) : _data(data) {}
	bool number(uint64_t &value, size_t size) {
		if (size > _data.size()) return false;
		value = 0;
		for (size_t i = 0; i != size; ++i) {
			value = (value << 8) | static_cast<unsigned char>(_data[i]);
		}
		_data.remove_prefix(size);
		return true;
	}
	bool string(std::string &value, size_t max, bool empty = false) {
		uint64_t size = 0;
		if (!number(size, 4) || size > max || size > _data.size()) return false;
		const auto view = _data.substr(0, size_t(size));
		if (!ValidString(view, max, empty)) return false;
		value.assign(view.data(), view.size());
		_data.remove_prefix(size_t(size));
		return true;
	}
	bool done() const { return _data.empty(); }
private:
	std::string_view _data;
};

bool Valid(const External &e) {
	return (e.engine == External::Engine::PostgreSQL || e.engine == External::Engine::MySQL)
		&& ValidString(e.host, 253) && e.port != 0
		&& ValidString(e.database, kMaxString) && ValidString(e.user, kMaxString)
		&& ValidString(e.password, kMaxString, true)
		&& (!e.certificate || (e.certificate->peerId > 0
			&& e.certificate->peerId <= uint64_t(std::numeric_limits<int64_t>::max())
			&& e.certificate->messageId > 0
			&& e.certificate->messageId <= uint32_t(std::numeric_limits<int32_t>::max())));
}

} // namespace

std::optional<std::string> Serialize(const Config &config) {
	auto result = std::string(kMagic);
	if (const auto e = std::get_if<External>(&config)) {
		if (!Valid(*e)) return std::nullopt;
		Put(result, 1, 1);
		Put(result, static_cast<uint8_t>(e->engine), 1);
		PutString(result, e->host);
		Put(result, e->port, 2);
		PutString(result, e->database);
		PutString(result, e->user);
		PutString(result, e->password);
		Put(result, e->certificate ? 1 : 0, 1);
		if (e->certificate) {
			Put(result, e->certificate->peerId, 8);
			Put(result, e->certificate->messageId, 4);
		}
	} else {
		const auto &local = std::get<SQLiteService>(config);
		if (!ValidString(local.databasePath, kMaxString)) return std::nullopt;
		Put(result, 2, 1);
		PutString(result, local.databasePath);
	}
	return result;
}

std::optional<Config> Parse(std::string_view bytes) {
	if (bytes.size() > kMaxSize || bytes.substr(0, kMagic.size()) != kMagic) {
		return std::nullopt;
	}
	auto reader = Reader(bytes.substr(kMagic.size()));
	uint64_t kind = 0;
	if (!reader.number(kind, 1)) return std::nullopt;
	if (kind == 2) {
		auto local = SQLiteService();
		if (!reader.string(local.databasePath, kMaxString) || !reader.done()) return std::nullopt;
		return Config(std::move(local));
	}
	if (kind != 1) return std::nullopt;
	auto external = External();
	uint64_t engine = 0, port = 0, hasCertificate = 0;
	if (!reader.number(engine, 1)
		|| (engine != 1 && engine != 2)
		|| !reader.string(external.host, 253)
		|| !reader.number(port, 2) || !port
		|| !reader.string(external.database, kMaxString)
		|| !reader.string(external.user, kMaxString)
		|| !reader.string(external.password, kMaxString, true)
		|| !reader.number(hasCertificate, 1) || hasCertificate > 1) return std::nullopt;
	external.engine = static_cast<External::Engine>(engine);
	external.port = uint16_t(port);
	if (hasCertificate) {
		uint64_t peer = 0, message = 0;
		if (!reader.number(peer, 8) || !reader.number(message, 4)
			|| !peer || peer > uint64_t(std::numeric_limits<int64_t>::max())
			|| !message || message > uint64_t(std::numeric_limits<int32_t>::max())) return std::nullopt;
		external.certificate = CertificateReference{ peer, uint32_t(message) };
	}
	if (!reader.done() || !Valid(external)) return std::nullopt;
	return Config(std::move(external));
}

} // namespace TeleForge::Sync::BootstrapConfig
