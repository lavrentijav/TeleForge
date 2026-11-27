#include "tfc/features/teleforge/teleforge_lm_studio.h"

#include "tfc/features/plugins/plugin_tool_registry.h"
#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_llama_runtime.h"
#include "tfc/features/teleforge/teleforge_openai_models.h"
#include "tfc/features/teleforge/teleforge_prompt_builder.h"

#include "base/invoke_queued.h"
#include "logs.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <algorithm>
#include <thread>

namespace TeleForge {
namespace {

// Servers report a failure as an object, a bare string, or a top-level message.
[[nodiscard]] QString ServerErrorMessage(const QJsonObject &root) {
	const auto error = root.value(QStringLiteral("error"));
	if (error.isObject()) {
		const auto object = error.toObject();
		const auto message = object.value(
			QStringLiteral("message")).toString().trimmed();
		if (!message.isEmpty()) {
			const auto type = object.value(
				QStringLiteral("type")).toString().trimmed();
			return type.isEmpty()
				? message
				: (type + QStringLiteral(": ") + message);
		}
		if (!object.isEmpty()) {
			return QString::fromUtf8(QJsonDocument(object).toJson(
				QJsonDocument::Compact));
		}
	} else if (error.isString()) {
		const auto text = error.toString().trimmed();
		if (!text.isEmpty()) {
			return text;
		}
	}
	const auto topLevel = root.value(QStringLiteral("message"));
	return topLevel.isString() ? topLevel.toString().trimmed() : QString();
}

} // namespace

LmStudioBridge &LmStudioBridge::instance() {
	static auto bridge = LmStudioBridge();
	return bridge;
}

void LmStudioBridge::setBaseUrl(const QString &baseUrl) {
	const auto normalized = NormalizeOpenAiBaseUrl(baseUrl);
	_baseUrl = normalized.isEmpty()
		? QStringLiteral("http://127.0.0.1:1234")
		: normalized;
}

void LmStudioBridge::setApiKey(const QString &apiKey) {
	_apiKey = apiKey.trimmed();
}

QString LmStudioBridge::baseUrl() const {
	return _baseUrl;
}

void LmStudioBridge::setNativeChatEnabled(const bool enabled) {
	_nativeChat = enabled;
}

bool LmStudioBridge::nativeChatEnabled() const {
	return _nativeChat;
}

QString LmStudioBridge::chatCompletionsUrl() const {
	return OpenAiEndpointUrl(_baseUrl, u"chat/completions"_q);
}

void LmStudioBridge::requestChatCompletion(
		const QJsonArray &messages,
		SuccessCallback onSuccess,
		ErrorCallback onError,
		const LmStudioRequestOptions &options) {
	if (_nativeChat) {
		const auto msgs = Prompt::NormalizeChatMessages(messages);
		const auto opt = options;
		const auto succ = std::move(onSuccess);
		const auto err = std::move(onError);
		std::thread([msgs, opt, succ, err]() mutable {
			QString outText;
			QString outErr;
			auto mt = opt.maxTokens;
			if (mt <= 0) {
				mt = 512;
			}
			mt = std::min(mt, 8192);
			const bool ok = NativeChatCompleteBlocking(
				msgs,
				opt.temperature,
				mt,
				&outText,
				&outErr);
			const auto app = QCoreApplication::instance();
			if (!app) {
				return;
			}
			InvokeQueued(app, [=]() mutable {
				if (!ok) {
					if (err) {
						err(outErr.isEmpty()
							? QStringLiteral("Native chat failed.")
							: outErr);
					}
					return;
				}
				if (succ) {
					succ(outText);
				}
			});
		}).detach();
		return;
	}

	// Plugin tools used to ride along with every completion; a server whose
	// model cannot call them aborts the whole request, so they follow the switch.
	postChatMessage(
		messages,
		AreToolsEnabled() ? Plugins::PluginToolsForInference() : QJsonArray(),
		[onSuccess = std::move(onSuccess), onError](
				const QJsonObject &message) {
			const auto content = message.value("content").toString();
			if (content.isEmpty()) {
				if (onError) {
					onError("LM Studio returned an empty content field.");
				}
			} else if (onSuccess) {
				onSuccess(content);
			}
		},
		std::move(onError),
		options,
		true);
}

void LmStudioBridge::requestChatCompletionRaw(
		const QJsonArray &messages,
		const QJsonArray &tools,
		RawSuccessCallback onSuccess,
		ErrorCallback onError,
		const LmStudioRequestOptions &options) {
	if (_nativeChat) {
		// In-process llama.cpp has no OpenAI tool-calling contract here, so we
		// fall back to a plain completion and wrap it as an assistant message.
		requestChatCompletion(
			messages,
			[onSuccess = std::move(onSuccess)](const QString &content) {
				if (onSuccess) {
					onSuccess(QJsonObject{
						{ QStringLiteral("role"), QStringLiteral("assistant") },
						{ QStringLiteral("content"), content },
					});
				}
			},
			std::move(onError),
			options);
		return;
	}

	postChatMessage(
		messages,
		AreToolsEnabled() ? tools : QJsonArray(),
		std::move(onSuccess),
		std::move(onError),
		options,
		true);
}

void LmStudioBridge::postChatMessage(
		const QJsonArray &messages,
		const QJsonArray &tools,
		RawSuccessCallback onSuccess,
		ErrorCallback onError,
		const LmStudioRequestOptions &options,
		bool toolsFallbackAllowed) {
	// Every chat body passes through here, so the template-safe shape is enforced here.
	const auto safeMessages = Prompt::NormalizeChatMessages(messages);
	auto payload = QJsonObject{
		{ "model", options.model.isEmpty() ? QString("local-model") : options.model },
		{ "temperature", options.temperature },
		{ "max_tokens", options.maxTokens },
		{ "messages", safeMessages },
	};
	if (!tools.isEmpty()) {
		payload.insert(QStringLiteral("tools"), tools);
	}

	auto request = QNetworkRequest(QUrl(chatCompletionsUrl()));
	request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	if (!_apiKey.isEmpty()) {
		request.setRawHeader(
			"Authorization",
			QByteArrayLiteral("Bearer ") + _apiKey.toUtf8());
	}
	const auto body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
	if (Logs::DebugEnabled()) {
		// The key travels in the header, never in the body, so nothing to redact;
		// past ~2000 chars is not where a validator rejects a request.
		LOG(("TeleForge chat request body: %1").arg(
			QString::fromUtf8(body.left(2000))));
	}
	const auto reply = _manager.post(request, body);

	QObject::connect(reply, &QNetworkReply::finished, [
			this,
			reply,
			safeMessages,
			tools,
			onSuccess = std::move(onSuccess),
			onError = std::move(onError),
			options,
			toolsFallbackAllowed] {
		const auto raw = reply->readAll();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto transportError = (reply->error() != QNetworkReply::NoError)
			? reply->errorString()
			: QString();
		reply->deleteLater();

		const auto root = transportError.isEmpty()
			? QJsonDocument::fromJson(raw).object()
			: QJsonObject();
		// A 200 can carry an error object instead of a choice; it wins here.
		const auto serverError = ServerErrorMessage(root);
		const auto choices = root.value("choices").toArray();
		if (serverError.isEmpty() && !choices.isEmpty()) {
			const auto choice = choices[0].toObject();
			if (Logs::DebugEnabled()) {
				LOG(("TeleForge chat response finish_reason='%1'").arg(
					choice.value("finish_reason").toString()));
			}
			if (onSuccess) {
				onSuccess(choice.value("message").toObject());
			}
			return;
		}
		auto reason = transportError;
		if (reason.isEmpty()) {
			reason = serverError;
		}
		if (reason.isEmpty()) {
			reason = (choices.isEmpty() && root.isEmpty())
				? QStringLiteral("LM Studio returned an unreadable response.")
				: QStringLiteral("LM Studio returned an empty choices array.");
		}
		// The server's own text is the only clue behind a bare "Channel Error".
		LOG(("TeleForge chat request failed: %1 | HTTP status: %2 | "
			"response body: %3").arg(
			reason,
			QString::number(status),
			QString::fromUtf8(raw.left(2000))));
		if (toolsFallbackAllowed && !tools.isEmpty()) {
			// Safety net: a model without tool support must not cost the user
			// the answer, so the same request is retried once without tools.
			LOG(("TeleForge: chat completion with tools failed (%1), "
				"retrying once without tools").arg(reason));
			postChatMessage(
				safeMessages,
				QJsonArray(),
				onSuccess,
				onError,
				options,
				false);
			return;
		}
		if (onError) {
			onError(reason);
		}
	});
}

void LmStudioBridge::requestCompletion(
		const QString &systemPrompt,
		const QString &userPrompt,
		SuccessCallback onSuccess,
		ErrorCallback onError,
		const LmStudioRequestOptions &options) {
	auto messages = QJsonArray();
	messages.push_back(QJsonObject{
		{ QStringLiteral("role"), QStringLiteral("system") },
		{ QStringLiteral("content"), systemPrompt },
	});
	messages.push_back(QJsonObject{
		{ QStringLiteral("role"), QStringLiteral("user") },
		{ QStringLiteral("content"), userPrompt },
	});
	requestChatCompletion(
		messages,
		std::move(onSuccess),
		std::move(onError),
		options);
}

} // namespace TeleForge
