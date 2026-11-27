// This is the source code of AyuGram for Desktop.
//
// Copyright @Radolyn, 2026
#include "tfc/ui/settings/settings_teleforge_ai.h"

#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_inference.h"
#include "tfc/features/teleforge/teleforge_memory.h"
#include "tfc/features/teleforge/teleforge_model_downloader.h"
#include "tfc/features/teleforge/teleforge_openai_models.h"
#include "tfc/features/teleforge/teleforge_paths.h"
#include "tfc/features/teleforge/teleforge_rerank.h"
#include "tfc/features/teleforge/teleforge_storage.h"
#include "tfc/features/translator/tf_translate_actions.h"
#include "tfc/features/teleforge/tf_memory_box.h"
#include "tfc/tf_settings.h"
#include "tfc/ui/components/dropdown_row.h"
#include "tfc/ui/settings/tf_builder.h"
#include "tfc/ui/settings/settings_tf_utils.h"
#include "lang_auto.h"
#include "tfc/ui/settings/settings_main.h"
#include "base/basic_types.h"
#include "base/unixtime.h"
#include "base/variant.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "apiwrap.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "data/data_search_controller.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "settings.h"

#include "logs.h"

#include <QtCore/QDateTime>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QPoint>
#include <QtCore/QPointer>
#include <QtCore/QStringList>
#include <QtCore/QUrl>

#include <cmath>

#include <rpl/map.h>
#include <rpl/variable.h>

namespace Settings {

using namespace Builder;
using namespace AyBuilder;

namespace {

[[nodiscard]] int ParseIntClamped(
		const QString &text,
		int lo,
		int hi,
		int fallback) {
	auto ok = false;
	const auto v = text.trimmed().toInt(&ok);
	if (!ok) {
		return fallback;
	}
	return std::clamp(v, lo, hi);
}

struct PresetOption {
	QString label;
	double value = 0.;
};

// Guards the single warning below: a broken whitelist must not spam the log.
bool WhitelistWarningShown = false;

[[nodiscard]] int NearestPresetIndex(
		const std::vector<PresetOption> &presets,
		double value) {
	auto best = 0;
	auto bestDistance = std::abs(presets.front().value - value);
	for (auto i = 1; i != int(presets.size()); ++i) {
		const auto distance = std::abs(presets[i].value - value);
		if (distance < bestDistance) {
			best = i;
			bestDistance = distance;
		}
	}
	return best;
}

not_null<Ui::FlatLabel*> AddRowSubtitle(
		not_null<Ui::VerticalLayout*> container,
		rpl::producer<QString> text) {
	const auto &padding = st::settingsButtonNoIcon.padding;
	return container->add(
		object_ptr<Ui::FlatLabel>(
			container,
			std::move(text),
			st::boxDividerLabel),
		style::margins(padding.left(), 0, padding.right(), padding.bottom()));
}

// WHY: raw top-K numbers mean nothing to a user, but power users still need
// to see the exact value that a preset writes.
void AddPresetRow(
		not_null<Ui::VerticalLayout*> container,
		const QString &title,
		std::vector<PresetOption> presets,
		double current,
		Fn<QString(double)> valueText,
		Fn<void(double)> commit) {
	if (presets.empty()) {
		return;
	}
	auto labels = std::vector<QString>();
	labels.reserve(presets.size());
	for (const auto &preset : presets) {
		labels.push_back(preset.label);
	}
	const auto index = NearestPresetIndex(presets, current);
	const auto value = container->lifetime().make_state<rpl::variable<double>>(
		current);
	auto text = value->value() | rpl::map(std::move(valueText));
	TfUi::AddDropdownRow(
		container,
		rpl::single(title),
		std::move(labels),
		index,
		[=, presets = std::move(presets)](int picked) {
			if (picked < 0 || picked >= int(presets.size())) {
				return;
			}
			const auto chosen = presets[picked].value;
			*value = chosen;
			if (commit) {
				commit(chosen);
			}
		});
	AddRowSubtitle(container, std::move(text));
}

[[nodiscard]] QStringList ParseDirectoryWhitelist(const QString &json) {
	const auto trimmed = json.trimmed();
	if (trimmed.isEmpty()) {
		return {};
	}
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(trimmed.toUtf8(), &error);
	auto broken = (error.error != QJsonParseError::NoError)
		|| !document.isArray();
	auto result = QStringList();
	if (!broken) {
		for (const auto &entry : document.array()) {
			if (!entry.isString()) {
				broken = true;
				break;
			}
			const auto path = entry.toString().trimmed();
			if (!path.isEmpty()) {
				result.push_back(path);
			}
		}
	}
	if (!broken) {
		return result;
	}
	if (!WhitelistWarningShown) {
		WhitelistWarningShown = true;
		LOG(("TeleForge: unreadable folder whitelist JSON, "
			"showing an empty list"));
	}
	return {};
}

[[nodiscard]] QString SerializeDirectoryWhitelist(
		const QStringList &folders) {
	auto array = QJsonArray();
	for (const auto &folder : folders) {
		array.append(folder);
	}
	return QString::fromUtf8(
		QJsonDocument(array).toJson(QJsonDocument::Compact));
}

[[nodiscard]] rpl::producer<QString> MarkNotWorking(
		rpl::producer<QString> title) {
	return std::move(title) | rpl::map([](QString text) {
		return text + u" — не работает"_q;
	});
}

void ApplyTunedStyle(
		std::shared_ptr<std::vector<QString>> texts,
		not_null<Window::SessionController*> controller) {
	if (texts->size() < 5) {
		controller->showToast(tr::tf_AiTuneNotEnoughMessages(tr::now));
		return;
	}
	auto tuned = TeleForge::BuildPersonalityCoreFromMessages(*texts);
	auto p = TeleForge::LoadPersonalityCore().value_or(
		TeleForge::DefaultPersonalityCore());
	p.weights = tuned.weights;
	if (!tuned.systemPrompt.isEmpty()) {
		p.systemPrompt = tuned.systemPrompt;
	}
	p.updatedAt = QDateTime::currentDateTimeUtc();
	TeleForge::PersistPersonalityCore(p);
	controller->showToast(tr::tf_AiTuneDone(tr::now));
}

// Pulls the account owner's own (outgoing) messages for the given peer from
// the server, page by page, so style tuning does not depend on how far the
// chat view happens to be scrolled. Mirrors the paging used by the
// "delete my messages" feature.
void AutoTuneStyleFromServer(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto session = &peer->session();
	auto texts = std::make_shared<std::vector<QString>>();
	const auto requestNext = std::make_shared<Fn<void(MsgId)>>();

	*requestNext = [=](MsgId from) {
		using Flag = MTPmessages_Search::Flag;
		session->api().request(MTPmessages_Search(
			MTP_flags(Flag::f_from_id),
			peer->input(),
			MTP_string(),
			MTP_inputPeerSelf(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0), // top_msg_id
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0), // min_date
			MTP_int(0), // max_date
			MTP_int(from.bare), // offset_id
			MTP_int(0), // add_offset
			MTP_int(100), // limit
			MTP_int(0), // max_id
			MTP_int(0), // min_id
			MTP_long(0)) // hash
		).done([=](const Api::HistoryRequestResult &result) {
			auto parsed = Api::ParseHistoryResult(
				peer,
				from,
				Data::LoadDirection::Before,
				result);
			auto minId = MsgId();
			for (const auto &id : parsed.messageIds) {
				if (!minId || id < minId) {
					minId = id;
				}
				const auto item = session->data().message(peer->id, id);
				if (!item || !item->out() || !item->isRegular()) {
					continue;
				}
				const auto t = item->originalText().text.trimmed();
				if (t.size() >= 8) {
					texts->push_back(t);
				}
			}
			if (parsed.messageIds.size() == 100
				&& minId
				&& texts->size() < 300) {
				(*requestNext)(minId - MsgId(1));
			} else {
				ApplyTunedStyle(texts, controller);
			}
		}).fail([=](const MTP::Error &error) {
			ApplyTunedStyle(texts, controller);
		}).send();
	};

