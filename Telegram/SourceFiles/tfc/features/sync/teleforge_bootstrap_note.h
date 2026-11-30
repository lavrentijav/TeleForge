#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace TeleForge::Sync::BootstrapNote {

struct Reference {
	std::string saltHex;
	// Absent for TFSALT1. Present IDs are scoped to Saved Messages.
	std::optional<int32_t> messageId;
};

[[nodiscard]] inline std::optional<Reference> Parse(std::string_view text) {
	constexpr auto legacy = std::string_view("TFSALT1:");
	constexpr auto current = std::string_view("TFBOOT1:");
	const auto isLegacy = text.substr(0, legacy.size()) == legacy;
	if (!isLegacy && text.substr(0, current.size()) != current) {
		return std::nullopt;
	}
	text.remove_prefix(isLegacy ? legacy.size() : current.size());
	const auto salt = text.substr(0, 32);
	if (salt.size() != 32
		|| salt.find_first_not_of("0123456789abcdefABCDEF") != salt.npos) {
		return std::nullopt;
	}
	text.remove_prefix(salt.size());
	if (isLegacy) {
		return text.empty() ? std::optional(Reference{ std::string(salt), {} }) : std::nullopt;
	}
	if (text.size() < 2 || text.front() != ':') return std::nullopt;
	text.remove_prefix(1);
	if (text.front() < '1' || text.front() > '9') return std::nullopt;
	int32_t id = 0;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
	if (error != std::errc() || end != text.data() + text.size() || id <= 0) {
		return std::nullopt;
	}
	return Reference{ std::string(salt), id };
}

[[nodiscard]] inline std::optional<std::string> Serialize(const Reference &note) {
	auto text = (note.messageId ? "TFBOOT1:" : "TFSALT1:") + note.saltHex;
	if (note.messageId) text += ':' + std::to_string(*note.messageId);
	return Parse(text) ? std::optional(std::move(text)) : std::nullopt;
}

} // namespace TeleForge::Sync::BootstrapNote
