#include "tfc/features/spy/online_tracker.h"

namespace TeleForge::Spy {

// Telegram already pushes updateUserStatus for every peer whose status we are
// allowed to see, and Data::User stores it. Recording the same thing again in
// the archive only duplicated that state and hammered the database.
void recordUserStatus(not_null<UserData*>, Data::LastseenStatus) {
}

Data::LastseenStatus applyLastseen(
		not_null<UserData*>,
		Data::LastseenStatus status) {
	return status;
}

void flushPending() {
}

} // namespace TeleForge::Spy
