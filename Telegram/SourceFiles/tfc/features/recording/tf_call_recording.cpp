/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tfc/features/recording/tf_call_recording.h"

#include "base/debug_log.h"
#include "ffmpeg/ffmpeg_utility.h"

#include <tgcalls/AudioFrame.h>

#include <api/video/i420_buffer.h>
#include <api/video/video_frame.h>
#include <api/video/video_frame_buffer.h>
#include <api/video/video_sink_interface.h>

#include <QtCore/QDir>
#include <QtCore/QFileInfo>

#include <algorithm>
#include <cstring>
#include <vector>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace TfFeatures::Recording {
namespace {

constexpr auto kAudioFrequency = 48000;
constexpr auto kAudioBitrate = 96 * 1024;
constexpr auto kAudioFrameSize = 1024;
constexpr auto kVideoBitrate = 2500000;
constexpr auto kVideoGop = 60;
constexpr auto kMaxQueuedVideoFrames = 2;
constexpr auto kMaxAudioGapSamples = kAudioFrequency / 20; // 50 ms.

struct AudioChunk {
	std::vector<int16_t> samples;
	int channels = 0;
	int sampleRate = 0;
	crl::time when = 0;
};

struct FileWriteWrap {
	QFile file;
	int64_t offset = 0;

	static int WriteImpl(void *opaque, const uint8_t *buffer, int bufferSize) {
		auto wrap = static_cast<FileWriteWrap*>(opaque);
		if (!wrap->file.isOpen()) {
			return -1;
		}
		if (wrap->file.pos() != wrap->offset
			&& !wrap->file.seek(wrap->offset)) {
			return -1;
		}
		const auto written = wrap->file.write(
			reinterpret_cast<const char*>(buffer),
			bufferSize);
		if (written < 0) {
			return -1;
		}
		wrap->offset += written;
		return int(written);
	}

#if DA_FFMPEG_CONST_WRITE_CALLBACK
	static int Write(void *opaque, const uint8_t *buffer, int bufferSize) {
		return WriteImpl(opaque, buffer, bufferSize);
	}
#else // DA_FFMPEG_CONST_WRITE_CALLBACK
	static int Write(void *opaque, uint8_t *buffer, int bufferSize) {
		return WriteImpl(opaque, buffer, bufferSize);
	}
#endif // DA_FFMPEG_CONST_WRITE_CALLBACK

	static int64_t Seek(void *opaque, int64_t offset, int whence) {
		auto wrap = static_cast<FileWriteWrap*>(opaque);
		auto updated = int64_t(-1);
		switch (whence) {
		case SEEK_SET: updated = offset; break;
		case SEEK_CUR: updated = wrap->offset + offset; break;
		case SEEK_END: updated = wrap->file.size() + offset; break;
		case AVSEEK_SIZE: return wrap->file.size();
		default: return -1;
		}
		if (updated < 0 || !wrap->file.seek(updated)) {
			return -1;
		}
		wrap->offset = updated;
		return updated;
	}
};

[[nodiscard]] std::vector<int16_t> ConvertToMono48k(
		const int16_t *samples,
		int count,
		int channels,
		int sampleRate) {
	if (!samples || count <= 0 || channels <= 0 || sampleRate <= 0) {
		return {};
	}
	if (channels == 1 && sampleRate == kAudioFrequency) {
		return std::vector<int16_t>(samples, samples + count);
	}
	if (channels == 2 && sampleRate == kAudioFrequency) {
		auto result = std::vector<int16_t>(count);
		for (auto i = 0; i != count; ++i) {
			result[i] = int16_t((int(samples[i * 2])
				+ int(samples[i * 2 + 1])) / 2);
		}
		return result;
	}

	auto srcLayout = AVChannelLayout{};
	av_channel_layout_default(&srcLayout, channels);
	auto dstLayout = AVChannelLayout AV_CHANNEL_LAYOUT_MONO;
	auto swr = (SwrContext*)nullptr;
	auto result = std::vector<int16_t>();
	auto error = FFmpeg::AvErrorWrap(swr_alloc_set_opts2(
		&swr,
		&dstLayout,
		AV_SAMPLE_FMT_S16,
		kAudioFrequency,
		&srcLayout,
		AV_SAMPLE_FMT_S16,
		sampleRate,
		0,
		nullptr));
	if (!error && swr) {
		error = FFmpeg::AvErrorWrap(swr_init(swr));
	}
	if (!error && swr) {
		const auto maxOut = swr_get_out_samples(swr, count);
		if (maxOut > 0) {
			result.resize(maxOut);
			auto outData = (uint8_t*)(result.data());
			const auto inData = (const uint8_t*)(samples);
			const auto converted = swr_convert(
				swr,
				&outData,
				maxOut,
				&inData,
				count);
			if (converted > 0) {
				result.resize(converted);
			} else {
				result.clear();
			}
		}
	}
	if (swr) {
		swr_free(&swr);
	}
	av_channel_layout_uninit(&srcLayout);
	av_channel_layout_uninit(&dstLayout);
	return result;
}

} // namespace

