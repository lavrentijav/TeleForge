#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace TeleForge::Cloud::ArchiveCrypto {

// Version 1: "TFAR" + envelope version byte + 12-byte random nonce,
// followed by ciphertext and a 16-byte AES-256-GCM tag. The header and
// length-prefixed tenant and event ID plus big-endian schema version are AAD.
// Metadata is supplied independently on decrypt and must match exactly.
// IDs are nonempty opaque bytes, each at most 1024 bytes; schemaVersion is
// nonzero. Payloads are limited to 16 MiB + 64 bytes (enough for an encoded
// ArchiveEvent). Empty payloads are valid. No key derivation or fallback occurs.
// Use a unique, uniformly random 32-byte key per account; retain the exact
// envelope for retries. Random 96-bit nonces require a per-key encryption
// limit (at most 2^32 invocations), including across devices and restores.
// A null result indicates invalid input, authentication failure or crypto error.
inline constexpr std::size_t kMaxPayload = 16 * 1024 * 1024 + 64;

[[nodiscard]] std::optional<std::vector<std::uint8_t>> Encrypt(
	std::string_view key,
	std::string_view tenant,
	std::string_view eventId,
	std::uint32_t schemaVersion,
	const std::vector<std::uint8_t> &plaintext);
[[nodiscard]] std::optional<std::vector<std::uint8_t>> Decrypt(
	std::string_view key,
	std::string_view tenant,
	std::string_view eventId,
	std::uint32_t schemaVersion,
	const std::vector<std::uint8_t> &envelope);

} // namespace TeleForge::Cloud::ArchiveCrypto
