#include "tfc/features/teleforge/teleforge_openai_models.h"

#include "base/invoke_queued.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QEventLoop>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <thread>

namespace TeleForge {
namespace {

[[nodiscard]] QString TrimTrailingSlash(QString u) {
	u = u.trimmed();
	while (u.endsWith(QLatin1Char('/'))) {
		u.chop(1);
	}
	return u;
}

} // namespace

QString NormalizeOpenAiBaseUrl(QString urlOrBase) {
	auto u = TrimTrailingSlash(std::move(urlOrBase));
	if (u.isEmpty()) {
		return {};
	}
	static const auto kEndpointTails = QStringList{
		u"/v1/embeddings"_q,
		u"/v1/chat/completions"_q,
		u"/v1/models"_q,
	};
	for (const auto &tail : kEndpointTails) {
		if (u.endsWith(tail, Qt::CaseInsensitive)) {
			u.chop(tail.size());
			break;
		}
	}
	static const auto kV1 = u"/v1"_q;
	u = TrimTrailingSlash(std::move(u));
	// An older build stored the version twice, so every trailing /v1 goes.
	while (u.endsWith(kV1, Qt::CaseInsensitive)) {
		u.chop(kV1.size());
		u = TrimTrailingSlash(std::move(u));
	}
	return u;
}

QString OpenAiEndpointUrl(const QString &urlOrBase, const QString &api) {
	// The model id may arrive as a query parameter and must not reach the path.
	auto parsed = QUrl(urlOrBase.trimmed());
	parsed.setQuery(QString());
	parsed.setFragment(QString());
	const auto url = parsed.toString();
	if (!api.isEmpty()
		&& parsed.path().endsWith(u"/"_q + api, Qt::CaseInsensitive)) {
		// The path already names the api, so this is a whole endpoint.
		return CanonicalOpenAiEndpointUrl(url);
	}
	const auto base = NormalizeOpenAiBaseUrl(url);
	if (base.isEmpty()) {
		return {};
	}
	if (api.isEmpty()) {
		return base;
	}
	return base + QStringLiteral("/v1/") + api;
}

QString CanonicalOpenAiEndpointUrl(const QString &urlOrBase) {
	auto parsed = QUrl(urlOrBase.trimmed());
	if (parsed.isEmpty()) {
		return {};
	}
	auto path = parsed.path();
	while (path.contains(u"/v1/v1"_q, Qt::CaseInsensitive)) {
		path.replace(u"/v1/v1"_q, u"/v1"_q, Qt::CaseInsensitive);
	}
	while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
		path.chop(1);
	}
	// A path that stops at the version (or has none) names no endpoint yet.
	if (path.isEmpty() || path == u"/"_q) {
		path = u"/v1/embeddings"_q;
	} else if (path.endsWith(u"/v1"_q, Qt::CaseInsensitive)) {
		path += u"/embeddings"_q;
	}
	parsed.setPath(path);
	return parsed.toString();
}

QString OpenAiOriginBaseForModelsList(const QString &urlOrBase) {
	const auto n = NormalizeOpenAiBaseUrl(urlOrBase);
	if (!n.isEmpty()) {
		return n;
	}
	const auto q = QUrl::fromUserInput(urlOrBase.trimmed());
	if (!q.isValid() || q.scheme().isEmpty()) {
		return {};
	}
	auto o = q;
	o.setPath(QString());
	o.setQuery(QString());
	o.setFragment(QString());
	return o.toString();
}

QString EmbeddingsUrlFromChatBase(const QString &urlOrBase) {
	return OpenAiEndpointUrl(urlOrBase, u"embeddings"_q);
}

ParsedOpenAiEndpoint ParseOpenAiEndpointUrl(
		const QString &urlOrBase,
		const QString &explicitModelId) {
	auto result = ParsedOpenAiEndpoint{
		.url = urlOrBase.trimmed(),
		.modelId = explicitModelId.trimmed(),
	};
	if (result.url.isEmpty()) {
		return result;
	}
	const auto parsed = QUrl::fromUserInput(result.url);
	if (!parsed.isValid() || parsed.scheme().isEmpty()) {
		return result;
	}
	const auto keys = {
		QStringLiteral("model"),
		QStringLiteral("model_id"),
		QStringLiteral("modelId"),
	};
	for (const auto &key : keys) {
		const auto value = QUrlQuery(parsed).queryItemValue(key);
		if (!value.isEmpty()) {
			if (result.modelId.isEmpty()) {
				result.modelId = value;
			}
			QUrlQuery query(parsed);
			query.removeAllQueryItems(key);
			auto cleaned = parsed;
			cleaned.setQuery(query);
			result.url = cleaned.toString(QUrl::RemoveFragment);
			break;
		}
	}
	return result;
}

void FetchOpenAiModelIdsAsync(
		const QString &baseUrl,
		Fn<void(QStringList ids, QString error)> onMainThread,
		const QString &authorizationBearer) {
	const auto modelsUrl = OpenAiEndpointUrl(baseUrl, u"models"_q);
	const auto bearer = authorizationBearer.trimmed();
	if (!onMainThread) {
		return;
	}
	if (modelsUrl.isEmpty()) {
		const auto app = QCoreApplication::instance();
		if (app) {
			InvokeQueued(app, [onMainThread = std::move(onMainThread)]() mutable {
				onMainThread({}, QStringLiteral("Пустой URL"));
			});
		}
		return;
	}
	std::thread([modelsUrl, bearer, cb = std::move(onMainThread)]() mutable {
		QStringList ids;
		QString err;
		const auto url = QUrl(modelsUrl);
		if (!url.isValid() || url.scheme().isEmpty()) {
			err = QStringLiteral("Некорректный URL");
		} else {
			auto request = QNetworkRequest(url);
			request.setTransferTimeout(15000);
			if (!bearer.isEmpty()) {
				request.setRawHeader(
					"Authorization",
					QByteArrayLiteral("Bearer ") + bearer.toUtf8());
			}
			QNetworkAccessManager nam;
			auto reply = nam.get(request);
			QEventLoop loop;
			QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
			loop.exec();
			if (reply->error() != QNetworkReply::NoError) {
				err = reply->errorString();
			} else {
				const auto root = QJsonDocument::fromJson(reply->readAll()).object();
				for (const auto &item : root.value(QStringLiteral("data")).toArray()) {
					const auto id = item.toObject().value(QStringLiteral("id")).toString();
					if (!id.isEmpty()) {
						ids.push_back(id);
					}
				}
				if (ids.isEmpty()) {
					err = QStringLiteral("Список моделей пуст");
				}
			}
			reply->deleteLater();
		}
		const auto app = QCoreApplication::instance();
		if (!app) {
			return;
		}
		InvokeQueued(app, [
				ids = std::move(ids),
				err = std::move(err),
				cb = std::move(cb)]() mutable {
			cb(std::move(ids), std::move(err));
		});
	}).detach();
}

} // namespace TeleForge
