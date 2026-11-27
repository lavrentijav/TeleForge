// Standalone archive crypto checks with independent synthetic device profiles.

#include "tfc/features/sync/teleforge_sync_crypto.h"

#include <QtCore/QByteArray>
#include <QtCore/QFile>

#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what) {
	std::cout << (ok ? "  ok   " : "  FAIL ") << what << "\n";
	if (!ok) {
		++g_failures;
	}
}

const auto kBundlePath = QStringLiteral("device-bundle.bin");
const auto kBinding = QByteArray("synthetic-account-a");
const auto kAccountSalt = QByteArray::fromHex("008829bcdfb013bc899455abcd440012");
const auto kPlain = QByteArray("telegram message text that must stay private");

int DeviceWrite() {
	using namespace TeleForge::Sync;
	const auto key = DeriveSyncKey(DeviceSecret(), {}, kBinding);
	const auto bundle = EncryptBundle(kPlain, key);
	Check(!bundle.isEmpty(), "device A wrote a bundle");
	Check(bundle.startsWith(QByteArray("TFSYNC1\0", 8)), "device bundle uses the TFSYNC1 envelope");
	auto file = QFile(kBundlePath);
	if (!file.open(QIODevice::WriteOnly)) {
		Check(false, "bundle saved to disk");
		return 1;
	}
	Check(file.write(bundle) == bundle.size() && file.flush(),
		"bundle saved to disk");
	return g_failures ? 1 : 0;
}

int DeviceRead(bool sameDevice) {
	using namespace TeleForge::Sync;
	auto file = QFile(kBundlePath);
	if (!file.open(QIODevice::ReadOnly)) {
		Check(false, "bundle loaded from disk");
		return 1;
	}
	const auto bundle = file.readAll();
	file.close();
	Check(!bundle.isEmpty(), "bundle loaded from disk");

	const auto key = DeriveSyncKey(DeviceSecret(), {}, kBinding);
	const auto opened = DecryptBundle(bundle, key);
	if (sameDevice) {
		Check(opened == kPlain, "device opens its own bundle after restart");
	} else {
		Check(!opened.has_value(), "another device cannot open the bundle");
	}
	return g_failures ? 1 : 0;
}

int PassphraseChecks() {
	using namespace TeleForge::Sync;

	const auto passphrase = QByteArray("correct horse battery staple");

	const auto keyA = DeriveAccountKey(passphrase, kAccountSalt);
	Check(keyA.size() == 32, "passphrase key is 32 bytes");
	const auto bundle = EncryptBundle(kPlain, keyA);
	Check(bundle.startsWith(QByteArray("TFSYNC1\0", 8)),
		"account bundle uses the TFSYNC1 envelope");
	Check(!bundle.contains(kPlain), "encrypted bytes omit the fixture text");
	const auto keyB = DeriveAccountKey(passphrase, kAccountSalt);
	Check(keyA == keyB, "both devices derive the same passphrase key");

	if (const auto opened = DecryptBundle(bundle, keyB)) {
		Check(*opened == kPlain, "device B decrypts what device A wrote");
	} else {
		Check(false, "device B decrypts what device A wrote");
	}

	const auto wrong = DeriveAccountKey(QByteArray("wrong passphrase"), kAccountSalt);
	Check(wrong != keyA, "a different passphrase gives a different key");
	Check(!DecryptBundle(bundle, wrong).has_value(), "wrong passphrase cannot decrypt");
	Check(!DecryptBundle(bundle, {}).has_value(), "missing key cannot decrypt");
	Check(DeriveAccountKey({}, kAccountSalt).isEmpty(), "empty passphrase has no key");
	const auto otherSalt = QByteArray::fromHex("108829bcdfb013bc899455abcd440012");
	Check(!DecryptBundle(bundle, DeriveAccountKey(passphrase, otherSalt)),
		"a key from another account salt cannot decrypt");
	return g_failures ? 1 : 0;
}

int LegacyChecks() {
	using namespace TeleForge::Sync;
	const auto legacyKey = DeriveLegacySyncKey(kBinding);
	const auto currentKey = DeriveAccountKey(QByteArray("test passphrase"), kAccountSalt);
	const auto first = kPlain + QByteArray(" first");
	const auto second = kPlain + QByteArray(" second");
	const auto firstBundle = EncryptBundle(first, legacyKey);
	const auto secondBundle = EncryptBundle(second, legacyKey);
	Check(DecryptBundle(secondBundle, legacyKey) == second, "second legacy fixture is valid");
	SetLegacySyncKey(legacyKey);
	Check(DecryptBundle(firstBundle, currentKey) == first, "first pre-v2 bundle opens");
	Check(DecryptBundle(secondBundle, currentKey) == second, "second pre-v2 bundle opens");
	return g_failures ? 1 : 0;
}

} // namespace

int main(int argc, char **argv) {
	const auto mode = (argc > 1) ? std::string(argv[1]) : std::string();
	if (mode == "device-write") {
		return DeviceWrite();
	} else if (mode == "device-read") {
		return DeviceRead(false);
	} else if (mode == "device-restart") {
		return DeviceRead(true);
	} else if (mode == "legacy") {
		return LegacyChecks();
	} else if (!mode.empty()) {
		return 2;
	}
	return PassphraseChecks();
}
