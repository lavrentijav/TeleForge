#include "tfc/features/archive/archive_connector_factory.h"
#include "tfc/features/sync/teleforge_cloud_outbox.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace TeleForge;

void Require(bool value) { if (!value) throw std::runtime_error("test assertion failed"); }
template <typename F> void Throws(F f) {
	try { f(); } catch (const std::exception &) { return; }
	throw std::runtime_error("expected exception");
}

int main() {
	const auto dir = std::filesystem::temp_directory_path() / ("teleforge-factory-" + Cloud::Outbox::NewId());
	std::filesystem::create_directory(dir);
	try {
		// SQLite needs a path and then behaves as a connector.
		Throws([&] { Archive::MakeConnector(Archive::ConnectorKind::Sqlite, {}); });
		Archive::ConnectorParams params;
		params.sqlitePath = (dir / "archive.db").string();
		{
			const auto connector = Archive::MakeConnector(Archive::ConnectorKind::Sqlite, params);
			Require(connector != nullptr);
			connector->ensureSchema();
			const auto tenant = std::string(64, 'a');
			const Cloud::OutboxEntry entry{ Cloud::Outbox::NewId(), 1, { 1, 2, 3 } };
			connector->insertBatch(tenant, { entry });
			connector->insertBatch(tenant, { entry });
		}
		// Remote kinds refuse to run without their connection.
		Throws([&] { Archive::MakeConnector(Archive::ConnectorKind::Postgres, {}); });
		Throws([&] { Archive::MakeConnector(Archive::ConnectorKind::MySql, {}); });
		std::filesystem::remove_all(dir);
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		std::filesystem::remove_all(dir);
		return 1;
	}
}
