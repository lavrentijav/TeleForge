/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "export/view/export_view_panel_controller.h"

#include "export/view/export_view_settings.h"
#include "export/view/export_view_progress.h"
#include "export/export_manager.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/separate_panel.h"
#include "ui/wrap/padding_wrap.h"
#include "mtproto/mtproto_config.h"
#include "ui/boxes/confirm_box.h"
#include "lang/lang_keys.h"
#include "storage/storage_account.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "main/main_session.h"
#include "tfc/features/teleforge/teleforge_storage.h"
#include "data/data_session.h"
#include "base/platform/base_platform_info.h"
#include "base/unixtime.h"
#include "base/qt/qt_common_adapters.h"
#include "boxes/abstract_box.h" // Ui::show().
#include "styles/style_export.h"
#include "styles/style_layers.h"

#include <QtCore/QCoreApplication>

#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

namespace Export {
namespace View {
namespace {

constexpr auto kSaveSettingsTimeout = crl::time(1000);

// How far back the estimated time left looks to estimate the current speed.
constexpr auto kEtaWindow = crl::time(60000);
constexpr auto kEtaMinSpan = crl::time(5000);

// Estimates the remaining export time from the overall progress speed.
[[nodiscard]] float64 ExportProgress(const ProcessingState &state) {
	const auto total = double(std::max(state.substepsTotal, 1));
	auto partial = 0.;
	if (state.itemCount > 0 && state.entityCount > 0) {
		partial = (state.entityIndex + std::clamp(
			double(state.itemIndex) / state.itemCount, 0., 1.)) / state.entityCount;
	} else if (state.entityCount > 0) {
		partial = double(state.entityIndex) / state.entityCount;
	} else if (state.itemCount > 0) {
		partial = double(state.itemIndex) / state.itemCount;
	} else if (state.bytesCount > 0) {
		partial = double(state.bytesLoaded) / state.bytesCount;
	}
	partial = std::clamp(partial, 0., 1.);
	return std::clamp(
		(double(state.substepsPassed) + partial) / total,
		0.,
		1.);
}

[[nodiscard]] QString FormatTimeLeft(int seconds) {
	if (seconds < 60) {
		return tr::lng_seconds(tr::now, lt_count, seconds);
	} else if (seconds < 3600) {
		return tr::lng_minutes(tr::now, lt_count, (seconds + 30) / 60);
	}
	const auto hours = seconds / 3600;
	const auto minutes = (seconds % 3600 + 30) / 60;
	if (hours >= 24 || !minutes) {
		return tr::lng_hours(tr::now, lt_count, hours);
	}
	return tr::lng_hours(tr::now, lt_count, hours)
		+ ' ' + tr::lng_minutes(tr::now, lt_count, minutes);
}

[[nodiscard]] QString EstimateTimeLeft(
		std::deque<std::pair<crl::time, double>> &samples,
		int &smoothedSeconds,
		const ProcessingState &state) {
	const auto progress = ExportProgress(state);
	if (progress <= 0.005 || progress >= 0.999) {
		samples.clear();
		smoothedSeconds = 0;
		return QString();
	}
	const auto now = crl::now();
	if (!samples.empty() && now - samples.back().first < 1000) {
		return smoothedSeconds ? FormatTimeLeft(smoothedSeconds) : QString();
	}
	samples.emplace_back(now, progress);
	while (samples.size() > 2 && now - samples.front().first > kEtaWindow) {
		samples.pop_front();
	}
	const auto span = now - samples.front().first;
	const auto advanced = progress - samples.front().second;
	if (span < kEtaMinSpan) {
		return smoothedSeconds ? FormatTimeLeft(smoothedSeconds) : QString();
	}
	if (advanced <= 0.) {
		// No progress in the whole window, so the current speed is zero and
		// the remaining time is unknown.
		return QString();
	}
	const auto rate = advanced / double(span);
	if (rate <= 0.) {
		return QString();
	}
	const auto seconds = int(std::llround((1. - progress) / rate / 1000.));
	if (seconds < 5) {
		return QString();
	}
	smoothedSeconds = smoothedSeconds
		? int(std::llround(smoothedSeconds * 0.85 + seconds * 0.15))
		: seconds;
	return FormatTimeLeft(smoothedSeconds);
}

class SuggestBox : public Ui::BoxContent {
public:
	SuggestBox(QWidget*, not_null<Main::Session*> session);

protected:
	void prepare() override;

private:
	const not_null<Main::Session*> _session;

};

SuggestBox::SuggestBox(QWidget*, not_null<Main::Session*> session)
: _session(session) {
}

void SuggestBox::prepare() {
	setTitle(tr::lng_export_suggest_title());

	addButton(tr::lng_box_ok(), [=] {
		const auto session = _session;
		closeBox();
		Core::App().exportManager().start(
			session,
			session->local().readExportSettings().singlePeer);
	});
	addButton(tr::lng_export_suggest_cancel(), [=] { closeBox(); });
	setCloseByOutsideClick(false);

	const auto content = Ui::CreateChild<Ui::FlatLabel>(
		this,
		tr::lng_export_suggest_text(tr::now),
		st::boxLabel);
	widthValue(
	) | rpl::on_next([=](int width) {
		const auto contentWidth = width
			- st::boxPadding.left()
			- st::boxPadding.right();
		content->resizeToWidth(contentWidth);
		content->moveToLeft(st::boxPadding.left(), 0);
	}, content->lifetime());
	content->heightValue(
	) | rpl::on_next([=](int height) {
		setDimensions(st::boxWidth, height + st::boxPadding.bottom());
	}, content->lifetime());
}

} // namespace

Environment PrepareEnvironment(not_null<Main::Session*> session) {
	auto result = Environment();
	result.archiveAccountId = session->userId().bare;
	result.archiveDatabasePath = TeleForge::Storage::databasePath().toUtf8();
	result.internalLinksDomain = session->serverConfig().internalLinksDomain;
	result.aboutTelegram = tr::lng_export_about_telegram(tr::now).toUtf8();
	result.aboutContacts = tr::lng_export_about_contacts(tr::now).toUtf8();
	result.aboutFrequent = tr::lng_export_about_frequent(tr::now).toUtf8();
	result.aboutSessions = tr::lng_export_about_sessions(tr::now).toUtf8();
	result.aboutWebSessions = tr::lng_export_about_web_sessions(tr::now).toUtf8();
	result.aboutChats = tr::lng_export_about_chats(tr::now).toUtf8();
	result.aboutLeftChats = tr::lng_export_about_left_chats(tr::now).toUtf8();
	return result;
}

base::weak_qptr<Ui::BoxContent> SuggestStart(not_null<Main::Session*> session) {
	if (Core::App().passcodeLocked()) {
		return {};
	}
	ClearSuggestStart(session);
	return Ui::show(
		Box<SuggestBox>(session),
		Ui::LayerOption::KeepOther).get();
}

void ClearSuggestStart(not_null<Main::Session*> session) {
	session->data().clearExportSuggestion();

	auto settings = session->local().readExportSettings();
	if (settings.availableAt) {
		settings.availableAt = 0;
		session->local().writeExportSettings(settings);
	}
}

bool IsDefaultPath(not_null<Main::Session*> session, const QString &path) {
	const auto check = [](const QString &value) {
		const auto result = value.endsWith('/')
			? value.mid(0, value.size() - 1)
			: value;
		return Platform::IsWindows() ? result.toLower() : result;
	};
	return (check(path) == check(File::DefaultDownloadPath(session)));
}

void ResolveSettings(not_null<Main::Session*> session, Settings &settings) {
	if (settings.path.isEmpty()) {
		settings.path = File::DefaultDownloadPath(session);
		settings.forceSubPath = true;
	} else {
		settings.forceSubPath = IsDefaultPath(session, settings.path);
	}
	if (!settings.onlySinglePeer()) {
		settings.singlePeerFrom = settings.singlePeerTill = 0;
	}
}

PanelController::PanelController(
	not_null<Main::Session*> session,
	not_null<Controller*> process,
	const Settings &initialSettings,
	bool autoStart)
: _session(session)
, _process(process)
, _settings(std::make_unique<Settings>(autoStart
	? initialSettings
	: _session->local().readExportSettings()))
, _saveSettingsTimer([=] { saveSettings(); })
, _autoStart(autoStart) {
	ResolveSettings(session, *_settings);

	_process->state(
	) | rpl::on_next([=](State &&state) {
		updateState(std::move(state));
	}, _lifetime);
}

Settings PanelController::templateSettings() const {
	auto result = *_settings;
	result.singlePeer = MTP_inputPeerEmpty();
	result.resumeAfterMessageId = 0;
	result.resumeMessagesWritten = 0;
	result.singlePeerFrom = result.singlePeerTill = 0;
	result.singleTopicRootId = 0;
	result.singleTopicPeerId = 0;
	result.singleTopicTitle.clear();
	result.availableAt = 0;
	return result;
}

PanelController::~PanelController() {
	if (_saveSettingsTimer.isActive()) {
		saveSettings();
	}
	if (_panel) {
		_panel->hideLayer(anim::type::instant);
	}
}

void PanelController::activatePanel() {
	if (_panel) {
		_panel->showAndActivate();
	}
}

void PanelController::createPanel() {
	const auto singlePeer = _settings->onlySinglePeer();
	const auto singleTopic = _settings->onlySingleTopic();
	_panel = base::make_unique_q<Ui::SeparatePanel>(Ui::SeparatePanelArgs{
		.onAllSpaces = true,
	});
	_panel->setTitle((singleTopic
		? tr::lng_export_header_topic
		: singlePeer
		? tr::lng_export_header_chats
		: tr::lng_export_title)());
	_panel->closeRequests(
	) | rpl::on_next([=] {
		LOG(("Export Info: Panel Hide By Close."));
		_panel->hideGetDuration();
	}, _panel->lifetime());
	_panelCloseEvents.fire(_panel->closeEvents());

	if (_autoStart) {
		showProgress();
		_process->startExport(*_settings, PrepareEnvironment(_session));
	} else {
		showSettings();
	}
}

void PanelController::showSettings() {
	auto settings = base::make_unique_q<SettingsWidget>(
		_panel,
		_session,
		*_settings);
	settings->setShowBoxCallback([=](object_ptr<Ui::BoxContent> box) {
		_panel->showBox(
			std::move(box),
			Ui::LayerOption::KeepOther,
			anim::type::normal);
	});

	settings->startClicks(
	) | rpl::on_next([=]() {
		showProgress();
		_process->startExport(*_settings, PrepareEnvironment(_session));
	}, settings->lifetime());

	settings->cancelClicks(
	) | rpl::on_next([=] {
		LOG(("Export Info: Panel Hide By Cancel."));
		_panel->hideGetDuration();
	}, settings->lifetime());

	settings->changes(
	) | rpl::on_next([=](Settings &&settings) {
		*_settings = std::move(settings);
	}, settings->lifetime());

	auto size = st::exportPanelSize;
	size.setHeight(size.height() + settings->sizeLimitExtraHeight());
	_panel->setInnerSize(size);

	_panel->showInner(std::move(settings));
}

void PanelController::showError(const ApiErrorState &error) {
	LOG(("Export Info: API Error '%1'.").arg(error.data.type()));

	if (error.data.type() == u"TAKEOUT_INVALID"_q) {
		showError(tr::lng_export_invalid(tr::now));
	} else if (error.data.type().startsWith(u"TAKEOUT_INIT_DELAY_"_q)) {
		const auto seconds = std::max(base::StringViewMid(
			error.data.type(),
			u"TAKEOUT_INIT_DELAY_"_q.size()).toInt(), 1);
		const auto now = QDateTime::currentDateTime();
		const auto when = now.addSecs(seconds);
		const auto hours = seconds / 3600;
		const auto hoursText = [&] {
			if (hours <= 0) {
				return tr::lng_export_delay_less_than_hour(tr::now);
			}
			return tr::lng_hours(tr::now, lt_count, hours);
		}();
		showError(tr::lng_export_delay(
			tr::now,
			lt_hours,
			hoursText,
			lt_date,
			langDateTimeFull(when)));

		_settings->availableAt = base::unixtime::now() + seconds;
		_saveSettingsTimer.callOnce(kSaveSettingsTimeout);

		_session->data().suggestStartExport(_settings->availableAt);
	} else {
		showCriticalError("API Error happened :(\n"
			+ QString::number(error.data.code()) + ": " + error.data.type()
			+ "\n" + error.data.description());
	}
}

void PanelController::showError(const OutputErrorState &error) {
	showCriticalError("Disk Error happened :(\n"
		"Could not write path:\n" + error.path);
}

void PanelController::showCriticalError(const QString &text) {
	auto container = base::make_unique_q<Ui::PaddingWrap<Ui::FlatLabel>>(
		_panel.get(),
		object_ptr<Ui::FlatLabel>(
			_panel.get(),
			text,
			st::exportErrorLabel),
		style::margins(0, st::exportPanelSize.height() / 4, 0, 0));
	container->widthValue(
	) | rpl::on_next([label = container->entity()](int width) {
		label->resize(width, label->height());
	}, container->lifetime());

	_panel->showInner(std::move(container));
	_panel->setHideOnDeactivate(false);
}

void PanelController::showError(const QString &text) {
	auto box = Ui::MakeInformBox(text);
	const auto weak = base::make_weak(box.data());
	const auto hidden = _panel->isHidden();
	_panel->showBox(
		std::move(box),
		Ui::LayerOption::CloseOther,
		hidden ? anim::type::instant : anim::type::normal);
	weak->setCloseByEscape(false);
	weak->setCloseByOutsideClick(false);
	weak->boxClosing(
	) | rpl::on_next([=] {
		LOG(("Export Info: Panel Hide By Error: %1.").arg(text));
		_panel->hideGetDuration();
	}, weak->lifetime());
	if (hidden) {
		_panel->showAndActivate();
	}
	_panel->setHideOnDeactivate(false);
}

rpl::producer<Content> PanelController::compactProgressState() const {
	return rpl::combine(
		progressState(),
		Core::App().exportManager().queueView(),
		[](const Content &full, const QueueViewState &queue) {
			auto result = Content();
			if (full.rows.empty()) {
				return result;
			}
			const auto done = full.rows.front().id == Content::kDoneId;
			if (queue.total > 1 && (!done || !queue.pending.isEmpty())) {
				result.rows.push_back({
					u"queue"_q,
					tr::lng_export_state_chats(tr::now),
					u"%1 / %2"_q.arg(queue.completed).arg(queue.total),
					double(queue.completed) / queue.total,
				});
				return result;
			}
			const auto row = ranges::find_if(full.rows, [](const Content::Row &row) {
				return row.id.startsWith(u"chat"_q) || row.id == u"topic"_q;
			});
			result.rows.push_back(row != end(full.rows) ? *row : full.rows.front());
			return result;
		});
}

void PanelController::showProgress() {
	_settings->availableAt = 0;
	ClearSuggestStart(_session);

	_etaSamples.clear();
	_etaSeconds = 0;
	_etaText.clear();

	_panel->setTitle(tr::lng_export_progress_title());

	auto progress = base::make_unique_q<ProgressWidget>(
		_panel.get(),
		rpl::single(
			ContentFromState(_settings.get(), ProcessingState())
		) | rpl::then(progressState()));

	progress->skipFileClicks(
	) | rpl::on_next([=](uint64 randomId) {
		_process->skipFile(randomId);
	}, progress->lifetime());

	progress->cancelClicks(
	) | rpl::on_next([=] {
		stopWithConfirmation();
	}, progress->lifetime());

	progress->doneClicks(
	) | rpl::on_next([=] {
		if (const auto finished = std::get_if<FinishedState>(&_state)) {
			File::ShowInFolder(finished->path);
			LOG(("Export Info: Panel Hide By Done: %1."
				).arg(finished->path));
			_panel->hideGetDuration();
		}
	}, progress->lifetime());

	progress->bindQueue(Core::App().exportManager().queueView(), [](int from, int to) {
		Core::App().exportManager().moveQueued(from, to);
	});
	auto panelSize = st::exportPanelSize;
	panelSize.rheight() += 204;
	_panel->setInnerSize(panelSize);
	_panel->showInner(std::move(progress));
	_panel->setHideOnDeactivate(true);
}

void PanelController::stopWithConfirmation(
		Fn<void()> callback,
		bool quitting) {
	if (!v::is<ProcessingState>(_state)) {
		LOG(("Export Info: Stop Panel Without Confirmation."));
		stopExport();
		if (callback) {
			callback();
		}
		return;
	}
	auto stop = [=, callback = std::move(callback)]() mutable {
		if (auto saved = std::move(callback)) {
			LOG(("Export Info: Stop Panel With Confirmation."));
			stopExport();
			saved();
		} else {
			_process->cancelExportFast();
		}
	};
	const auto hidden = _panel->isHidden();
	const auto old = _confirmStopBox;
	auto box = Ui::MakeConfirmBox({
		.text = quitting
			? rpl::single(QCoreApplication::translate("ExportProgress",
				"Quit TeleForge? Pending exports and completed JSON parts are kept. "
				"The active export can resume only if a supported checkpoint exists."))
			: tr::lng_export_sure_stop(),
		.confirmed = std::move(stop),
		.confirmText = quitting ? tr::lng_quit_from_tray() : tr::lng_export_stop(),
		.confirmStyle = &st::attentionBoxButton,
	});
	_confirmStopBox = box.data();
	_panel->showBox(
		std::move(box),
		Ui::LayerOption::CloseOther,
		hidden ? anim::type::instant : anim::type::normal);
	if (hidden) {
		_panel->showAndActivate();
	}
	if (old) {
		old->closeBox();
	}
}

void PanelController::stopExport() {
	_stopRequested = true;
	_panel->showAndActivate();
	LOG(("Export Info: Panel Hide By Stop"));
	_panel->hideGetDuration();
}

rpl::producer<> PanelController::stopRequests() const {
	return _panelCloseEvents.events(
	) | rpl::flatten_latest(
	) | rpl::filter([=] {
		return !v::is<ProcessingState>(_state) || _stopRequested;
	});
}

void PanelController::fillParams(const PasswordCheckState &state) {
	_settings->singlePeer = state.singlePeer;
}

void PanelController::updateState(State &&state) {
	if (const auto start = std::get_if<PasswordCheckState>(&state)) {
		fillParams(*start);
	}
	if (!_panel) {
		createPanel();
	}
	const auto previous = std::get_if<ProcessingState>(&_state);
	const auto next = std::get_if<ProcessingState>(&state);
	if (next && (!previous || previous->step != next->step
		|| previous->entityIndex != next->entityIndex)) {
		_etaSamples.clear();
		_etaSeconds = 0;
	}
	_state = std::move(state);
	if (const auto process = std::get_if<ProcessingState>(&_state)) {
		const auto left = (process->step == ProcessingState::Step::DialogsList)
			? QString()
			: EstimateTimeLeft(_etaSamples, _etaSeconds, *process);
		_etaText = left.isEmpty()
			? u"ETA: —"_q
			: tr::lng_auction_join_time_left(
				tr::now,
				lt_time,
				left);
	} else {
		_etaSamples.clear();
		_etaSeconds = 0;
		_etaText.clear();
	}
	if (const auto apiError = std::get_if<ApiErrorState>(&_state)) {
		showError(*apiError);
	} else if (const auto error = std::get_if<OutputErrorState>(&_state)) {
		showError(*error);
	} else if (v::is<FinishedState>(_state)) {
		_panel->setTitle(tr::lng_export_title());
		_panel->setHideOnDeactivate(false);
	} else if (v::is<CancelledState>(_state)) {
		LOG(("Export Info: Stop Panel After Cancel."));
		stopExport();
	}
}

void PanelController::saveSettings() const {
	const auto check = [](const QString &value) {
		const auto result = value.endsWith('/')
			? value.mid(0, value.size() - 1)
			: value;
		return Platform::IsWindows() ? result.toLower() : result;
	};
	auto settings = *_settings;
	if (check(settings.path) == check(File::DefaultDownloadPath(_session))) {
		settings.path = QString();
	}
	_session->local().writeExportSettings(settings);
}

} // namespace View
} // namespace Export
