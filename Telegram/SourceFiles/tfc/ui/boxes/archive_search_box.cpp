#include "tfc/ui/boxes/archive_search_box.h"

#include "lang_auto.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "data/data_session.h"
#include "styles/style_widgets.h"
#include "main/main_session.h"
#include "tfc/features/archive/archive_search_service.h"
#include "tfc/ui/message_history/history_section.h"

#include "window/section_memento.h"
#include "window/section_widget.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtCore/QTimer>
#include <QtCore/QRegularExpression>
#include <limits>
#include <QtGui/QFontMetrics>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QVBoxLayout>

namespace {

using TeleForge::Archive::DocKind;
using TeleForge::Archive::SearchFilter;
using TeleForge::Archive::SearchHit;

struct SearchState {
	QString query;
	bool deleted = true;
	bool edited = true;
	QString chat;
	QString author;
	bool regex = false;
};

PeerData *ResolveDialog(Main::Session &session, std::int64_t id) {
	auto &data = session.data();
	if (id > 0) return data.userLoaded(UserId(id));
	if (!id || id == std::numeric_limits<std::int64_t>::min()) return nullptr;
	const auto channel = data.channelLoaded(ChannelId(-id));
	const auto chat = data.chatLoaded(ChatId(-id));
	if (channel && chat) return nullptr;
	return channel ? static_cast<PeerData*>(channel) : static_cast<PeerData*>(chat);
}

class ArchiveSearchMemento final : public Window::SectionMemento {
public:
	explicit ArchiveSearchMemento(SearchState state) : _state(std::move(state)) {
	}

	object_ptr<Window::SectionWidget> createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) override;

private:
	SearchState _state;
};

class ArchiveSearchSection final : public Window::SectionWidget {
public:
	ArchiveSearchSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		const SearchState &state)
	: Window::SectionWidget(parent, controller)
	, _controller(controller) {
		setObjectName(QStringLiteral("archiveSearch"));
		setAttribute(Qt::WA_StyledBackground);
		applyTheme();
		style::PaletteChanged() | rpl::on_next([this] { applyTheme(); }, lifetime());
		auto layout = new QVBoxLayout(this);
		layout->setContentsMargins(24, 16, 24, 16);
		layout->setSpacing(12);
		auto header = new QHBoxLayout();
		auto back = new QPushButton(QStringLiteral("←"), this);
		back->setAccessibleName(tr::lng_go_back(tr::now));
		auto title = new QLabel(tr::tf_ArchiveSearchTitle(tr::now), this);
		auto font = title->font();
		font.setBold(true);
		title->setFont(font);
		header->addWidget(back);
		header->addWidget(title, 1);
		layout->addLayout(header);
		connect(back, &QPushButton::clicked, this, [=] {
			controller->showBackFromStack();
		});

		_field = new QLineEdit(state.query, this);
		_field->setPlaceholderText(tr::tf_ArchiveSearchPlaceholder(tr::now));
		layout->addWidget(_field);
		auto filters = new QHBoxLayout();
		_deleted = new QCheckBox(tr::tf_ArchiveSearchDeleted(tr::now), this);
		_edited = new QCheckBox(tr::tf_ArchiveSearchEdited(tr::now), this);
		_deleted->setChecked(state.deleted);
		_edited->setChecked(state.edited);
		filters->addWidget(_deleted);
		filters->addWidget(_edited);
		filters->addStretch();
		_regex = new QCheckBox(tr::tf_ArchiveSearchRegex(tr::now), this);
		_regex->setChecked(state.regex);
		filters->insertWidget(2, _regex);
		layout->addLayout(filters);
		auto peers = new QHBoxLayout();
		_chat = new QLineEdit(state.chat, this);
		_author = new QLineEdit(state.author, this);
		_chat->setPlaceholderText(tr::tf_ArchiveSearchChatId(tr::now));
		_author->setPlaceholderText(tr::tf_ArchiveSearchAuthorId(tr::now));
		peers->addWidget(_chat);
		peers->addWidget(_author);
		layout->addLayout(peers);
		_status = new QLabel(this);
		layout->addWidget(_status);

		auto scroll = new QScrollArea(this);
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		auto contents = new QWidget();
		_rows = new QVBoxLayout(contents);
		_rows->setContentsMargins(0, 0, 8, 0);
		_rows->setSpacing(8);
		_rows->setAlignment(Qt::AlignTop);
		scroll->setWidget(contents);
		layout->addWidget(scroll, 1);

		_timer.setSingleShot(true);
		connect(&_timer, &QTimer::timeout, this, [this] { search(); });
		const auto schedule = [this] {
			++_request;
			clearResults();
			_status->setText(tr::tf_ArchiveSearchWorking(tr::now));
			_timer.start(300);
		};
		for (const auto field : { _field, _chat, _author }) {
			connect(field, &QLineEdit::textChanged, this, schedule);
		}
		connect(_regex, &QCheckBox::toggled, this, [this] { search(); });
		connect(_deleted, &QCheckBox::toggled, this, [this] { search(); });
		connect(_edited, &QCheckBox::toggled, this, [this] { search(); });
		search();
	}

	bool floatPlayerHandleWheelEvent(QEvent *) override {
		return false;
	}

	QRect floatPlayerAvailableRect() override {
		return QRect(mapToGlobal(QPoint()), size());
	}

	bool showInternal(
		not_null<Window::SectionMemento*>,
		const Window::SectionShow &) override {
		return false;
	}

	std::shared_ptr<Window::SectionMemento> createMemento() override {
		return std::make_shared<ArchiveSearchMemento>(SearchState{
			_field->text(), _deleted->isChecked(), _edited->isChecked(),
			_chat->text(), _author->text(), _regex->isChecked(),
		});
	}

