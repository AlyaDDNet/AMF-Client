#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_MEDIA_SESSION_LIFECYCLE_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_MEDIA_SESSION_LIFECYCLE_H

#include <cstdint>
#include <string>
#include <string_view>

namespace AmfMusicPlayerMediaSession
{
enum class ESoundCloudUiaSyncTrigger
{
	TIMELINE_TICK,
	DISCRETE_CHANGE,
};

constexpr bool ShouldRequestSoundCloudUiaSync(ESoundCloudUiaSyncTrigger Trigger)
{
	return Trigger != ESoundCloudUiaSyncTrigger::TIMELINE_TICK;
}

constexpr bool ShouldResetSoundCloudFailureRetries(ESoundCloudUiaSyncTrigger Trigger)
{
	return Trigger != ESoundCloudUiaSyncTrigger::TIMELINE_TICK;
}

constexpr bool ShouldQueryMediaProperties(bool HasAttemptedQuery, bool MediaPropertiesChanged, bool HasChangeEventSubscription)
{
	return !HasChangeEventSubscription || !HasAttemptedQuery || MediaPropertiesChanged;
}

constexpr bool HasSameVerifiedSoundCloudTrack(
	bool PreviousSnapshotValid,
	bool PreviousHasFallbackTimeline,
	uint64_t PreviousGeneration,
	uint64_t Generation,
	std::string_view PreviousSource,
	std::string_view Source,
	std::string_view PreviousTitle,
	std::string_view Title,
	std::string_view PreviousArtist,
	std::string_view Artist)
{
	// Match the same identity fields used by ApplySnapshot's track-change test.
	// Album metadata is often transient and must not discard a verified local
	// clock for an otherwise unchanged track.
	return PreviousSnapshotValid && PreviousHasFallbackTimeline &&
		PreviousGeneration == Generation && PreviousSource == Source &&
		PreviousTitle == Title && PreviousArtist == Artist;
}

constexpr bool ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure(std::string_view Error)
{
	// The event-driven GSMTC cache can retain old track properties if the
	// MediaPropertiesChanged event was missed or its async read returned stale
	// data. A recoverable UIA failure is evidence to refresh that cache before
	// the already bounded retry. Cancellation/supersession are not failures.
	return !Error.empty() && Error != "worker-stopping" && Error != "request-superseded";
}

class CSoundCloudUiaResyncCoalescer
{
	int64_t m_LastMs = 0;
	int64_t m_DueMs = 0;
	uintptr_t m_Session = 0;
public:
	void Reset() { m_LastMs = 0; m_DueMs = 0; m_Session = 0; }
	bool OnEvent(int64_t NowMs, uintptr_t Session)
	{
		if(m_LastMs > 0 && NowMs >= m_LastMs && NowMs - m_LastMs < 1000)
		{
			m_DueMs = m_LastMs + 1000;
			m_Session = Session;
			return false;
		}
		m_LastMs = NowMs;
		m_DueMs = 0;
		m_Session = 0;
		return true;
	}
	int64_t DueMs() const { return m_DueMs; }
	bool TakeDue(int64_t NowMs, uintptr_t CurrentSession)
	{
		if(!m_DueMs || NowMs < m_DueMs) return false;
		const bool SameSession = m_Session != 0 && m_Session == CurrentSession;
		m_DueMs = 0;
		m_Session = 0;
		if(SameSession) m_LastMs = NowMs;
		return SameSession;
	}
};

// A failed first metadata read gets a small, finite number of event-driven
// retries. This is a timer for those failures, not a polling interval.
class CSoundCloudUiaFailureRetry
{
	static constexpr int MAX_RETRIES = 2;
	int m_RetriesScheduled = 0;
	int64_t m_DueMs = 0;
	uintptr_t m_Session = 0;
	uint64_t m_Generation = 0;
	std::string m_Track;

public:
	void Reset()
	{
		m_RetriesScheduled = 0;
		m_DueMs = 0;
		m_Session = 0;
		m_Generation = 0;
		m_Track.clear();
	}

