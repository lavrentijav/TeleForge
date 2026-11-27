#include "tfc/features/sync/teleforge_archive_event.h"

#include <limits>
#include <type_traits>

namespace TeleForge::Cloud {
namespace {

constexpr std::size_t kMaxPayload = 16 * 1024 * 1024;
constexpr std::size_t kHeaderSize = 38;

bool ValidKind(ArchiveEventKind kind, bool fullSnapshot) {
	return kind == ArchiveEventKind::EditedMessage
		|| kind == ArchiveEventKind::DeletedMessage
		|| (fullSnapshot && kind == ArchiveEventKind::ObservedMessage);
}

void Put(std::vector<std::uint8_t> &out, std::uint64_t value, int bytes) {
	for (auto i = bytes - 1; i >= 0; --i) {
		out.push_back(std::uint8_t(value >> (i * 8)));
	}
}

bool Get(const std::vector<std::uint8_t> &in, std::size_t &pos, int bytes, std::uint64_t &value) {
	if (pos > in.size() || in.size() - pos < std::size_t(bytes)) return false;
	value = 0;
	for (auto i = 0; i != bytes; ++i) value = (value << 8) | in[pos++];
	return true;
}

template <typename Signed, typename Unsigned>
Signed SignedValue(Unsigned value) {
	const auto max = Unsigned(std::numeric_limits<Signed>::max());
	return value <= max ? Signed(value) : Signed(-1 - Signed(~value));
}

template <typename F>
bool SnapshotFields(ArchiveSnapshot &s, F &&f) {
	return f(s.fakeId) && f(s.userId) && f(s.groupedId) && f(s.peerId)
		&& f(s.fromId) && f(s.topicId) && f(s.date) && f(s.flags)
		&& f(s.views) && f(s.reactionsCount) && f(s.fwdFlags) && f(s.fwdFromId)
		&& f(s.fwdName) && f(s.fwdDate) && f(s.fwdPostAuthor) && f(s.postAuthor)
		&& f(s.replyFlags) && f(s.replyMessageId) && f(s.replyPeerId)
		&& f(s.replyTopId) && f(s.replyForumTopic) && f(s.replySerialized)
		&& f(s.replyMarkupSerialized) && f(s.entityCreateDate) && f(s.mediaPath)
		&& f(s.hqThumbPath) && f(s.documentType) && f(s.documentSerialized)
		&& f(s.thumbsSerialized) && f(s.documentAttributesSerialized)
		&& f(s.mimeType) && f(s.contentHash);
}

struct Writer {
	std::vector<std::uint8_t> &out;
	std::size_t &total;
	template <typename T> bool operator()(T &value) {
		if constexpr (std::is_same_v<T, bool>) {
			Put(out, value ? 1 : 0, 1);
		} else if constexpr (std::is_integral_v<T>) {
			using U = std::make_unsigned_t<T>;
			Put(out, U(value), sizeof(T));
		} else {
			if (value.size() > kMaxPayload - total) return false;
			total += value.size();
			Put(out, value.size(), 4);
			out.insert(out.end(), value.begin(), value.end());
		}
		return true;
	}
};

struct Reader {
	const std::vector<std::uint8_t> &in;
	std::size_t &pos;
	std::size_t &total;
	template <typename T> bool operator()(T &value) {
		std::uint64_t n;
		if constexpr (std::is_same_v<T, bool>) {
			if (!Get(in, pos, 1, n) || n > 1) return false;
			value = n != 0;
		} else if constexpr (std::is_integral_v<T>) {
			if (!Get(in, pos, sizeof(T), n)) return false;
			value = SignedValue<T>(std::make_unsigned_t<T>(n));
		} else {
			if (!Get(in, pos, 4, n) || n > kMaxPayload - total
				|| n > in.size() - pos) return false;
			total += std::size_t(n);
			value.assign(in.begin() + pos, in.begin() + pos + std::size_t(n));
			pos += std::size_t(n);
		}
		return true;
	}
};

} // namespace

std::optional<std::vector<std::uint8_t>> EncodeArchiveEvent(const ArchiveEvent &event) {
	if (!ValidKind(event.kind, event.snapshot.has_value()) || !event.accountId || !event.dialogId || event.messageId <= 0
		|| event.text.size() > kMaxPayload
		|| event.textEntities.size() > kMaxPayload - event.text.size()) {
		return std::nullopt;
	}
	std::vector<std::uint8_t> result;
	result.reserve(kHeaderSize + event.text.size() + event.textEntities.size());
	result.insert(result.end(), { 'T', 'F', 'A', 'E', std::uint8_t(event.snapshot ? 2 : 1), std::uint8_t(event.kind) });
	Put(result, event.accountId, 8);
	Put(result, std::uint64_t(event.dialogId), 8);
	Put(result, std::uint32_t(event.messageId), 4);
	Put(result, std::uint32_t(event.editDate), 4);
	Put(result, event.text.size(), 4);
	Put(result, event.textEntities.size(), 4);
	result.insert(result.end(), event.text.begin(), event.text.end());
	result.insert(result.end(), event.textEntities.begin(), event.textEntities.end());
	if (event.snapshot) {
		auto snapshot = *event.snapshot;
		if (snapshot.userId <= 0 || std::uint64_t(snapshot.userId) != event.accountId) return std::nullopt;
		auto total = event.text.size() + event.textEntities.size();
		if (!SnapshotFields(snapshot, Writer{ result, total })) return std::nullopt;
	}
	return result;
}

std::optional<ArchiveEvent> DecodeArchiveEvent(const std::vector<std::uint8_t> &bytes) {
	if (bytes.size() < kHeaderSize || bytes[0] != 'T' || bytes[1] != 'F'
		|| bytes[2] != 'A' || bytes[3] != 'E' || (bytes[4] != 1 && bytes[4] != 2)) return std::nullopt;
	ArchiveEvent event;
	event.kind = ArchiveEventKind(bytes[5]);
	std::size_t pos = 6;
	std::uint64_t account, dialog, message, edit, textSize, entitiesSize;
	if (!Get(bytes, pos, 8, account) || !Get(bytes, pos, 8, dialog)
		|| !Get(bytes, pos, 4, message) || !Get(bytes, pos, 4, edit)
		|| !Get(bytes, pos, 4, textSize) || !Get(bytes, pos, 4, entitiesSize)
		|| !ValidKind(event.kind, bytes[4] == 2) || !account || !dialog
		|| !message || message > std::uint64_t(std::numeric_limits<std::int32_t>::max())
		|| textSize > kMaxPayload || entitiesSize > kMaxPayload - textSize
		|| bytes.size() - pos < textSize + entitiesSize) return std::nullopt;
	event.accountId = account;
	event.dialogId = SignedValue<std::int64_t>(dialog);
	event.messageId = std::int32_t(message);
	event.editDate = SignedValue<std::int32_t>(std::uint32_t(edit));
	event.text.assign(bytes.begin() + pos, bytes.begin() + pos + std::size_t(textSize));
	pos += std::size_t(textSize);
	event.textEntities.assign(bytes.begin() + pos, bytes.begin() + pos + std::size_t(entitiesSize));
	pos += std::size_t(entitiesSize);
	if (bytes[4] == 2) {
		auto &snapshot = event.snapshot.emplace();
		auto total = std::size_t(textSize + entitiesSize);
		if (!SnapshotFields(snapshot, Reader{ bytes, pos, total })
			|| snapshot.userId <= 0 || std::uint64_t(snapshot.userId) != event.accountId) return std::nullopt;
	}
	if (pos != bytes.size()) return std::nullopt;
	return event;
}

} // namespace TeleForge::Cloud
