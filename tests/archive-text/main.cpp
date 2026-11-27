#include "tfc/features/archive/archive_text_normalize.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace TeleForge::Archive::Text;

void Require(bool value, const char *what = "test assertion failed") {
	if (!value) throw std::runtime_error(what);
}
template <typename F> void Throws(F f) {
	try { f(); } catch (const std::exception &) { return; }
	throw std::runtime_error("expected exception");
}
template <typename F> void NoThrow(F f) {
	try { f(); } catch (...) { throw std::runtime_error("unexpected exception"); }
}

std::string Join(const std::vector<std::string> &v) {
	std::string r;
	for (const auto &s : v) { if (!r.empty()) r += '|'; r += s; }
	return r;
}
std::string One(const std::string &word) {
	const auto t = SearchTokens(word);
	if (t.size() != 1) throw std::runtime_error("expected one token for: " + word + " got " + Join(t));
	return t[0];
}
void Eq(const std::string &got, const std::string &want) {
	if (got != want) throw std::runtime_error("got [" + got + "] want [" + want + "]");
}

void TestRussianStemming() {
	Eq(One("красивая"), "красив");
	Eq(One("красивый"), "красив");
	Eq(One("красивого"), "красив");
	Eq(One("красивые"), "красив");
	Eq(One("телефоны"), "телефон");
	Eq(One("телефона"), "телефон");
	Eq(One("телефонов"), "телефон");
	Eq(One("сообщение"), "сообщен");
	Eq(One("сообщения"), "сообщен");
	Eq(One("сообщений"), "сообщен");
	Eq(One("книга"), "книг");
	Eq(One("книги"), "книг");
	Eq(One("книгу"), "книг");
	// Verb group 1 ending preceded by "а": "л"/"ли" removed.
	Eq(One("писал"), "писа");
	Eq(One("писали"), "писа");
	// "ет" needs a preceding а/я, so nothing is removed.
	Eq(One("пишет"), "пишет");
	// Adjective + tidy_up: "нн" undoubled, superlative removed.
	Eq(One("длинный"), "длин");
	Eq(One("сильнейший"), "сильн");
}

void TestFolding() {
	Eq(One("ёлка"), One("елка"));
	Eq(One("ЁЛКА"), One("елка"));
	Eq(One("ПРИВЕТ"), One("привет"));
	Eq(One("Привет"), "привет");
	Eq(One("HELLO"), "hello");
	Eq(One("Їжак"), "їжак");
	Eq(One("ҐАНОК"), "ґанок");
	Eq(One("Ўзбек"), "ўзбек");
	Eq(One("ЄВРОПА"), "європа");
	Eq(One("Café"), "cafe");
	Eq(One("Müller"), "muller");
	Eq(One("naïve"), "naive");
	Eq(One("Łódź"), "lodz");
	Eq(One("Straße"), "strasse");
	Eq(One("e\xCC\x81"), "e");
	Eq(One("приве\xCC\x81т"), "привет");
}

void TestEnglish() {
	Eq(One("cats"), "cat");
	Eq(One("running"), "run");
	Eq(One("runs"), "run");
	Eq(One("hopped"), "hop");
	Eq(One("hoped"), "hope");
	Eq(One("hoping"), One("hoped"));
	Eq(One("ponies"), One("pony"));
	Eq(One("caresses"), "caress");
	Eq(One("sing"), "sing");
	Eq(One("bus"), "bus");
	Eq(One("quickly"), "quick");
	Eq(One("only"), "onli");
}

void TestTokenization() {
	Eq(Join(SearchTokens("Hello, World!")), "hello|world");
	Eq(One("iPhone15"), "iphone15");
	Eq(Join(SearchTokens("2024-11-25")), "2024|11|25");
	Eq(Join(SearchTokens("hi\xF0\x9F\x98\x80there")), "hi|there");
	Eq(Join(SearchTokens("a,b;c.d/e")), "a|b|c|d|e");
	Eq(Join(SearchTokens("  \t\n ")), "");
	Eq(Join(SearchTokens("")), "");
	Eq(Join(SearchTokens("你好 世界")), "你好|世界");
	Eq(One("مرحبا"), "مرحبا");
	Eq(One("١٢٣"), "١٢٣");
	Eq(NormalizeForIndex("Hello,  World!"), "hello world");
	Eq(NormalizeForIndex("Привет, Мир"), "привет мир");
	Eq(NormalizeForIndex(""), "");
}

