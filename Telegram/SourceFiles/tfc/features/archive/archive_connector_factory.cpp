#include "tfc/features/archive/archive_connector_factory.h"

#include "tfc/features/sync/teleforge_archive_pg.h"
#include "tfc/features/sync/teleforge_archive_sqlite.h"
#ifndef TELEFORGE_ARCHIVE_NO_MYSQL
#include "tfc/features/sync/teleforge_archive_mysql.h"
#endif

#include <stdexcept>

namespace TeleForge::Archive {

std::unique_ptr<Cloud::ArchiveConnector> MakeConnector(
		ConnectorKind kind,
		const ConnectorParams &params) {
	switch (kind) {
	case ConnectorKind::Postgres:
		if (!params.pg) throw std::invalid_argument("missing PostgreSQL connection");
		return std::make_unique<Cloud::ArchivePg>(params.pg);
	case ConnectorKind::MySql:
#ifdef TELEFORGE_ARCHIVE_NO_MYSQL
		throw std::runtime_error("MySQL archive connector is not part of this build");
#else
		if (!params.mysql) throw std::invalid_argument("missing MySQL connection");
		return std::make_unique<Cloud::ArchiveMysql>(params.mysql);
#endif
	case ConnectorKind::Sqlite:
		if (params.sqlitePath.empty()) throw std::invalid_argument("missing SQLite archive path");
		return std::make_unique<Cloud::ArchiveSqlite>(params.sqlitePath);
	}
	throw std::invalid_argument("unknown archive connector kind");
}

} // namespace TeleForge::Archive