class GroupCallRecorder::Impl final {
public:
	Impl(QString path, QSize maxVideoSize);
	~Impl();

	[[nodiscard]] bool start();
	void pushAudio(AudioChunk chunk);
	void pushVideo(const webrtc::VideoFrame &frame, crl::time when);
	[[nodiscard]] bool stop();

private:
	[[nodiscard]] bool initAudio();
	[[nodiscard]] bool initVideo();
	void encodeAudio(const int16_t *samples, int count, int64_t atSample);
	void encodeVideo(
		const uint8_t *y,
		const uint8_t *u,
		const uint8_t *v,
		int width,
		int height,
		int strideY,
		int strideU,
		int strideV,
		int64_t pts);
	void drain(AVCodecContext *codec, AVStream *stream);
	void flushPendingAudio();
	void fillVideoFrame(int64_t pts);

	const QString _path;
	const QSize _maxVideoSize;
	FileWriteWrap _file;
	FFmpeg::FormatPointer _format;
	AVPacket *_packet = nullptr;

	AVStream *_audioStream = nullptr;
	FFmpeg::CodecPointer _audioCodec;
	FFmpeg::FramePointer _audioFrame;
	std::vector<int16_t> _audioPending;
	int64_t _audioPendingStart = -1;

	AVStream *_videoStream = nullptr;
	FFmpeg::CodecPointer _videoCodec;
	FFmpeg::FramePointer _videoFrame;
	FFmpeg::SwscalePointer _sws;
	int _videoWidth = 0;
	int _videoHeight = 0;
	int64_t _lastVideoPts = -1;
	int64_t _firstVideoTimestamp = -1;
	int64_t _firstVideoArrival = -1;

	crl::time _startedAt = 0;
	bool _started = false;
	bool _finished = false;
	bool _saved = false;
	bool _wrotePackets = false;
	bool _writeFailed = false;

};

GroupCallRecorder::Impl::Impl(QString path, QSize maxVideoSize)
: _path(std::move(path))
, _maxVideoSize(maxVideoSize)
, _packet(av_packet_alloc()) {
}

GroupCallRecorder::Impl::~Impl() {
	(void)stop();
	if (_packet) {
		av_packet_free(&_packet);
	}
}

bool GroupCallRecorder::Impl::start() {
	if (_started) {
		return true;
	} else if (!_packet || _path.isEmpty()) {
		return false;
	}
	QDir().mkpath(QFileInfo(_path).absolutePath());
	_file.file.setFileName(_path);
	if (!_file.file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		LOG(("Recording Error: Could not open '%1'.").arg(_path));
		return false;
	}
	_file.offset = 0;
	_format = FFmpeg::MakeWriteFormatPointer(
		&_file,
		nullptr,
		&FileWriteWrap::Write,
		&FileWriteWrap::Seek,
		"mp4");
	if (!_format) {
		_file.file.close();
		QFile::remove(_path);
		return false;
	}
	if (!initAudio()) {
		_format = nullptr;
		_file.file.close();
		QFile::remove(_path);
		return false;
	}
	if (!initVideo()) {
		LOG(("Recording: H.264 encoder unavailable, audio only."));
	}
	const auto error = FFmpeg::AvErrorWrap(avformat_write_header(
		_format.get(),
		nullptr));
	if (error) {
		LOG(("Recording Error: avformat_write_header failed: %1"
			).arg(error.text()));
		_format = nullptr;
		_file.file.close();
		QFile::remove(_path);
		return false;
	}
	_started = true;
	_finished = false;
	_saved = true;
	_startedAt = crl::now();
	return true;
}

