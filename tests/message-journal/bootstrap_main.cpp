#include "tfc/data/tf_journal_bootstrap.h"

#include <iostream>
#include <string_view>

int main(int argc, char **argv) {
	if (argc != 3) return 2;
	using namespace TfDatabase::JournalBootstrap;
	try {
		sqlite3 *raw = nullptr;
		const auto status = sqlite3_open_v2(argv[1], &raw, SQLITE_OPEN_READWRITE, nullptr);
		const auto db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>(raw, sqlite3_close);
		Check(raw, status);
		if (std::string_view(argv[2]) == "install") {
			Install(raw);
		} else {
			std::cout << (Step(raw) ? "more" : "done");
		}
	} catch (const std::exception &e) {
		std::cerr << e.what();
		return 1;
	}
}
