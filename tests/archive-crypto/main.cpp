#include "tfc/features/sync/teleforge_archive_crypto.h"
#include "tfc/features/sync/teleforge_archive_event.h"

#include <cstdlib>
#include <iostream>
#include <string>

using namespace TeleForge::Cloud;
namespace Crypto = TeleForge::Cloud::ArchiveCrypto;

void Check(bool value, int line) {
	if (!value) {
		std::cerr << "archive crypto test failed at line " << line << '\n';
		std::exit(1);
	}
}
#define CHECK(x) Check(bool(x), __LINE__)

int main() {
	const auto key = std::string(32, 'k');
	const auto otherKey = std::string(32, 'q');
	const auto tenant = std::string(64, 'a');
	const auto id = std::string("event-1");
	ArchiveEvent event;
	event.accountId = 42; event.dialogId = 7; event.messageId = 12;
	event.text = std::string("secret\0text", 11);
	const auto encoded = EncodeArchiveEvent(event);
	CHECK(encoded);
	const auto sealed = Crypto::Encrypt(key, tenant, id, 1, *encoded);
	CHECK(sealed);
	const auto opened = Crypto::Decrypt(key, tenant, id, 1, *sealed);
	CHECK(opened && *opened == *encoded);
	const auto decoded = DecodeArchiveEvent(*opened);
	CHECK(decoded && decoded->text == event.text);
	const auto again = Crypto::Encrypt(key, tenant, id, 1, *encoded);
	CHECK(again && *again != *sealed);
	CHECK(!Crypto::Decrypt(otherKey, tenant, id, 1, *sealed));
	CHECK(!Crypto::Decrypt(key, std::string(64, 'b'), id, 1, *sealed));
	CHECK(!Crypto::Decrypt(otherKey, std::string(64, 'b'), id, 1, *sealed));
	CHECK(!Crypto::Decrypt(key, tenant, "event-2", 1, *sealed));
	CHECK(!Crypto::Decrypt(key, tenant, id, 2, *sealed));
	CHECK(!Crypto::Decrypt(key, "a", "bc", 1, *Crypto::Encrypt(key, "ab", "c", 1, *encoded)));
	for (std::size_t i = 0; i != sealed->size(); ++i) {
		auto altered = *sealed; altered[i] ^= 1;
		CHECK(!Crypto::Decrypt(key, tenant, id, 1, altered));
		CHECK(!Crypto::Decrypt(key, tenant, id, 1, { sealed->begin(), sealed->begin() + i }));
	}
	auto extra = *sealed; extra.push_back(0);
	CHECK(!Crypto::Decrypt(key, tenant, id, 1, extra));
	CHECK(!Crypto::Encrypt("", tenant, id, 1, *encoded));
	CHECK(!Crypto::Encrypt(std::string(31, 'k'), tenant, id, 1, *encoded));
	CHECK(!Crypto::Decrypt(std::string(33, 'k'), tenant, id, 1, *sealed));
	CHECK(!Crypto::Encrypt(key, "", id, 1, *encoded));
	CHECK(!Crypto::Encrypt(key, tenant, "", 1, *encoded));
	CHECK(!Crypto::Encrypt(key, tenant, id, 0, *encoded));
	CHECK(!Crypto::Encrypt(key, std::string(1025, 't'), id, 1, *encoded));
	const auto empty = Crypto::Encrypt(key, tenant, id, 1, {});
	CHECK(empty && Crypto::Decrypt(key, tenant, id, 1, *empty) == std::vector<std::uint8_t>());
	const auto max = std::vector<std::uint8_t>(Crypto::kMaxPayload, 123);
	const auto maxSealed = Crypto::Encrypt(key, tenant, id, 1, max);
	CHECK(maxSealed && Crypto::Decrypt(key, tenant, id, 1, *maxSealed) == max);
	CHECK(!Crypto::Encrypt(key, tenant, id, 1, std::vector<std::uint8_t>(Crypto::kMaxPayload + 1)));
	CHECK(!Crypto::Decrypt(key, tenant, id, 1, std::vector<std::uint8_t>(Crypto::kMaxPayload + 34)));
}
