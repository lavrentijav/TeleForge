/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/rp_widget.h"
#include "export/view/export_view_content.h"
#include "base/object_ptr.h"
#include "base/timer.h"

namespace Ui {
class FixedHeightWidget;
class VerticalLayout;
class RoundButton;
class FlatLabel;
class LinkButton;
template <typename Widget>
class FadeWrap;
} // namespace Ui

class QLabel;
class QToolButton;
class QListWidget;
class QProgressBar;

namespace Export {
struct QueueViewState;
namespace View {

class ProgressWidget : public Ui::RpWidget {
public:
	ProgressWidget(
		QWidget *parent,
		rpl::producer<Content> content);

	void bindQueue(rpl::producer<QueueViewState> queue, Fn<void(int, int)> move);
	rpl::producer<uint64> skipFileClicks() const;
	rpl::producer<> cancelClicks() const;
	rpl::producer<> doneClicks() const;

	~ProgressWidget();

private:
	void setupBottomButton(not_null<Ui::RoundButton*> button);
	void updateState(Content &&content);
	void showDone();

	void updateMediaDownloads(const std::vector<MediaDownloadState> &downloads);

	QToolButton *_queueToggle = nullptr;
	Ui::FixedHeightWidget *_queueListWrap = nullptr;
	QListWidget *_queueList = nullptr;
	QProgressBar *_queueProgress = nullptr;
	Ui::FixedHeightWidget *_queueWrap = nullptr;
	Ui::FixedHeightWidget *_mediaWrap = nullptr;
	std::vector<QProgressBar*> _mediaBars;
	std::vector<QLabel*> _mediaLabels;
	Content _content;

	class Row;
	QPointer<Ui::VerticalLayout> _body;
	std::vector<not_null<Row*>> _rows;

	base::unique_qptr<Ui::FadeWrap<Ui::LinkButton>> _skipFile;
	QPointer<Ui::FlatLabel> _about;
	QPointer<Ui::FlatLabel> _timeLeft;
	base::unique_qptr<Ui::RoundButton> _cancel;
	base::unique_qptr<Ui::RoundButton> _done;
	rpl::event_stream<> _doneClicks;

	uint64 _fileRandomId = 0;
	base::Timer _fileShowSkipTimer;

};

} // namespace View
} // namespace Export
