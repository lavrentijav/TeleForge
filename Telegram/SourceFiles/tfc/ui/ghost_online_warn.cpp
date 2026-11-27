#include "tfc/ui/ghost_online_warn.h"

#include "lang_auto.h"

#include "apiwrap.h"
#include "base/weak_ptr.h"
#include "data/data_session.h"
#include "data/data_message_reaction_id.h"
#include "data/data_message_reactions.h"
#include "main/main_app_config.h"
#include "history/history.h"
#include "history/history_item.h"
#include "chat_helpers/compose/compose_show.h"
#include "main/main_session.h"
#include "styles/style_layers.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"

#include <QtCore/QTimer>

#include <algorithm>

#include "tfc/tf_settings.h"
#include "lang/lang_keys.h"
#include "ui/toast/toast.h"
#include "window/window_session_controller.h"

namespace Ayu::GhostOnlineWarn {
namespace {

using Queue = TeleForge::Presence::ActionQueue;

struct QueuedActions {
	Queue queue;
	std::map<Queue::Id, QString> targets;
	rpl::event_stream<> changed;
};

std::map<Main::Session*, std::weak_ptr<QueuedActions>> Queues;

[[nodiscard]] std::shared_ptr<QueuedActions> ForSession(
		not_null<Main::Session*> session) {
	auto &slot = Queues[session.get()];
	if (auto state = slot.lock()) {
		return state;
	}
	const auto state = std::make_shared<QueuedActions>();
	slot = state;
	session->lifetime().add([session, owned = state]() mutable {
		Queues.erase(session.get());
		owned.reset();
	});
	return state;
}

void RunAction(
		const std::shared_ptr<QueuedActions> &state,
		Queue::Id id,
		Queue::Status expected,
		Queue::Id previousAttempt) {
	auto attempt = Queue::Id();
	const auto run = state->queue.start(id, expected, previousAttempt, attempt);
	if (!run) {
		return;
	}
	state->changed.fire({});
	run([weak = std::weak_ptr<QueuedActions>(state), id, attempt](bool ok) {
		if (const auto state = weak.lock()) {
			if (state->queue.complete(id, attempt, ok)) {
				if (ok) {
					state->targets.erase(id);
				}
				state->changed.fire({});
			}
		}
	});
}

constexpr auto kToastDuration = crl::time(4500);

[[nodiscard]] TextWithEntities textFor(Action action) {
	switch (action) {
	case Action::PinMessage:
		return { tr::tf_GhostOnlineWarnPin(tr::now) };
	case Action::UnpinMessage:
		return { tr::tf_GhostOnlineWarnUnpin(tr::now) };
	case Action::SendMessage:
		return { tr::tf_GhostOnlineWarnSend(tr::now) };
	case Action::Reaction:
		return { tr::tf_GhostOnlineWarnReaction(tr::now) };
	case Action::PollVote:
		return { tr::tf_GhostOnlineWarnPoll(tr::now) };
	case Action::EditMessage:
		return { tr::tf_GhostOnlineWarnEdit(tr::now) };
	case Action::Forward:
		return { tr::tf_GhostOnlineWarnForward(tr::now) };
	case Action::StartBot:
		return { tr::tf_GhostOnlineWarnBot(tr::now) };
	case Action::ChatPin:
		return { tr::tf_GhostOnlineWarnChatPin(tr::now) };
	case Action::Read:
		return { u"Sending a read receipt may reveal your activity."_q };
	case Action::Typing:
		return { u"Sending a typing indicator may reveal your activity."_q };
	case Action::Generic:
		break;
	}
	return { tr::tf_GhostOnlineWarnGeneric(tr::now) };
}

} // namespace

void confirm(
		not_null<Window::SessionController*> controller,
		QString key,
		QString target,
		Action action,
		Queue::Run run) {
	if (!run) {
		return;
	}
	const auto session = &controller->session();
	if (!shouldWarn(session)) {
		run([](bool) {});
		return;
	}
	const auto state = ForSession(session);
	const auto id = state->queue.add(
		key.toStdString(),
		static_cast<int>(action),
		std::move(run));
	if (!id) {
		if (action == Action::Reaction) {
			controller->showToast({ u"A reaction for this message is already pending in Ghost Mode."_q }, kToastDuration);
		}
		return;
	}
	state->targets.emplace(id, std::move(target));
	const auto weak = std::weak_ptr<QueuedActions>(state);
	const auto window = base::make_weak(controller.get());
	controller->uiShow()->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Ghost Mode"_q));
		const auto state = weak.lock();
		if (!state) {
			return;
		}
		const auto i = state->targets.find(id);
		if (i == state->targets.end()) {
			return;
		}
		const auto &target = i->second;
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(target.isEmpty()
				? textFor(action).text
				: target + u"\n"_q + textFor(action).text),
			st::boxLabel));
		const auto cancelPrompt = [=] {
			if (const auto state = weak.lock()) {
				if (state->queue.remove(id, Queue::Status::Prompt)) {
					state->targets.erase(id);
				}
			}
		};
		box->boxClosing() | rpl::on_next(cancelPrompt, box->lifetime());
		box->lifetime().add(cancelPrompt);
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		box->addButton(rpl::single(u"Run now"_q), [=] {
			if (const auto state = weak.lock(); state && window) {
				RunAction(state, id, Queue::Status::Prompt, 0);
			}
			if (weakBox) {
				weakBox->closeBox();
			}
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
		box->addLeftButton(rpl::single(u"Defer"_q), [=] {
			if (const auto state = weak.lock(); state && window) {
				if (state->queue.defer(id)) {
					state->changed.fire({});
				}
			}
			if (weakBox) {
				weakBox->closeBox();
			}
		});
	}));
}

