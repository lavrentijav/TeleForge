#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>
#include <QtCore/QStringList>

namespace TeleForge {

[[nodiscard]] QString NormalizeOpenAiBaseUrl(QString urlOrBase);

/// Canonical endpoint for `api` (e.g. "embeddings") from any stored base form,
/// including the trailing /v1 or /v1/v1 that older builds left behind; a path
/// that already ends with `api` is kept as the whole endpoint.
[[nodiscard]] QString OpenAiEndpointUrl(
	const QString &urlOrBase,
	const QString &api);

/// Canonical form of an endpoint typed with its own path: the path is kept,
/// only a doubled /v1 is collapsed, and a path that stops at the version
/// gets /embeddings appended.
[[nodiscard]] QString CanonicalOpenAiEndpointUrl(const QString &urlOrBase);

[[nodiscard]] QString OpenAiOriginBaseForModelsList(const QString &urlOrBase);

[[nodiscard]] QString EmbeddingsUrlFromChatBase(const QString &urlOrBase);

struct ParsedOpenAiEndpoint {
	QString url;
	QString modelId;
};

[[nodiscard]] ParsedOpenAiEndpoint ParseOpenAiEndpointUrl(
	const QString &urlOrBase,
	const QString &explicitModelId = {});

void FetchOpenAiModelIdsAsync(
	const QString &baseUrl,
	Fn<void(QStringList ids, QString error)> onMainThread,
	const QString &authorizationBearer = {});

} // namespace TeleForge
