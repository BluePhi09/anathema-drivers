/* How long an access point is asked before it is given up. After a give-up macOS takes the next one of the same name, however weak, and
 * stays there: a busy router that loses a second's worth of answers must not cost the good link. Six tries are 2.4 s; both exchanges
 * together, renewals of the channel included, stay well inside the 15 s the IO80211 front end allows a join.
 * Only silence is asked again. A refusal ends the join at once, and a wrong password shows after the association, not here. */
#pragma once
#include <stdint.h>

namespace anxwifi {

static const int kJoinTries = 6;
static const uint32_t kJoinAnswerMs = 400;

/* the firmware keeps the radio on the channel for a limited time: is there less left than one try needs? */
static inline bool joinStayShort(uint64_t now, uint64_t since, uint32_t stayMs)
{
	return now - since + kJoinAnswerMs > stayMs;
}

} /* namespace anxwifi */
