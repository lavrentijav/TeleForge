// Copyright @Radolyn, 2026
#include "tfc/features/teleforge/teleforge_tools.h"

#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_memory.h"
#include "tfc/utils/tf_text_similarity.h"

#include "core/application.h"
#include "data/data_msg_id.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"

#include "base/unixtime.h"

#include "logs.h"

#include <optional>
#include <utility>
#include <vector>

#include <QtCore/QDateTime>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonValue>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>

namespace TeleForge::Tools {
namespace {

constexpr auto kMaxLadderMessages = 5;
constexpr auto kMaxEmojiLength = 32;

enum class MessageTool {
	None,
	Reply,
	Reaction,
	Edit,
	Delete,
};

[[nodiscard]] QJsonObject Function(
		const QString &name,
		const QString &description,
		const QJsonObject &parameters) {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("function") },
		{ QStringLiteral("function"), QJsonObject{
			{ QStringLiteral("name"), name },
			{ QStringLiteral("description"), description },
			{ QStringLiteral("parameters"), parameters },
		} },
	};
}

[[nodiscard]] QJsonObject NoParams() {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("object") },
		{ QStringLiteral("properties"), QJsonObject{} },
	};
}

[[nodiscard]] QJsonObject SingleStringParams(
		const QString &name,
		const QString &description) {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("object") },
		{ QStringLiteral("properties"), QJsonObject{
			{ name, QJsonObject{
				{ QStringLiteral("type"), QStringLiteral("string") },
				{ QStringLiteral("description"), description },
			} },
		} },
		{ QStringLiteral("required"), QJsonArray{
			name } },
	};
}

[[nodiscard]] QJsonObject MessageIdProperty(const QString &what) {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("integer") },
		{ QStringLiteral("description"), what + QStringLiteral(
			" Pass the number shown in brackets at the start of the "
			"transcript line, for example 12345 for \"[#12345]\"; never the "
			"brackets and never a made-up number.") },
	};
}

[[nodiscard]] QJsonObject MessageIdParams(const QString &what) {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("object") },
		{ QStringLiteral("properties"), QJsonObject{
			{ QStringLiteral("message_id"), MessageIdProperty(what) },
		} },
		{ QStringLiteral("required"), QJsonArray{
			QStringLiteral("message_id") } },
	};
}

[[nodiscard]] QJsonObject MessageIdTextParams(
		const QString &idWhat,
		const QString &textWhat) {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("object") },
		{ QStringLiteral("properties"), QJsonObject{
			{ QStringLiteral("message_id"), MessageIdProperty(idWhat) },
			{ QStringLiteral("text"), QJsonObject{
				{ QStringLiteral("type"), QStringLiteral("string") },
				{ QStringLiteral("description"), textWhat },
			} },
		} },
		{ QStringLiteral("required"), QJsonArray{
			QStringLiteral("message_id"),
			QStringLiteral("text") } },
	};
}

[[nodiscard]] QJsonObject MessageIdEmojiParams(const QString &idWhat) {
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("object") },
		{ QStringLiteral("properties"), QJsonObject{
			{ QStringLiteral("message_id"), MessageIdProperty(idWhat) },
			{ QStringLiteral("emoji"), QJsonObject{
				{ QStringLiteral("type"), QStringLiteral("string") },
				{ QStringLiteral("description"), QStringLiteral(
				"One standard emoji, e.g. \"👍\".") },
			} },
		} },
		{ QStringLiteral("required"), QJsonArray{
			QStringLiteral("message_id"),
			QStringLiteral("emoji") } },
	};
}

[[nodiscard]] QJsonObject LadderParams() {
	auto messages = QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("array") },
		{ QStringLiteral("items"), QJsonObject{
			{ QStringLiteral("type"), QStringLiteral("string") },
		} },
		{ QStringLiteral("minItems"), 1 },
		{ QStringLiteral("maxItems"), kMaxLadderMessages },
		{ QStringLiteral("description"), QStringLiteral(
			"1 to 5 non-empty messages, sent one by one in order.") },
	};
	return QJsonObject{
		{ QStringLiteral("type"), QStringLiteral("object") },
		{ QStringLiteral("properties"), QJsonObject{
			{ QStringLiteral("messages"), messages },
		} },
		{ QStringLiteral("required"), QJsonArray{
			QStringLiteral("messages") } },
	};
}

