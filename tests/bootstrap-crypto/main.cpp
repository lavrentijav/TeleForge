#include "tfc/features/sync/teleforge_bootstrap_crypto.h"

#include <cstdlib>
#include <iostream>
#include <string>

using namespace TeleForge::Sync::BootstrapCrypto;

void Check(bool condition, const char *message) {
	if (!condition) {
		std::cerr << message << '\n';
		std::exit(1);
	}
}

int main() {
	const auto password = std::string("pass\0word", 9);
	const auto data = std::string("config\0data", 11);
	const auto encrypted = Encrypt(data, password);
	Check(encrypted.has_value(), "encrypt failed");
	Check(Decrypt(*encrypted, password) == data, "roundtrip failed");
	const auto second = Encrypt(data, password);
	Check(second && *second != *encrypted, "salt and nonce must be random");
	Check(encrypted->substr(7, 16) != second->substr(7, 16), "salt repeated");
	Check(encrypted->substr(23, 12) != second->substr(23, 12), "nonce repeated");
	Check(!Decrypt(*encrypted, "wrong"), "wrong password accepted");
	Check(!Decrypt(*encrypted, {}), "empty password accepted for decryption");
	Check(!Encrypt(data, {}), "empty password accepted for encryption");
	const auto empty = Encrypt({}, password);
	Check(empty && Decrypt(*empty, password) == std::string(), "empty roundtrip failed");
	for (size_t i = 0; i != encrypted->size(); ++i) {
		auto tampered = *encrypted;
		tampered[i] ^= 1;
		Check(!Decrypt(tampered, password), "tampering accepted");
	}
	for (size_t i = 0; i != encrypted->size(); ++i) {
		Check(!Decrypt(std::string_view(*encrypted).substr(0, i), password), "truncation accepted");
	}
	Check(!Decrypt(*encrypted + 'x', password), "trailing data accepted");
	Check(!Decrypt("TFSYNC1\0legacy", password), "legacy format accepted");
	Check(!Encrypt(std::string(16 * 1024 * 1024 + 1, 'x'), password), "oversize payload accepted");
	std::cout << "bootstrap crypto tests passed\n";
}