void TestInvalidUtf8() {
	NoThrow([] {
		Eq(Join(SearchTokens("ab\xFF" "cd")), "ab|cd");
		Eq(Join(SearchTokens("ab\xC0\xAF" "cd")), "ab|cd");
		Eq(Join(SearchTokens("ab\xE2\x82")), "ab");
		Eq(Join(SearchTokens("ab\xED\xA0\x80" "cd")), "ab|cd");
		Eq(Join(SearchTokens("\x80\x80\x80")), "");
		Eq(Join(SearchTokens("\xF4\x90\x80\x80x")), "x");
		std::string all;
		for (int i = 0; i < 256; ++i) all.push_back(char(i));
		(void)SearchTokens(all);
		(void)FtsQuery(all);
	});
}

void TestCaps() {
	std::string many;
	for (int i = 0; i != 50000; ++i) many += "a ";
	Require(many.size() >= 100000);
	Require(SearchTokens(many).size() == 10000, "token cap");
	Require(One(std::string(100000, 'a')).size() == 64, "long latin token");
	std::string cyr;
	for (int i = 0; i != 100; ++i) cyr += "я";
	const auto t = One(cyr);
	Require(t.size() <= 64 && t.size() % 2 == 0, "utf-8 boundary truncation");
	std::string cjk;
	for (int i = 0; i != 100; ++i) cjk += "世";
	const auto c = One(cjk);
	Require(c.size() == 63, "3-byte truncation");
}

void TestFtsQuery() {
	Eq(FtsQuery("привет мир"), "\"привет\" AND \"мир\"*");
	Eq(FtsQuery("тел"), "\"тел\"*");
	Eq(FtsQuery("hello"), "\"hello\"*");
	Eq(FtsQuery("  Hello,   World  "), "\"hello\" AND \"world\"*");
	Eq(FtsQuery("\"hello world\""), "\"hello world\"");
	Eq(FtsQuery("foo \"hello world\" bar"), "\"foo\" AND \"hello world\" AND \"bar\"*");
	Eq(FtsQuery("\"привет мир\" тел"), "\"привет мир\" AND \"тел\"*");
	Eq(FtsQuery("\"\" x"), "\"x\"*");
	Eq(FtsQuery("a\" OR b"), "\"a\" AND \"or\" AND \"b\"*");
	Eq(FtsQuery("NEAR(a b)"), "\"near\" AND \"a\" AND \"b\"*");
	Eq(FtsQuery("-x"), "\"x\"*");
	Eq(FtsQuery("col:y"), "\"col\" AND \"y\"*");
	Eq(FtsQuery("x^ *(y)"), "\"x\" AND \"y\"*");
	Eq(FtsQuery("\""), "");
	Eq(FtsQuery("\"\"\"\""), "");
	Eq(FtsQuery(""), "");
	Eq(FtsQuery("   "), "");
	Eq(FtsQuery("!!! ??? ---"), "");
	// Outside the quoted strings only AND, * and spaces may appear.
	const char *evil[] = { "a\" OR b", "NEAR(a b)", "-x", "col:y", "\"", "a AND NOT b", "^a*", "(a OR b)", "\"a\"\"b\"" };
	for (const char *e : evil) {
		const auto q = FtsQuery(e);
		int quotes = 0;
		for (char ch : q) if (ch == '"') ++quotes;
		Require(quotes % 2 == 0, "balanced quotes");
		bool in = false;
		for (std::size_t i = 0; i != q.size(); ++i) {
			if (q[i] == '"') { in = !in; continue; }
			if (in) Require(q[i] != '*' && q[i] != '(' && q[i] != ')' && q[i] != ':' && q[i] != '^' && q[i] != '-');
		}
	}
}

int main() {
	struct Case { const char *name; void (*fn)(); };
	const Case cases[] = {
		{ "russian", TestRussianStemming },
		{ "folding", TestFolding },
		{ "english", TestEnglish },
		{ "tokenization", TestTokenization },
		{ "invalid_utf8", TestInvalidUtf8 },
		{ "caps", TestCaps },
		{ "fts_query", TestFtsQuery },
	};
	int failed = 0;
	for (const auto &c : cases) {
		try {
			c.fn();
			std::cout << "PASS " << c.name << "\n";
		} catch (const std::exception &e) {
			++failed;
			std::cout << "FAIL " << c.name << ": " << e.what() << "\n";
		}
	}
	return failed ? 1 : 0;
}