	int RetryCount() const { return m_RetriesScheduled; }
	int64_t DueMs() const { return m_DueMs; }

	int Schedule(int64_t NowMs, uintptr_t Session, uint64_t Generation, const std::string &Track)
	{
		if(NowMs < 0 || Session == 0 || Track.empty())
			return 0;
		if(m_Session != Session || m_Generation != Generation || m_Track != Track)
			Reset();
		if(m_RetriesScheduled >= MAX_RETRIES)
			return 0;
		++m_RetriesScheduled;
		m_Session = Session;
		m_Generation = Generation;
		m_Track = Track;
		// Keep recovery bounded and sparse: 1 second, then 4 seconds.
		m_DueMs = NowMs + (m_RetriesScheduled == 1 ? 1000 : 4000);
		return m_RetriesScheduled;
	}

	bool TakeDue(int64_t NowMs, uintptr_t Session, uint64_t Generation, const std::string &Track)
	{
		if(m_DueMs == 0 || NowMs < m_DueMs)
			return false;
		const bool Matches = m_Session == Session && m_Generation == Generation && m_Track == Track;
		m_DueMs = 0;
		return Matches;
	}
};
// Small, platform-independent state machine shared by the Windows GSMTC
// provider and its regression tests. It deliberately has no clock or polling
// API: refreshes are requested only by enable/actions or native events.
class CSessionLifecycle
{
	bool m_Enabled = false;
	bool m_RefreshRequested = false;
	bool m_AuthoritativeEmptyPending = false;
	uintptr_t m_SelectedIdentity = 0;
	uint64_t m_Generation = 0;
	uint64_t m_EventRevision = 0;

public:
	void SetEnabled(bool Enabled)
	{
		if(m_Enabled == Enabled)
			return;
		m_Enabled = Enabled;
		++m_EventRevision;
		++m_Generation;
		if(!Enabled && m_SelectedIdentity != 0)
			m_AuthoritativeEmptyPending = true;
		m_SelectedIdentity = 0;
		m_RefreshRequested = Enabled;
	}

	void NotifyNativeChange()
	{
		++m_EventRevision;
		if(m_Enabled)
			m_RefreshRequested = true;
	}

	void RequestRefresh()
	{
		if(m_Enabled)
			m_RefreshRequested = true;
	}

	bool TakeRefreshRequest()
	{
		const bool Requested = m_Enabled && m_RefreshRequested;
		m_RefreshRequested = false;
		return Requested;
	}

	bool HasRefreshRequest() const { return m_Enabled && m_RefreshRequested; }

	uint64_t EventRevision() const { return m_EventRevision; }
	uint64_t Generation() const { return m_Generation; }
	bool IsRevisionCurrent(uint64_t Revision) const { return Revision == m_EventRevision; }
	bool IsEnabled() const { return m_Enabled; }

	uint64_t ReconcileSelection(uintptr_t Identity)
	{
		if(m_SelectedIdentity != Identity)
		{
			m_SelectedIdentity = Identity;
			++m_Generation;
		}
		if(Identity != 0)
			m_AuthoritativeEmptyPending = false;
		return m_Generation;
	}

	bool CanPublish(uint64_t Generation, uintptr_t Identity, uint64_t Revision) const
	{
		return m_Enabled && m_Generation == Generation && m_SelectedIdentity == Identity && IsRevisionCurrent(Revision);
	}

	void ConfirmEmpty(bool HadPublishedSnapshot)
	{
		const bool HadSelection = m_SelectedIdentity != 0;
		ReconcileSelection(0);
		if(HadPublishedSnapshot || HadSelection)
			m_AuthoritativeEmptyPending = true;
	}

	bool ConsumeAuthoritativeEmpty()
	{
		const bool Pending = m_AuthoritativeEmptyPending;
		m_AuthoritativeEmptyPending = false;
		return Pending;
	}
};
} // namespace AmfMusicPlayerMediaSession

#endif