	controller->showToast(tr::tf_AiTuneAnalyzing(tr::now));
	(*requestNext)(MsgId(0));
}

void UpsertGlobalDefaults(
		TeleForge::Storage::PerChatSettingsRecord r,
		not_null<Window::SessionController*> controller) {
	r.peerId = TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId;
	r.updatedAt = base::unixtime::now();
	const auto saved = TeleForge::Storage::upsertPerChatSettings(r);
	controller->showToast(saved
		? tr::tf_AiDefaultsSaved(tr::now)
		: u"Не удалось сохранить настройки ИИ."_q);
}

[[nodiscard]] Fn<void(double)> IntFieldSaver(
		not_null<Window::SessionController*> controller,
		int TeleForge::Storage::PerChatSettingsRecord::*field) {
	return [=](double value) {
		auto next = TeleForge::Storage::effectivePerChatSettings(
			TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
		next.*field = int(std::lround(value));
		UpsertGlobalDefaults(next, controller);
	};
}

[[nodiscard]] Fn<void(double)> DoubleFieldSaver(
		not_null<Window::SessionController*> controller,
		double TeleForge::Storage::PerChatSettingsRecord::*field,
		double minimum) {
	return [=](double value) {
		auto next = TeleForge::Storage::effectivePerChatSettings(
			TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
		next.*field = std::max(minimum, value);
		UpsertGlobalDefaults(next, controller);
	};
}

constexpr auto kAiChatsFirstPage = 20;
constexpr auto kAiChatsAutoExpandLimit = 5;

class AiChatAvatar final : public Ui::RpWidget {
public:
	AiChatAvatar(
		QWidget *parent,
		PeerData *peer,
		const QString &title,
		int size)
	: RpWidget(parent)
	, _userpic(peer ? Ui::MakeUserpicThumbnail(peer) : nullptr)
	, _letter(title.isEmpty() ? QStringLiteral("?") : title.left(1).toUpper()) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		resize(size, size);
		if (_userpic) {
			_userpic->subscribeToUpdates([=] { update(); });
		}
	}
	~AiChatAvatar() {
		if (_userpic) {
			_userpic->subscribeToUpdates(nullptr);
		}
	}

protected:
	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		if (_userpic) {
			p.drawImage(0, 0, _userpic->image(width()));
			return;
		}
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(rect());
		p.setPen(st::windowSubTextFg);
		p.setFont(st::boxLabel.style.font);
		p.drawText(rect(), Qt::AlignCenter, _letter);
	}

private:
	const std::shared_ptr<Ui::DynamicImage> _userpic;
	const QString _letter;

};

void BuildDraftScratchpad(
		not_null<Ui::VerticalLayout*> section) {
	AddSettingsHint(section, rpl::single(
		u"Запрос отправляет введённый текст настроенной модели. "_q
		+ u"История, память и календарь не загружаются автоматически. "_q
		+ u"Черновик остаётся здесь и не отправляется в Telegram."_q));
	const auto addField = [&](QString placeholder) {
		const auto field = section->add(object_ptr<Ui::InputField>(
			section,
			st::defaultInputField,
			Ui::InputField::Mode::MultiLine,
			rpl::single(std::move(placeholder))), st::boxRowPadding);
		field->setMaxHeight(st::defaultInputField.heightMin * 6);
		return field;
	};
	const auto instruction = addField(u"Что написать"_q);
	const auto memory = addField(u"Фрагменты из поиска (необязательно)"_q);
	const auto calendar = addField(u"Сведения о событии (необязательно)"_q);
	const auto generate = section->add(object_ptr<Ui::SettingsButton>(
		section,
		rpl::single(u"Запросить черновик у модели"_q),
		st::settingsButtonNoIcon));
	const auto status = AddSettingsHint(section, rpl::single(QString()));
	const auto output = addField(u"Редактируемый черновик"_q);
	generate->setClickedCallback([=] {
		const auto request = TeleForge::DraftRequest{
			.instruction = instruction->getLastText(),
			.memoryContext = memory->getLastText(),
			.calendarContext = calendar->getLastText(),
		};
		if (request.instruction.trimmed().isEmpty()) {
			status->setText(u"Введите задание для черновика."_q);
			return;
		}
		generate->setEnabled(false);
		output->setEnabled(false);
		status->setText(u"Ожидание модели…"_q);
		const auto finish = [button = QPointer(generate),
				result = QPointer(output), hint = QPointer(status.get())](
				const QString &text, bool success) {
			if (!button || !result || !hint) {
				return;
			}
			if (success) {
				result->setTextWithTags(TextWithTags{ text });
			}
			hint->setText(success
				? u"Черновик готов."_q
				: u"Не удалось получить черновик от модели."_q);
			result->setEnabled(true);
			button->setEnabled(true);
		};
		TeleForge::RequestTeleForgeDraft(request,
			[=](const QString &text) { finish(text, true); },
			[=](const QString &) { finish(QString(), false); });
	});
}

[[nodiscard]] PeerData *AiChatPeer(long long peerId) {
	const auto id = DeserializePeerId(static_cast<quint64>(peerId));
	for (const auto &entry : Core::App().domain().accounts()) {
		if (const auto session = entry.account->maybeSession()) {
			if (const auto peer = session->data().peerLoaded(id)) {
				return peer;
			}
		}
	}
	return nullptr;
}

[[nodiscard]] QString AiChatsCountText(int count) {
	const auto lastTwo = count % 100;
	const auto last = count % 10;
	const auto chats = (last == 1 && lastTwo != 11) ? u"чате"_q : u"чатах"_q;
	return u"Сейчас ИИ включён в "_q
		+ QString::number(count)
		+ u" "_q
		+ chats
		+ u"."_q;
}

void AddAiChatRow(
		not_null<Ui::VerticalLayout*> section,
		not_null<Window::SessionController*> controller,
		TeleForge::Storage::PerChatSettingsRecord record,
		Fn<void()> turnedOff) {
	const auto peer = AiChatPeer(record.peerId);
	auto title = peer ? peer->name() : QString();
	if (title.isEmpty()) {
		title = u"Чат %1"_q.arg(record.peerId);
	}
	const auto &st = st::settingsButtonNoIcon;
	const auto avatarSize = st.height + st.padding.top();
	const auto titleText = std::make_shared<rpl::variable<QString>>(title);
	const auto toggled = std::make_shared<rpl::variable<bool>>(true);
	const auto row = section->add(
		object_ptr<Ui::SettingsButton>(
			section,
			titleText->value(),
			st));
	row->toggleOn(toggled->value(), true);
	row->setPaddingOverride(style::margins(
		st.padding.left() + avatarSize + st.padding.left() / 2,
		st.padding.top(),
		st.padding.right(),
		st.padding.bottom()));
	const auto avatar = Ui::CreateChild<AiChatAvatar>(
		row,
		peer,
		title,
		avatarSize);
	avatar->show();
	row->sizeValue(
	) | rpl::on_next([=](const QSize &size) {
		avatar->move(
			st::settingsButtonNoIcon.padding.left(),
			(size.height() - avatar->height()) / 2);
	}, row->lifetime());

	const auto peerId = record.peerId;
	const auto done = std::make_shared<bool>(false);
	row->setClickedCallback([=] {
		if (*done) {
			return;
		}
		auto settings = TeleForge::Storage::effectivePerChatSettings(peerId);
		settings.peerId = peerId;
		settings.aiAnswer = false;
		settings.updatedAt = base::unixtime::now();
		if (!TeleForge::Storage::upsertPerChatSettings(settings)) {
			controller->showToast(u"Не удалось выключить ИИ в этом чате."_q);
			return;
		}
		*done = true;
		*toggled = false;
		*titleText = title + u" — выключен"_q;
		row->setColorOverride(st::windowSubTextFg->c);
		row->setEnabled(false);
		controller->showToast(u"ИИ выключен в этом чате."_q);
		if (turnedOff) {
			turnedOff();
		}
	});
}

void BuildChatsWithAiList(
		not_null<Ui::VerticalLayout*> section,
		not_null<Window::SessionController*> controller,
		std::shared_ptr<const std::vector<
			TeleForge::Storage::PerChatSettingsRecord>> chats) {
	const auto count = int(chats->size());
	if (!count) {
		AddSettingsHint(section, rpl::single(
			u"Ни в одном чате ИИ не включён."_q));
		return;
	}
	const auto hint = AddSettingsHint(
		section,
		rpl::single(AiChatsCountText(count)));
	const auto left = std::make_shared<int>(count);
	const auto turnedOff = [=] {
		const auto remaining = --*left;
		hint->setText(remaining
			? AiChatsCountText(remaining)
			: u"Ни в одном чате ИИ не включён."_q);
	};
	const auto shown = std::min(count, kAiChatsFirstPage);
	for (auto i = 0; i != shown; ++i) {
		AddAiChatRow(section, controller, (*chats)[i], turnedOff);
	}
	if (count <= shown) {
		return;
	}
	const auto rest = section->add(object_ptr<Ui::VerticalLayout>(section));
	const auto wrap = section->add(
		object_ptr<Ui::SlideWrap<Ui::SettingsButton>>(
			section,
			object_ptr<Ui::SettingsButton>(
				section,
				rpl::single(u"Показать все (%1)"_q.arg(count)),
				st::settingsButtonNoIcon)));
	wrap->entity()->setClickedCallback([=] {
		wrap->hide(anim::type::normal);
		for (auto i = shown; i != count; ++i) {
			AddAiChatRow(rest, controller, (*chats)[i], turnedOff);
		}
		rest->resizeToWidth(rest->width());
		section->resizeToWidth(section->width());
	});
}

void BuildChatsWithAi(
		TfSectionBuilder &ayu,
		not_null<Window::SessionController*> controller) {
	const auto chats = std::make_shared<
		const std::vector<TeleForge::Storage::PerChatSettingsRecord>>(
			TeleForge::Storage::listChatsWithAiEnabled());
	ayu.addCollapsibleSection({
		.id = u"teleforge/aiChatsOn"_q,
		.title = rpl::single(u"Чаты с включённым ИИ"_q),
		.fill = [=](not_null<Ui::VerticalLayout*> section) {
			BuildChatsWithAiList(section, controller, chats);
		},
		.expandedByDefault = int(chats->size()) <= kAiChatsAutoExpandLimit,
	});
}

void ShowStringPickMenu(
		QWidget *parent,
		QPoint globalPos,
		const QStringList &items,
		Fn<void(const QString &)> onPick) {
	if (!parent || items.isEmpty()) {
		return;
	}
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(parent, st::defaultPopupMenu);
	for (const auto &s : items) {
		menu->addAction(s, [=] {
			onPick(s);
			menu->hideMenu();
		});
	}
	menu->deleteOnHide(true);
	menu->popup(globalPos);
}

void BuildAiTranslation(SectionBuilder &builder, TfSectionBuilder &ayu) {
	auto *settings = &TfSettings::getInstance();

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto core = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			const auto localPath = core.chatModelPath.trimmed();
			const auto modelId = core.chatModelId.trimmed();
			const auto endpoint = core.lmStudioBaseUrl.trimmed().isEmpty()
				? u"http://127.0.0.1:1234"_q
				: core.lmStudioBaseUrl.trimmed();
			auto model = QString();
			if (!localPath.isEmpty() && QFileInfo::exists(localPath)) {
				model = QFileInfo(localPath).fileName();
			} else if (!modelId.isEmpty()) {
				model = modelId;
			}
			const auto configured = !model.isEmpty()
				|| !core.lmStudioBaseUrl.trimmed().isEmpty();
			auto status = QString();
			if (!configured) {
				status = tr::tf_AiTranslationModelMissing(tr::now);
			} else {
				const auto name = model.isEmpty()
					? tr::tf_AiLocalModel(tr::now)
					: model;
				status = Ayu::Translator::AiTranslationAvailable()
					? tr::tf_AiTranslationStatus(
						tr::now,
						lt_model,
						name,
						lt_endpoint,
						endpoint)
					: tr::tf_AiTranslationStatusInactive(
						tr::now,
						lt_model,
						name,
						lt_endpoint,
						endpoint);
			}
			AddSettingsHint(c, rpl::single(status));
		}, [](const SearchContext &) {});
	});

	ayu.addToggle({
		.id = u"tf/aiTranslationEnabled"_q,
		.title = tr::tf_AiTranslationEnabled(),
		.getter = [=] {
			return settings->aiTranslationEnabled();
		},
		.setter = [=](bool enabled) {
			settings->setAiTranslationEnabled(enabled);
		},
	});
	ayu.addToggle({
		.id = u"tf/aiCompressionEnabled"_q,
		.title = tr::tf_AiCompressionEnabled(),
		.getter = [=] {
			return settings->aiCompressionEnabled();
		},
		.setter = [=](bool enabled) {
			settings->setAiCompressionEnabled(enabled);
		},
	});
	builder.addSkip();
	builder.addDividerText(tr::tf_AiTranslationEnabledDescription());
}

