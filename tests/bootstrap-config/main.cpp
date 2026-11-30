#include "tfc/features/sync/teleforge_bootstrap_config.h"
#include "tfc/features/sync/teleforge_bootstrap_crypto.h"

#include "tfc/features/sync/teleforge_bootstrap_payload.h"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace TeleForge::Sync::BootstrapConfig;
namespace Crypto = TeleForge::Sync::BootstrapCrypto;

void Check(bool condition, const char *message) {
	if (!condition) {
		std::cerr << message << '\n';
		std::exit(1);
	}
}

int main() {
	External e;
	e.host = "db.example.org";
	e.port = 5432;
	e.database = "main";
	e.user = "user";
	e.password = "secret";
	e.certificate = CertificateReference{ 123, 456 };
	for (const auto engine : { External::Engine::PostgreSQL, External::Engine::MySQL }) {
		e.engine = engine;
		const auto bytes = Serialize(e);
		Check(bool(bytes), "external serialization failed");
		const auto parsed = Parse(*bytes);
		Check(parsed && Serialize(*parsed) == bytes, "external roundtrip failed");
		const auto encrypted = Crypto::Encrypt(*bytes, "password");
		Check(bool(encrypted), "encryption failed");
		const auto plain = Crypto::Decrypt(*encrypted, "password");
		Check(plain && Parse(*plain) && Serialize(*Parse(*plain)) == bytes, "crypto roundtrip failed");
		for (size_t i = 0; i < bytes->size(); ++i) {
			Check(!Parse(std::string_view(*bytes).substr(0, i)), "truncation accepted");
		}
		Check(!Parse(*bytes + 'x'), "trailing data accepted");
		auto bad = *bytes;
		bad[6] = 2;
		Check(!Parse(bad), "unknown version accepted");
		bad = *bytes; bad[7] = 3;
		Check(!Parse(bad), "unknown kind accepted");
		bad = *bytes; bad[8] = 3;
		Check(!Parse(bad), "unknown engine accepted");
		bad = *bytes; bad[9] = char(0xff);
		Check(!Parse(bad), "oversize length accepted");
		bad = *bytes; bad[bytes->size() - 13] = 2;
		Check(!Parse(bad), "invalid certificate flag accepted");
	}
	e.certificate.reset();
	Check(bool(Serialize(e)), "system trust rejected");
	e.password.clear();
	Check(bool(Serialize(e)), "empty password rejected");
	e.port = 0; Check(!Serialize(e), "zero port accepted"); e.port = 65535;
	Check(bool(Serialize(e)), "maximum port rejected");
	e.host = std::string(253, 'a'); Check(bool(Serialize(e)), "maximum host rejected");
	e.host += 'a'; Check(!Serialize(e), "oversize host accepted");
	e.host = "db"; e.user = std::string(4096, 'a'); Check(bool(Serialize(e)), "maximum field rejected");
	e.user += 'a'; Check(!Serialize(e), "oversize field accepted");
	e.user = std::string("a\0b", 3); Check(!Serialize(e), "NUL accepted"); e.user = "user";
	e.certificate = CertificateReference{ 0, 1 }; Check(!Serialize(e), "zero peer accepted");
	e.certificate = CertificateReference{ 1, 0 }; Check(!Serialize(e), "zero message accepted");
	e.certificate = CertificateReference{ uint64_t(std::numeric_limits<int64_t>::max()), uint32_t(std::numeric_limits<int32_t>::max()) };
	Check(bool(Serialize(e)), "maximum IDs rejected");
	e.certificate->peerId++; Check(!Serialize(e), "oversize peer accepted");
	e.certificate->peerId = 1; e.certificate->messageId++; Check(!Serialize(e), "oversize message accepted");
	const auto local = Serialize(SQLiteService{ "local.db" });
	Check(local && Parse(*local) && Serialize(*Parse(*local)) == local, "local roundtrip failed");
	Check(!Serialize(SQLiteService{}), "empty path accepted");
	Check(!Parse(std::string(20000, 'x')), "oversize input accepted");
	namespace Payload = TeleForge::Sync::BootstrapPayload;
	const auto salt = std::string(16, 'a');
	const auto otherSalt = std::string(16, 'b');
	e.certificate.reset();
	e.password = "unique-test-database-secret";
	const auto document = Payload::Encode(e, salt, "archive password");
	Check(document && document->find(e.password) == std::string::npos, "plaintext config exposed");
	const auto decoded = Payload::Decode(*document, salt, "archive password");
	Check(decoded && Serialize(*decoded) == Serialize(e), "document roundtrip failed");
	Check(!Payload::Decode(*document, salt, "wrong password"), "wrong password accepted");
	Check(!Payload::Decode(*document, otherSalt, "archive password"), "note salt mismatch accepted");
	auto tampered = *document;
	tampered.replace(Payload::kMagic.size(), salt.size(), otherSalt);
	Check(!Payload::Decode(tampered, otherSalt, "archive password"), "salt substitution accepted");
	tampered = *document;
	tampered.back() ^= 1;
	Check(!Payload::Decode(tampered, salt, "archive password"), "damaged document accepted");
	Check(!Payload::Encode(e, {}, "archive password"), "missing salt accepted");
	std::cout << "bootstrap config tests passed\n";
}
