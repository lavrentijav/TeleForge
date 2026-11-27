#include "tfc/features/sync/teleforge_archive_connector.h"
#include "tfc/features/sync/teleforge_cloud_drain.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <filesystem>
#include <map>
#include <iostream>
#include <stdexcept>
#include <string>


using namespace TeleForge::Cloud;

void Require(bool value) {
	if (!value) throw std::runtime_error("test assertion failed");
}
template <typename F> void Throws(F f) {
	try { f(); } catch (const std::exception &) { return; }
	throw std::runtime_error("expected exception");
}
void Sql(sqlite3 *db, const char *sql) {
	if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) throw std::runtime_error("test SQL failed");
}

class TestConnector final : public ArchiveConnector {
public:
	explicit TestConnector(CloudDrain::Sink sink) : sink(std::move(sink)) {}
	void ensureSchema() override { ++schemaCalls; }
	void insert(const std::string &tenant, const OutboxEntry &entry) override {
		Require(schemaCalls > 0);
		sink(tenant, entry);
	}
	void beginRecovery(const std::string &) override { throw std::logic_error("unexpected recovery"); }
	std::vector<OutboxEntry> nextRecoveryPage(int) override { throw std::logic_error("unexpected recovery"); }
	void endRecovery() override { throw std::logic_error("unexpected recovery"); }
	void cancelRecovery() noexcept override {}

	int schemaCalls = 0;
private:
	CloudDrain::Sink sink;
};

// Overrides only insertBatch: a single insert() reaching it means drain bypassed batching.
class BatchConnector final : public ArchiveConnector {
public:
	void ensureSchema() override { ++schemaCalls; }
	void insert(const std::string &, const OutboxEntry &) override {
		throw std::logic_error("unexpected single insert");
	}
	void insertBatch(const std::string &, const std::vector<OutboxEntry> &entries) override {
		batchSizes.push_back(entries.size());
		if (fail) throw std::runtime_error("batch rejected");
	}
	void beginRecovery(const std::string &) override { throw std::logic_error("unexpected recovery"); }
	std::vector<OutboxEntry> nextRecoveryPage(int) override { throw std::logic_error("unexpected recovery"); }
	void endRecovery() override { throw std::logic_error("unexpected recovery"); }
	void cancelRecovery() noexcept override {}

	int schemaCalls = 0;
	bool fail = false;
	std::vector<std::size_t> batchSizes;
};

int main() {

	const auto dir = std::filesystem::temp_directory_path() / ("teleforge-drain-" + Outbox::NewId());
	std::filesystem::create_directory(dir);
	try {
		const auto path = (dir / "a.db").string();
		const auto otherPath = (dir / "b.db").string();
		const auto tenant = std::string(64, 'a');
		const auto otherTenant = std::string(64, 'b');
		const OutboxEntry a{Outbox::NewId(), 1, {0, 255}}, b{Outbox::NewId(), 1, {3}}, c{Outbox::NewId(), 2, {4}};
		std::map<std::string, OutboxEntry> remote;
		int attempts = 0;
		bool failBefore = false, failAfter = false;
		auto sink = [&](const std::string &t, const OutboxEntry &e) {
			++attempts;
			if (failBefore) throw std::runtime_error("remote unavailable");
			const auto [it, inserted] = remote.emplace(t + e.id, e);
			if (!inserted && (it->second.version != e.version || it->second.ciphertext != e.ciphertext)) {
				throw std::runtime_error("remote conflict");
			}
			if (failAfter) throw std::runtime_error("lost commit response");
		};
		auto archive = TestConnector(sink);
		{
			auto box = Outbox::Create(path);
			auto other = Outbox::Create(otherPath);
			box.enqueue(a); box.enqueue(b); box.enqueue(c);
			other.enqueue(a);
			CloudDrain drain(box, tenant, archive), otherDrain(other, otherTenant, sink);
			Throws([&] { CloudDrain bad(box, "bad", sink); });
			Throws([&] { drain.drain(0); });
			Throws([&] { drain.drain(CloudDrain::kMaxBatch + 1); });
			Require(attempts == 0 && archive.schemaCalls == 0);
			failBefore = true;
			Throws([&] { drain.drain(2); });
			Require(box.pending(8).size() == 3 && remote.empty());
			failBefore = false; failAfter = true;
			Throws([&] { drain.drain(2); });
			Require(box.pending(8).size() == 3 && remote.size() == 1);
			failAfter = false;
			Require(drain.drain(1) == 1 && box.pending(8).size() == 2);
			Require(otherDrain.drain(1) == 1 && remote.size() == 2);
			Require(box.pending(8).front().id == b.id);
			// A remote writer pre-populates the same ID with different encrypted bytes.
			remote.emplace(tenant + b.id, OutboxEntry{b.id, b.version, {99}});
			Throws([&] { drain.drain(8); });
			Require(box.pending(8).size() == 2 && remote.count(tenant + c.id) == 0);
			remote[tenant + b.id] = OutboxEntry{b.id, b.version + 1, b.ciphertext};
			Throws([&] { drain.drain(8); });
			Require(box.pending(8).size() == 2);
			remote.erase(tenant + b.id);
			// Commit succeeds but the local ACK fails, as after a crash at that boundary.
			sqlite3 *raw = nullptr;
			Require(sqlite3_open(path.c_str(), &raw) == SQLITE_OK);
			Sql(raw, "CREATE TRIGGER fail_ack BEFORE UPDATE ON outbox BEGIN SELECT RAISE(ABORT, 'failure'); END");
			Throws([&] { drain.drain(8); });
			Require(box.pending(8).size() == 2 && remote.count(tenant + b.id) == 1);
			Require(archive.schemaCalls == 1);
			Sql(raw, "DROP TRIGGER fail_ack");
			Require(sqlite3_close(raw) == SQLITE_OK);
		}
		{
			auto box = Outbox::Open(path);
			CloudDrain drain(box, tenant, sink);
			Require(drain.drain(8) == 2 && box.pending(8).empty());
			Require(drain.drain(8) == 0);
			Throws([&] { box.enqueue(b); });
			Require(remote.size() == 4);
		}
		{
			// One drain pass hands the whole page to the connector in a single batch.
			auto box = Outbox::Create((dir / "batch.db").string());
			box.enqueue(a); box.enqueue(b); box.enqueue(c);
			BatchConnector batch;
			CloudDrain drain(box, tenant, batch);
			batch.fail = true;
			Throws([&] { drain.drain(8); });
			Require(box.pending(8).size() == 3 && batch.batchSizes == std::vector<std::size_t>{3});
			batch.fail = false;
			Require(drain.drain(8) == 3 && box.pending(8).empty());
			Require(batch.batchSizes == (std::vector<std::size_t>{3, 3}) && batch.schemaCalls == 1);
			Require(drain.drain(8) == 0 && batch.batchSizes.size() == 2);
		}
		std::filesystem::remove_all(dir);
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		std::filesystem::remove_all(dir);
		return 1;
	}
}