const auto kMeta = BuildHelper({
	.id = TeleForgeAi::Id(),
	.parentId = TfMain::Id(),
	.title = &tr::tf_CategoryTeleForgeAi,
	.icon = &st::menuIconIpAddress,
}, [](SectionBuilder &builder) {
	auto ayu = TfSectionBuilder(builder);
	const auto controller = builder.controller();

	builder.addSkip();
	builder.addSubsectionTitle(tr::tf_AiChatSection());

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto core = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());

			TeleForge::TeleForgeEnsureModelsDirectoryExists();

			const auto lm = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(u"https://api.openai.com"_q),
					TextWithTags{
						core.lmStudioBaseUrl.isEmpty()
							? u"http://127.0.0.1:1234"_q
							: core.lmStudioBaseUrl,
					}),
				st::boxRowPadding);

			const auto pickProvider = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiProviderButton(),
					st::settingsButtonNoIcon));
			pickProvider->setClickedCallback([=] {
				const auto items = QStringList{
					u"OpenAI (https://api.openai.com)"_q,
					u"LM Studio (http://127.0.0.1:1234)"_q,
					u"Ollama (http://127.0.0.1:11434)"_q,
					tr::tf_AiOwnUrl(tr::now),
				};
				ShowStringPickMenu(
					c,
					pickProvider->mapToGlobal(
						QPoint(0, pickProvider->height())),
					items,
					[=](const QString &choice) {
						if (choice.startsWith(u"OpenAI"_q)) {
							lm->setText(u"https://api.openai.com"_q);
						} else if (choice.startsWith(u"LM Studio"_q)) {
							lm->setText(u"http://127.0.0.1:1234"_q);
						} else if (choice.startsWith(u"Ollama"_q)) {
							lm->setText(u"http://127.0.0.1:11434"_q);
						}
					});
			});

			const auto apiKey = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(u"sk-…"_q),
					TextWithTags{ core.openAiApiKey }),
				st::boxRowPadding);

			AddSettingsHint(c, tr::tf_AiChatModel());

			const auto chatModelIdField = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.chatModelId }),
				st::boxRowPadding);

			const auto loadChatModels = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiLoadChatModels(),
					st::settingsButtonNoIcon));
			loadChatModels->setClickedCallback([=] {
				const auto base = TeleForge::OpenAiOriginBaseForModelsList(
					lm->getLastText());
				TeleForge::FetchOpenAiModelIdsAsync(
					base,
					[=](QStringList ids, QString error) {
						if (!error.isEmpty()) {
							controller->showToast(error);
							return;
						}
						ShowStringPickMenu(
							c,
							loadChatModels->mapToGlobal(
								QPoint(0, loadChatModels->height())),
							ids,
							[=](const QString &id) { chatModelIdField->setText(id); });
					},
					apiKey->getLastText());
			});

			AddSettingsHint(c, tr::tf_AiLocalGguf());

			const auto chatGguf = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.chatModelPath }),
				st::boxRowPadding);

			const auto browseChatGguf = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiBrowseChatModel(),
					st::settingsButtonNoIcon));
			browseChatGguf->setClickedCallback([=] {
				FileDialog::GetOpenPath(
					Core::App().getFileDialogParent(),
					tr::tf_AiChatModelGgufDialog(tr::now),
					tr::tf_GgufFilter(tr::now),
					[=](const FileDialog::OpenResult &result) {
						if (!result.paths.isEmpty()) {
							chatGguf->setText(result.paths.front());
						}
					});
			});

			const auto pickChatFromModelsDir = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiPickChatFromModels(),
					st::settingsButtonNoIcon));
			pickChatFromModelsDir->setClickedCallback([=] {
				const auto items = TeleForge::TeleForgeListGgufInModelsDirectory();
				if (items.isEmpty()) {
					controller->showToast(tr::tf_AiNoGgufInModels(tr::now));
					return;
				}
				ShowStringPickMenu(
					c,
					pickChatFromModelsDir->mapToGlobal(
						QPoint(0, pickChatFromModelsDir->height())),
					items,
					[=](const QString &p) { chatGguf->setText(p); });
			});

			AddSettingsHint(c, tr::tf_AiContextMessages());

			const auto ctxMsgs = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{
						QString::number(
							core.chatContextMessages > 0 ? core.chatContextMessages : 40),
					}),
				st::boxRowPadding);

			builder.addSubsectionTitle(tr::tf_AiEmbeddingsSection());

			AddSettingsHint(c, tr::tf_AiEmbeddingUrl());

			const auto emb = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.embeddingEndpointUrl }),
				st::boxRowPadding);

			AddSettingsHint(c, tr::tf_AiEmbeddingModel());

			const auto embModel = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.embeddingModelId }),
				st::boxRowPadding);

			const auto loadEmbModels = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiLoadEmbeddingModels(),
					st::settingsButtonNoIcon));
			loadEmbModels->setClickedCallback([=] {
				const auto base = TeleForge::OpenAiOriginBaseForModelsList(
					emb->getLastText());
				TeleForge::FetchOpenAiModelIdsAsync(
					base,
					[=](QStringList ids, QString error) {
						if (!error.isEmpty()) {
							controller->showToast(error);
							return;
						}
						ShowStringPickMenu(
							c,
							loadEmbModels->mapToGlobal(
								QPoint(0, loadEmbModels->height())),
							ids,
							[=](const QString &id) { embModel->setText(id); });
					},
					apiKey->getLastText());
			});

			builder.addSubsectionTitle(tr::tf_AiRerankSection());

			AddSettingsHint(c, tr::tf_AiRerankUrl());

			const auto rerankUrl = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.rerankEndpointUrl }),
				st::boxRowPadding);

			AddSettingsHint(c, tr::tf_AiRerankModel());

			const auto rerankModel = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.rerankModelId }),
				st::boxRowPadding);

			const auto loadRerankModels = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiLoadRerankModels(),
					st::settingsButtonNoIcon));
			loadRerankModels->setClickedCallback([=] {
				const auto base = TeleForge::OpenAiOriginBaseForModelsList(
					rerankUrl->getLastText());
				TeleForge::FetchOpenAiModelIdsAsync(
					base,
					[=](QStringList ids, QString error) {
						if (!error.isEmpty()) {
							controller->showToast(error);
							return;
						}
						ShowStringPickMenu(
							c,
							loadRerankModels->mapToGlobal(
								QPoint(0, loadRerankModels->height())),
							ids,
							[=](const QString &id) { rerankModel->setText(id); });
					},
					apiKey->getLastText());
			});

			AddSettingsHint(c, tr::tf_AiRerankGguf());

			const auto defaultGguf = TeleForge::DefaultTeleForgeRerankGgufPath();
			const auto rerankPath = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{
						core.rerankModelPath.isEmpty()
							? defaultGguf
							: core.rerankModelPath,
					}),
				st::boxRowPadding);

			const auto browseRerankGguf = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiBrowseRerank(),
					st::settingsButtonNoIcon));
			browseRerankGguf->setClickedCallback([=] {
				FileDialog::GetOpenPath(
					Core::App().getFileDialogParent(),
					tr::tf_AiRerankGgufDialog(tr::now),
					tr::tf_GgufFilter(tr::now),
					[=](const FileDialog::OpenResult &result) {
						if (!result.paths.isEmpty()) {
							rerankPath->setText(result.paths.front());
						}
					});
			});

			const auto pickRerankFromModelsDir = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiPickRerankFromModels(),
					st::settingsButtonNoIcon));
			pickRerankFromModelsDir->setClickedCallback([=] {
				const auto items = TeleForge::TeleForgeListGgufInModelsDirectory();
				if (items.isEmpty()) {
					controller->showToast(tr::tf_AiNoGgufInModels(tr::now));
					return;
				}
				ShowStringPickMenu(
					c,
					pickRerankFromModelsDir->mapToGlobal(
						QPoint(0, pickRerankFromModelsDir->height())),
					items,
					[=](const QString &p) { rerankPath->setText(p); });
			});

			AddSettingsHint(c, tr::tf_AiEmbeddingGguf());

			const auto embGguf = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{
						core.embeddingModelPath.isEmpty()
							? TeleForge::DefaultTeleForgeEmbeddingGgufPath()
							: core.embeddingModelPath,
					}),
				st::boxRowPadding);

			const auto browseEmbGguf = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiBrowseEmbedding(),
					st::settingsButtonNoIcon));
			browseEmbGguf->setClickedCallback([=] {
				FileDialog::GetOpenPath(
					Core::App().getFileDialogParent(),
					tr::tf_AiEmbeddingGgufDialog(tr::now),
					tr::tf_GgufFilter(tr::now),
					[=](const FileDialog::OpenResult &result) {
						if (!result.paths.isEmpty()) {
							embGguf->setText(result.paths.front());
						}
					});
			});

			const auto downloadEmbGguf = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiDownloadModel(),
					st::settingsButtonNoIcon));
			downloadEmbGguf->setClickedCallback([=] {
				auto titles = QStringList();
				for (const auto &entry : TeleForge::ModelCatalog()) {
					titles.push_back(TeleForge::ModelDownloaded(entry)
						? tr::tf_AiModelAlreadyDownloaded(
							tr::now,
							lt_title,
							entry.title)
						: entry.title);
				}
				ShowStringPickMenu(
					c,
					downloadEmbGguf->mapToGlobal(
						QPoint(0, downloadEmbGguf->height())),
					titles,
					[=](const QString &picked) {
						for (const auto &entry : TeleForge::ModelCatalog()) {
							if (!picked.startsWith(entry.title)) {
								continue;
							}
							if (TeleForge::ModelDownloaded(entry)) {
								embGguf->setText(
									TeleForge::ModelLocalPath(entry));
								return;
							}
							TeleForge::ShowModelDownloadBox(entry);
							return;
						}
					});
			});

			const auto save = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiSaveConnection(),
					st::settingsButtonNoIcon));
			const auto persistConnection = [=] {
				auto p = TeleForge::LoadPersonalityCore().value_or(
					TeleForge::DefaultPersonalityCore());
				p.lmStudioBaseUrl = TeleForge::NormalizeOpenAiBaseUrl(
					lm->getLastText());
				p.openAiApiKey = apiKey->getLastText().trimmed();
				p.chatModelId = chatModelIdField->getLastText().trimmed();
				p.chatModelPath = chatGguf->getLastText().trimmed();
				p.chatContextMessages = ParseIntClamped(
					ctxMsgs->getLastText(),
					4,
					128,
					40);
				const auto embParsed = TeleForge::ParseOpenAiEndpointUrl(
					emb->getLastText(),
					embModel->getLastText());
				const auto rerankParsed = TeleForge::ParseOpenAiEndpointUrl(
					rerankUrl->getLastText(),
					rerankModel->getLastText());
				// Store the canonical form, so a typed /v1 is never doubled later.
				p.embeddingEndpointUrl = TeleForge::OpenAiEndpointUrl(
					embParsed.url,
					u"embeddings"_q);
				p.embeddingModelId = embParsed.modelId;
				p.rerankEndpointUrl = TeleForge::CanonicalOpenAiEndpointUrl(
					rerankParsed.url);
				p.rerankModelId = rerankParsed.modelId;
				p.rerankModelPath = rerankPath->getLastText().trimmed();
				p.embeddingModelPath = embGguf->getLastText().trimmed();
				p.updatedAt = QDateTime::currentDateTimeUtc();
				TeleForge::PersistPersonalityCore(p);
			};
			for (const auto field : {
					lm, apiKey, chatModelIdField, chatGguf, ctxMsgs,
					emb, embModel, rerankUrl, rerankModel, rerankPath,
					embGguf }) {
				field->focusedChanges(
				) | rpl::on_next([=](bool focused) {
					if (!focused) {
						persistConnection();
					}
				}, field->lifetime());
			}
			save->setClickedCallback([=] {
				persistConnection();
				controller->showToast(tr::tf_AiConnectionSaved(tr::now));
			});

		}, [](const SearchContext &) {});
	});

	ayu.addSectionDivider();
	builder.addSubsectionTitle(tr::tf_AiDeliverySection());
	ayu.addToggle({
		.id = u"teleforge/autoSend"_q,
		.title = tr::tf_AiAutoSend(),
		.getter = [] {
			return TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).autoSendEnabled;
		},
		.setter = [](bool v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.autoSendEnabled = v;
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
	});
	ayu.addToggle({
		.id = u"teleforge/vision"_q,
		.title = tr::tf_AiVision(),
		.getter = [] {
			return TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).visionEnabled;
		},
		.setter = [](bool v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.visionEnabled = v;
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
	});
	ayu.addToggle({
		.id = u"teleforge/toolsEnabled"_q,
		.title = rpl::single(u"Разрешить инструменты (tools)"_q),
		.getter = [] {
			return TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).toolsEnabled;
		},
		.setter = [](bool v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.toolsEnabled = v;
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
	});
	builder.addDividerText(rpl::single(
		u"Многие локальные модели не поддерживают инструменты: с включённым "
		u"переключателем сервер может оборвать ответ с Channel Error."_q));
	builder.addSkip();

	ayu.addSectionDivider();
	builder.addSubsectionTitle(tr::tf_AiTranslationSection());
	BuildAiTranslation(builder, ayu);

	ayu.addSectionDivider();
	builder.addSubsectionTitle(tr::tf_AiSystemPromptSection());
	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto core = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			const auto prompt = c->add(
				object_ptr<Ui::InputField>(
					c,
					st::defaultInputField,
					Ui::InputField::Mode::MultiLine,
					rpl::single(QString()),
					TextWithTags{ core.systemPrompt }),
				st::boxRowPadding);
			prompt->setMaxHeight(st::defaultInputField.heightMin * 8);
			const auto save = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiSaveSystemPrompt(),
					st::settingsButtonNoIcon));
			const auto persistPrompt = [=] {
				auto p = TeleForge::LoadPersonalityCore().value_or(
					TeleForge::DefaultPersonalityCore());
				p.systemPrompt = prompt->getLastText();
				p.updatedAt = QDateTime::currentDateTimeUtc();
				TeleForge::PersistPersonalityCore(p);
			};
			prompt->focusedChanges(
			) | rpl::on_next([=](bool focused) {
				if (!focused) {
					persistPrompt();
				}
			}, prompt->lifetime());
			save->setClickedCallback([=] {
				persistPrompt();
				controller->showToast(tr::tf_AiSystemPromptSaved(tr::now));
			});
		}, [](const SearchContext &) {});
	});

	ayu.addSectionDivider();
	builder.addSubsectionTitle(tr::tf_AiStyleSection());

	ayu.addSlider({
		.id = u"teleforge/weight_aggression"_q,
		.title = tr::tf_AiStyleAggression(),
		.steps = 11,
		.current = int(std::round(
			TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).weights.aggression)),
		.onFinalChanged = [=](int v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.weights.aggression = static_cast<double>(v);
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
		.formatLabel = [](int x) { return QString::number(x); },
	});
	ayu.addSlider({
		.id = u"teleforge/weight_brevity"_q,
		.title = tr::tf_AiStyleBrevity(),
		.steps = 11,
		.current = int(std::round(
			TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).weights.brevity)),
		.onFinalChanged = [=](int v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.weights.brevity = static_cast<double>(v);
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
		.formatLabel = [](int x) { return QString::number(x); },
	});
	ayu.addSlider({
		.id = u"teleforge/weight_emojis"_q,
		.title = tr::tf_AiStyleEmojis(),
		.steps = 11,
		.current = int(std::round(
			TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).weights.emojis)),
		.onFinalChanged = [=](int v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.weights.emojis = static_cast<double>(v);
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
		.formatLabel = [](int x) { return QString::number(x); },
	});
	ayu.addSlider({
		.id = u"teleforge/weight_toxicity"_q,
		.title = tr::tf_AiStyleToxicity(),
		.steps = 11,
		.current = int(std::round(
			TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).weights.toxicity)),
		.onFinalChanged = [=](int v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.weights.toxicity = static_cast<double>(v);
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
		.formatLabel = [](int x) { return QString::number(x); },
	});
	ayu.addSlider({
		.id = u"teleforge/weight_creativity"_q,
		.title = tr::tf_AiStyleCreativity(),
		.steps = 11,
		.current = int(std::round(
			TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).weights.creativity)),
		.onFinalChanged = [=](int v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.weights.creativity = static_cast<double>(v);
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
		},
		.formatLabel = [](int x) { return QString::number(x); },
	});

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto autoTune = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_AiTuneStyle(),
					st::settingsButtonNoIcon));
			autoTune->setClickedCallback([=] {
				const auto history =
						controller->activeChatCurrent().owningHistory();
					if (!history) {
						controller->showToast(tr::tf_AiOpenChatToAnalyze(tr::now));
						return;
					}
					AutoTuneStyleFromServer(controller, history->peer);
			});
		}, [](const SearchContext &) {});
	});

	ayu.addSectionDivider();
	builder.addSubsectionTitle(rpl::single(u"Что ИИ помнит"_q));
	builder.addDividerText(tr::tf_AiDefaultsSection());

	ayu.addToggle({
		.id = u"teleforge/defaultMemRead"_q,
		.title = tr::tf_AiMemoryRead(),
		.getter = [=] {
			return TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId).memoryReadEnabled;
		},
		.setter = [=](bool v) {
			auto p = TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
			p.memoryReadEnabled = v;
			UpsertGlobalDefaults(p, controller);
		},
	});
	ayu.addToggle({
		.id = u"teleforge/defaultMemWrite"_q,
		.title = tr::tf_AiMemoryWrite(),
		.getter = [=] {
			return TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId).memoryWriteEnabled;
		},
		.setter = [=](bool v) {
			auto p = TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
			p.memoryWriteEnabled = v;
			UpsertGlobalDefaults(p, controller);
		},
	});

	// The list is where the "what does it know about me" question actually gets
	// answered, so it sits right under the two switches that fill it.
	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto open = c->add(object_ptr<Ui::SettingsButton>(
				c,
				rpl::single(u"Посмотреть, что запомнено"_q),
				st::settingsButtonNoIcon));
			open->setClickedCallback([=] {
				TeleForge::MemoryUi::ShowMemoryBox(controller);
			});
		}, [](const SearchContext &) {});
	});

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			using Record = TeleForge::Storage::PerChatSettingsRecord;
			const auto c = wctx.container;
			const auto r = TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
			const auto addCountPreset = [=](
					const QString &title,
					std::vector<PresetOption> presets,
					int current,
					const QString &unit,
					int Record::*field) {
				AddPresetRow(
					c,
					title,
					std::move(presets),
					double(current),
					[unit](double value) {
						const auto count = int(std::lround(value));
						return (count <= 0)
							? u"Сейчас: ничего не подставляется"_q
							: (u"Сейчас: до "_q
								+ QString::number(count)
								+ u" "_q
								+ unit);
					},
					IntFieldSaver(controller, field));
			};

			addCountPreset(
				u"Сведения о собеседниках"_q,
				{ { u"Мало"_q, 2 }, { u"Обычно"_q, 3 }, { u"Много"_q, 6 } },
				r.userMemoryTopK,
				u"записей"_q,
				&Record::userMemoryTopK);
			addCountPreset(
				u"Память этого чата"_q,
				{ { u"Мало"_q, 4 }, { u"Обычно"_q, 8 }, { u"Много"_q, 16 } },
				r.chatMemoryTopK,
				u"записей"_q,
				&Record::chatMemoryTopK);
			addCountPreset(
				u"Общая память"_q,
				{ { u"Мало"_q, 3 }, { u"Обычно"_q, 6 }, { u"Много"_q, 12 } },
				r.globalMemoryTopK,
				u"записей"_q,
				&Record::globalMemoryTopK);
			addCountPreset(
				u"Сводки переписки"_q,
				{ { u"Выкл"_q, 0 }, { u"Мало"_q, 3 },
				  { u"Обычно"_q, 6 }, { u"Много"_q, 12 } },
				r.recentSummaryLimit,
				u"сводок"_q,
				&Record::recentSummaryLimit);
			addCountPreset(
				u"Устойчивые факты"_q,
				{ { u"Выкл"_q, 0 }, { u"Мало"_q, 4 },
				  { u"Обычно"_q, 8 }, { u"Много"_q, 16 } },
				r.stableFactsLimit,
				u"фактов"_q,
				&Record::stableFactsLimit);

			AddPresetRow(
				c,
				u"Скорость забывания"_q,
				{ { u"Не забывать"_q, 0. }, { u"Медленно"_q, 0.01 },
				  { u"Обычно"_q, 0.05 }, { u"Быстро"_q, 0.2 } },
				r.memoryDecayPerDay,
				[](double value) {
					return (value <= 0.)
						? u"Сейчас: память не угасает"_q
						: (u"Сейчас: "_q
							+ QString::number(value, 'g', 4)
							+ u" в день"_q);
				},
				DoubleFieldSaver(controller, &Record::memoryDecayPerDay, 0.));

			AddPresetRow(
				c,
				u"Объём памяти в запросе"_q,
				{ { u"Компактно"_q, 4000 }, { u"Обычно"_q, 12000 },
				  { u"Подробно"_q, 30000 } },
				r.maxMemoryBlockChars,
				[](double value) {
					return u"Сейчас: "_q
						+ QString::number(int(std::lround(value)))
						+ u" символов"_q;
				},
				IntFieldSaver(controller, &Record::maxMemoryBlockChars));
		}, [](const SearchContext &) {});
	});

	ayu.addSectionDivider();
	BuildChatsWithAi(ayu, controller);
	ayu.addCollapsibleSection({
		.id = u"teleforge/draftScratchpad"_q,
		.title = rpl::single(u"Черновик с контекстом"_q),
		.fill = BuildDraftScratchpad,
		.expandedByDefault = false,
	});

	ayu.addSectionDivider();
	builder.addSubsectionTitle(rpl::single(u"Как ИИ отвечает"_q));

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			using Record = TeleForge::Storage::PerChatSettingsRecord;
			const auto c = wctx.container;
			const auto r = TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
			AddPresetRow(
				c,
				u"Поиск по смыслу в памяти"_q,
				{ { u"Быстро"_q, 2 }, { u"Сбалансированно"_q, 6 },
				  { u"Точнее"_q, 12 } },
				r.memoryAppendixTopK,
				[](double value) {
					return (value <= 0.)
						? u"Сейчас: поиск по смыслу выключен"_q
						: (u"Сейчас: до "_q
							+ QString::number(int(std::lround(value)))
							+ u" фрагментов"_q);
				},
				IntFieldSaver(controller, &Record::memoryAppendixTopK));
		}, [](const SearchContext &) {});
	});
	builder.addDividerText(rpl::single(
		u"Модель и остальные параметры ответов — в разделах выше."_q));
	ayu.addSectionDivider();
	builder.addSubsectionTitle(rpl::single(
		u"Что ИИ разрешено использовать"_q));
	builder.addDividerText(rpl::single(
		u"Пока ИИ только отвечает в чате: доступ к сайтам, календарю "_q
		+ u"и файлам не используется."_q));

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto r = TeleForge::Storage::effectivePerChatSettings(
				TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);

			const auto folders = std::make_shared<QStringList>(
				ParseDirectoryWhitelist(
					QString::fromStdString(r.directoryWhitelistJson)));
			const auto persist = [=] {
				auto next = TeleForge::Storage::effectivePerChatSettings(
					TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
				next.directoryWhitelistJson = SerializeDirectoryWhitelist(
					*folders).toStdString();
				UpsertGlobalDefaults(next, controller);
			};

			AddRowSubtitle(c, rpl::single(
				u"Папки, к которым ИИ может обращаться:"_q));
			const auto list = c->add(object_ptr<Ui::VerticalLayout>(c));
			const auto rebuild = c->lifetime().make_state<Fn<void()>>();
			*rebuild = [=] {
				list->clear();
				if (folders->isEmpty()) {
					AddRowSubtitle(list, rpl::single(
						u"Папки не выбраны."_q));
					return;
				}
				for (auto i = 0; i != int(folders->size()); ++i) {
					const auto index = i;
					const auto path = folders->at(i);
					const auto row = AddButtonWithLabel(
						list,
						rpl::single(path),
						rpl::single(u"Удалить"_q),
						st::settingsButtonNoIcon);
					row->setClickedCallback([=] {
						if (index >= int(folders->size())) {
							return;
						}
						folders->removeAt(index);
						persist();
						Ui::PostponeCall(list, [=] { (*rebuild)(); });
					});
				}
			};

			const auto addFolder = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					rpl::single(u"Добавить папку…"_q),
					st::settingsButtonNoIcon));
			addFolder->setClickedCallback([=] {
				FileDialog::GetFolder(
					Core::App().getFileDialogParent(),
					u"Папка для доступа ИИ"_q,
					QString(),
					crl::guard(list, [=](QString &&path) {
						const auto clean = path.trimmed();
						if (clean.isEmpty() || folders->contains(clean)) {
							return;
						}
						folders->push_back(clean);
						persist();
						(*rebuild)();
					}));
			});
			(*rebuild)();
		}, [](const SearchContext &) {});
	});

	ayu.addCollapsibleSection({
		.id = u"teleforge/experimental"_q,
		.title = rpl::single(u"Экспериментальное"_q),
		.fill = [ayu, controller](not_null<Ui::VerticalLayout*> inner) mutable {
			AddSettingsHint(inner, rpl::single(
				u"Эти переключатели пока ничего не меняют: значения "_q
				+ u"сохраняются, но ИИ их не использует."_q));
			ayu.addToggleTo(inner, {
				.title = MarkNotWorking(tr::tf_AiWebAccess()),
				.getter = [=] {
					return TeleForge::Storage::effectivePerChatSettings(
						TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId
					).webAccess;
				},
				.setter = [=](bool v) {
					auto p = TeleForge::Storage::effectivePerChatSettings(
						TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
					p.webAccess = v;
					UpsertGlobalDefaults(p, controller);
				},
			});
			ayu.addToggleTo(inner, {
				.title = MarkNotWorking(tr::tf_AiCalendarAccess()),
				.getter = [=] {
					return TeleForge::Storage::effectivePerChatSettings(
						TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId
					).calendarAccess;
				},
				.setter = [=](bool v) {
					auto p = TeleForge::Storage::effectivePerChatSettings(
						TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
					p.calendarAccess = v;
					UpsertGlobalDefaults(p, controller);
				},
			});
			ayu.addToggleTo(inner, {
				.title = MarkNotWorking(tr::tf_AiPcAgent()),
				.getter = [=] {
					return TeleForge::Storage::effectivePerChatSettings(
						TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId
					).pcAgent;
				},
				.setter = [=](bool v) {
					auto p = TeleForge::Storage::effectivePerChatSettings(
						TeleForge::Storage::kTeleForgeGlobalDefaultsPeerId);
					p.pcAgent = v;
					UpsertGlobalDefaults(p, controller);
				},
			});
		},
	});

	builder.addSkip();
});

} // namespace

rpl::producer<QString> TeleForgeAi::title() {
	return tr::tf_CategoryTeleForgeAi();
}

TeleForgeAi::TeleForgeAi(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void TeleForgeAi::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

Type TeleForgeAiId() {
	return TeleForgeAi::Id();
}

} // namespace Settings
