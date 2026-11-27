#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "tfc/features/sync/teleforge_archive_mysql.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef TELEFORGE_WITH_MYSQL
#include <mysql.h>
#endif

using namespace TeleForge::Cloud;

namespace {

int failures = 0;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #condition); \
			++failures; \
		} \
	} while (false)

template <typename Exception, typename F>
bool Throws(F &&f) {
	try {
		f();
	} catch (const Exception &) {
		return true;
	} catch (...) {
		return false;
	}
	return false;
}

} // namespace

#ifndef TELEFORGE_WITH_MYSQL

// Compile-only check of the not-compiled branch: no MySQL headers involved.
int main() {
	int dummy = 0;
	auto message = std::string();
	try {
		ArchiveMysql repo(reinterpret_cast<st_mysql*>(&dummy));
	} catch (const std::runtime_error &e) {
		message = e.what();
	}
	CHECK(message == "MySQL support not compiled");
	CHECK(Throws<std::runtime_error>([&] { ArchiveMysql repo(nullptr); }));
	if (failures) return 1;
	std::cout << "archive_mysql stub: OK (not-compiled branch only; no database)\n";
	return 0;
}

#else // !TELEFORGE_WITH_MYSQL

namespace {

struct Params {
	std::string host = "127.0.0.1";
	std::string user, password, db;
	unsigned port = 3306;
};

Params Parse(const std::string &url) {
	auto result = Params();
	auto pos = std::size_t(0);
	while (pos < url.size()) {
		while (pos < url.size() && url[pos] == ' ') ++pos;
		const auto end = url.find(' ', pos);
		const auto token = url.substr(pos, end == std::string::npos ? end : end - pos);
		pos = (end == std::string::npos) ? url.size() : end;
		const auto eq = token.find('=');
		if (eq == std::string::npos) continue;
		const auto key = token.substr(0, eq), value = token.substr(eq + 1);
		if (key == "host") result.host = value;
		else if (key == "port") result.port = unsigned(std::stoul(value));
		else if (key == "user") result.user = value;
		else if (key == "password") result.password = value;
		else if (key == "dbname") result.db = value;
	}
	return result;
}

MYSQL *Connect(const Params &p) {
	const auto connection = mysql_init(nullptr);
	if (!connection || !mysql_real_connect(connection, p.host.c_str(), p.user.c_str(),
			p.password.empty() ? nullptr : p.password.c_str(), p.db.c_str(), p.port,
			nullptr, 0)) {
		std::fprintf(stderr, "connect failed: %s\n",
			connection ? mysql_error(connection) : "mysql_init");
		std::exit(2);
	}
	return connection;
}

bool InTransaction(MYSQL *connection) {
	return (connection->server_status & SERVER_STATUS_IN_TRANS) != 0;
}

std::string RandomHex(std::size_t size) {
	static std::random_device device;
	auto result = std::string();
	for (auto i = std::size_t(0); i != size; ++i) {
		result += "0123456789abcdef"[device() % 16];
	}
	return result;
}

std::vector<std::string> used;
std::string Tenant() {
	used.push_back(RandomHex(64));
	return used.back();
}

// Ordered by n: ids sort the same way as their numbers.
std::string Id(int n) {
	char buffer[40];
	std::snprintf(buffer, sizeof(buffer), "%08x-0000-4000-8000-000000000000", n);
	return buffer;
}

OutboxEntry Entry(int n, std::vector<unsigned char> data = {}) {
	if (data.empty()) data = { (unsigned char)n, 0, 255, (unsigned char)(n * 7) };
	return OutboxEntry{ Id(n), 1, std::move(data) };
}

std::vector<OutboxEntry> Scan(ArchiveConnector &repo, const std::string &tenant, int limit) {
	auto result = std::vector<OutboxEntry>();
	repo.beginRecovery(tenant);
	while (true) {
		auto page = repo.nextRecoveryPage(limit);
		if (page.empty()) break;
		CHECK(int(page.size()) <= limit);
		for (auto &entry : page) result.push_back(std::move(entry));
	}
	repo.endRecovery();
	return result;
}

bool Same(const OutboxEntry &a, const OutboxEntry &b) {
	return a.id == b.id && a.version == b.version && a.ciphertext == b.ciphertext;
}

void TestValidation(MYSQL *c) {
	CHECK(Throws<std::invalid_argument>([] { ArchiveMysql repo(nullptr); }));
	ArchiveMysql repo(c);
	const auto tenant = Tenant();
	const auto good = Entry(1);
	CHECK(Throws<std::invalid_argument>([&] { repo.insert("bad", good); }));
	CHECK(Throws<std::invalid_argument>([&] { repo.insert(std::string(64, 'A'), good); }));
	auto bad = good;
	bad.id = "00000000-0000-1000-8000-000000000001"; // not v4
	CHECK(Throws<std::invalid_argument>([&] { repo.insert(tenant, bad); }));
	bad = good; bad.version = 0;
	CHECK(Throws<std::invalid_argument>([&] { repo.insert(tenant, bad); }));
	bad = good; bad.ciphertext.clear();
	CHECK(Throws<std::invalid_argument>([&] { repo.insert(tenant, bad); }));
	bad = good; bad.ciphertext.assign(16 * 1024 * 1024 + 4096 + 1, 1);
	CHECK(Throws<std::invalid_argument>([&] { repo.insert(tenant, bad); }));
	CHECK(Throws<std::invalid_argument>([&] { repo.beginRecovery("bad"); }));
	CHECK(!InTransaction(c));
	CHECK(Scan(repo, tenant, 8).empty());
}

void TestInsertAndConflict(MYSQL *c) {
	ArchiveMysql repo(c);
	const auto a = Tenant(), b = Tenant();
	const auto first = Entry(1);
	repo.insert(a, first);
	repo.insert(a, first); // Exact retry.
	repo.insert(b, first); // Same ID, another tenant.
	auto conflict = first;
	conflict.ciphertext[0] ^= 1;
	CHECK(Throws<std::runtime_error>([&] { repo.insert(a, conflict); }));
	conflict = first; ++conflict.version;
	CHECK(Throws<std::runtime_error>([&] { repo.insert(a, conflict); }));
	CHECK(!InTransaction(c));
	const auto scanA = Scan(repo, a, 8), scanB = Scan(repo, b, 8);
	CHECK(scanA.size() == 1 && Same(scanA[0], first));
	CHECK(scanB.size() == 1 && Same(scanB[0], first));

	// Binary-safe round trip: every byte value, embedded zeros, then ~1 MiB.
	auto all = std::vector<unsigned char>();
	for (auto i = 0; i != 512; ++i) all.push_back((unsigned char)i);
	auto large = std::vector<unsigned char>(1024 * 1024);
	for (auto i = std::size_t(0); i != large.size(); ++i) large[i] = (unsigned char)(i * 31);
	repo.insert(a, Entry(2, all));
	repo.insert(a, Entry(3, large));
	repo.insert(a, Entry(3, large));
	const auto scan = Scan(repo, a, 8);
	CHECK(scan.size() == 3 && Same(scan[1], Entry(2, all)) && Same(scan[2], Entry(3, large)));
}

void TestBatch(MYSQL *c) {
	ArchiveMysql repo(c);
	const auto t = Tenant();
	repo.insertBatch(t, {}); // Empty is a no-op.
	CHECK(Scan(repo, t, 8).empty());

	repo.insert(t, Entry(1));
	repo.insertBatch(t, { Entry(1), Entry(2), Entry(3) }); // Exact retry + new.
	CHECK(Scan(repo, t, 8).size() == 3);

	auto conflict = Entry(1);
	conflict.ciphertext.push_back(9);
	CHECK(Throws<std::runtime_error>([&] {
		repo.insertBatch(t, { Entry(10), Entry(11), conflict });
	}));
	CHECK(!InTransaction(c));
	auto scan = Scan(repo, t, 8);
	CHECK(scan.size() == 3); // 10 and 11 were rolled back.

	auto invalid = Entry(12);
	invalid.version = -1;
	CHECK(Throws<std::invalid_argument>([&] { repo.insertBatch(t, { Entry(12), invalid }); }));
	CHECK(Scan(repo, t, 8).size() == 3); // Nothing written for an invalid page.

	// Duplicate IDs inside one batch: identical is fine, different conflicts.
	repo.insertBatch(t, { Entry(20), Entry(20) });
	auto different = Entry(21);
	different.ciphertext = { 1 };
	CHECK(Throws<std::runtime_error>([&] { repo.insertBatch(t, { Entry(21), different }); }));
	scan = Scan(repo, t, 8);
	CHECK(scan.size() == 4 && scan.back().id == Id(20));
}

void TestRecovery(MYSQL *c, MYSQL *other) {
	ArchiveMysql repo(c), writer(other);
	const auto t = Tenant(), u = Tenant();
	for (auto n = 5; n != 0; --n) repo.insert(t, Entry(n)); // Insert out of order.
	repo.insert(u, Entry(99));

	// Paging by every legal limit returns ID order and then EOF.
	for (auto limit = 1; limit <= 8; ++limit) {
		const auto scan = Scan(repo, t, limit);
		CHECK(scan.size() == 5);
		for (auto i = 0; i != int(scan.size()); ++i) CHECK(Same(scan[i], Entry(i + 1)));
	}
	CHECK(Scan(repo, u, 8).size() == 1);
	CHECK(Scan(repo, Tenant(), 8).empty());

	// Snapshot: a commit from another connection after begin stays invisible.
	repo.beginRecovery(t);
	CHECK(InTransaction(c));
	writer.insert(t, Entry(6));
	auto page = repo.nextRecoveryPage(2);
	CHECK(page.size() == 2 && page[0].id == Id(1) && page[1].id == Id(2));
	writer.insert(t, Entry(7));
	page = repo.nextRecoveryPage(8);
	CHECK(page.size() == 3 && page.back().id == Id(5));
	CHECK(repo.nextRecoveryPage(8).empty());
	CHECK(repo.nextRecoveryPage(8).empty()); // EOF is sticky.
	repo.endRecovery();
	CHECK(!InTransaction(c));
	CHECK(Scan(repo, t, 8).size() == 7); // A fresh scan sees them.

	// State and argument guards.
	CHECK(Throws<std::invalid_argument>([&] { repo.nextRecoveryPage(1); })); // Not begun.
	CHECK(Throws<std::logic_error>([&] { repo.endRecovery(); }));
	repo.beginRecovery(t);
	CHECK(Throws<std::invalid_argument>([&] { repo.nextRecoveryPage(0); }));
	CHECK(Throws<std::invalid_argument>([&] { repo.nextRecoveryPage(9); }));
	CHECK(Throws<std::logic_error>([&] { repo.beginRecovery(t); }));
	CHECK(Throws<std::logic_error>([&] { repo.ensureSchema(); }));
	CHECK(Throws<std::logic_error>([&] { repo.insert(t, Entry(30)); }));
	CHECK(Throws<std::logic_error>([&] { repo.insertBatch(t, { Entry(30) }); }));
	CHECK(repo.nextRecoveryPage(1).size() == 1); // Still usable after the rejects.
	repo.endRecovery();
}

void TestCancel(MYSQL *c, MYSQL *other) {
	const auto t = Tenant();
	{
		ArchiveMysql repo(c);
		repo.insert(t, Entry(1));
		repo.cancelRecovery(); // Never begun.
		repo.cancelRecovery();
		repo.beginRecovery(t);
		CHECK(InTransaction(c));
		repo.cancelRecovery();
		CHECK(!InTransaction(c));
		repo.cancelRecovery(); // Twice.
		CHECK(Throws<std::invalid_argument>([&] { repo.nextRecoveryPage(1); }));
		CHECK(Throws<std::logic_error>([&] { repo.endRecovery(); }));
		repo.insert(t, Entry(2)); // The connection is usable again.

		repo.beginRecovery(t);
		CHECK(repo.nextRecoveryPage(1).size() == 1);
		repo.endRecovery();
		repo.cancelRecovery(); // After a normal end.
		CHECK(!InTransaction(c));

		repo.beginRecovery(t); // Abandoned: the destructor must cancel.
		CHECK(InTransaction(c));
	}
	CHECK(!InTransaction(c));
	ArchiveMysql again(c);
	CHECK(Scan(again, t, 8).size() == 2);

	// A snapshot dropped by cancel must not hide later commits from a new scan.
	ArchiveMysql writer(other);
	again.beginRecovery(t);
	CHECK(again.nextRecoveryPage(1).size() == 1);
	again.cancelRecovery();
	writer.insert(t, Entry(3));
	CHECK(Scan(again, t, 8).size() == 3);
}

void Cleanup(MYSQL *c) {
	// Only rows of this run's random tenants are removed; the table is kept.
	for (const auto &tenant : used) {
		const auto sql = "DELETE FROM teleforge_archive_events_v1 WHERE tenant_id='"
			+ tenant + "'";
		mysql_real_query(c, sql.data(), (unsigned long)sql.size());
	}
}

} // namespace

int main() {
	const auto url = std::getenv("TF_TEST_MYSQL_URL");
	if (!url || !*url) {
		std::cout << "SKIPPED: TF_TEST_MYSQL_URL is not set\n";
		return 0;
	}
	const auto params = Parse(url);
	const auto c = Connect(params), other = Connect(params);
	{
		ArchiveMysql(c).ensureSchema();
		ArchiveMysql(c).ensureSchema(); // Idempotent.
	}
	TestValidation(c);
	TestInsertAndConflict(c);
	TestBatch(c);
	TestRecovery(c, other);
	TestCancel(c, other);
	Cleanup(c);
	mysql_close(other);
	mysql_close(c);
	if (failures) {
		std::fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	std::cout << "archive_mysql: all checks passed against a real server\n";
	return 0;
}

#endif // TELEFORGE_WITH_MYSQL
