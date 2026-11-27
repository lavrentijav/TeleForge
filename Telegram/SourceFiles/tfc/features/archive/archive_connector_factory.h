#pragma once

#include "tfc/features/sync/teleforge_archive_connector.h"

#include <memory>
#include <string>

struct pg_conn;
struct st_mysql;

namespace TeleForge::Archive {

// Which database an archive destination talks to. The module only ever sees
// Cloud::ArchiveConnector; this is the single place that knows the concrete types.
enum class ConnectorKind {
	Postgres,
	MySql,
	Sqlite,
};

struct ConnectorParams {
	pg_conn *pg = nullptr;        // Borrowed, connected, exclusively owned (Postgres).
	st_mysql *mysql = nullptr;    // Borrowed, connected, exclusively owned (MySql).
	std::string sqlitePath;       // File to open or create (Sqlite).
};

// Throws std::invalid_argument when the parameter the kind needs is missing.
[[nodiscard]] std::unique_ptr<Cloud::ArchiveConnector> MakeConnector(
	ConnectorKind kind,
	const ConnectorParams &params);

} // namespace TeleForge::Archive