bool GroupCallRecorder::Impl::initAudio() {
	const auto codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
	if (!codec) {
		LOG(("Recording Error: AAC encoder not found."));
		return false;
	}
	_audioCodec = FFmpeg::CodecPointer(avcodec_alloc_context3(codec));
	if (!_audioCodec) {
		return false;
	}
	_audioCodec->sample_fmt = AV_SAMPLE_FMT_FLTP;
	_audioCodec->sample_rate = kAudioFrequency;
	_audioCodec->ch_layout = AV_CHANNEL_LAYOUT_MONO;
	_audioCodec->bit_rate = kAudioBitrate;
	_audioCodec->time_base = AVRational{ 1, kAudioFrequency };
	auto error = FFmpeg::AvErrorWrap(avcodec_open2(
		_audioCodec.get(),
		codec,
		nullptr));
	if (error) {
		LOG(("Recording Error: avcodec_open2(AAC) failed: %1"
			).arg(error.text()));
		_audioCodec = nullptr;
		return false;
	}
	_audioStream = avformat_new_stream(_format.get(), codec);
	if (!_audioStream) {
		_audioCodec = nullptr;
		return false;
	}
	error = FFmpeg::AvErrorWrap(avcodec_parameters_from_context(
		_audioStream->codecpar,
		_audioCodec.get()));
	if (error) {
		_audioCodec = nullptr;
		_audioStream = nullptr;
		return false;
	}
	_audioStream->time_base = _audioCodec->time_base;
	_audioStream->codecpar->codec_tag = 0;

	_audioFrame = FFmpeg::MakeFramePointer();
	if (!_audioFrame) {
		return false;
	}
	_audioFrame->nb_samples = _audioCodec->frame_size > 0
		? _audioCodec->frame_size
		: kAudioFrameSize;
	_audioFrame->format = _audioCodec->sample_fmt;
	_audioFrame->sample_rate = _audioCodec->sample_rate;
	av_channel_layout_copy(&_audioFrame->ch_layout, &_audioCodec->ch_layout);
	error = FFmpeg::AvErrorWrap(av_frame_get_buffer(_audioFrame.get(), 0));
	if (error) {
		LOG(("Recording Error: av_frame_get_buffer(AAC) failed."));
		return false;
	}
	return true;
}

bool GroupCallRecorder::Impl::initVideo() {
	if (_maxVideoSize.isEmpty()) {
		return false;
	}
	auto codec = avcodec_find_encoder_by_name("libopenh264");
	if (!codec) {
		codec = avcodec_find_encoder(AV_CODEC_ID_H264);
	}
	if (!codec) {
		return false;
	}
	_videoWidth = std::max(2, _maxVideoSize.width() & ~1);
	_videoHeight = std::max(2, _maxVideoSize.height() & ~1);
	_videoCodec = FFmpeg::CodecPointer(avcodec_alloc_context3(codec));
	if (!_videoCodec) {
		return false;
	}
	_videoCodec->codec_id = codec->id;
	_videoCodec->codec_type = AVMEDIA_TYPE_VIDEO;
	_videoCodec->width = _videoWidth;
	_videoCodec->height = _videoHeight;
	_videoCodec->time_base = AVRational{ 1, 1'000'000 };
	_videoCodec->framerate = AVRational{ 0, 1 };
	_videoCodec->pix_fmt = AV_PIX_FMT_YUV420P;
	_videoCodec->bit_rate = kVideoBitrate;
	_videoCodec->gop_size = kVideoGop;
	if (_format->oformat->flags & AVFMT_GLOBALHEADER) {
		_videoCodec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	}
	auto error = FFmpeg::AvErrorWrap(avcodec_open2(
		_videoCodec.get(),
		codec,
		nullptr));
	if (error) {
		LOG(("Recording Error: avcodec_open2(H264) failed: %1"
			).arg(error.text()));
		_videoCodec = nullptr;
		return false;
	}
	_videoStream = avformat_new_stream(_format.get(), codec);
	if (!_videoStream) {
		_videoCodec = nullptr;
		return false;
	}
	error = FFmpeg::AvErrorWrap(avcodec_parameters_from_context(
		_videoStream->codecpar,
		_videoCodec.get()));
	if (error) {
		_videoCodec = nullptr;
		_videoStream = nullptr;
		return false;
	}
	_videoStream->time_base = _videoCodec->time_base;
	_videoStream->codecpar->codec_tag = 0;

	_videoFrame = FFmpeg::MakeFramePointer();
	if (!_videoFrame) {
		return false;
	}
	_videoFrame->format = _videoCodec->pix_fmt;
	_videoFrame->width = _videoWidth;
	_videoFrame->height = _videoHeight;
	error = FFmpeg::AvErrorWrap(av_frame_get_buffer(_videoFrame.get(), 0));
	if (error) {
		LOG(("Recording Error: av_frame_get_buffer(H264) failed."));
		return false;
	}
	return true;
}

