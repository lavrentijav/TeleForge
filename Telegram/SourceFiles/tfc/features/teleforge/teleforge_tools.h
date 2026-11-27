// Copyright @Radolyn, 2026
#pragma once

#include <optional>

#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>
#include <QtCore/QStringList>

namespace TeleForge::Tools {

// A tool call the model wrote as plain text instead of calling the tool.
struct TextualToolCall {
	QString name;
	QJsonObject arguments;
};

// A model answer ready for delivery; an empty `text` means "no reply".
struct SanitizedReplyText {
	QString text;
	bool foundToolBlock = false;
	std::optional<TextualToolCall> toolCall;
};

// Strips the echoed transcript label, quotes wrapping the whole text and any
// textual tool-call block (LM Studio's default tool use) from a model answer. A
// parsed call is reported in `toolCall` so the caller routes it through the
// action executor instead of sending it to the chat.
[[nodiscard]] SanitizedReplyText SanitizeReplyText(
	const QString &raw,
	const QString &ownDisplayName = QString());

// The account's own display name for a chat peer, empty when unknown.
[[nodiscard]] QString OwnReplyDisplayName(long long peerId);

// What the model decided about delivering the reply, filled by control tools.
struct ReplyDirective {
	bool decided = false;      // a control tool (no_reply / send_ladder) fired
	bool shouldReply = true;   // false when the model called no_reply
	QStringList parts;         // >1 => ladder; empty => fall back to content
	QString error;             // set when a control tool rejected its arguments
};

// OpenAI-style definitions of the built-in tools the model may call.
[[nodiscard]] QJsonArray BuiltinToolsJson();

[[nodiscard]] bool IsControlTool(const QString &name);

// Runs a "data" tool (get_current_time / recall_memory) and validates the
// arguments of a message-targeted tool: returned text means do not run the
// tool, std::nullopt lets the caller route it to the action executor.
[[nodiscard]] std::optional<QString> RunDataTool(
	const QString &name,
	const QJsonObject &args,
	long long peerId);

// Interprets a control tool (no_reply / send_ladder), updating `out`. A
// rejected ladder only sets `error` and leaves `decided` false, so nothing is
// delivered. Returns true if `name` was a control tool.
bool ApplyControlTool(
	const QString &name,
	const QJsonObject &args,
	ReplyDirective &out);

} // namespace TeleForge::Tools