void confirmReaction(
		not_null<Window::SessionController*> controller,
		FullMsgId id,
		const Data::ReactionId &reaction,
		bool addToRecent) {
	const auto session = &controller->session();
	const auto item = session->data().message(id);
	if (!item || reaction.empty() || reaction.paid()) {
		return;
	}
	const auto selected = ranges::contains(item->chosenReactions(), reaction);
	const auto key = QString::number(qulonglong(SerializePeerId(id.peer)))
		+ u":"_q + QString::number(qlonglong(id.msg.bare));
	const auto label = reaction.custom()
		? u"custom emoji "_q + QString::number(qulonglong(reaction.custom()))
		: reaction.emoji();
	const auto target = item->history()->peer->name() + u" / #"_q
		+ QString::number(qlonglong(id.msg.bare)) + u" / "_q
		+ (selected ? u"Remove "_q : u"Add "_q) + label;
	confirm(controller, key, target, Action::Reaction,
		[=](Queue::Completion finish) {
			const auto item = session->data().message(id);
			if (!item
				|| session->data().reactions().sending(item)
				|| (!selected && !item->reactionsAreTags() && !item->canReact())) {
				finish(false);
				return;
			}
			auto chosen = item->chosenReactions();
			chosen.erase(ranges::remove_if(chosen, [&](const auto &one) {
				return one.paid() || one == reaction;
			}), end(chosen));
			if (!selected) {
				const auto config = &session->appConfig();
				const auto limit = session->premium()
					? config->get<int>("reactions_user_max_premium", 3)
					: config->get<int>("reactions_user_max_default", 1);
				while (int(chosen.size()) >= std::max(limit, 1)) {
					chosen.pop_back();
				}
				chosen.push_back(reaction);
			}
			using Flag = MTPmessages_SendReaction::Flag;
			const auto flags = (chosen.empty() ? Flag(0) : Flag::f_reaction)
				| ((addToRecent && !selected) ? Flag::f_add_to_recent : Flag(0));
			session->api().request(MTPmessages_SendReaction(
				MTP_flags(flags),
				item->history()->peer->input(),
				MTP_int(id.msg),
				MTP_vector<MTPReaction>(chosen | ranges::views::filter([](const auto &one) {
					return !one.paid();
				}) | ranges::views::transform(Data::ReactionToMTP)
					| ranges::to<QVector<MTPReaction>>())
			)).done([=](const MTPUpdates &result) {
				session->api().applyUpdates(result);
				finish(true);
			}).fail([=] {
				finish(false);
			}).send();
		});
}

