#include "tfc/features/sync/teleforge_bootstrap_crypto.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <limits>
#include <memory>

namespace TeleForge::Sync::BootstrapCrypto {
namespace {

constexpr auto kMagic = std::string_view("TFBOOT\x01", 7);
constexpr auto kSaltSize = 16;
constexpr auto kNonceSize = 12;
constexpr auto kTagSize = 16;
constexpr auto kHeaderSize = 7 + kSaltSize + kNonceSize;
constexpr auto kMaxPayload = 16 * 1024 * 1024;
constexpr auto kIterations = 300000;
using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

struct Key {
	std::array<unsigned char, 32> bytes = {};
	~Key() { OPENSSL_cleanse(bytes.data(), bytes.size()); }
};

[[nodiscard]] bool Derive(Key &key, std::string_view password, const char *salt) {
	return !password.empty()
		&& password.size() <= size_t(std::numeric_limits<int>::max())
		&& PKCS5_PBKDF2_HMAC(
			password.data(), int(password.size()),
			reinterpret_cast<const unsigned char*>(salt), kSaltSize,
			kIterations, EVP_sha256(), int(key.bytes.size()), key.bytes.data()) == 1;
}

} // namespace

std::optional<std::string> Encrypt(
		std::string_view plaintext,
		std::string_view password) {
	if (plaintext.size() > kMaxPayload || password.empty()) {
		return std::nullopt;
	}
	auto result = std::string(kHeaderSize + plaintext.size() + kTagSize, '\0');
	result.replace(0, kMagic.size(), kMagic);
	auto salt = result.data() + kMagic.size();
	auto nonce = salt + kSaltSize;
	if (RAND_bytes(reinterpret_cast<unsigned char*>(salt), kSaltSize) != 1
		|| RAND_bytes(reinterpret_cast<unsigned char*>(nonce), kNonceSize) != 1) {
		return std::nullopt;
	}
	auto key = Key();
	auto ctx = Context(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
	if (!ctx || !Derive(key, password, salt)) {
		return std::nullopt;
	}
	auto len = 0;
	auto written = 0;
	auto ciphertext = reinterpret_cast<unsigned char*>(result.data() + kHeaderSize);
	if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
		|| EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kNonceSize, nullptr) != 1
		|| EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, key.bytes.data(),
			reinterpret_cast<unsigned char*>(nonce)) != 1
		|| EVP_EncryptUpdate(ctx.get(), nullptr, &len,
			reinterpret_cast<const unsigned char*>(result.data()), kHeaderSize) != 1
		|| EVP_EncryptUpdate(ctx.get(), ciphertext, &written,
			reinterpret_cast<const unsigned char*>(plaintext.data()), int(plaintext.size())) != 1
		|| EVP_EncryptFinal_ex(ctx.get(), ciphertext + written, &len) != 1
		|| written + len != int(plaintext.size())
		|| EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kTagSize,
			result.data() + kHeaderSize + plaintext.size()) != 1) {
		return std::nullopt;
	}
	return result;
}

std::optional<std::string> Decrypt(
		std::string_view envelope,
		std::string_view password) {
	if (password.empty() || envelope.size() < kHeaderSize + kTagSize
		|| envelope.size() > kHeaderSize + kMaxPayload + kTagSize
		|| envelope.substr(0, kMagic.size()) != kMagic) {
		return std::nullopt;
	}
	const auto salt = envelope.data() + kMagic.size();
	const auto nonce = salt + kSaltSize;
	const auto size = envelope.size() - kHeaderSize - kTagSize;
	auto key = Key();
	auto ctx = Context(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
	if (!ctx || !Derive(key, password, salt)) {
		return std::nullopt;
	}
	// Reserve space for Final even when the plaintext is empty.
	auto plaintext = std::string(size + 16, '\0');
	auto len = 0;
	auto written = 0;
	const auto ok = EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
		&& EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kNonceSize, nullptr) == 1
		&& EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, key.bytes.data(),
			reinterpret_cast<const unsigned char*>(nonce)) == 1
		&& EVP_DecryptUpdate(ctx.get(), nullptr, &len,
			reinterpret_cast<const unsigned char*>(envelope.data()), kHeaderSize) == 1
		&& EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(plaintext.data()), &written,
			reinterpret_cast<const unsigned char*>(envelope.data() + kHeaderSize), int(size)) == 1
		&& EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kTagSize,
			const_cast<char*>(envelope.data() + kHeaderSize + size)) == 1
		&& EVP_DecryptFinal_ex(ctx.get(),
			reinterpret_cast<unsigned char*>(plaintext.data()) + written, &len) == 1
		&& written + len == int(size);
	if (!ok) {
		OPENSSL_cleanse(plaintext.data(), plaintext.size());
		return std::nullopt;
	}
	plaintext.resize(size);
	return plaintext;
}

} // namespace TeleForge::Sync::BootstrapCrypto
