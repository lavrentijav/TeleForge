#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace TeleForge::Archive::Text {

// Splits UTF-8 text into word tokens (letters and digits of any script),
// lowercases, folds diacritics and stems (Snowball Russian for Cyrillic,
// Porter step 1 for Latin). Invalid UTF-8 bytes act as separators.
[[nodiscard]] std::vector<std::string> SearchTokens(std::string_view utf8);

// Tokens joined with single spaces.
[[nodiscard]] std::string NormalizeForIndex(std::string_view utf8);

// Builds a safe SQLite FTS5 MATCH expression from free user input.
// Returns an empty string when there is nothing to search for.
[[nodiscard]] std::string FtsQuery(std::string_view userInput);

} // namespace TeleForge::Archive::Text