void confirmMessagePin(
		not_null<Window::SessionController*> controller,
		FullMsgId id,
		bool pin,
		bool silent,
		bool oneSide) {
	const auto session = &controller->session();
	const auto item = session->data().message(id);
	if (!item || !item->canPin()) {
		return;
	}
	const auto key = QString::number(qulonglong(SerializePeerId(id.peer)))
		+ u":"_q + QString::number(qlonglong(id.msg.bare));
	confirm(controller, key, item->history()->peer->name(),
		pin ? Action::PinMessage : Action::UnpinMessage,
		[=](Queue::Completion finish) {
			const auto item = session->data().message(id);
			if (!item || !item->canPin()) {
				finish(false);
				return;
			}
			using Flag = MTPmessages_UpdatePinnedMessage::Flag;
			auto flags = MTPmessages_UpdatePinnedMessage::Flags(0);
			if (!pin) flags |= Flag::f_unpin;
			if (silent) flags |= Flag::f_silent;
			if (oneSide) flags |= Flag::f_pm_oneside;
			session->api().request(MTPmessages_UpdatePinnedMessage(
				MTP_flags(flags),
				item->history()->peer->input(),
				MTP_int(id.msg)
			)).done([=](const MTPUpdates &result) {
				session->api().applyUpdates(result);
				finish(true);
			}).fail([=] {
				finish(false);
			}).send();
		});
}

rpl::producer<bool> hasQueuedActions(not_null<Main::Session*> session) {
	const auto state = ForSession(session);
	const auto weak = std::weak_ptr<QueuedActions>(state);
	return (rpl::single(rpl::empty_value()) | rpl::then(state->changed.events())
	) | rpl::map([=] {
		if (const auto state = weak.lock()) {
			for (const auto &[id, entry] : state->queue.entries()) {
				if (entry.status != Queue::Status::Prompt) {
					return true;
				}
			}
		}
		return false;
	}) | rpl::distinct_until_changed();
}

void showQueue(not_null<Window::SessionController*> controller) {
	const auto weak = std::weak_ptr<QueuedActions>(
		ForSession(&controller->session()));
	const auto window = base::make_weak(controller.get());
	controller->uiShow()->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Ghost Mode queue"_q));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
		const auto refresh = [=] {
			const auto state = weak.lock();
			if (!state || !window) {
				return;
			}
			box->verticalLayout()->clear();
			auto empty = true;
			for (const auto &[id, entry] : state->queue.entries()) {
				const auto status = entry.status;
				const auto attempt = entry.attempt;
				if (status == Queue::Status::Prompt) {
					continue;
				}
				empty = false;
				auto text = state->targets.at(id);
				if (!text.isEmpty()) {
					text += u"\n"_q;
				}
				text += textFor(static_cast<Action>(entry.action)).text;
				if (status == Queue::Status::Running) {
					text += u"\nRunning…"_q;
				} else if (status == Queue::Status::Failed) {
					text += u"\nAction failed."_q;
				}
				box->addRow(object_ptr<Ui::FlatLabel>(
					box, rpl::single(std::move(text)), st::boxLabel));
				if (status == Queue::Status::Running) {
					continue;
				}
				const auto run = box->addRow(object_ptr<Ui::LinkButton>(
					box, status == Queue::Status::Failed
						? u"Retry"_q
						: u"Run now"_q));
				run->setClickedCallback([=] {
					if (const auto state = weak.lock(); state && window) {
						RunAction(state, id, status, attempt);
					}
				});
				const auto remove = box->addRow(object_ptr<Ui::LinkButton>(
					box, u"Remove"_q));
				remove->setClickedCallback([=] {
					if (const auto state = weak.lock(); state && window) {
						if (state->queue.remove(id, status, attempt)) {
							state->targets.erase(id);
							state->changed.fire({});
						}
					}
				});
			}
			if (empty) {
				box->addRow(object_ptr<Ui::FlatLabel>(
					box, rpl::single(u"The queue is empty."_q), st::boxLabel));
			}
		};
		if (const auto state = weak.lock()) {
			state->changed.events() | rpl::on_next([=] {
				QTimer::singleShot(0, box.get(), refresh);
			}, box->lifetime());
		}
		refresh();
	}));
}

bool shouldWarn(not_null<Main::Session*> session) {
	return TfSettings::ghost(session).isGhostModeActive();
}

void warn(
		not_null<QWidget*> parent,
		not_null<Main::Session*> session,
		Action action) {
	if (!shouldWarn(session)) {
		return;
	}
	Ui::Toast::Show(parent, {
		.text = textFor(action),
		.duration = kToastDuration,
	});
}

void warnController(
		not_null<Window::SessionController*> controller,
		Action action) {
	if (!shouldWarn(&controller->session())) {
		return;
	}
	controller->showToast(textFor(action), kToastDuration);
}

} // namespace Ayu::GhostOnlineWarn