[[nodiscard]] QString RecallMemory(const QString &query, long long peerId) {
	auto settings = LoadMemorySettings(peerId);
	auto request = RetrievalRequest{
		.chatId = peerId,
		.queryText = query,
		.uniqueUserIds = {},
		.settings = settings,
	};
	const auto context = BuildMemoryContext(request);
	auto blocks = QStringList();
	for (const auto &block : {
			context.globalBlock,
			context.chatBlock,
			context.appendixBlock }) {
		if (!block.trimmed().isEmpty()) {
			blocks.push_back(block.trimmed());
		}
	}
	if (blocks.isEmpty()) {
		return QStringLiteral("No additional relevant facts were found in memory.");
	}
	return blocks.join(QStringLiteral("\n\n"));
}

[[nodiscard]] MessageTool MessageToolFor(const QString &name) {
	if (name == QStringLiteral("reply_to")) {
		return MessageTool::Reply;
	} else if (name == QStringLiteral("set_reaction")) {
		return MessageTool::Reaction;
	} else if (name == QStringLiteral("edit_message")) {
		return MessageTool::Edit;
	} else if (name == QStringLiteral("delete_message")) {
		return MessageTool::Delete;
	}
	return MessageTool::None;
}

[[nodiscard]] std::optional<MsgId> ParseMessageId(const QJsonValue &value) {
	if (!value.isDouble()) {
		return std::nullopt;
	}
	const auto number = value.toDouble();
	if (!(number >= 1.) || number >= double(ServerMaxMsgId.bare)) {
		return std::nullopt;
	}
	const auto id = MsgId(static_cast<int64>(number));
	if (double(id.bare) != number) {
		return std::nullopt;
	}
	return id;
}

[[nodiscard]] QString MessageIdError() {
	return QStringLiteral(
		"message_id must be one of the [#...] numbers in the transcript, "
		"for example 12345 for \"[#12345]\", passed as a positive integer.");
}

