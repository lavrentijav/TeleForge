#include "tfc/features/sync/teleforge_archive_batch.h"

#include <cassert>

using namespace TeleForge::Cloud;

int main() {
	ArchiveEvent edit;
	edit.accountId = 7;
	edit.dialogId = -42;
	edit.messageId = 1;
	edit.text = "private";
	auto deleted = edit;
	deleted.kind = ArchiveEventKind::DeletedMessage;
	deleted.messageId = 2;
	const std::vector<ArchiveBatchItem> page = { { 3, edit }, { 8, deleted } };
	const auto first = PlanArchiveBatch(7, 0, page, 1);
	assert(first && first->indices == std::vector<std::size_t>{ 0 } && first->lastSequence == 3);
	const auto retry = PlanArchiveBatch(7, 0, page, 1);
	assert(retry && retry->indices == first->indices && retry->lastSequence == first->lastSequence);
	const auto next = PlanArchiveBatch(7, 3, { page[1] }, 8);
	assert(next && next->lastSequence == 8 && next->indices.size() == 1);
	const auto empty = PlanArchiveBatch(7, 8, {}, 1);
	assert(empty && empty->indices.empty() && empty->lastSequence == 8);
	assert(!PlanArchiveBatch(0, 0, page, 1));
	assert(!PlanArchiveBatch(7, 0, page, 0));
	assert(!PlanArchiveBatch(8, 0, page, 1));
	assert(!PlanArchiveBatch(7, 3, page, 1));
	assert(!PlanArchiveBatch(7, 0, { page[1], page[0] }, 1));
	assert(!PlanArchiveBatch(7, 0, { page[0], page[0] }, 1));
	auto invalid = deleted;
	invalid.messageId = 0;
	assert(!PlanArchiveBatch(7, 0, { page[0], { 8, invalid } }, 1));
	auto other = deleted;
	other.accountId = 8;
	assert(!PlanArchiveBatch(7, 0, { page[0], { 8, other } }, 1));
}
