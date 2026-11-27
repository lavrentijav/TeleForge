#include "tfc/features/sync/teleforge_journal_cloud_bridge.h"
#include "tfc/features/sync/teleforge_archive_crypto.h"

#include "tfc/features/sync/teleforge_cloud_drain.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <cstdio>
#include <stdexcept>
#include <string>

using namespace TeleForge::Cloud;
void require(bool value) { if (!value) throw std::runtime_error("test failed"); }
template <typename F> void fails(F f) { try { f(); } catch (const std::exception &) { return; } throw std::runtime_error("expected failure"); }
void testBatch() {
	const std::string source = "bridge-source.db", stage = "bridge-stage.db", queue = "bridge-queue.db";
	for (const auto &path : {source, stage, queue}) std::remove(path.c_str());
	const auto first = Outbox::NewId(), second = Outbox::NewId(), ordinary = Outbox::NewId();
	const std::string key(32, 'k'), tenant(64, 'a');
	sqlite3 *db = nullptr;
	require(sqlite3_open(source.c_str(), &db) == SQLITE_OK);
	const auto sql = std::string("CREATE TABLE MessageMutationJournal (id INTEGER PRIMARY KEY,"
		"eventId,kind,dialogId,messageId,editDate,text,textEntities,fakeId,userId,groupedId,"
		"peerId,fromId,topicId,date,flags,views,reactionsCount,fwdFlags,fwdFromId,fwdName,"
		"fwdDate,fwdPostAuthor,replyFlags,replyMessageId,replyPeerId,replyTopId,replyForumTopic,"
		"replySerialized,entityCreateDate,mediaPath,hqThumbPath,documentType,documentSerialized,"
		"thumbsSerialized,documentAttributesSerialized,mimeType,contentHash);"
		"INSERT INTO MessageMutationJournal(id,eventId,userId,kind,dialogId,messageId,text,textEntities) VALUES"
		"(1,'foreign',99,1,1,7,'other',x'00'),(2,'") + first
		+ "',42,1,1,7,'edit',x'00ff'),(3,'" + second + "',42,2,1,7,'delete',x''),(4,'" + ordinary + "',42,3,1,8,'ordinary',x'');";
	require(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
	require(sqlite3_close(db) == SQLITE_OK);
	std::vector<std::uint8_t> original;
	{
		auto bridge = JournalCloudBridge::Create(stage);
		auto outbox = Outbox::Create(queue);
		// Simulate death after enqueue, before the producer committed progress.
		ArchiveEvent e;
		e.accountId = 42; e.dialogId = 1; e.messageId = 7;
		e.text = "edit"; e.textEntities = {0, 255}; e.snapshot.emplace().userId = 42;
		bridge.enqueue(outbox, key, tenant, 42, first, e);
		original = outbox.pending(1).at(0).ciphertext;
	}
	{
		auto bridge = JournalCloudBridge::Open(stage);
		auto outbox = Outbox::Open(queue);
		auto called = false;
		CloudDrain fail(outbox, tenant, [&](const auto &, const auto &entry) {
			require(entry.id == first && entry.ciphertext == original);
			called = true;
			throw std::runtime_error("uncertain remote commit");
		});
		fails([&] { bridge.uploadBatch(source, outbox, fail, {}, tenant, 42, "destination", 1); });
		require(!called);
		fails([&] { bridge.uploadBatch(source, outbox, fail, key, tenant, 42, "destination", 1); });
		require(called && outbox.pending(1).size() == 1);
	}
	{
		auto bridge = JournalCloudBridge::Open(stage);
		auto outbox = Outbox::Open(queue);
		std::vector<std::string> sent;
		CloudDrain drain(outbox, tenant, [&](const auto &owner, const auto &entry) {
			const auto plain = ArchiveCrypto::Decrypt(key, owner, entry.id, entry.version, entry.ciphertext);
			require(plain.has_value());
			const auto event = DecodeArchiveEvent(*plain);
			require(event && event->accountId == 42 && entry.version == 1);
			if (entry.id == first) require(entry.ciphertext == original && event->textEntities == std::vector<std::uint8_t>{0, 255});
			else if (entry.id == second) require(event->kind == ArchiveEventKind::DeletedMessage);
			else require(entry.id == ordinary && event->kind == ArchiveEventKind::ObservedMessage
				&& event->snapshot && event->text == "ordinary");
			sent.push_back(entry.id);
		});
		fails([&] { bridge.uploadBatch(source, outbox, drain, std::string(32, 'x'), tenant, 42, "destination", 1); });
		require(sent.empty());
		for (const auto count : {1, 1, 1, 0}) {
			require(bridge.uploadBatch(source, outbox, drain, key, tenant, 42, "destination", 1) == count);
		}
		require(sent == std::vector<std::string>{first, second, ordinary} && outbox.pending(1).empty());
	}
	std::remove(queue.c_str());
	{
		auto bridge = JournalCloudBridge::Open(stage);
		auto outbox = Outbox::Create(queue);
		CloudDrain drain(outbox, tenant, [&](const auto &, const auto &) { require(false); });
		fails([&] { bridge.uploadBatch(source, outbox, drain, key, tenant, 42, "destination", 1); });
		require(outbox.pending(1).empty());
	}
	require(sqlite3_open_v2(source.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
	sqlite3_stmt *rows = nullptr;
	require(sqlite3_prepare_v2(db, "SELECT count(*) FROM MessageMutationJournal", -1, &rows, nullptr) == SQLITE_OK);
	require(sqlite3_step(rows) == SQLITE_ROW && sqlite3_column_int(rows, 0) == 4);
	sqlite3_finalize(rows);
	require(sqlite3_close(db) == SQLITE_OK);
	for (const auto &path : {source, stage, queue}) std::remove(path.c_str());
}

int main() {
	testBatch();
	const std::string stage = "journal-bridge-test-stage.db", queue = "journal-bridge-test-outbox.db";
	std::remove(stage.c_str()); std::remove(queue.c_str());
	{
		auto bridge = JournalCloudBridge::Create(stage);
		auto outbox = Outbox::Create(queue);
		const auto id = Outbox::NewId();
		const std::string key(32, 'k');
		ArchiveEvent event;
		event.accountId = 42; event.dialogId = 1; event.messageId = 7; event.text = "secret";
		event.snapshot.emplace().userId = 42;
		fails([&] { bridge.enqueue(outbox, "", "tenant", 42, id, event); });
		fails([&] { bridge.enqueue(outbox, key, "tenant", 43, id, event); });
		bridge.enqueue(outbox, key, "tenant", 42, id, event);
		const auto first = outbox.pending(10);
		require(first.size() == 1);
		const auto plain = ArchiveCrypto::Decrypt(key, "tenant", id, 1, first[0].ciphertext);
		require(plain && DecodeArchiveEvent(*plain)->text == "secret");
		bridge.enqueue(outbox, key, "tenant", 42, id, event);
		require(outbox.pending(10)[0].ciphertext == first[0].ciphertext);
		fails([&] { bridge.enqueue(outbox, std::string(32, 'x'), "tenant", 42, id, event); });
		fails([&] { bridge.enqueue(outbox, key, "other", 42, id, event); });
		event.text = "changed";
		fails([&] { bridge.enqueue(outbox, key, "tenant", 42, id, event); });
		event.text = "secret";
		outbox.ack(id);
		fails([&] { bridge.enqueue(outbox, key, "tenant", 42, id, event); });
	}
	std::remove(stage.c_str()); std::remove(queue.c_str());
}