[[nodiscard]] bool LooksLikeSingleEmoji(const QString &value) {
	const auto text = value.trimmed();
	if (text.isEmpty() || text.size() > kMaxEmojiLength) {
		return false;
	}
	for (const auto ch : text) {
		if (ch.isLetterOrNumber() || ch.isPunct() || ch.isSpace()) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] Main::Session *SessionForPeer(long long peerId) {
	const auto id = DeserializePeerId(static_cast<quint64>(peerId));
	for (const auto &entry : Core::App().domain().accounts()) {
		if (const auto session = entry.account->maybeSession()) {
			if (session->data().peerLoaded(id)) {
				return session;
			}
		}
	}
	return nullptr;
}

[[nodiscard]] std::optional<QString> ValidateMessageTool(
		MessageTool tool,
		const QString &name,
		const QJsonObject &args,
		long long peerId) {
	const auto id = ParseMessageId(args.value(QStringLiteral("message_id")));
	if (!id) {
		return MessageIdError();
	}
	const auto session = SessionForPeer(peerId);
	if (!session) {
		// The action executor owns a live peer and can still judge the id.
		return std::nullopt;
	}
	const auto item = session->data().message(
		DeserializePeerId(static_cast<quint64>(peerId)),
		*id);
	if (!item) {
		return QStringLiteral(
			"Message #%1 is not in this chat's loaded history, so %2 cannot "
			"use it; only the [#...] ids from the transcript are valid.")
			.arg(id->bare)
			.arg(name);
	}
	if ((tool == MessageTool::Edit || tool == MessageTool::Delete)
		&& !item->out()) {
		return QStringLiteral(
			"Message #%1 was not sent by this account; %2 only works on your "
			"own messages.").arg(id->bare).arg(name);
	}
	if (tool == MessageTool::Edit
		&& !item->allowsEdit(base::unixtime::now())) {
		return QStringLiteral(
			"Message #%1 cannot be edited (too old, forwarded, or not an "
			"editable message of this chat).").arg(id->bare);
	}
	if (tool == MessageTool::Delete && !item->canDelete()) {
		return QStringLiteral(
			"Message #%1 cannot be deleted by this account.").arg(id->bare);
	}
	if ((tool == MessageTool::Reply || tool == MessageTool::Edit)
		&& args.value(QStringLiteral("text")).toString().trimmed().isEmpty()) {
		return QStringLiteral("%1 requires a non-empty text.").arg(name);
	}
	if (tool == MessageTool::Reaction && !LooksLikeSingleEmoji(
			args.value(QStringLiteral("emoji")).toString())) {
		return QStringLiteral("set_reaction needs one standard emoji, "
			"for example \"👍\".");
	}
	return std::nullopt;
}

constexpr auto kMaxSanitizePasses = 8;
constexpr auto kMaxSanitizeDepth = 2;

[[nodiscard]] const QRegularExpression &ToolCallBlockRx() {
	static const auto result = QRegularExpression(
		QStringLiteral("(?is)<tool_call\\b[^>]*>(.*?)(?:</tool_call>|$)"));
	return result;
}

[[nodiscard]] const QRegularExpression &ToolRequestBodyRx() {
	static const auto result = QRegularExpression(
		QStringLiteral("(?is)\\[TOOL_REQUEST\\](.*?)"
			"(?:\\[END_TOOL_REQUEST\\]|$)"));
	return result;
}

[[nodiscard]] const QRegularExpression &LabelRx() {
	static const auto result = QRegularExpression(
		QStringLiteral("^\\s*(?:You|Вы|<\\S+>)\\s*(?:\\[#\\d+\\])?\\s*:\\s*"),
		QRegularExpression::CaseInsensitiveOption);
	return result;
}

[[nodiscard]] QRegularExpression OwnLabelRx(const QString &ownDisplayName) {
	return QRegularExpression(
		QStringLiteral("^\\s*%1\\s*(?:\\[#\\d+\\])?\\s*:\\s*")
			.arg(QRegularExpression::escape(ownDisplayName.trimmed())),
		QRegularExpression::CaseInsensitiveOption);
}

[[nodiscard]] QChar ClosingQuote(QChar opening) {
	using Pair = std::pair<ushort, ushort>;
	static const auto pairs = std::vector<Pair>{
		{ 0x0022, 0x0022 },
		{ 0x0027, 0x0027 },
		{ 0x0060, 0x0060 },
		{ 0x00AB, 0x00BB },
		{ 0x201C, 0x201D },
		{ 0x201E, 0x201C },
		{ 0x201E, 0x201D },
	};
	for (const auto &pair : pairs) {
		if (opening.unicode() == pair.first) {
			return QChar(pair.second);
		}
	}
	return QChar();
}

[[nodiscard]] QJsonObject NormalizedToolArguments(QJsonObject arguments) {
	const auto id = arguments.value(QStringLiteral("message_id"));
	if (id.isString()) {
		auto ok = false;
		const auto number = id.toString().trimmed().toLongLong(&ok);
		if (ok) {
			arguments.insert(QStringLiteral("message_id"), double(number));
		}
	}
	return arguments;
}

[[nodiscard]] QJsonObject ArgumentsFromJson(const QJsonValue &value) {
	if (value.isObject()) {
		return NormalizedToolArguments(value.toObject());
	}
	if (value.isString()) {
		const auto parsed = QJsonDocument::fromJson(value.toString().toUtf8());
		return parsed.isObject()
			? NormalizedToolArguments(parsed.object())
			: QJsonObject();
	}
	return QJsonObject();
}

[[nodiscard]] std::optional<TextualToolCall> ParseJsonToolCall(
		const QJsonObject &object) {
	auto name = object.value(QStringLiteral("name")).toString().trimmed();
	const auto function = object.value(QStringLiteral("function"));
	auto arguments = QJsonValue();
	if (function.isObject()) {
		const auto inner = function.toObject();
		if (name.isEmpty()) {
			name = inner.value(QStringLiteral("name")).toString().trimmed();
		}
		arguments = inner.value(QStringLiteral("arguments"));
	} else if (function.isString()) {
		if (name.isEmpty()) {
			name = function.toString().trimmed();
		}
	} else {
		arguments = object.value(QStringLiteral("arguments"));
	}
	if (name.isEmpty()) {
		return std::nullopt;
	}
	if (function.isString()) {
		auto flat = NormalizedToolArguments(object);
		flat.remove(QStringLiteral("function"));
		flat.remove(QStringLiteral("name"));
		flat.remove(QStringLiteral("arguments"));
		return TextualToolCall{ .name = name, .arguments = std::move(flat) };
	}
	return TextualToolCall{
		.name = name,
		.arguments = ArgumentsFromJson(arguments),
	};
}

// LM Studio's default tool use writes a call as text, which must not be sent.
[[nodiscard]] std::optional<TextualToolCall> ParseTextualToolCall(
		const QString &body) {
	const auto text = body.trimmed();
	if (text.isEmpty()) {
		return std::nullopt;
	}
	if (text.startsWith(u'{')) {
		const auto document = QJsonDocument::fromJson(text.toUtf8());
		return document.isObject()
			? ParseJsonToolCall(document.object())
			: std::nullopt;
	}
	static const auto functionRx = QRegularExpression(
		QStringLiteral("(?is)<function\\s*[=:]\\s*[\"']?([\\w.\\-]+)"
			"[\"']?\\s*>"));
	const auto function = functionRx.match(text);
	if (!function.hasMatch()) {
		return std::nullopt;
	}
	auto call = TextualToolCall{ .name = function.captured(1).trimmed() };
	if (call.name.isEmpty()) {
		return std::nullopt;
	}
	static const auto parameterRx = QRegularExpression(
		QStringLiteral("(?is)<parameter\\s*[=:]\\s*[\"']?([\\w.\\-]+)"
			"[\"']?\\s*>(.*?)(?:</parameter>|$)"));
	auto parameters = QJsonObject();
	auto iterator = parameterRx.globalMatch(text);
	while (iterator.hasNext()) {
		const auto parameter = iterator.next();
		parameters.insert(
			parameter.captured(1).trimmed(),
			parameter.captured(2).trimmed());
	}
	call.arguments = NormalizedToolArguments(std::move(parameters));
	return call;
}

[[nodiscard]] bool RemoveToolBlocks(
		QString *text,
		const QRegularExpression &rx,
		std::optional<TextualToolCall> *call) {
	auto found = false;
	auto ranges = std::vector<std::pair<int, int>>();
	auto iterator = rx.globalMatch(*text);
	while (iterator.hasNext()) {
		const auto match = iterator.next();
		found = true;
		ranges.push_back({
			int(match.capturedStart()),
			int(match.capturedLength()),
		});
		if (!*call) {
			*call = ParseTextualToolCall(match.captured(1));
		}
	}
	for (auto i = ranges.rbegin(); i != ranges.rend(); ++i) {
		text->remove(i->first, i->second);
	}
	return found;
}

[[nodiscard]] QString StripLeadingLabel(
		const QString &text,
		const QString &ownDisplayName) {
	const auto own = ownDisplayName.trimmed();
	const auto ownRx = own.isEmpty() ? QRegularExpression() : OwnLabelRx(own);
	auto result = text;
	for (auto pass = 0; pass != kMaxSanitizePasses; ++pass) {
		auto length = 0;
		if (const auto match = LabelRx().match(result); match.hasMatch()) {
			length = int(match.capturedLength());
		} else if (!own.isEmpty()) {
			const auto match = ownRx.match(result);
			if (match.hasMatch()) {
				length = int(match.capturedLength());
			}
		}
		if (length <= 0) {
			break;
		}
		result = result.mid(length);
	}
	return result;
}

[[nodiscard]] QString StripWrappingQuotes(const QString &text) {
	auto result = text.trimmed();
	for (auto pass = 0; pass != kMaxSanitizePasses; ++pass) {
		if (result.size() < 2) {
			break;
		}
		const auto closing = ClosingQuote(result.front());
		if (closing.isNull() || result.back() != closing) {
			break;
		}
		// Only the whole text counts as wrapped: "a" and "b" is not one quote.
		const auto inner = result.mid(1, result.size() - 2);
		if (inner.contains(closing)) {
			break;
		}
		result = inner.trimmed();
	}
	return result;
}

[[nodiscard]] QString NormalizeReplyWhitespace(const QString &text) {
	auto result = text;
	result.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
	static const auto manyNewlines = QRegularExpression(
		QStringLiteral("\n{3,}"));
	result.replace(manyNewlines, QStringLiteral("\n\n"));
	return result.trimmed();
}

constexpr auto kMinRepeatedLineChars = 16;

[[nodiscard]] bool LooksLikeCodeLine(const QString &line) {
	return line.contains(u'(')
		|| line.contains(u'=')
		|| line.contains(u';')
		|| line.contains(u'{')
		|| line.contains(u'[');
}

// Emphasis markers only; the underscore rules skip code, where `__init__` and
// `snake_case` are identifiers rather than formatting.
[[nodiscard]] QString FlattenMarkdownLine(const QString &line) {
	auto text = line;
	static const auto headingRx = QRegularExpression(
		QStringLiteral("^\\s{0,3}#{1,6}\\s+"));
	static const auto headingTailRx = QRegularExpression(
		QStringLiteral("\\s*#+\\s*$"));
	static const auto quoteRx = QRegularExpression(
		QStringLiteral("^\\s*>+\\s?"));
	static const auto breakRx = QRegularExpression(
		QStringLiteral("^\\s*(?:-{3,}|\\*{3,}|_{3,})\\s*$"));
	static const auto bulletRx = QRegularExpression(
		QStringLiteral("^\\s*[-*+]\\s+"));
	static const auto numberRx = QRegularExpression(
		QStringLiteral("^\\s*\\d{1,3}[.)]\\s+"));
	static const auto unicode = QRegularExpression::UseUnicodePropertiesOption;
	static const auto boldRx = QRegularExpression(
		QStringLiteral("(?<![\\w*])\\*\\*(?=\\S)(.+?)(?<=\\S)\\*\\*"),
		unicode);
	static const auto underscoreBoldRx = QRegularExpression(
		QStringLiteral("(?<![\\w])__(?=\\S)(.+?)(?<=\\S)__(?![\\w])"),
		unicode);
	static const auto italicRx = QRegularExpression(
		QStringLiteral("(?<![\\w*])\\*(?=\\S)([^*\\n]+?)(?<=\\S)\\*"
			"(?![\\w*])"),
		unicode);
	static const auto underscoreItalicRx = QRegularExpression(
		QStringLiteral("(?<![\\w])_(?=\\S)([^_\\n]*\\s[^_\\n]*?)(?<=\\S)_"
			"(?![\\w])"),
		unicode);

	if (headingRx.match(text).hasMatch()) {
		text.remove(headingRx);
		text.remove(headingTailRx);
	}
	for (auto pass = 0; pass != 3; ++pass) {
		if (!quoteRx.match(text).hasMatch()) {
			break;
		}
		text.remove(quoteRx);
	}
	if (breakRx.match(text).hasMatch()) {
		return QString();
	}
	for (auto pass = 0; pass != 2; ++pass) {
		text.remove(bulletRx);
		text.remove(numberRx);
	}
	text.replace(boldRx, u"\\1"_q);
	if (!LooksLikeCodeLine(text)) {
		text.replace(underscoreBoldRx, u"\\1"_q);
		text.replace(underscoreItalicRx, u"\\1"_q);
	}
	text.replace(italicRx, u"\\1"_q);
	return text.trimmed();
}

[[nodiscard]] QString FlattenMarkdown(const QString &text) {
	if (text.isEmpty()) {
		return text;
	}
	auto lines = QStringList();
	auto inCode = false;
	for (const auto &line : text.split(u'\n')) {
		if (line.trimmed().startsWith(u"```"_q)) {
			inCode = !inCode;
			continue;
		}
		lines.push_back(inCode ? line : FlattenMarkdownLine(line));
	}
	return lines.join(u'\n');
}

[[nodiscard]] QString RemoveRepeatedLines(const QString &text) {
	auto seen = QSet<QString>();
	auto lines = QStringList();
	for (const auto &line : text.split(u'\n')) {
		const auto key = TfTextSimilarity::Normalize(line);
		if (key.size() >= kMinRepeatedLineChars) {
			if (seen.contains(key)) {
				continue;
			}
			seen.insert(key);
		}
		lines.push_back(line);
	}
	return lines.join(u'\n');
}

// The reply-style slider at 0 is a hard "no emoji" setting, and models keep
// ignoring it, so the text is cleaned once here for every delivery path.
[[nodiscard]] QString StripEmojiIfBudgetIsZero(const QString &text) {
	const auto core = LoadPersonalityCore().value_or(DefaultPersonalityCore());
	if (core.weights.emojis >= 0.5) {
		return text;
	}
	static const auto emojiRx = QRegularExpression(QStringLiteral(
		"[\\x{1F000}-\\x{1FAFF}\\x{2600}-\\x{27BF}\\x{2B00}-\\x{2BFF}"
		"\\x{2934}\\x{2935}\\x{3030}\\x{303D}\\x{3297}\\x{3299}"
		"\\x{2049}\\x{203C}\\x{FE0F}\\x{200D}]"));
	auto result = QStringList();
	for (auto line : text.split(u'\n')) {
		line.remove(emojiRx);
		if (line.isEmpty() || !line.front().isSpace()) {
			static const auto doubleSpace = QRegularExpression(
				QStringLiteral("[ \\t]{2,}"));
			line.replace(doubleSpace, u" "_q);
			line = line.trimmed();
		}
		result.push_back(line);
	}
	return result.join(u'\n');
}

struct SanitizedReply {
	SanitizedReplyText value;
	bool strippedLabel = false;
	bool strippedQuotes = false;
	bool flattenedMarkdown = false;
	bool strippedEmoji = false;
	bool droppedRepeatedLines = false;
};

[[nodiscard]] SanitizedReply SanitizeReply(
		const QString &raw,
		const QString &ownDisplayName,
		int depth) {
	auto result = SanitizedReply();
	auto text = raw;
	auto found = RemoveToolBlocks(&text, ToolCallBlockRx(), &result.value.toolCall);
	found = RemoveToolBlocks(&text, ToolRequestBodyRx(), &result.value.toolCall)
		|| found;
	result.value.foundToolBlock = found;

	for (auto pass = 0; pass != kMaxSanitizePasses; ++pass) {
		const auto before = text;
		if (const auto stripped = StripLeadingLabel(text, ownDisplayName);
			stripped != text) {
			text = stripped;
			result.strippedLabel = true;
		}
		if (const auto unquoted = StripWrappingQuotes(text);
			unquoted != text) {
			text = unquoted;
			result.strippedQuotes = true;
		}
		if (text == before) {
			break;
		}
	}

	if (depth < kMaxSanitizeDepth
		&& result.value.toolCall
		&& result.value.toolCall->name == QStringLiteral("reply_to")) {
		auto &arguments = result.value.toolCall->arguments;
		const auto body = arguments.value(QStringLiteral("text")).toString();
		if (!body.isEmpty()) {
			const auto nested = SanitizeReply(body, ownDisplayName, depth + 1);
			if (!nested.value.text.isEmpty()) {
				arguments.insert(QStringLiteral("text"), nested.value.text);
			}
		}
	}

	const auto flattened = FlattenMarkdown(text);
	result.flattenedMarkdown = (flattened != text);
	const auto withoutEmoji = StripEmojiIfBudgetIsZero(flattened);
	result.strippedEmoji = (withoutEmoji != flattened);
	const auto deduped = RemoveRepeatedLines(withoutEmoji);
	result.droppedRepeatedLines = (deduped != withoutEmoji);
	result.value.text = NormalizeReplyWhitespace(deduped);
	return result;
}

} // namespace

