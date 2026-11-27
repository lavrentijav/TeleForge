#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct sqlite3;

namespace TeleForge::Cloud {

struct OutboxEntry {
	std::string id;
	int version = 0;
	std::vector<unsigned char> ciphertext;
};

// This class never encrypts or authenticates data. See cloud-outbox/README.md.
class Outbox final {
public:
	// Create requires a new, dedicated path; Open only accepts an outbox database.
	static Outbox Create(const std::string &path);
	static Outbox Open(const std::string &path);
	static std::string NewId();

	Outbox(Outbox &&other) noexcept;
	Outbox &operator=(Outbox &&other) noexcept;
	Outbox(const Outbox &) = delete;
	Outbox &operator=(const Outbox &) = delete;
	~Outbox();

	// Identical pending entries are a no-op; conflicting or acknowledged IDs fail.
	void enqueue(const OutboxEntry &entry);
	std::vector<OutboxEntry> pending(int limit);
	// Call only after durable remote acceptance of this exact ID.
	void ack(const std::string &id);

	// Includes the durable acknowledgment marker.
	bool contains(const std::string &id);

private:
	explicit Outbox(sqlite3 *db);
	sqlite3 *_db = nullptr;
};

} // namespace TeleForge::Cloud
