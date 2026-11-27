#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace TeleForge::Sync::BootstrapCrypto {

// Version 1: "TFBOOT" + version byte (1) + 16-byte salt + 12-byte
// nonce + ciphertext + 16-byte GCM tag. The entire header is GCM AAD.
// The key is PBKDF2-HMAC-SHA256(password bytes, salt, 300000, 32).
// Passwords are nonempty byte strings; callers must use the same encoding.
// Payloads are opaque bytes, limited to 16 MiB. Empty payloads are valid.
// A null result means invalid input, authentication failure, or crypto failure.
[[nodiscard]] std::optional<std::string> Encrypt(
	std::string_view plaintext,
	std::string_view password);
[[nodiscard]] std::optional<std::string> Decrypt(
	std::string_view envelope,
	std::string_view password);

} // namespace TeleForge::Sync::BootstrapCrypto