SanitizedReplyText SanitizeReplyText(
		const QString &raw,
		const QString &ownDisplayName) {
	const auto sanitized = SanitizeReply(raw, ownDisplayName, 0);
	auto reasons = QStringList();
	if (const auto call = sanitized.value.toolCall) {
		reasons.push_back(QStringLiteral("removed a textual %1 call")
			.arg(call->name));
	} else if (sanitized.value.foundToolBlock) {
		reasons.push_back(
			QStringLiteral("removed an unparsable textual tool call"));
	}
	if (sanitized.strippedLabel) {
		reasons.push_back(QStringLiteral("stripped a transcript label"));
	}
	if (sanitized.strippedQuotes) {
		reasons.push_back(QStringLiteral("stripped wrapping quotes"));
	}
	if (sanitized.flattenedMarkdown) {
		reasons.push_back(QStringLiteral("flattened markdown"));
	}
	if (sanitized.strippedEmoji) {
		reasons.push_back(QStringLiteral("removed emoji for a zero budget"));
	}
	if (sanitized.droppedRepeatedLines) {
		reasons.push_back(QStringLiteral("dropped repeated lines"));
	}
	if (sanitized.value.text.isEmpty() && !reasons.isEmpty()) {
		reasons.push_back(QStringLiteral("nothing left to deliver"));
	}
	if (!reasons.isEmpty()) {
		LOG(("TeleForge reply text sanitiser: %1").arg(
			reasons.join(QStringLiteral(", "))));
	}
	return sanitized.value;
}

