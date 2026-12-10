#ifndef GAME_CLIENT_COMPONENTS_SMART_AFK_TIMER_H
#define GAME_CLIENT_COMPONENTS_SMART_AFK_TIMER_H

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace SmartAfkTimerPolicy
{
constexpr int AFK_THRESHOLD_SECONDS = 300;

enum class EObservation
{
	NONE,
	RESET,
	FIRST_SEEN_AFK,
	STARTED_AFK,
	STOPPED_AFK,
};

inline EObservation Observe(bool PreviousPresent, bool SameIdentity, bool PreviousAfk, bool CurrentPresent, bool CurrentAfk)
{
	if(!CurrentPresent)
		return PreviousPresent ? EObservation::RESET : EObservation::NONE;

	if(!PreviousPresent || !SameIdentity)
		return CurrentAfk ? EObservation::FIRST_SEEN_AFK : EObservation::RESET;

	if(CurrentAfk != PreviousAfk)
		return CurrentAfk ? EObservation::STARTED_AFK : EObservation::STOPPED_AFK;

	return EObservation::NONE;
}

inline int DisplaySeconds(int64_t Now, int64_t Start, int64_t Frequency)
{
	if(Frequency <= 0 || Now <= Start)
		return AFK_THRESHOLD_SECONDS;

	const int64_t Elapsed = (Now - Start) / Frequency;
	return static_cast<int>(std::min<int64_t>(AFK_THRESHOLD_SECONDS + Elapsed, 0x7fffffff));
}

inline bool ShouldUpdateText(int PreviousSeconds, int CurrentSeconds)
{
	return PreviousSeconds != CurrentSeconds;
}

inline void Format(char *pBuffer, size_t BufferSize, int Seconds, bool LateJoin)
{
	Seconds = std::max(0, Seconds);
	std::snprintf(pBuffer, BufferSize, "%s%02d:%02d", LateJoin ? ">" : "", Seconds / 60, Seconds % 60);
}
}

#endif