void GroupCallRecorder::Impl::drain(
		AVCodecContext *codec,
		AVStream *stream) {
	if (!codec || !stream || !_packet) {
		return;
	}
	while (true) {
		av_packet_unref(_packet);
		const auto result = avcodec_receive_packet(codec, _packet);
		if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
			break;
		} else if (result < 0) {
			LOG(("Recording Error: avcodec_receive_packet failed: %1"
				).arg(result));
			break;
		}
		_packet->stream_index = stream->index;
		av_packet_rescale_ts(
			_packet,
			codec->time_base,
			stream->time_base);
		_packet->pos = -1;
		if (av_interleaved_write_frame(_format.get(), _packet) < 0) {
			LOG(("Recording Error: av_interleaved_write_frame failed."));
			_writeFailed = true;
			av_packet_unref(_packet);
			break;
		}
		_wrotePackets = true;
		av_packet_unref(_packet);
	}
}

void GroupCallRecorder::Impl::encodeAudio(
		const int16_t *samples,
		int count,
		int64_t atSample) {
	if (!_audioCodec || !_audioFrame || _writeFailed || count <= 0) {
		return;
	}
	if (av_frame_make_writable(_audioFrame.get()) < 0) {
		return;
	}
	_audioFrame->nb_samples = count;
	auto to = (float*)_audioFrame->data[0];
	for (auto i = 0; i != count; ++i) {
		to[i] = samples[i] / 32768.f;
	}
	_audioFrame->pts = atSample;
	if (avcodec_send_frame(_audioCodec.get(), _audioFrame.get()) < 0) {
		LOG(("Recording Error: avcodec_send_frame(AAC) failed."));
		return;
	}
	drain(_audioCodec.get(), _audioStream);
}

void GroupCallRecorder::Impl::flushPendingAudio() {
	if (_audioPending.empty() || !_audioCodec) {
		return;
	}
	const auto frameSize = _audioFrame->nb_samples;
	while (!_audioPending.empty()) {
		const auto count = std::min(
			int(frameSize),
			int(_audioPending.size()));
		if (count < frameSize) {
			_audioPending.resize(_audioPending.size() + (frameSize - count));
		}
		encodeAudio(_audioPending.data(), frameSize, _audioPendingStart);
		_audioPending.erase(
			_audioPending.begin(),
			_audioPending.begin() + frameSize);
		_audioPendingStart += frameSize;
	}
	_audioPendingStart = -1;
}

void GroupCallRecorder::Impl::pushAudio(AudioChunk chunk) {
	if (!_started || _finished || _writeFailed) {
		return;
	}
	auto mono = ConvertToMono48k(
		chunk.samples.data(),
		int(chunk.samples.size() / std::max(1, chunk.channels)),
		chunk.channels,
		chunk.sampleRate);
	if (mono.empty()) {
		return;
	}
	auto absolute = int64_t((chunk.when - _startedAt) * kAudioFrequency / 1000);
	if (absolute < 0) {
		absolute = 0;
	}
	if (_audioPendingStart < 0) {
		_audioPendingStart = absolute;
	} else if (absolute > _audioPendingStart
		+ int64_t(_audioPending.size())
		+ kMaxAudioGapSamples) {
		flushPendingAudio();
		_audioPendingStart = absolute;
	}
	if (absolute < _audioPendingStart) {
		const auto skip = std::min<int64_t>(
			_audioPendingStart - absolute,
			int64_t(mono.size()));
		mono.erase(mono.begin(), mono.begin() + skip);
		absolute += skip;
	}
	const auto expected = _audioPendingStart + int64_t(_audioPending.size());
	if (absolute > expected) {
		_audioPending.resize(
			_audioPending.size() + (absolute - expected),
			0);
	}
	_audioPending.insert(
		_audioPending.end(),
		mono.begin(),
		mono.end());

	const auto frameSize = _audioFrame->nb_samples;
	while (int(_audioPending.size()) >= frameSize) {
		encodeAudio(_audioPending.data(), frameSize, _audioPendingStart);
		_audioPending.erase(
			_audioPending.begin(),
			_audioPending.begin() + frameSize);
		_audioPendingStart += frameSize;
	}
}

