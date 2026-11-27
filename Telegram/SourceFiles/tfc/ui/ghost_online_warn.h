#pragma once

#include "tfc/features/presence/tf_presence_queue.h"
#include "base/basic_types.h"
#include "rpl/producer.h"

class QString;
struct FullMsgId;
class QWidget;

namespace Data {
struct ReactionId;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ayu::GhostOnlineWarn {

enum class Action {
	PinMessage,
	UnpinMessage,
	SendMessage,
	Reaction,
	PollVote,
	EditMessage,
	Forward,
	StartBot,
	ChatPin,
	Generic,
	Read,
	Typing,
};

// Call before optimistic UI changes. The continuation must resolve its targets
// by ID and finish on the UI thread with the confirmed RPC result.
// Equal keys coalesce while awaiting a decision, queued, or in flight.
void confirm(
	not_null<Window::SessionController*> controller,
	QString key,
	QString target,
	Action action,
	TeleForge::Presence::ActionQueue::Run run);

void confirmReaction(
	not_null<Window::SessionController*> controller,
	FullMsgId id,
	const Data::ReactionId &reaction,
	bool addToRecent);

void confirmMessagePin(
	not_null<Window::SessionController*> controller,
	FullMsgId id,
	bool pin,
	bool silent = false,
	bool oneSide = false);

[[nodiscard]] rpl::producer<bool> hasQueuedActions(
	not_null<Main::Session*> session);

void showQueue(not_null<Window::SessionController*> controller);

[[nodiscard]] bool shouldWarn(not_null<Main::Session*> session);

void warn(
	not_null<QWidget*> parent,
	not_null<Main::Session*> session,
	Action action);

void warnController(
	not_null<Window::SessionController*> controller,
	Action action);

} // namespace Ayu::GhostOnlineWarn
