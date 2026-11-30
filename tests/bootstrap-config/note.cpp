#include "tfc/features/sync/teleforge_bootstrap_note.h"

using namespace TeleForge::Sync::BootstrapNote;

int main() {
	const auto salt = std::string("0123456789abcdef0123456789abcdef");
	const auto legacy = Serialize({ salt, {} });
	const auto current = Serialize({ salt, 10311 });
	if (legacy != "TFSALT1:" + salt || current != "TFBOOT1:" + salt + ":10311") return 1;
	const auto a = Parse(*legacy);
	const auto b = Parse(*current);
	if (!a || a->saltHex != salt || a->messageId || !b || b->saltHex != salt || b->messageId != 10311) return 2;
	for (const auto suffix : { "", ":", ":0", ":-1", ":01", ":4x", ":2147483648", ":1:2" }) {
		if (Parse("TFBOOT1:" + salt + suffix)) return 3;
	}
	if (Parse("TFBOOT2:" + salt + ":1") || Parse(*legacy + ":1")
		|| Serialize({ salt + "!", {} }) || Serialize({ salt, -1 })) return 4;
}