void GroupCallRecorder::Impl::encodeVideo(
		const uint8_t *y,
		const uint8_t *u,
		const uint8_t *v,
		int width,
		int height,
		int strideY,
		int strideU,
		int strideV,
		int64_t pts) {
	if (!_videoCodec || !_videoFrame || _writeFailed) {
		return;
	}
	if (av_frame_make_writable(_videoFrame.get()) < 0) {
		return;
	}
	auto fitWidth = _videoWidth;
	auto fitHeight = int((int64_t(_videoHeight) * height) / width);
	if (fitHeight > _videoHeight) {
		fitHeight = _videoHeight;
		fitWidth = int((int64_t(_videoWidth) * width) / height);
	}
	fitWidth = std::max(2, fitWidth & ~1);
	fitHeight = std::max(2, fitHeight & ~1);
	if (fitWidth > _videoWidth) {
		fitWidth = _videoWidth;
	}
	if (fitHeight > _videoHeight) {
		fitHeight = _videoHeight;
	}
	const auto x = (_videoWidth - fitWidth) / 2;
	const auto yOffset = (_videoHeight - fitHeight) / 2;

	memset(_videoFrame->data[0], 16, _videoFrame->linesize[0] * _videoHeight);
	memset(
		_videoFrame->data[1],
		128,
		_videoFrame->linesize[1] * (_videoHeight / 2));
	memset(
		_videoFrame->data[2],
		128,
		_videoFrame->linesize[2] * (_videoHeight / 2));

	_sws = FFmpeg::MakeSwscalePointer(
		QSize(width, height),
		AV_PIX_FMT_YUV420P,
		QSize(fitWidth, fitHeight),
		AV_PIX_FMT_YUV420P,
		&_sws);
	if (!_sws) {
		return;
	}
	const uint8_t *srcData[3] = { y, u, v };
	int srcStride[3] = { strideY, strideU, strideV };
	uint8_t *dstData[3] = {
		_videoFrame->data[0] + yOffset * _videoFrame->linesize[0] + x,
		_videoFrame->data[1] + (yOffset / 2) * _videoFrame->linesize[1] + (x / 2),
		_videoFrame->data[2] + (yOffset / 2) * _videoFrame->linesize[2] + (x / 2),
	};
	int dstStride[3] = {
		_videoFrame->linesize[0],
		_videoFrame->linesize[1],
		_videoFrame->linesize[2],
	};
	sws_scale(
		_sws.get(),
		srcData,
		srcStride,
		0,
		height,
		dstData,
		dstStride);

	_videoFrame->pts = pts;
	if (avcodec_send_frame(_videoCodec.get(), _videoFrame.get()) < 0) {
		return;
	}
	drain(_videoCodec.get(), _videoStream);
}

void GroupCallRecorder::Impl::pushVideo(
		const webrtc::VideoFrame &frame,
		crl::time when) {
	if (!_started || _finished || !_videoCodec || _writeFailed) {
		return;
	}
	const auto buffer = frame.video_frame_buffer();
	if (!buffer) {
		return;
	}
	const auto i420 = buffer->ToI420();
	if (!i420) {
		return;
	}
	const auto width = i420->width();
	const auto height = i420->height();
	if (width <= 0 || height <= 0) {
		return;
	}
	const auto arrival = int64_t((when - _startedAt) * 1000);
	auto pts = arrival;
	if (frame.timestamp_us() > 0) {
		if (_firstVideoTimestamp < 0) {
			_firstVideoTimestamp = frame.timestamp_us();
			_firstVideoArrival = arrival;
		}
		const auto candidate = _firstVideoArrival
			+ (frame.timestamp_us() - _firstVideoTimestamp);
		if (candidate >= 0 && candidate <= arrival + 2'000'000) {
			pts = candidate;
		}
	}
	if (pts <= _lastVideoPts) {
		pts = _lastVideoPts + 1000;
	}
	_lastVideoPts = pts;
	encodeVideo(
		i420->DataY(),
		i420->DataU(),
		i420->DataV(),
		width,
		height,
		i420->StrideY(),
		i420->StrideU(),
		i420->StrideV(),
		pts);
}

