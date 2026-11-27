#include "tfc/features/archive/archive_module.h"
#include "tfc/features/sync/teleforge_archive_crypto.h"
#include "tfc/features/sync/teleforge_profile_archive.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <cstdio>
#include <iostream>
#include <memory>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>

using namespace TeleForge;
using namespace TeleForge::Cloud;

void Require(bool value) { if (!value) throw std::runtime_error("test assertion failed"); }

// In-memory destination with Pg-like semantics: exact repeats succeed, conflicts throw,
// a batch is all or nothing.
class FakeCloud final : public ArchiveConnector {
public:
	struct State {
		std::map<std::string, OutboxEntry> rows;
		bool down = false;
		int batches = 0;
	};
	explicit FakeCloud(State &state) : _state(state) {}
	void ensureSchema() override {}
	void insert(const std::string &tenant, const OutboxEntry &entry) override { insertBatch(tenant, {entry}); }
	void insertBatch(const std::string &tenant, const std::vector<OutboxEntry> &entries) override {
		if (_state.down) throw std::runtime_error("cloud unreachable");
		++_state.batches;
		auto staged = _state.rows;
		for (const auto &e : entries) {
			const auto [it, inserted] = staged.emplace(tenant + e.id, e);
			if (!inserted && (it->second.version != e.version || it->second.ciphertext != e.ciphertext)) {
				throw std::runtime_error("conflict");
			}
		}
		_state.rows = std::move(staged);
	}
	void beginRecovery(const std::string &tenant) override {
		_snapshot.clear(); _position = 0;
		for (const auto &[key, entry] : _state.rows) {
			if (key.compare(0, tenant.size(), tenant) == 0) _snapshot.push_back(entry);
		}
	}
	std::vector<OutboxEntry> nextRecoveryPage(int limit) override {
		std::vector<OutboxEntry> page;
		while (_position < _snapshot.size() && int(page.size()) < limit) page.push_back(_snapshot[_position++]);
		return page;
	}
	void endRecovery() override {}
	void cancelRecovery() noexcept override {}
private:
	State &_state;
	std::vector<OutboxEntry> _snapshot;
	std::size_t _position = 0;
};

void MakeJournal(const std::string &path, const std::string &a, const std::string &b, const std::string &c) {
	sqlite3 *db = nullptr;
	Require(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
	const auto sql = std::string("CREATE TABLE MessageMutationJournal (id INTEGER PRIMARY KEY,"
		"eventId,kind,dialogId,messageId,editDate,text,textEntities,fakeId,userId,groupedId,"
		"peerId,fromId,topicId,date,flags,views,reactionsCount,fwdFlags,fwdFromId,fwdName,"
		"fwdDate,fwdPostAuthor,replyFlags,replyMessageId,replyPeerId,replyTopId,replyForumTopic,"
		"replySerialized,entityCreateDate,mediaPath,hqThumbPath,documentType,documentSerialized,"
		"thumbsSerialized,documentAttributesSerialized,mimeType,contentHash);"
		"INSERT INTO MessageMutationJournal(id,eventId,userId,kind,dialogId,messageId,text,textEntities) VALUES"
		"(1,'") + a + "',42,1,1,7,'edit',x'00ff'),(2,'" + b + "',42,2,1,7,'delete',x''),(3,'" + c
		+ "',42,3,1,8,'ordinary',x'');";
	Require(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
	Require(sqlite3_close(db) == SQLITE_OK);
}

Archive::Config MakeConfig(const std::string &journal, const std::string &key) {
	Archive::Config config;
	config.journalPath = journal;
	config.tenant = std::string(64, 'a');
	config.accountId = 42;
	config.key = key;
	config.destination = "test-destination";
	return config;
}

int main() {
	const auto dir = std::filesystem::temp_directory_path() / ("teleforge-archive-module-" + Outbox::NewId());
	std::filesystem::create_directory(dir);
	try {
		const auto journal = (dir / "journal.db").string();
		MakeJournal(journal, Outbox::NewId(), Outbox::NewId(), Outbox::NewId());
		FakeCloud::State cloud;
		const auto factory = [&]() -> std::unique_ptr<ArchiveConnector> {
			if (cloud.down) throw std::runtime_error("cannot connect");
			return std::make_unique<FakeCloud>(cloud);
		};

		// A wrong key size never throws into the caller and never reaches the cloud.
		{
			Archive::Module bad(MakeConfig(journal, "short"), factory);
			const auto result = bad.upload(8);
			Require(!result.ok && result.sent == 0 && !result.error.empty() && cloud.rows.empty());
		}

		Archive::Module module(MakeConfig(journal, std::string(32, 'k')), factory);

		// Cloud unreachable: reported, nothing lost, nothing sent.
		cloud.down = true;
		auto result = module.upload(8);
		Require(!result.ok && result.sent == 0 && !result.error.empty() && cloud.rows.empty());

		// Cloud reachable at connect but rejecting the write: still no loss.
		cloud.down = false;
		auto failing = FakeCloud::State();
		failing.down = true;
		Archive::Module rejected(MakeConfig(journal, std::string(32, 'k')), [&]() -> std::unique_ptr<ArchiveConnector> {
			return std::make_unique<FakeCloud>(failing);
		});
		result = rejected.upload(8);
		Require(!result.ok && failing.rows.empty());

		// Cloud back: everything queued while offline arrives, in one pass, as batches.
		result = module.upload(8);
		Require(result.ok && result.sent == 3 && !result.more && result.error.empty());
		Require(cloud.rows.size() == 3);

		// Nothing left; a repeat is a no-op, not a duplicate.
		result = module.upload(8);
		Require(result.ok && result.sent == 0 && cloud.rows.size() == 3);

		// A fresh module over the same files (app restart) resumes without resending.
		Archive::Module restarted(MakeConfig(journal, std::string(32, 'k')), factory);
		result = restarted.upload(8);
		Require(result.ok && result.sent == 0 && cloud.rows.size() == 3);

		// Presence and profile events: queued while the cloud is down, delivered on return,
		// readable through the profile reader, and never lost by a bad key.
		{
			Archive::Module bad(MakeConfig(journal, "short"), factory);
			Require(!bad.enqueue(ProfileArchiveEvent{42, 7, 1000, ExactPresence(ExactOnline{})}));
		}
		const auto before = cloud.rows.size();
		cloud.down = true;
		Require(module.enqueue(ProfileArchiveEvent{42, 7, 1000, ExactPresence(ExactOnline{})}));
		Require(module.enqueue(ProfileArchiveEvent{42, 7, 1010, ExactPresence(ExactOffline{1009})}));
		Require(module.enqueue(ProfileArchiveEvent{42, 7, 1020, ProfileSnapshot{"A", "B", "ab"}}));
		result = module.upload(8);
		Require(!result.ok && cloud.rows.size() == before);
		cloud.down = false;
		result = module.upload(8);
		Require(result.ok && result.sent == 3 && cloud.rows.size() == before + 3);
		Require(module.upload(8).sent == 0 && cloud.rows.size() == before + 3);
		// Wrong account in the event is rejected and never queued.
		Require(!module.enqueue(ProfileArchiveEvent{43, 7, 1030, ExactPresence(ExactOnline{})}));
		{
			FakeCloud reader(cloud);
			const auto view = ReadProfileArchive(reader, std::string(64, 'a'), std::string(32, 'k'), 42, 7);
			Require(view.profile && view.presence && view.lastExactOffline);
			Require(std::get<ProfileSnapshot>(view.profile->value).username == "ab");
		}

		std::filesystem::remove_all(dir);
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		std::filesystem::remove_all(dir);
		return 1;
	}
}
