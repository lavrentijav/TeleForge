#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace TeleForge::Sync::BootstrapConfig {

// V1 strings are nonempty byte strings without NUL/control bytes. They are
// limited to 4096 bytes (host: 253). Password may be empty, but is secret.
// A certificate reference identifies an encrypted document by positive peer
// and message IDs; resolving and decrypting it is the caller's responsibility.
struct CertificateReference {
	uint64_t peerId = 0;
	uint32_t messageId = 0;
};

struct External {
	enum class Engine : uint8_t { PostgreSQL = 1, MySQL = 2 };
	Engine engine = Engine::PostgreSQL;
	std::string host;
	uint16_t port = 0;
	std::string database;
	std::string user;
	std::string password;
	std::optional<CertificateReference> certificate;
	// TLS with certificate chain and hostname verification is mandatory.
	// Without a reference, use the platform trust store.
};

struct SQLiteService {
	std::string databasePath;
};

using Config = std::variant<External, SQLiteService>;

// Canonical binary V1, suitable as the opaque input to BootstrapCrypto::Encrypt.
// Serialize and Parse return nullopt for invalid data. Neither logs secrets.
// Serialized plaintext and Config contain secrets: the caller owns their lifetime
// and must protect them, encrypt before persistence, and avoid logging them.
[[nodiscard]] std::optional<std::string> Serialize(const Config &config);
[[nodiscard]] std::optional<Config> Parse(std::string_view bytes);

} // namespace TeleForge::Sync::BootstrapConfig