bool GroupCallRecorder::Impl::stop() {
	if (!_started) {
		return _saved;
	} else if (_finished) {
		return _saved;
	}
	_finished = true;
	flushPendingAudio();
	if (_audioCodec) {
		avcodec_send_frame(_audioCodec.get(), nullptr);
		drain(_audioCodec.get(), _audioStream);
	}
	if (_videoCodec) {
		avcodec_send_frame(_videoCodec.get(), nullptr);
		drain(_videoCodec.get(), _videoStream);
	}
	if (_format) {
		const auto error = FFmpeg::AvErrorWrap(av_write_trailer(_format.get()));
		if (error) {
			LOG(("Recording Error: av_write_trailer failed: %1"
				).arg(error.text()));
			_saved = false;
		}
		_format = nullptr;
	}
	_file.file.flush();
	_file.file.close();
	_saved = _saved && _wrotePackets && !_writeFailed;
	if (!_saved) {
		QFile::remove(_path);
	}
	_started = false;
	return _saved;
}

GroupCallRecorder::GroupCallRecorder(QString path, QSize maxVideoSize)
: _impl(std::move(path), std::move(maxVideoSize))
, _videoQueued(std::make_shared<std::atomic<int>>(0)) {
}

GroupCallRecorder::~GroupCallRecorder() {
	(void)stop();
}

bool GroupCallRecorder::start() {
	auto result = false;
	_impl.with_sync([&](Impl &impl) {
		result = impl.start();
	});
	_active = result;
	return result;
}

void GroupCallRecorder::pushAudio(const tgcalls::AudioFrame &frame) {
	if (!_active.load(std::memory_order_acquire)
		|| !frame.audio_samples
		|| !frame.num_samples
		|| !frame.num_channels) {
		return;
	}
	const auto count = frame.num_samples * frame.num_channels;
	auto chunk = AudioChunk{
		.samples = std::vector<int16_t>(
			frame.audio_samples,
			frame.audio_samples + count),
		.channels = int(frame.num_channels),
		.sampleRate = int(frame.samples_per_sec),
		.when = crl::now(),
	};
	_impl.with([chunk = std::move(chunk)](Impl &impl) mutable {
		impl.pushAudio(std::move(chunk));
	});
}

void GroupCallRecorder::pushVideo(const webrtc::VideoFrame &frame) {
	if (!_active.load(std::memory_order_acquire)) {
		return;
	}
	if (_videoQueued->fetch_add(1) >= kMaxQueuedVideoFrames) {
		_videoQueued->fetch_sub(1);
		return;
	}
	auto copy = frame;
	const auto queued = _videoQueued;
	const auto when = crl::now();
	_impl.with([frame = std::move(copy), when, queued](Impl &impl) mutable {
		impl.pushVideo(frame, when);
		queued->fetch_sub(1);
	});
}

bool GroupCallRecorder::stop() {
	_active = false;
	if (_stopped) {
		return true;
	}
	_stopped = true;
	auto result = false;
	_impl.with_sync([&](Impl &impl) {
		result = impl.stop();
	});
	return result;
}

void LocalRecordingSlot::set(std::shared_ptr<GroupCallRecorder> recorder) {
	auto lock = std::lock_guard(_mutex);
	_recorder = std::move(recorder);
}

std::shared_ptr<GroupCallRecorder> LocalRecordingSlot::take() {
	auto lock = std::lock_guard(_mutex);
	return std::move(_recorder);
}

std::shared_ptr<GroupCallRecorder> LocalRecordingSlot::recorder() const {
	auto lock = std::lock_guard(_mutex);
	return _recorder;
}

void LocalRecordingSlot::pushAudio(const tgcalls::AudioFrame &frame) {
	if (const auto recorder = this->recorder()) {
		recorder->pushAudio(frame);
	}
}

void LocalRecordingSlot::pushVideo(const webrtc::VideoFrame &frame) {
	if (const auto recorder = this->recorder()) {
		recorder->pushVideo(frame);
	}
}

namespace {

class VideoSink final : public Webrtc::SinkInterface {
public:
	explicit VideoSink(std::shared_ptr<LocalRecordingSlot> slot)
	: _slot(std::move(slot)) {
	}

	void OnFrame(const webrtc::VideoFrame &frame) override {
		_slot->pushVideo(frame);
	}

	void OnDiscardedFrame() override {
	}

private:
	const std::shared_ptr<LocalRecordingSlot> _slot;

};

} // namespace

std::shared_ptr<Webrtc::SinkInterface> MakeVideoSink(
		std::shared_ptr<LocalRecordingSlot> slot) {
	return std::make_shared<VideoSink>(std::move(slot));
}

} // namespace TfFeatures::Recording