QString OwnReplyDisplayName(long long peerId) {
	if (const auto session = SessionForPeer(peerId)) {
		return session->user()->name();
	}
	return QString();
}

QJsonArray BuiltinToolsJson() {
	auto tools = QJsonArray();

	tools.push_back(Function(
		QStringLiteral("get_current_time"),
		QStringLiteral(
			"Returns the current local date and time. Call this whenever the "
			"reply depends on the current time, day of week or date."),
		NoParams()));

	tools.push_back(Function(
		QStringLiteral("recall_memory"),
		QStringLiteral(
			"Retrieves additional relevant facts from the long-term memory "
			"database for a natural-language query. Use it when you need more "
			"context about the user, the chat or a topic than is already in "
			"the conversation."),
		SingleStringParams(
			QStringLiteral("query"),
			QStringLiteral("What to look up in memory."))));

	tools.push_back(Function(
		QStringLiteral("send_ladder"),
		QStringLiteral(
			"Sends the reply as two or three short consecutive messages (a "
			"\"ladder\") instead of one long message. Use it only when the "
			"answer is naturally a few separate short messages, never to wrap "
			"a list. Provide 1 to 5 non-empty items in order, one chat message "
			"per item; empty items and more than 5 items are rejected."),
		LadderParams()));

	tools.push_back(Function(
		QStringLiteral("no_reply"),
		QStringLiteral(
			"Explicitly decide NOT to answer. Call this when the best action "
			"is to stay silent: nothing to add, not addressed to the owner, "
			"spam, or a message whose content this chat has already answered. "
			"Silence beats sending the same paragraph again."),
		NoParams()));

	tools.push_back(Function(
		QStringLiteral("reply_to"),
		QStringLiteral(
			"Sends a message as a reply to a specific earlier message of this "
			"chat. The target is the id printed in brackets in the transcript, "
			"e.g. [#12345]. Use it when the answer is directed at one message "
			"rather than the whole chat."),
		MessageIdTextParams(
			QStringLiteral("Id of the message to reply to."),
			QStringLiteral("The reply text, written as a message body: no "
				"name, no [#...] prefix, no timestamp, no tool-call syntax, "
				"no markdown emphasis, no list markers, and nothing this chat "
				"already holds."))));

	tools.push_back(Function(
		QStringLiteral("typing"),
		QStringLiteral(
			"Shows the \"typing...\" indicator in the chat for a few seconds. "
			"Call it before a reply to look more natural."),
		NoParams()));

	tools.push_back(Function(
		QStringLiteral("mark_read"),
		QStringLiteral(
			"Marks the current chat as read (all incoming messages seen)."),
		NoParams()));

	tools.push_back(Function(
		QStringLiteral("set_reaction"),
		QStringLiteral(
			"Adds an emoji reaction to a specific earlier message of this "
			"chat. The target is the id printed in brackets in the transcript, "
			"e.g. [#12345]. Use a single standard emoji the chat allows."),
		MessageIdEmojiParams(
			QStringLiteral("Id of the message to react to."))));

	tools.push_back(Function(
		QStringLiteral("edit_message"),
		QStringLiteral(
			"Edits the text of one of the account owner's own messages. The "
			"target is the id printed in brackets in the transcript, e.g. "
			"[#12345]."),
		MessageIdTextParams(
			QStringLiteral("Id of your message to edit."),
			QStringLiteral("New message text."))));

	tools.push_back(Function(
		QStringLiteral("delete_message"),
		QStringLiteral(
			"Deletes one of the account owner's own messages for everyone, "
			"where Telegram still allows that. The target is the id printed in "
			"brackets in the transcript, e.g. [#12345]."),
		MessageIdParams(
			QStringLiteral("Id of your message to delete."))));

	tools.push_back(Function(
		QStringLiteral("send_sticker"),
		QStringLiteral(
			"Sends a sticker matching the given emoji, chosen from the "
			"account owner's recent and favorite stickers. Fails if none of "
			"them matches that emoji."),
		SingleStringParams(
			QStringLiteral("emoji"),
			QStringLiteral("Emoji the sticker represents."))));

	return tools;
}

