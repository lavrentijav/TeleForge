#pragma once

#include "tfc/features/sync/teleforge_bootstrap_config.h"
#include "tfc/features/sync/teleforge_bootstrap_crypto.h"

#include <openssl/crypto.h>

namespace TeleForge::Sync::BootstrapPayload {

// Saved Messages document: magic + public archive salt + encrypted payload.
// The inner salt authenticates the public salt independently of the note.
inline constexpr std::string_view kMagic = "TFSAVED1";
inline constexpr auto kSaltSize = 16;
inline constexpr auto kMaxSize = 16 * 1024;

[[nodiscard]] inline std::optional<std::string> Encode(
		const BootstrapConfig::Config &config,
		std::string_view archiveSalt,
		std::string_view password) {
	if (archiveSalt.size() != kSaltSize) return std::nullopt;
	auto plain = BootstrapConfig::Serialize(config);
	if (!plain) return std::nullopt;
	plain->append(archiveSalt);
	const auto encrypted = BootstrapCrypto::Encrypt(*plain, password);
	OPENSSL_cleanse(plain->data(), plain->size());
	if (!encrypted || kMagic.size() + kSaltSize + encrypted->size() > kMaxSize) {
		return std::nullopt;
	}
	return std::string(kMagic).append(archiveSalt).append(*encrypted);
}

[[nodiscard]] inline std::optional<BootstrapConfig::Config> Decode(
		std::string_view document,
		std::string_view noteSalt,
		std::string_view password) {
	const auto headerSize = kMagic.size() + kSaltSize;
	if (document.size() <= headerSize || document.size() > kMaxSize
		|| document.substr(0, kMagic.size()) != kMagic
		|| noteSalt.size() != kSaltSize
		|| document.substr(kMagic.size(), kSaltSize) != noteSalt) {
		return std::nullopt;
	}
	auto plain = BootstrapCrypto::Decrypt(document.substr(headerSize), password);
	if (!plain) return std::nullopt;
	const auto bytes = std::string_view(*plain);
	const auto size = bytes.size();
	auto result = (size > kSaltSize && bytes.substr(size - kSaltSize) == noteSalt)
		? BootstrapConfig::Parse(bytes.substr(0, size - kSaltSize))
		: std::nullopt;
	OPENSSL_cleanse(plain->data(), plain->size());
	return result;
}

} // namespace TeleForge::Sync::BootstrapPayload
