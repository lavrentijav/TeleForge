#include "tfc/features/sync/teleforge_archive_crypto.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <memory>

namespace TeleForge::Cloud::ArchiveCrypto {
namespace {

constexpr std::array<std::uint8_t, 5> kMagic = { 'T', 'F', 'A', 'R', 1 };
constexpr int kNonceSize = 12;
constexpr int kTagSize = 16;
constexpr auto kHeaderSize = kMagic.size() + kNonceSize;
using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

bool Valid(std::string_view key, std::string_view tenant, std::string_view id, std::uint32_t version) {
	return key.size() == 32 && !tenant.empty() && tenant.size() <= 1024
		&& !id.empty() && id.size() <= 1024 && version != 0;
}

bool Aad(EVP_CIPHER_CTX *ctx, bool encrypt, const std::uint8_t *data, int size) {
	int written = 0;
	return (encrypt
		? EVP_EncryptUpdate(ctx, nullptr, &written, data, size)
		: EVP_DecryptUpdate(ctx, nullptr, &written, data, size)) == 1;
}

bool Metadata(EVP_CIPHER_CTX *ctx, bool encrypt, std::string_view tenant, std::string_view id, std::uint32_t version) {
	const auto number = [&](std::uint32_t value) {
		const std::array<std::uint8_t, 4> bytes = {
			std::uint8_t(value >> 24), std::uint8_t(value >> 16),
			std::uint8_t(value >> 8), std::uint8_t(value) };
		return Aad(ctx, encrypt, bytes.data(), int(bytes.size()));
	};
	const auto field = [&](std::string_view value) {
		return number(std::uint32_t(value.size()))
			&& Aad(ctx, encrypt, reinterpret_cast<const std::uint8_t*>(value.data()), int(value.size()));
	};
	return field(tenant) && field(id) && number(version);
}

} // namespace

std::optional<std::vector<std::uint8_t>> Encrypt(
		std::string_view key, std::string_view tenant, std::string_view eventId,
		std::uint32_t schemaVersion, const std::vector<std::uint8_t> &plaintext) {
	if (!Valid(key, tenant, eventId, schemaVersion) || plaintext.size() > kMaxPayload) {
		return std::nullopt;
	}
	auto result = std::vector<std::uint8_t>(kHeaderSize + plaintext.size() + kTagSize);
	std::copy(kMagic.begin(), kMagic.end(), result.begin());
	auto nonce = result.data() + kMagic.size();
	if (RAND_bytes(nonce, kNonceSize) != 1) return std::nullopt;
	auto ctx = Context(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
	if (!ctx) return std::nullopt;
	int written = 0, final = 0;
	const auto cipher = result.data() + kHeaderSize;
	if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
		|| EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kNonceSize, nullptr) != 1
		|| EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()), nonce) != 1
		|| !Aad(ctx.get(), true, result.data(), int(kHeaderSize))
		|| !Metadata(ctx.get(), true, tenant, eventId, schemaVersion)
		|| (!plaintext.empty() && EVP_EncryptUpdate(ctx.get(), cipher, &written, plaintext.data(), int(plaintext.size())) != 1)
		|| EVP_EncryptFinal_ex(ctx.get(), cipher + written, &final) != 1
		|| std::size_t(written + final) != plaintext.size()
		|| EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kTagSize, cipher + plaintext.size()) != 1) {
		return std::nullopt;
	}
	return result;
}

std::optional<std::vector<std::uint8_t>> Decrypt(
		std::string_view key, std::string_view tenant, std::string_view eventId,
		std::uint32_t schemaVersion, const std::vector<std::uint8_t> &envelope) {
	if (!Valid(key, tenant, eventId, schemaVersion)
		|| envelope.size() < kHeaderSize + kTagSize
		|| envelope.size() > kHeaderSize + kMaxPayload + kTagSize
		|| !std::equal(kMagic.begin(), kMagic.end(), envelope.begin())) {
		return std::nullopt;
	}
	const auto size = envelope.size() - kHeaderSize - kTagSize;
	auto ctx = Context(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
	if (!ctx) return std::nullopt;
	// GCM can write unauthenticated plaintext before Final; never expose it on failure.
	auto plaintext = std::vector<std::uint8_t>(size + 16);
	int written = 0, final = 0;
	const auto ok = EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
		&& EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kNonceSize, nullptr) == 1
		&& EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()), envelope.data() + kMagic.size()) == 1
		&& Aad(ctx.get(), false, envelope.data(), int(kHeaderSize))
		&& Metadata(ctx.get(), false, tenant, eventId, schemaVersion)
		&& (size == 0 || EVP_DecryptUpdate(ctx.get(), plaintext.data(), &written, envelope.data() + kHeaderSize, int(size)) == 1)
		&& EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kTagSize, const_cast<std::uint8_t*>(envelope.data() + kHeaderSize + size)) == 1
		&& EVP_DecryptFinal_ex(ctx.get(), plaintext.data() + written, &final) == 1
		&& std::size_t(written + final) == size;
	if (!ok) {
		OPENSSL_cleanse(plaintext.data(), plaintext.size());
		return std::nullopt;
	}
	plaintext.resize(size);
	return plaintext;
}

} // namespace TeleForge::Cloud::ArchiveCrypto
