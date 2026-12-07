/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "webrtc/webrtc_video_track.h"

#include <crl/crl_object_on_thread.h>

#include <QtCore/QSize>
#include <QtCore/QString>

#include <atomic>
#include <memory>
#include <mutex>

namespace tgcalls {
struct AudioFrame;
} // namespace tgcalls

namespace webrtc {
class VideoFrame;
} // namespace webrtc

namespace TfFeatures::Recording {

class GroupCallRecorder final {
public:
	GroupCallRecorder(QString path, QSize maxVideoSize = QSize(1280, 720));
	~GroupCallRecorder();

	[[nodiscard]] bool start();
	void pushAudio(const tgcalls::AudioFrame &frame);
	void pushVideo(const webrtc::VideoFrame &frame);
	[[nodiscard]] bool stop();

private:
	class Impl;
	crl::object_on_thread<Impl> _impl;
	std::shared_ptr<std::atomic<int>> _videoQueued;
	std::atomic<bool> _active = false;
	bool _stopped = false;

};

class LocalRecordingSlot final {
public:
	void set(std::shared_ptr<GroupCallRecorder> recorder);
	[[nodiscard]] std::shared_ptr<GroupCallRecorder> take();
	[[nodiscard]] std::shared_ptr<GroupCallRecorder> recorder() const;

	void pushAudio(const tgcalls::AudioFrame &frame);
	void pushVideo(const webrtc::VideoFrame &frame);

private:
	mutable std::mutex _mutex;
	std::shared_ptr<GroupCallRecorder> _recorder;

};

[[nodiscard]] std::shared_ptr<Webrtc::SinkInterface> MakeVideoSink(
	std::shared_ptr<LocalRecordingSlot> slot);

} // namespace TfFeatures::Recording
