#include "tfc/features/archive/archive_text_normalize.h"

#include <algorithm>
#include <cstddef>

namespace TeleForge::Archive::Text {
namespace {

constexpr auto kMaxTokenBytes = std::size_t(64);
constexpr auto kMaxTokens = std::size_t(10000);
constexpr char32_t kInvalid = 0xFFFFFFFFu;

// ---- UTF-8 ----

// Decodes one code point at data[pos]; advances pos. Returns kInvalid for a
// bad sequence (overlong, surrogate, out of range, truncated), consuming
// exactly one byte so that decoding resynchronizes.
char32_t DecodeOne(std::string_view s, std::size_t &pos) {
	const auto b0 = static_cast<unsigned char>(s[pos]);
	if (b0 < 0x80) {
		++pos;
		return b0;
	}
	auto need = 0;
	auto cp = char32_t();
	auto min = char32_t();
	if (b0 >= 0xC2 && b0 <= 0xDF) {
		need = 1;
		cp = b0 & 0x1F;
		min = 0x80;
	} else if (b0 >= 0xE0 && b0 <= 0xEF) {
		need = 2;
		cp = b0 & 0x0F;
		min = 0x800;
	} else if (b0 >= 0xF0 && b0 <= 0xF4) {
		need = 3;
		cp = b0 & 0x07;
		min = 0x10000;
	} else {
		++pos;
		return kInvalid;
	}
	if (pos + need >= s.size()) {
		++pos;
		return kInvalid;
	}
	for (auto i = 1; i <= need; ++i) {
		const auto b = static_cast<unsigned char>(s[pos + i]);
		if ((b & 0xC0) != 0x80) {
			++pos;
			return kInvalid;
		}
		cp = (cp << 6) | (b & 0x3F);
	}
	if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
		++pos;
		return kInvalid;
	}
	pos += need + 1;
	return cp;
}

void AppendUtf8(std::string &out, char32_t cp) {
	if (cp < 0x80) {
		out.push_back(char(cp));
	} else if (cp < 0x800) {
		out.push_back(char(0xC0 | (cp >> 6)));
		out.push_back(char(0x80 | (cp & 0x3F)));
	} else if (cp < 0x10000) {
		out.push_back(char(0xE0 | (cp >> 12)));
		out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(char(0x80 | (cp & 0x3F)));
	} else {
		out.push_back(char(0xF0 | (cp >> 18)));
		out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(char(0x80 | (cp & 0x3F)));
	}
}

// ---- Character classes ----

bool InRange(char32_t c, char32_t lo, char32_t hi) {
	return c >= lo && c <= hi;
}

// Combining marks that are dropped from words without splitting them.
bool IsIgnorableMark(char32_t c) {
	return InRange(c, 0x300, 0x36F)
		|| InRange(c, 0x483, 0x489)
		|| InRange(c, 0x591, 0x5C7)
		|| InRange(c, 0x64B, 0x65F)
		|| c == 0x670
		|| c == 0xAD
		|| InRange(c, 0x1AB0, 0x1AFF)
		|| InRange(c, 0x1DC0, 0x1DFF)
		|| InRange(c, 0x20D0, 0x20FF)
		|| InRange(c, 0xFE20, 0xFE2F);
}

// Approximation of "letter or digit" for the scripts we care about; anything
// not listed (punctuation, symbols, emoji, spaces) separates words.
bool IsWordChar(char32_t c) {
	if (c < 0x80) {
		return InRange(c, '0', '9') || InRange(c, 'a', 'z') || InRange(c, 'A', 'Z');
	}
	return (InRange(c, 0xC0, 0xFF) && c != 0xD7 && c != 0xF7)
		|| InRange(c, 0x100, 0x24F)
		|| (InRange(c, 0x386, 0x3CE) && c != 0x387)
		|| InRange(c, 0x400, 0x481)
		|| InRange(c, 0x48A, 0x52F)
		|| InRange(c, 0x531, 0x556)
		|| InRange(c, 0x561, 0x587)
		|| InRange(c, 0x5D0, 0x5EA)
		|| InRange(c, 0x620, 0x64A)
		|| InRange(c, 0x660, 0x669)
		|| InRange(c, 0x66E, 0x6D3)
		|| InRange(c, 0x6F0, 0x6FC)
		|| (InRange(c, 0x900, 0xDFF) && c != 0x964 && c != 0x965 && c != 0x970)
		|| (InRange(c, 0xE01, 0xE4E) && c != 0xE3F)
		|| InRange(c, 0x10D0, 0x10FA)
		|| InRange(c, 0x1100, 0x11FF)
		|| InRange(c, 0x1E00, 0x1EFF)
		|| InRange(c, 0x3041, 0x3096)
		|| InRange(c, 0x309D, 0x309F)
		|| InRange(c, 0x30A1, 0x30FA)
		|| InRange(c, 0x30FC, 0x30FF)
		|| InRange(c, 0x3400, 0x4DBF)
		|| InRange(c, 0x4E00, 0x9FFF)
		|| InRange(c, 0xAC00, 0xD7A3)
		|| InRange(c, 0xF900, 0xFAFF)
		|| InRange(c, 0xFF10, 0xFF19)
		|| InRange(c, 0xFF21, 0xFF3A)
		|| InRange(c, 0xFF41, 0xFF5A)
		|| InRange(c, 0x20000, 0x2FA1F);
}

struct Fold {
	char32_t lo;
	char32_t hi;
	const char *to;
};

// Latin-1 supplement (lowercase forms) and Latin Extended-A, to ASCII.
constexpr Fold kLatinFolds[] = {
	{ 0xE0, 0xE5, "a" }, { 0xE6, 0xE6, "ae" }, { 0xE7, 0xE7, "c" },
	{ 0xE8, 0xEB, "e" }, { 0xEC, 0xEF, "i" }, { 0xF0, 0xF0, "d" },
	{ 0xF1, 0xF1, "n" }, { 0xF2, 0xF6, "o" }, { 0xF8, 0xF8, "o" },
	{ 0xF9, 0xFC, "u" }, { 0xFD, 0xFD, "y" }, { 0xFE, 0xFE, "th" },
	{ 0xFF, 0xFF, "y" }, { 0xDF, 0xDF, "ss" },
	{ 0x100, 0x105, "a" }, { 0x106, 0x10D, "c" }, { 0x10E, 0x111, "d" },
	{ 0x112, 0x11B, "e" }, { 0x11C, 0x123, "g" }, { 0x124, 0x127, "h" },
	{ 0x128, 0x131, "i" }, { 0x132, 0x133, "ij" }, { 0x134, 0x135, "j" },
	{ 0x136, 0x138, "k" }, { 0x139, 0x142, "l" }, { 0x143, 0x14B, "n" },
	{ 0x14C, 0x151, "o" }, { 0x152, 0x153, "oe" }, { 0x154, 0x159, "r" },
	{ 0x15A, 0x161, "s" }, { 0x162, 0x167, "t" }, { 0x168, 0x173, "u" },
	{ 0x174, 0x175, "w" }, { 0x176, 0x178, "y" }, { 0x179, 0x17E, "z" },
	{ 0x17F, 0x17F, "s" },
};

// Appends the normalized form of one word character (lowercased, folded).
void NormalizeChar(char32_t c, std::u32string &out) {
	if (InRange(c, 'A', 'Z')) {
		out.push_back(c + 0x20);
		return;
	} else if (c < 0x80) {
		out.push_back(c);
		return;
	}
	if (InRange(c, 0xFF10, 0xFF19)) {
		out.push_back(c - 0xFF10 + '0');
		return;
	} else if (InRange(c, 0xFF21, 0xFF3A)) {
		out.push_back(c - 0xFF21 + 'a');
		return;
	} else if (InRange(c, 0xFF41, 0xFF5A)) {
		out.push_back(c - 0xFF41 + 'a');
		return;
	}
	// Uppercase Latin-1 letters -> lowercase, then fold.
	if (InRange(c, 0xC0, 0xDE) && c != 0xD7) {
		c += 0x20;
	}
	// Latin Extended-A uppercase has no simple offset but the fold table
	// covers both cases, so lowercase is not needed there.
	if (InRange(c, 0xC0, 0x17F)) {
		for (const auto &f : kLatinFolds) {
			if (c >= f.lo && c <= f.hi) {
				for (auto p = f.to; *p; ++p) {
					out.push_back(char32_t(*p));
				}
				return;
			}
		}
		out.push_back(c);
		return;
	}
	// Cyrillic.
	if (InRange(c, 0x410, 0x42F)) {
		c += 0x20;
	} else if (InRange(c, 0x400, 0x40F)) {
		c += 0x50;
	} else if (InRange(c, 0x460, 0x481)
		|| InRange(c, 0x48A, 0x4BF)
		|| InRange(c, 0x4D0, 0x52F)) {
		if ((c & 1) == 0) {
			++c;
		}
	}
	if (c == 0x451) {
		c = 0x435; // ё -> е
	}
	// Greek.
	if (InRange(c, 0x391, 0x3A9)) {
		c += 0x20;
	} else if (c == 0x3C2) {
		c = 0x3C3;
	}
	// Armenian.
	if (InRange(c, 0x531, 0x556)) {
		c += 0x30;
	}
	// Latin Extended Additional.
	if ((InRange(c, 0x1E00, 0x1E95) || InRange(c, 0x1EA0, 0x1EFF))
		&& (c & 1) == 0) {
		++c;
	}
	out.push_back(c);
}

// ---- English: Porter step 1 (+ conservative -ly) ----

bool IsVowelAt(const std::string &w, std::size_t i) {
	switch (w[i]) {
	case 'a': case 'e': case 'i': case 'o': case 'u': return true;
	case 'y': return i > 0 && !IsVowelAt(w, i - 1);
	}
	return false;
}

bool HasVowel(const std::string &w, std::size_t end) {
	for (auto i = std::size_t(0); i != end; ++i) {
		if (IsVowelAt(w, i)) {
			return true;
		}
	}
	return false;
}

// Porter's m: number of VC sequences in w[0, end).
int Measure(const std::string &w, std::size_t end) {
	auto m = 0;
	auto i = std::size_t(0);
	while (i < end && !IsVowelAt(w, i)) {
		++i;
	}
	while (i < end) {
		while (i < end && IsVowelAt(w, i)) {
			++i;
		}
		if (i >= end) {
			break;
		}
		++m;
		while (i < end && !IsVowelAt(w, i)) {
			++i;
		}
	}
	return m;
}

bool EndsWith(const std::string &w, std::string_view suffix) {
	return w.size() >= suffix.size()
		&& w.compare(w.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool EndsDoubleConsonant(const std::string &w) {
	const auto n = w.size();
	return n >= 2 && w[n - 1] == w[n - 2] && !IsVowelAt(w, n - 1);
}

// consonant-vowel-consonant, last consonant not w, x or y.
bool EndsCvc(const std::string &w) {
	const auto n = w.size();
	if (n < 3) {
		return false;
	}
	const auto last = w[n - 1];
	return !IsVowelAt(w, n - 1) && IsVowelAt(w, n - 2) && !IsVowelAt(w, n - 3)
		&& last != 'w' && last != 'x' && last != 'y';
}

std::string StemEnglish(std::string w) {
	if (w.size() < 3) {
		return w;
	}
	// Conservative adverb suffix.
	if (EndsWith(w, "ly") && w.size() >= 7) {
		w.resize(w.size() - 2);
	}
	// Step 1a.
	if (EndsWith(w, "sses")) {
		w.resize(w.size() - 2);
	} else if (EndsWith(w, "ies")) {
		w.resize(w.size() - (w.size() > 4 ? 2 : 1));
	} else if (EndsWith(w, "ss")) {
	} else if (EndsWith(w, "s") && w.size() > 3
		&& w[w.size() - 2] != 'u' && w[w.size() - 2] != 'i') {
		w.pop_back();
	}
	// Step 1b.
	auto cleanup = false;
	if (EndsWith(w, "eed")) {
		if (Measure(w, w.size() - 3) > 0) {
			w.pop_back();
		}
	} else if (EndsWith(w, "ed") && HasVowel(w, w.size() - 2)) {
		w.resize(w.size() - 2);
		cleanup = true;
	} else if (EndsWith(w, "ing") && HasVowel(w, w.size() - 3)) {
		w.resize(w.size() - 3);
		cleanup = true;
	}
	if (cleanup) {
		if (EndsWith(w, "at") || EndsWith(w, "bl") || EndsWith(w, "iz")) {
			w.push_back('e');
		} else if (EndsDoubleConsonant(w)
			&& w.back() != 'l' && w.back() != 's' && w.back() != 'z') {
			w.pop_back();
		} else if (Measure(w, w.size()) == 1 && EndsCvc(w)) {
			w.push_back('e');
		}
	}
	// Step 1c.
	if (w.size() > 1 && w.back() == 'y' && HasVowel(w, w.size() - 1)) {
		w.back() = 'i';
	}
	return w;
}

// ---- Russian: Snowball ----

bool IsRuVowel(char32_t c) {
	switch (c) {
	case U'а': case U'е': case U'и': case U'о': case U'у':
	case U'ы': case U'э': case U'ю': case U'я': return true;
	}
	return false;
}

// Longest ending from the list that fits entirely at or after `limit`;
// returns its length or 0.
std::size_t LongestEnding(
		const std::u32string &w,
		std::size_t limit,
		std::initializer_list<const char32_t*> endings) {
	auto best = std::size_t(0);
	for (const auto e : endings) {
		const auto len = std::char_traits<char32_t>::length(e);
		if (len <= best || len > w.size() || w.size() - len < limit) {
			continue;
		}
		if (w.compare(w.size() - len, len, e) == 0) {
			best = len;
		}
	}
	return best;
}

// Ending found (longest); when `needAorYa`, it must be preceded by а or я
// inside the limit. Deletes it on success.
bool DeleteEnding(
		std::u32string &w,
		std::size_t limit,
		std::initializer_list<const char32_t*> endings,
		bool needAorYa) {
	const auto len = LongestEnding(w, limit, endings);
	if (!len) {
		return false;
	}
	if (needAorYa) {
		const auto at = w.size() - len;
		if (at <= limit || (w[at - 1] != U'а' && w[at - 1] != U'я')) {
			return false;
		}
	}
	w.resize(w.size() - len);
	return true;
}

bool RuPerfectiveGerund(std::u32string &w, std::size_t rv) {
	const auto g1 = LongestEnding(w, rv, { U"в", U"вши", U"вшись" });
	const auto g2 = LongestEnding(w, rv, {
		U"ив", U"ивши", U"ившись", U"ыв", U"ывши", U"ывшись" });
	if (g2 && g2 >= g1) {
		w.resize(w.size() - g2);
		return true;
	} else if (g1) {
		const auto at = w.size() - g1;
		if (at > rv && (w[at - 1] == U'а' || w[at - 1] == U'я')) {
			w.resize(at);
			return true;
		}
	}
	return false;
}

bool RuAdjective(std::u32string &w, std::size_t rv) {
	return DeleteEnding(w, rv, {
		U"ее", U"ие", U"ые", U"ое", U"ими", U"ыми", U"ей", U"ий", U"ый",
		U"ой", U"ем", U"им", U"ым", U"ом", U"его", U"ого", U"ему", U"ому",
		U"их", U"ых", U"ую", U"юю", U"ая", U"яя", U"ою", U"ею" }, false);
}

bool RuAdjectival(std::u32string &w, std::size_t rv) {
	if (!RuAdjective(w, rv)) {
		return false;
	}
	// Optional participle ending before the adjective ending.
	const auto g1 = LongestEnding(w, rv, { U"ем", U"нн", U"вш", U"ющ", U"щ" });
	const auto g2 = LongestEnding(w, rv, { U"ивш", U"ывш", U"ующ" });
	if (g2 && g2 >= g1) {
		w.resize(w.size() - g2);
	} else if (g1) {
		const auto at = w.size() - g1;
		if (at > rv && (w[at - 1] == U'а' || w[at - 1] == U'я')) {
			w.resize(at);
		}
	}
	return true;
}

bool RuVerb(std::u32string &w, std::size_t rv) {
	const auto g1 = LongestEnding(w, rv, {
		U"ла", U"на", U"ете", U"йте", U"ли", U"й", U"л", U"ем", U"н", U"ло",
		U"но", U"ет", U"ют", U"ны", U"ть", U"ешь", U"нно" });
	const auto g2 = LongestEnding(w, rv, {
		U"ила", U"ыла", U"ена", U"ейте", U"уйте", U"ите", U"или", U"ыли",
		U"ей", U"уй", U"ил", U"ыл", U"им", U"ым", U"ен", U"ило", U"ыло",
		U"ено", U"ят", U"ует", U"уют", U"ит", U"ыт", U"ены", U"ить", U"ыть",
		U"ишь", U"ую", U"ю" });
	if (g2 && g2 >= g1) {
		w.resize(w.size() - g2);
		return true;
	} else if (g1) {
		const auto at = w.size() - g1;
		if (at > rv && (w[at - 1] == U'а' || w[at - 1] == U'я')) {
			w.resize(at);
			return true;
		}
	}
	return false;
}

bool RuNoun(std::u32string &w, std::size_t rv) {
	return DeleteEnding(w, rv, {
		U"а", U"ев", U"ов", U"ие", U"ье", U"е", U"иями", U"ями", U"ами",
		U"еи", U"ии", U"и", U"ией", U"ей", U"ой", U"ий", U"й", U"иям",
		U"ям", U"ием", U"ем", U"ам", U"ом", U"о", U"у", U"ах", U"иях",
		U"ях", U"ы", U"ь", U"ию", U"ью", U"ю", U"ия", U"ья", U"я" }, false);
}

bool IsRussianWord(const std::u32string &w) {
	for (const auto c : w) {
		if (c < U'а' || c > U'я') {
			return false;
		}
	}
	return !w.empty();
}

std::u32string StemRussian(std::u32string w) {
	// Regions.
	auto rv = w.size(), r1 = w.size(), r2 = w.size();
	{
		auto i = std::size_t(0);
		while (i < w.size() && !IsRuVowel(w[i])) ++i;
		if (i < w.size()) {
			rv = ++i;
			while (i < w.size() && IsRuVowel(w[i])) ++i;
			if (i < w.size()) {
				r1 = ++i;
				while (i < w.size() && !IsRuVowel(w[i])) ++i;
				if (i < w.size()) {
					++i;
					while (i < w.size() && IsRuVowel(w[i])) ++i;
					if (i < w.size()) {
						r2 = ++i;
					}
				}
			}
		}
	}
	(void)r1;
	// Step 1.
	if (!RuPerfectiveGerund(w, rv)) {
		DeleteEnding(w, rv, { U"ся", U"сь" }, false);
		if (!RuAdjectival(w, rv)) {
			if (!RuVerb(w, rv)) {
				RuNoun(w, rv);
			}
		}
	}
	// Step 2.
	if (w.size() > rv && w.back() == U'и') {
		w.pop_back();
	}
	// Step 3.
	{
		const auto len = LongestEnding(w, rv, { U"ост", U"ость" });
		if (len && w.size() - len >= r2) {
			w.resize(w.size() - len);
		}
	}
	// Step 4.
	const auto len = LongestEnding(w, rv, { U"ейше", U"ейш", U"нн", U"ь" });
	if (len == 4 || len == 3) {
		w.resize(w.size() - len);
		if (w.size() >= 2 && w.size() - 2 >= rv
			&& w[w.size() - 1] == U'н' && w[w.size() - 2] == U'н') {
			w.pop_back();
		}
	} else if (len == 2) {
		w.pop_back();
	} else if (len == 1) {
		w.pop_back();
	}
	return w;
}

// ---- Tokenizer ----

std::string FinishToken(const std::u32string &word) {
	auto stem = word;
	auto out = std::string();
	if (IsRussianWord(word)) {
		stem = StemRussian(word);
	} else {
		auto ascii = true;
		for (const auto c : word) {
			if (c < U'a' || c > U'z') {
				ascii = false;
				break;
			}
		}
		if (ascii && !word.empty()) {
			auto narrow = std::string();
			for (const auto c : word) {
				narrow.push_back(char(c));
			}
			narrow = StemEnglish(std::move(narrow));
			stem.assign(narrow.begin(), narrow.end());
		}
	}
	for (const auto c : stem) {
		auto piece = std::string();
		AppendUtf8(piece, c);
		if (out.size() + piece.size() > kMaxTokenBytes) {
			break;
		}
		out += piece;
	}
	return out;
}

} // namespace

std::vector<std::string> SearchTokens(std::string_view utf8) {
	auto result = std::vector<std::string>();
	auto word = std::u32string();
	const auto flush = [&] {
		if (!word.empty()) {
			auto token = FinishToken(word);
			if (!token.empty()) {
				result.push_back(std::move(token));
			}
			word.clear();
		}
	};
	auto pos = std::size_t(0);
	while (pos < utf8.size() && result.size() < kMaxTokens) {
		const auto cp = DecodeOne(utf8, pos);
		if (cp == kInvalid) {
			flush();
		} else if (IsIgnorableMark(cp)) {
			continue;
		} else if (IsWordChar(cp)) {
			// Bound memory for absurdly long runs; the token is capped
			// at 64 bytes anyway, and 64 code points always cover that.
			if (word.size() < 4096) {
				NormalizeChar(cp, word);
			}
		} else {
			flush();
		}
	}
	if (result.size() < kMaxTokens) {
		flush();
	}
	return result;
}

std::string NormalizeForIndex(std::string_view utf8) {
	auto result = std::string();
	for (const auto &token : SearchTokens(utf8)) {
		if (!result.empty()) {
			result.push_back(' ');
		}
		result += token;
	}
	return result;
}

std::string FtsQuery(std::string_view userInput) {
	struct Item {
		std::string text;
		bool phrase = false;
	};
	auto items = std::vector<Item>();
	const auto addPlain = [&](std::string_view part) {
		for (auto &token : SearchTokens(part)) {
			items.push_back({ std::move(token), false });
		}
	};
	auto pos = std::size_t(0);
	while (pos < userInput.size()) {
		const auto open = userInput.find('"', pos);
		if (open == std::string_view::npos) {
			addPlain(userInput.substr(pos));
			break;
		}
		const auto close = userInput.find('"', open + 1);
		if (close == std::string_view::npos) {
			// Unterminated quote: just a separator.
			addPlain(userInput.substr(pos));
			break;
		}
		addPlain(userInput.substr(pos, open - pos));
		auto phrase = std::string();
		for (const auto &token : SearchTokens(
				userInput.substr(open + 1, close - open - 1))) {
			if (!phrase.empty()) {
				phrase.push_back(' ');
			}
			phrase += token;
		}
		if (!phrase.empty()) {
			items.push_back({ std::move(phrase), true });
		}
		pos = close + 1;
	}
	auto result = std::string();
	for (auto i = std::size_t(0); i != items.size(); ++i) {
		auto text = items[i].text;
		text.erase(std::remove(text.begin(), text.end(), '"'), text.end());
		if (i) {
			result += " AND ";
		}
		result.push_back('"');
		result += text;
		result.push_back('"');
		if (i + 1 == items.size() && !items[i].phrase) {
			result.push_back('*');
		}
	}
	return result;
}

} // namespace TeleForge::Archive::Text
