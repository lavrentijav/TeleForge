#include "tfc/features/sync/teleforge_archive_pg.h"

#include <libpq-fe.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

using namespace TeleForge::Cloud;
using Connection = std::unique_ptr<PGconn, decltype(&PQfinish)>;
using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;

void Check(bool ok, const char *message) {
	if (!ok) throw std::runtime_error(message);
}

Connection Connect(const char *port, const std::filesystem::path &expected) {
	const char *keys[] = {"hostaddr", "port", "user", "dbname", "sslmode", "connect_timeout", nullptr};
	const char *values[] = {"127.0.0.1", port, "isolated_test", "postgres", "disable", "5", nullptr};
	Connection connection(PQconnectdbParams(keys, values, 0), &PQfinish);
	Check(connection && PQstatus(connection.get()) == CONNECTION_OK, "isolated connection failed");
	Result result(PQexec(connection.get(), "SHOW data_directory"), &PQclear);
	Check(result && PQresultStatus(result.get()) == PGRES_TUPLES_OK
		&& PQntuples(result.get()) == 1, "cannot verify server data directory");
	Check(std::filesystem::equivalent(expected, PQgetvalue(result.get(), 0, 0)),
		"server does not use the temporary cluster");
	return connection;
}

void CheckEntry(const OutboxEntry &actual, const OutboxEntry &expected) {
	Check(actual.id == expected.id && actual.version == expected.version
		&& actual.ciphertext == expected.ciphertext, "recovered entry differs");
}

int main(int argc, char **argv) {
	try {
		Check(argc == 3, "run through run.py --run, not directly");
		auto reader = Connect(argv[1], argv[2]);
		auto writer = Connect(argv[1], argv[2]);
		ArchivePg archive(reader.get()), concurrent(writer.get());
		const auto tenant = std::string(64, 'a');
		const auto other = std::string(64, 'b');
		const OutboxEntry first{"00000000-0000-4000-8000-000000000001", 1, {0, 1, 255}};
		const OutboxEntry second{"00000000-0000-4000-8000-000000000002", 2, {3, 0, 4}};
		archive.ensureSchema();
		archive.ensureSchema();
		std::cout << "PASS schema and repeated schema creation\n";
		archive.insert(tenant, first);
		archive.insert(tenant, first);
		const OutboxEntry otherEntry{"00000000-0000-4000-8000-000000000003", 1, {9}};
		archive.insert(other, otherEntry);
		auto conflict = first;
		conflict.ciphertext = {42};
		bool rejected = false;
		try { archive.insert(tenant, conflict); } catch (const std::runtime_error &) { rejected = true; }
		Check(rejected, "conflicting ciphertext was accepted");
		Check(PQtransactionStatus(reader.get()) == PQTRANS_IDLE, "conflict did not roll back");
		std::cout << "PASS insert, retry, tenant isolation and conflicting ciphertext\n";
		archive.beginRecovery(tenant);
		auto page = archive.nextRecoveryPage(1);
		Check(page.size() == 1, "first recovery page size");
		CheckEntry(page[0], first);
		concurrent.insert(tenant, second);
		Check(archive.nextRecoveryPage(1).empty(), "snapshot saw a later commit");
		archive.endRecovery();
		archive.beginRecovery(tenant);
		page = archive.nextRecoveryPage(1);
		Check(page.size() == 1, "fresh recovery first page size");
		CheckEntry(page[0], first);
		page = archive.nextRecoveryPage(1);
		Check(page.size() == 1, "fresh recovery second page size");
		CheckEntry(page[0], second);
		Check(archive.nextRecoveryPage(1).empty(), "fresh recovery has unexpected rows");
		archive.endRecovery();
		std::cout << "PASS paginated snapshot recovery and fresh scan\n";
		return 0;
	} catch (const std::exception &error) {
		std::cerr << "FAIL: " << error.what() << '\n';
		return 1;
	}
}