protected:
	void doSetInnerFocus() override {
		_field->setFocus();
	}

private:
	void applyTheme() {
		setStyleSheet(QStringLiteral(R"(
			#archiveSearch, #archiveSearch QScrollArea { background: %1; }
			#archiveSearch QLabel, #archiveSearch QCheckBox { color: %2; }
			#archiveSearch QLabel[role="meta"] { color: %3; }
			#archiveSearch QWidget[role="row"] { background: %4; border-radius: 8px; }
			#archiveSearch QLineEdit { color: %2; background: %4; border: 1px solid %4;
				border-radius: 8px; padding: 7px 10px; }
			#archiveSearch QLineEdit:focus { border-color: %5; }
			#archiveSearch QPushButton { color: %5; background: transparent; border: none;
				border-radius: 5px; padding: 5px 9px; text-align: left; }
			#archiveSearch QPushButton:hover { background: %1; }
			#archiveSearch QPushButton:disabled { color: %3; }
			#archiveSearch QScrollBar:vertical { background: %1; width: 8px; }
			#archiveSearch QScrollBar::handle:vertical { background: %3; min-height: 24px; border-radius: 4px; }
			#archiveSearch QScrollBar::add-line:vertical, #archiveSearch QScrollBar::sub-line:vertical { height: 0; }
			#archiveSearch QScrollBar::add-page:vertical, #archiveSearch QScrollBar::sub-page:vertical { background: transparent; }
		)").arg(st::windowBg->c.name(), st::windowFg->c.name(),
			st::windowSubTextFg->c.name(), st::windowBgOver->c.name(), st::windowActiveTextFg->c.name()));
	}

	void clearResults() {
		while (const auto item = _rows->takeAt(0)) {
			item->widget()->hide();
			item->widget()->deleteLater();
			delete item;
		}
	}

	void search() {
		_timer.stop();
		const auto request = ++_request;
		clearResults();
		auto filter = SearchFilter();
		filter.accountId = std::int64_t(
			_controller->session().userId().bare & PeerId::kChatTypeMask);
		if (_deleted->isChecked()) filter.kinds.push_back(DocKind::Deleted);
		if (_edited->isChecked()) filter.kinds.push_back(DocKind::Edited);
		if (filter.kinds.empty()) {
			_status->setText(tr::tf_ArchiveSearchEmpty(tr::now));
			return;
		}
		const auto readId = [](QLineEdit *field, std::optional<std::int64_t> &target) {
			const auto text = field->text().trimmed();
			if (text.isEmpty()) return true;
			auto ok = false;
			const auto value = text.toLongLong(&ok);
			if (!ok || !value) return false;
			target = value;
			return true;
		};
		if (!readId(_chat, filter.dialogId) || !readId(_author, filter.fromId)) {
			_status->setText(tr::tf_ArchiveSearchBadId(tr::now));
			return;
		}
		const auto query = _regex->isChecked() ? _field->text() : _field->text().trimmed();
		const auto regex = _regex->isChecked() && !query.isEmpty();
		if (regex) {
			const auto expression = QRegularExpression(query, QRegularExpression::UseUnicodePropertiesOption);
			if (!expression.isValid()) {
				_status->setText(tr::tf_ArchiveSearchBadRegex(tr::now) + expression.errorString());
				return;
			}
		}
		_status->setText(tr::tf_ArchiveSearchWorking(tr::now));
		using namespace TeleForge::Archive::SearchService;
		const auto search = regex ? &searchRegexAsync : &searchAsync;
		search(query.toStdString(), std::move(filter), 50,
			crl::guard(this, [this, request](std::vector<SearchHit> hits) {
				if (request == _request) showResults(hits);
			}));
	}

	void showResults(const std::vector<SearchHit> &hits) {
		_status->setText(hits.empty() ? tr::tf_ArchiveSearchEmpty(tr::now) : QString());
		for (const auto &hit : hits) {
			const auto deleted = (hit.kind == DocKind::Deleted);
			const auto label = deleted
				? tr::tf_ArchiveSearchDeleted(tr::now)
				: tr::tf_ArchiveSearchEdited(tr::now);
			const auto date = QDateTime::fromSecsSinceEpoch(hit.date)
				.toString(QStringLiteral("dd.MM.yy HH:mm"));
			const auto peer = ResolveDialog(_controller->session(), hit.dialogId);
			const auto name = peer ? peer->name() : QString::number(hit.dialogId);
			auto row = new QWidget();
			row->setProperty("role", QStringLiteral("row"));
			row->setAttribute(Qt::WA_StyledBackground);
			auto content = new QVBoxLayout(row);
			content->setContentsMargins(8, 4, 8, 4);
			auto meta = new QLabel(label + QStringLiteral(" · ") + date, row);
			meta->setProperty("role", QStringLiteral("meta"));
			auto heading = new QHBoxLayout();
			auto button = new QPushButton(row);
			button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
			button->setText(name);
			button->setToolTip(name);
			button->setEnabled(peer != nullptr);
			button->setFlat(true);
			heading->addWidget(button, 1);
			heading->addWidget(meta);
			content->addLayout(heading);
			auto text = new QLabel(QString::fromStdString(hit.text).simplified().left(240), row);
			text->setTextFormat(Qt::PlainText);
			text->setWordWrap(true);
			text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
			text->setMaximumHeight(2 * text->fontMetrics().lineSpacing() + 2);
			text->setToolTip(QString::fromStdString(hit.text).toHtmlEscaped());
			content->addWidget(text);
			_rows->addWidget(row);
			connect(button, &QPushButton::clicked, this, [this, hit, deleted] {
				const auto peer = ResolveDialog(_controller->session(), hit.dialogId);
				if (!peer) return;
				if (deleted) {
					_controller->showSection(std::make_shared<MessageHistory::SectionMemento>(peer, nullptr, 0));
				} else {
					_controller->showPeerHistory(peer, Window::SectionShow::Way::Forward, MsgId(hit.messageId));
				}
			});
		}
	}

	not_null<Window::SessionController*> _controller;
	QLineEdit *_field = nullptr;
	QLineEdit *_chat = nullptr;
	QLineEdit *_author = nullptr;
	QCheckBox *_regex = nullptr;
	QCheckBox *_deleted = nullptr;
	QCheckBox *_edited = nullptr;
	QLabel *_status = nullptr;
	QVBoxLayout *_rows = nullptr;
	QTimer _timer;
	int _request = 0;
};

object_ptr<Window::SectionWidget> ArchiveSearchMemento::createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) {
	if (column == Window::Column::Third) {
		return { nullptr };
	}
	auto result = object_ptr<ArchiveSearchSection>(parent, controller, _state);
	result->setGeometry(geometry);
	return result;
}

} // namespace

void ShowArchiveSearch(not_null<Window::SessionController*> controller) {
	controller->showSection(std::make_shared<ArchiveSearchMemento>(SearchState{}));
}