bool IsControlTool(const QString &name) {
	return name == QStringLiteral("send_ladder")
		|| name == QStringLiteral("no_reply");
}

std::optional<QString> RunDataTool(
		const QString &name,
		const QJsonObject &args,
		long long peerId) {
	if (name == QStringLiteral("get_current_time")) {
		const auto now = QDateTime::currentDateTime();
		return now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss dddd"));
	}
	if (name == QStringLiteral("recall_memory")) {
		const auto query = args.value(QStringLiteral("query")).toString();
		if (query.trimmed().isEmpty()) {
			return QStringLiteral("recall_memory requires a non-empty query.");
		}
		return RecallMemory(query, peerId);
	}
	const auto tool = MessageToolFor(name);
	if (tool != MessageTool::None) {
		return ValidateMessageTool(tool, name, args, peerId);
	}
	if (name == QStringLiteral("send_sticker") && !LooksLikeSingleEmoji(
			args.value(QStringLiteral("emoji")).toString())) {
		return QStringLiteral("send_sticker needs one standard emoji, "
			"for example \"👍\".");
	}
	return std::nullopt;
}

bool ApplyControlTool(
		const QString &name,
		const QJsonObject &args,
		ReplyDirective &out) {
	if (name == QStringLiteral("no_reply")) {
		out.decided = true;
		out.shouldReply = false;
		out.parts.clear();
		out.error.clear();
		return true;
	}
	if (name == QStringLiteral("send_ladder")) {
		const auto messages = args.value(QStringLiteral("messages"));
		if (!messages.isArray()) {
			out.error = QStringLiteral(
				"send_ladder requires a \"messages\" array of strings.");
			return true;
		}
		const auto array = messages.toArray();
		if (array.size() > kMaxLadderMessages) {
			out.error = QStringLiteral(
				"send_ladder accepts at most %1 messages per call, got %2; "
				"merge them into fewer messages and call it again.")
				.arg(kMaxLadderMessages)
				.arg(array.size());
			return true;
		}
		auto parts = QStringList();
		for (const auto &value : array) {
			const auto text = value.toString().trimmed();
			if (text.isEmpty()) {
				out.error = QStringLiteral(
					"send_ladder entry %1 is empty; every entry must be "
					"non-empty text.").arg(parts.size() + 1);
				return true;
			}
			parts.push_back(text);
		}
		if (parts.isEmpty()) {
			out.error = QStringLiteral(
				"send_ladder requires at least one non-empty message.");
			return true;
		}
		out.decided = true;
		out.shouldReply = true;
		out.parts = std::move(parts);
		out.error.clear();
		return true;
	}
	return false;
}

} // namespace TeleForge::Tools
