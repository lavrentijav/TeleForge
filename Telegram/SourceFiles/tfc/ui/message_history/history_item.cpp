// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "tfc/ui/message_history/history_item.h"

#include "lang_auto.h"

#include "history/history_item.h"
#include "api/api_text_entities.h"
#include "tfc/data/entities.h"
#include "tfc/data/messages_storage.h"
#include "tfc/ui/message_history/history_inner.h"
#include "tfc/utils/tf_mapper.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "data/data_channel.h"
#include "data/data_file_origin.h"
#include "data/data_forum_topic.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/view/history_view_element.h"
#include "ui/basic_click_handlers.h"
#include "ui/text/text_utilities.h"

#include <vector>

namespace MessageHistory {

OwnedItem::OwnedItem(std::nullptr_t) {
}

OwnedItem::OwnedItem(
	not_null<HistoryView::ElementDelegate*> delegate,
	not_null<HistoryItem*> data)
	: _data(data), _view(_data->createView(delegate)) {
}

OwnedItem::OwnedItem(OwnedItem &&other)
	: _data(base::take(other._data)), _view(base::take(other._view)) {
}

OwnedItem &OwnedItem::operator=(OwnedItem &&other) {
	_data = base::take(other._data);
	_view = base::take(other._view);
	return *this;
}

OwnedItem::~OwnedItem() {
	clearView();
	if (_data) {
		_data->destroy();
	}
}

void OwnedItem::refreshView(
	not_null<HistoryView::ElementDelegate*> delegate) {
	_view = _data->createView(delegate);
}

void OwnedItem::clearView() {
	_view = nullptr;
}

void GenerateItems(
	not_null<HistoryView::ElementDelegate*> delegate,
	not_null<History*> history,
	TfMessageBase message,
	bool deletedView,
	Fn<void(OwnedItem item, TimeId sentDate, MsgId)> callback) {
	const auto addPart = [&](
		not_null<HistoryItem*> item,
		TimeId sentDate = 0,
		MsgId realId = MsgId()) {
		return callback(OwnedItem(delegate, item), sentDate, realId);
	};

	const auto addSimpleTextMessage = [&](
		const TfMessageBase &sourceMessage) {
		PeerData *from = history->owner().userLoaded(sourceMessage.fromId);
		if (!from) {
			from = history->owner().channelLoaded(sourceMessage.fromId);
		}
		if (!from) {
			from = reinterpret_cast<PeerData*>(history->owner().chatLoaded(sourceMessage.fromId));
		}
		const auto date = sourceMessage.entityCreateDate;
		base::flags<MessageFlag> flags = MessageFlag::AdminLogEntry;
		if (from) {
			flags |= MessageFlag::HasFromId;
		}
		if (TfMessageIsOut(sourceMessage.flags)) {
			flags |= MessageFlag::Outgoing;
		} else {
			flags |= MessageFlag::HasPostAuthor;
		}
		if (!sourceMessage.postAuthor.empty()) {
			flags |= MessageFlag::HasPostAuthor;
		}

		auto text = Ui::Text::WithEntities(QString::fromStdString(sourceMessage.text));
		const auto entities = TfMapper::deserializeTextWithEntities(sourceMessage.textEntities);
		text.entities = Api::EntitiesFromMTP(&history->session(), entities.v);

		addPart(history->makeMessage({
				.id = history->nextNonHistoryEntryId(),
				.flags = flags,
				.from = from ? from->id : 0,
				.date = date,
				.postAuthor = !sourceMessage.postAuthor.empty()
					? QString::fromStdString(sourceMessage.postAuthor)
					: from
						? QString()
						: tr::tf_UnknownUser(
							tr::now,
							lt_id,
							QString::number(sourceMessage.fromId)),
			},
			std::move(text),
			MTP_messageMediaEmpty()));
	};

	if (deletedView) {
		const auto timeline = TfMessages::buildDeletedMessageTimeline(
			history->peer,
			message);
		if (!timeline.empty()) {
			for (const auto &entry : timeline) {
				addSimpleTextMessage(entry);
			}
			return;
		}
	}
	addSimpleTextMessage(message);
}

} // namespace MessageHistory
