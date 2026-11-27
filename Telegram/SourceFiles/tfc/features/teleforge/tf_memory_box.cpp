// Copyright @Radolyn, 2026

#include "tfc/features/teleforge/tf_memory_box.h"

#include "tfc/features/teleforge/teleforge_memory.h"

#include "base/weak_ptr.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "lang/lang_keys.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

#include <QtCore/QDateTime>
#include <QtCore/QStringList>
#include <QtCore/QTimer>

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace TeleForge::MemoryUi {
namespace {

constexpr auto kPageSize = 50;
constexpr auto kTitlePreviewChars = 96;

[[nodiscard]] QString ScopeLabel(MemoryScope scope) {
	switch (scope) {
	case MemoryScope::Global:
		return u"Общая память"_q;
	case MemoryScope::Chat:
		return u"Память чата"_q;
	case MemoryScope::User:
		return u"Сведения о собеседнике"_q;
	}
	return QString();
}

[[nodiscard]] QString EntryPreview(const MemoryEntry &entry) {
	auto text = entry.title.trimmed();
	if (text.isEmpty()) {
		text = entry.summary.simplified();
	}
	if (text.size() > kTitlePreviewChars) {
		text = text.left(kTitlePreviewChars) + u"…"_q;
	}
	return text;
}

[[nodiscard]] QString EntrySearchBlob(const MemoryEntry &entry) {
	return (entry.title
		+ u' '
		+ entry.summary
		+ u' '
		+ entry.details
		+ u' '
		+ entry.factType).toLower();
}

/// Jumping needs the chat to be loaded; the archive-like fallback is a toast
/// instead of opening an empty history.
void JumpToSource(
		not_null<Window::SessionController*> controller,
		const MemoryEntry &entry,
		not_null<Ui::GenericBox*> box) {
	if (!entry.sourcePeerId || !entry.sourceMessageId) {
		controller->showToast(u"У этой записи нет исходного сообщения."_q);
		return;
	}
	const auto peerId = DeserializePeerId(
		static_cast<quint64>(*entry.sourcePeerId));
	const auto peer = controller->session().data().peer(peerId);
	if (!peer) {
		controller->showToast(
			u"Чат не загружен в этом клиенте."_q);
		return;
	}
	box->closeBox();
	controller->showPeerHistory(
		peer,
		Window::SectionShow::Way::Forward,
		MsgId(*entry.sourceMessageId));
}

void ShowEntryBox(
		not_null<Window::SessionController*> controller,
		MemoryEntry entry,
		Fn<void()> onChanged) {
	controller->uiShow()->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(EntryPreview(entry)));
		box->setWidth(st::boxWideWidth);

		const auto add = [&](rpl::producer<QString> text) {
			return box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					std::move(text),
					st::boxLabel),
				st::boxRowPadding);
		};
		add(rpl::single(ScopeLabel(entry.scope)));

		const auto summary = entry.summary.trimmed();
		if (!summary.isEmpty() && summary != entry.title.trimmed()) {
			add(rpl::single(summary));
		}
		const auto details = entry.details.trimmed();
		if (!details.isEmpty()) {
			add(rpl::single(details));
		}

		auto meta = QString();
		if (entry.createdAt > 0) {
			meta = u"Запомнено: "_q
				+ QDateTime::fromSecsSinceEpoch(entry.createdAt)
					.toString(u"dd.MM.yyyy HH:mm"_q);
		}
		if (entry.accessCount > 0) {
			meta += (meta.isEmpty() ? QString() : u" · "_q)
				+ u"использовалось: "_q
				+ QString::number(entry.accessCount);
		}
		if (!meta.isEmpty()) {
			add(rpl::single(meta));
		}

		if (entry.sourcePeerId && entry.sourceMessageId) {
			const auto open = box->addRow(
				object_ptr<Ui::SettingsButton>(
					box,
					rpl::single(u"Открыть сообщение-источник"_q),
					st::settingsButtonNoIcon));
			open->setClickedCallback([=] {
				JumpToSource(controller, entry, box);
			});
		}

		const auto hide = box->addRow(
			object_ptr<Ui::SettingsButton>(
				box,
				rpl::single(u"Скрыть из памяти"_q),
				st::settingsButtonNoIcon));
		hide->setClickedCallback([=] {
			HideMemory(entry.id, true);
			if (onChanged) {
				onChanged();
			}
			box->closeBox();
		});

		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

} // namespace

void ShowMemoryBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Память ИИ"_q));
		box->setWidth(st::boxWideWidth);
		box->setMaxHeight(st::boxMaxListHeight);

		const auto search = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				Ui::InputField::Mode::SingleLine,
				rpl::single(u"Поиск по запомненному"_q),
				TextWithTags{}),
			st::boxRowPadding);

		const auto counter = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(QString()),
				st::boxDividerLabel),
			st::boxRowPadding);

		const auto list = box->addRow(object_ptr<Ui::VerticalLayout>(box));

		const auto shown = std::make_shared<int>(kPageSize);
		const auto more = box->addRow(
			object_ptr<Ui::SettingsButton>(
				box,
				rpl::single(u"Показать ещё"_q),
				st::settingsButtonNoIcon));

		// Owned by the box lifetime, not by the closure: the row callback has to
		// reach `refill`, and a lambda that captures itself would be a cycle.
		const auto refill = box->lifetime().make_state<Fn<void()>>();
		const auto weakBox = base::make_weak(box);
		*refill = [=] {
			const auto all = ListMemories(
				std::nullopt,
				std::nullopt,
				std::nullopt,
				false);
			const auto needle = search->getLastText().trimmed().toLower();
			auto matches = std::vector<const MemoryEntry*>();
			auto matched = 0;
			for (const auto &entry : all) {
				if (!needle.isEmpty()
					&& !EntrySearchBlob(entry).contains(needle)) {
					continue;
				}
				++matched;
				if (int(matches.size()) < *shown) {
					matches.push_back(&entry);
				}
			}
			counter->setText((needle.isEmpty()
				? u"Всего: %1"_q
				: u"Найдено: %1"_q).arg(matched));

			while (list->count() > 0) {
				delete list->widgetAt(0);
			}
			if (matches.empty()) {
				list->add(
					object_ptr<Ui::FlatLabel>(
						list,
						rpl::single(needle.isEmpty()
							? u"Память пока пуста. Факты появляются из "_q
								u"переписки при включённой записи памяти."_q
							: u"Ничего не найдено."_q),
						st::boxLabel),
					st::boxRowPadding);
				more->setVisible(false);
				return;
			}
			for (const auto *entry : matches) {
				const auto button = list->add(
					object_ptr<Ui::SettingsButton>(
						list,
						rpl::single(EntryPreview(*entry)),
						st::settingsButtonNoIcon));
				const auto copy = *entry;
				button->setClickedCallback([=] {
					ShowEntryBox(controller, copy, [=] {
						if (weakBox) {
							(*refill)();
						}
					});
				});
			}
			more->setVisible(matched > *shown);
		};

		more->setClickedCallback([=] {
			*shown += kPageSize;
			(*refill)();
		});

		// Same 200 ms debounce as the archive list: rebuilding widgets on every
		// keystroke used to make the box stutter.
		auto *delay = new QTimer(box);
		delay->setSingleShot(true);
		delay->setInterval(200);
		QObject::connect(delay, &QTimer::timeout, box, [=] {
			*shown = kPageSize;
			(*refill)();
		});

		(*refill)();

		search->changes(
		) | rpl::on_next([=] { delay->start(); }, search->lifetime());

		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
		box->setFocusCallback([=] { search->setFocusFast(); });
	}));
}

} // namespace TeleForge::MemoryUi
