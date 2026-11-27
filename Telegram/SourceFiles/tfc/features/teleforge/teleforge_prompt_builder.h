#pragma once

#include <utility>
#include <vector>

#include <QtCore/QJsonArray>
#include <QtCore/QString>

namespace TeleForge {

struct RetrievedMemoryContext;

namespace Prompt {

struct ContextTurn {
	QString role;
	QString content;
	long long senderUserId = 0;
};

struct AssemblyOptions {
	int maxMemoryBlockChars = 12000;
	/// Personality / base instructions — merged with the memory blocks into the single leading system message.
	QString baseSystemPrompt;
	QString replyInstruction; // closing user turn; joins the last turn if it is a user one
};

struct BuiltChatPrompt {
	std::vector<std::pair<QString, QString>> messages;
};

struct ReplyInstructionOptions {
	/// `PersonalityCore::weights.emojis`, the 0-10 reply-style emoji rate.
	int emojiBudget = 0;
	/// Chat turns already in the request; more than one means a live chat.
	int transcriptTurns = 0;
};

/// The closing user turn of a reply request.
[[nodiscard]] QString BuildReplyInstruction(
	const ReplyInstructionOptions &options);

/// The rules always sent before the stored persona, so a cleared or stale
/// system prompt still cannot turn the model into a help desk.
[[nodiscard]] QString ReplySystemPreamble();

[[nodiscard]] QString TruncateBlock(const QString &text, int maxChars);

[[nodiscard]] BuiltChatPrompt BuildOpenAiStyleMessages(
	const RetrievedMemoryContext &memory,
	const std::vector<ContextTurn> &chronologicalOldestFirst,
	const AssemblyOptions &options = {});

/// Collapses any array to the template-safe shape; logs once when it changes anything.
[[nodiscard]] QJsonArray NormalizeChatMessages(const QJsonArray &messages);

} // namespace Prompt
} // namespace TeleForge
