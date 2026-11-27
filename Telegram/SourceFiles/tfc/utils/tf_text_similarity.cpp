// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "tfc/utils/tf_text_similarity.h"

#include <QtCore/QSet>

namespace TfTextSimilarity {
namespace {

constexpr auto kTrigramLength = 3;
constexpr auto kMinComparedChars = 12;
constexpr auto kMinPrefixChars = 24;

[[nodiscard]] QSet<QString> Trigrams(const QString &normalized) {
	auto result = QSet<QString>();
	const auto count = normalized.size() - kTrigramLength + 1;
	if (count <= 0) {
		return result;
	}
	result.reserve(count);
	for (auto i = 0; i != count; ++i) {
		result.insert(normalized.mid(i, kTrigramLength));
	}
	return result;
}

} // namespace

QString Normalize(const QString &text) {
	auto result = QString();
	result.reserve(text.size());
	const auto lower = text.toLower();
	for (const auto ch : lower) {
		if (ch.isLetter() || ch.isNumber()) {
			result.push_back(ch);
		} else if (ch.isSpace() || ch.isPunct() || ch.isSymbol()) {
			result.push_back(u' ');
		}
	}
	return result.simplified();
}

double TrigramJaccard(
		const QString &normalizedA,
		const QString &normalizedB) {
	if (normalizedA.isEmpty() || normalizedB.isEmpty()) {
		return 0.;
	} else if (normalizedA == normalizedB) {
		return 1.;
	}
	const auto left = Trigrams(normalizedA);
	const auto right = Trigrams(normalizedB);
	if (left.isEmpty() || right.isEmpty()) {
		return 0.;
	}
	const auto &smaller = (left.size() <= right.size()) ? left : right;
	const auto &bigger = (left.size() <= right.size()) ? right : left;
	auto intersection = 0;
	for (const auto &gram : smaller) {
		intersection += bigger.contains(gram) ? 1 : 0;
	}
	const auto united = left.size() + right.size() - intersection;
	return united > 0 ? (double(intersection) / united) : 0.;
}

bool LooksRepeated(
		const QString &normalizedA,
		const QString &normalizedB,
		double threshold) {
	if (normalizedA.isEmpty() || normalizedB.isEmpty()) {
		return false;
	}
	const auto &shorter = (normalizedA.size() <= normalizedB.size())
		? normalizedA
		: normalizedB;
	const auto &longer = (normalizedA.size() <= normalizedB.size())
		? normalizedB
		: normalizedA;
	if (shorter.size() < kMinComparedChars) {
		return false;
	} else if (shorter == longer) {
		return true;
	} else if (shorter.size() >= kMinPrefixChars
		&& longer.startsWith(shorter)) {
		return true;
	}
	return TrigramJaccard(normalizedA, normalizedB) >= threshold;
}

} // namespace TfTextSimilarity
