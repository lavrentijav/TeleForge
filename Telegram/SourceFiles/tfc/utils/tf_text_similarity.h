// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include <QtCore/QString>

namespace TfTextSimilarity {

// Lowercased, emoji / punctuation / symbol free, whitespace collapsed.
[[nodiscard]] QString Normalize(const QString &text);

// Jaccard similarity of the character trigram sets of two normalised texts.
[[nodiscard]] double TrigramJaccard(
	const QString &normalizedA,
	const QString &normalizedB);

// A repeated message: one is a prefix of the other, or the trigram similarity
// reaches `threshold`. Texts too short to judge never count as repeated.
[[nodiscard]] bool LooksRepeated(
	const QString &normalizedA,
	const QString &normalizedB,
	double threshold = 0.85);

} // namespace TfTextSimilarity
