#include "tfc/features/sync/teleforge_archive_sqlite.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace TeleForge::Cloud;

void RequireAt(bool value, int line) {
	if (!value) throw std::runtime_error("test assertion failed at line " + std::to_string(line));
}
#define Require(x) RequireAt((x), __LINE__)
template <typename F> void Throws(F f) {
	try { f(); } catch (const std::exception &) { return; }
	throw std::runtime_error("expected exception");
}
template <typename E, typename F> void ThrowsAs(F f) {
	try { f(); } catch (const E &) { return; } catch (...) {
		throw std::runtime_error("wrong exception type");
	}
	throw std::runtime_error("expected exception");
}

OutboxEntry Entry(int version, std::vector<unsigned char> data) {
	return OutboxEntry{Outbox::NewId(), version, std::move(data)};
}

int main() {
	const auto dir = std::filesystem::temp_directory_path() / ("teleforge-archive-" + Outbox::NewId());
	std::filesystem::create_directory(dir);
	try {
		const auto path = (dir / "archive.db").string();
		const auto tenant = std::string(64, 'a');
		const auto other = std::string(64, 'b');
		{
			ArchiveSqlite archive(path);
			archive.ensureSchema();

			// Exact retry succeeds; conflicts throw.
			const auto a = Entry(1, {1, 2, 3});
			archive.insert(tenant, a);
			archive.insert(tenant, a);
			auto changed = a;
			changed.ciphertext = {1, 2, 4};
			ThrowsAs<std::runtime_error>([&] { archive.insert(tenant, changed); });
			changed = a;
			changed.version = 2;
			ThrowsAs<std::runtime_error>([&] { archive.insert(tenant, changed); });
			archive.insert(tenant, a);

			// Tenants are isolated.
			archive.insert(other, a);
			auto different = a;
			different.ciphertext = {9};
			Throws([&] { archive.insert(tenant, different); });

			// Batch is all-or-nothing.
			const auto b = Entry(1, {5}), c = Entry(1, {6});
			auto conflict = a;
			conflict.ciphertext = {7};
			ThrowsAs<std::runtime_error>([&] { archive.insertBatch(tenant, {b, conflict, c}); });
			archive.beginRecovery(tenant);
			auto page = archive.nextRecoveryPage(8);
			archive.endRecovery();
			Require(page.size() == 1 && page[0].id == a.id);
			archive.insertBatch(tenant, {});
			archive.insertBatch(tenant, {b, a, c});
			archive.insertBatch(tenant, {b, a, c});

			// Validation.
			const auto good = Entry(1, {1});
			ThrowsAs<std::invalid_argument>([&] { archive.insert("abc", good); });
			ThrowsAs<std::invalid_argument>([&] { archive.insert(std::string(64, 'A'), good); });
			ThrowsAs<std::invalid_argument>([&] { archive.insert(tenant, OutboxEntry{"not-a-uuid", 1, {1}}); });
			ThrowsAs<std::invalid_argument>([&] { archive.insert(tenant, OutboxEntry{Outbox::NewId(), 0, {1}}); });
			ThrowsAs<std::invalid_argument>([&] { archive.insert(tenant, OutboxEntry{Outbox::NewId(), 1, {}}); });
			ThrowsAs<std::invalid_argument>([&] {
				archive.insert(tenant, OutboxEntry{Outbox::NewId(), 1,
					std::vector<unsigned char>(16781312 + 1, 1)});
			});
			ThrowsAs<std::invalid_argument>([&] { archive.insertBatch(tenant, {good, OutboxEntry{"x", 1, {1}}}); });
			ThrowsAs<std::invalid_argument>([&] { archive.beginRecovery("abc"); });
			archive.insert(tenant, OutboxEntry{Outbox::NewId(), 1,
				std::vector<unsigned char>(16781312, 7)});
		}

		// Persistence across reopen; ordered pages.
		const auto rpath = (dir / "recovery.db").string();
		std::vector<std::string> ids;
		{
			ArchiveSqlite archive(rpath);
			for (auto i = 0; i != 5; ++i) {
				const auto e = Entry(1, {static_cast<unsigned char>(i + 1)});
				ids.push_back(e.id);
				archive.insert(tenant, e);
			}
			archive.insert(other, Entry(1, {42}));
		}
		std::sort(ids.begin(), ids.end());
		{
			ArchiveSqlite archive(rpath);
			ArchiveSqlite writer(rpath);
			archive.beginRecovery(tenant);
			ThrowsAs<std::logic_error>([&] { archive.insert(tenant, Entry(1, {1})); });
			ThrowsAs<std::logic_error>([&] { archive.insertBatch(tenant, {Entry(1, {1})}); });
			ThrowsAs<std::logic_error>([&] { archive.beginRecovery(tenant); });
			ThrowsAs<std::invalid_argument>([&] { archive.nextRecoveryPage(0); });
			ThrowsAs<std::invalid_argument>([&] { archive.nextRecoveryPage(9); });
			auto p1 = archive.nextRecoveryPage(2);
			// Written by another instance after the snapshot began.
			writer.insert(tenant, Entry(1, {99}));
			auto p2 = archive.nextRecoveryPage(2);
			auto p3 = archive.nextRecoveryPage(2);
			auto p4 = archive.nextRecoveryPage(2);
			auto p5 = archive.nextRecoveryPage(2);
			Require(p1.size() == 2 && p2.size() == 2 && p3.size() == 1);
			Require(p4.empty() && p5.empty());
			std::vector<std::string> got;
			for (const auto *page : {&p1, &p2, &p3}) for (const auto &e : *page) got.push_back(e.id);
			Require(got == ids);
			Require(p1[0].ciphertext == std::vector<unsigned char>{1} || p1[0].version == 1);
			archive.endRecovery();
			archive.cancelRecovery();
			archive.cancelRecovery();
			ThrowsAs<std::logic_error>([&] { archive.endRecovery(); });
			ThrowsAs<std::invalid_argument>([&] { archive.nextRecoveryPage(2); });

			// A fresh scan sees the later write; the other tenant stays hidden.
			archive.beginRecovery(tenant);
			auto all = archive.nextRecoveryPage(8);
			Require(all.size() == 6);
			archive.cancelRecovery();
			archive.cancelRecovery();
			archive.insert(tenant, Entry(1, {8}));

			archive.beginRecovery(other);
			Require(archive.nextRecoveryPage(8).size() == 1);
			Require(archive.nextRecoveryPage(8).empty());
			archive.endRecovery();
			archive.beginRecovery(std::string(64, 'c'));
			Require(archive.nextRecoveryPage(8).empty());
			archive.cancelRecovery();
		}
		{
			ArchiveSqlite archive(rpath);
			archive.beginRecovery(tenant);
			Require(archive.nextRecoveryPage(8).size() == 7);
			Require(archive.nextRecoveryPage(8).empty());
			archive.endRecovery();
		}
		// Refuse a foreign sqlite file.
		{
			const auto foreign = (dir / "foreign.db").string();
			std::FILE *f = std::fopen(foreign.c_str(), "wb");
			std::fputs("this is not a database, just some text padding padding padding", f);
			std::fclose(f);
			Throws([&] { ArchiveSqlite bad(foreign); });
		}
	} catch (const std::exception &e) {
		std::filesystem::remove_all(dir);
		std::cerr << "FAILED: " << e.what() << '\n';
		return 1;
	}
	std::filesystem::remove_all(dir);
	std::cout << "archive-sqlite tests passed\n";
	return 0;
}
