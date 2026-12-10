#include <game/client/components/tclient/music_player/visualizer/service.h>
#include <game/client/components/tclient/music_player/media_session_lifecycle.h>
#include <gtest/gtest.h>

TEST(MusicPlayerLifecycle, CoalescedSoundCloudEventIsDeliveredWithoutAnotherEvent)
{
	AmfMusicPlayerMediaSession::CSoundCloudUiaResyncCoalescer Events;
	EXPECT_TRUE(Events.OnEvent(10000, 1));
	EXPECT_FALSE(Events.OnEvent(10100, 1));
	EXPECT_FALSE(Events.OnEvent(10500, 1));
	EXPECT_FALSE(Events.TakeDue(10999, 1));
	EXPECT_TRUE(Events.TakeDue(11000, 1));
	EXPECT_FALSE(Events.TakeDue(12000, 1));
	EXPECT_FALSE(Events.OnEvent(11100, 1));
	EXPECT_FALSE(Events.TakeDue(12000, 2));
	EXPECT_TRUE(Events.OnEvent(13000, 2));
}

TEST(MusicPlayerLifecycle, OrdinarySoundCloudTimelineTicksDoNotRequestUiaSync)
{
	using AmfMusicPlayerMediaSession::ESoundCloudUiaSyncTrigger;
	EXPECT_FALSE(AmfMusicPlayerMediaSession::ShouldRequestSoundCloudUiaSync(ESoundCloudUiaSyncTrigger::TIMELINE_TICK));
	EXPECT_TRUE(AmfMusicPlayerMediaSession::ShouldRequestSoundCloudUiaSync(ESoundCloudUiaSyncTrigger::DISCRETE_CHANGE));
	EXPECT_FALSE(AmfMusicPlayerMediaSession::ShouldResetSoundCloudFailureRetries(ESoundCloudUiaSyncTrigger::TIMELINE_TICK));
	EXPECT_TRUE(AmfMusicPlayerMediaSession::ShouldResetSoundCloudFailureRetries(ESoundCloudUiaSyncTrigger::DISCRETE_CHANGE));
}

TEST(MusicPlayerLifecycle, MediaPropertiesAreFetchedInitiallyAndInvalidatedByTheirEvent)
{
	using AmfMusicPlayerMediaSession::ShouldQueryMediaProperties;
	EXPECT_TRUE(ShouldQueryMediaProperties(false, false, true));
	EXPECT_FALSE(ShouldQueryMediaProperties(true, false, true));
	EXPECT_TRUE(ShouldQueryMediaProperties(true, true, true));
	EXPECT_TRUE(ShouldQueryMediaProperties(true, false, false));
}

TEST(MusicPlayerLifecycle, AlbumMetadataChangeDoesNotDiscardVerifiedSoundCloudClock)
{
	using AmfMusicPlayerMediaSession::HasSameVerifiedSoundCloudTrack;
	EXPECT_TRUE(HasSameVerifiedSoundCloudTrack(true, true, 9, 9,
		"Soundcloud", "Soundcloud", "Track", "Track", "Artist", "Artist"));
	EXPECT_FALSE(HasSameVerifiedSoundCloudTrack(true, true, 9, 10,
		"Soundcloud", "Soundcloud", "Track", "Track", "Artist", "Artist"));
	EXPECT_FALSE(HasSameVerifiedSoundCloudTrack(true, true, 9, 9,
		"Soundcloud", "Soundcloud", "Track", "New track", "Artist", "Artist"));
	EXPECT_FALSE(HasSameVerifiedSoundCloudTrack(true, false, 9, 9,
		"Soundcloud", "Soundcloud", "Track", "Track", "Artist", "Artist"));
}

TEST(MusicPlayerLifecycle, RecoverableUiaFailureRefreshesCachedTrackProperties)
{
	using AmfMusicPlayerMediaSession::ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure;
	using AmfMusicPlayerMediaSession::ShouldQueryMediaProperties;
	bool Dirty = false;
	const bool HasEventSubscription = true;
	const bool HasAttemptedQuery = true;

	EXPECT_FALSE(ShouldQueryMediaProperties(HasAttemptedQuery, Dirty, HasEventSubscription));
	EXPECT_TRUE(ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("worker-response-timeout"));
	EXPECT_TRUE(ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("worker-response-pipe-closed"));
	EXPECT_TRUE(ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("soundcloud-track-title-not-found"));
	EXPECT_FALSE(ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("worker-stopping"));
	EXPECT_FALSE(ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("request-superseded"));
	Dirty = ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("worker-response-timeout");
	EXPECT_TRUE(ShouldQueryMediaProperties(HasAttemptedQuery, Dirty, HasEventSubscription));
	Dirty = false;
	EXPECT_FALSE(ShouldQueryMediaProperties(HasAttemptedQuery, Dirty, HasEventSubscription));
	Dirty = ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure("soundcloud-track-title-not-found");
	EXPECT_TRUE(ShouldQueryMediaProperties(HasAttemptedQuery, Dirty, HasEventSubscription));
}

TEST(MusicPlayerLifecycle, SoundCloudFailureRetriesAreTrackScopedFiniteAndSparse)
{
	AmfMusicPlayerMediaSession::CSoundCloudUiaFailureRetry Retry;
	EXPECT_EQ(Retry.Schedule(10000, 7, 3, "track-a"), 1);
	EXPECT_EQ(Retry.DueMs(), 11000);
	EXPECT_FALSE(Retry.TakeDue(10999, 7, 3, "track-a"));
	EXPECT_TRUE(Retry.TakeDue(11000, 7, 3, "track-a"));

	EXPECT_EQ(Retry.Schedule(12000, 7, 3, "track-a"), 2);
	EXPECT_EQ(Retry.DueMs(), 16000);
	EXPECT_TRUE(Retry.TakeDue(16000, 7, 3, "track-a"));
	EXPECT_EQ(Retry.Schedule(17000, 7, 3, "track-a"), 0);
	if(AmfMusicPlayerMediaSession::ShouldResetSoundCloudFailureRetries(AmfMusicPlayerMediaSession::ESoundCloudUiaSyncTrigger::DISCRETE_CHANGE))
		Retry.Reset();
	EXPECT_EQ(Retry.Schedule(17500, 7, 3, "track-a"), 1);
	EXPECT_EQ(Retry.Schedule(18000, 7, 3, "track-b"), 1);
	EXPECT_FALSE(Retry.TakeDue(18499, 7, 3, "track-a"));
	EXPECT_TRUE(Retry.TakeDue(19000, 7, 3, "track-b"));

	Retry.Reset();
	EXPECT_EQ(Retry.Schedule(20000, 7, 3, "track-a"), 1);
	EXPECT_FALSE(Retry.TakeDue(21000, 8, 3, "track-a"));
	EXPECT_EQ(Retry.DueMs(), 0);
	Retry.Reset();
	EXPECT_EQ(Retry.Schedule(22000, 7, 4, "track-b"), 1);
}

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

namespace
{
	struct SWorkerCounts
	{
		std::atomic<int> m_Active{0};
		std::atomic<int> m_MaxActive{0};
		std::atomic<int> m_Started{0};
		std::atomic<int> m_Stopped{0};
	};

	class CThreadedFakeVisualizerSource final : public BestClientVisualizer::IVisualizerSource
	{
		std::shared_ptr<SWorkerCounts> m_pCounts;
		std::atomic<bool> m_Stop{false};
		std::thread m_Worker;
		std::mutex m_Mutex;
		BestClientVisualizer::SVisualizerFrame m_Frame;
		bool m_HasFrame = false;
		int m_FrameNumber = 0;

	public:
		explicit CThreadedFakeVisualizerSource(std::shared_ptr<SWorkerCounts> pCounts) :
			m_pCounts(std::move(pCounts))
		{
			const int Active = ++m_pCounts->m_Active;
			++m_pCounts->m_Started;
			int Peak = m_pCounts->m_MaxActive.load();
			while(Active > Peak && !m_pCounts->m_MaxActive.compare_exchange_weak(Peak, Active))
			{
			}

			m_Worker = std::thread([this]() {
				while(!m_Stop.load())
				{
					{
						std::lock_guard<std::mutex> Lock(m_Mutex);
						m_Frame.m_HasRealtimeSignal = true;
						m_Frame.m_Rms = (m_FrameNumber++ % 100) / 100.0f;
						m_HasFrame = true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
			});
		}

		~CThreadedFakeVisualizerSource() override
		{
			m_Stop = true;
			if(m_Worker.joinable())
				m_Worker.join();
			--m_pCounts->m_Active;
			++m_pCounts->m_Stopped;
		}

		void SetPlaybackHint(const BestClientVisualizer::SVisualizerPlaybackHint &) override {}
		void SetConfig(const BestClientVisualizer::SVisualizerConfig &) override {}

		bool PollFrame(BestClientVisualizer::SVisualizerFrame &OutFrame) override
		{
			std::lock_guard<std::mutex> Lock(m_Mutex);
			OutFrame = m_Frame;
			return m_HasFrame;
		}
	};

	auto MakeFakeFactory(const std::shared_ptr<SWorkerCounts> &pCounts, int &FactoryCalls)
	{
		return [&pCounts, &FactoryCalls]() -> std::unique_ptr<BestClientVisualizer::IVisualizerSource> {
			++FactoryCalls;
			return std::make_unique<CThreadedFakeVisualizerSource>(pCounts);
		};
	}
}

TEST(MusicPlayerLifecycle, DisabledFromStartupDoesNotCreateCaptureWorker)
{
	BestClientVisualizer::CVisualizerSourceLifecycle Lifecycle;
	auto pCounts = std::make_shared<SWorkerCounts>();
	int FactoryCalls = 0;
	auto Factory = MakeFakeFactory(pCounts, FactoryCalls);

	EXPECT_FALSE(Lifecycle.SetEnabled(false, Factory));
	EXPECT_FALSE(Lifecycle.IsEnabled());
	EXPECT_EQ(FactoryCalls, 0);
	EXPECT_EQ(pCounts->m_Active.load(), 0);
}

TEST(MusicPlayerLifecycle, RepeatedEnableDisableJoinsEachWorkerAndNeverDuplicates)
{
	BestClientVisualizer::CVisualizerSourceLifecycle Lifecycle;
	auto pCounts = std::make_shared<SWorkerCounts>();
	int FactoryCalls = 0;
	auto Factory = MakeFakeFactory(pCounts, FactoryCalls);

	for(int Iteration = 0; Iteration < 64; ++Iteration)
	{
		ASSERT_TRUE(Lifecycle.SetEnabled(true, Factory));
		ASSERT_TRUE(Lifecycle.SetEnabled(true, Factory));
		EXPECT_EQ(FactoryCalls, Iteration + 1);
		EXPECT_EQ(pCounts->m_Active.load(), 1);

		BestClientVisualizer::SVisualizerFrame Frame;
		bool HasFrame = false;
		for(int Retry = 0; Retry < 100 && !HasFrame; ++Retry)
		{
			HasFrame = Lifecycle.Get()->PollFrame(Frame);
			if(!HasFrame)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		ASSERT_TRUE(HasFrame);
		const float CopiedRms = Frame.m_Rms;

		EXPECT_FALSE(Lifecycle.SetEnabled(false, Factory));
		EXPECT_FALSE(Lifecycle.IsEnabled());
		EXPECT_EQ(pCounts->m_Active.load(), 0);
		EXPECT_FLOAT_EQ(Frame.m_Rms, CopiedRms);
	}

	EXPECT_EQ(pCounts->m_Started.load(), 64);
	EXPECT_EQ(pCounts->m_Stopped.load(), 64);
	EXPECT_EQ(pCounts->m_MaxActive.load(), 1);
}

TEST(MusicPlayerLifecycle, DestroyingActivePipelineJoinsCaptureWorker)
{
	auto pCounts = std::make_shared<SWorkerCounts>();
	int FactoryCalls = 0;
	auto Factory = MakeFakeFactory(pCounts, FactoryCalls);
	{
		BestClientVisualizer::CVisualizerSourceLifecycle Lifecycle;
		ASSERT_TRUE(Lifecycle.SetEnabled(true, Factory));
		EXPECT_EQ(pCounts->m_Active.load(), 1);
	}

	EXPECT_EQ(pCounts->m_Active.load(), 0);
	EXPECT_EQ(pCounts->m_Started.load(), 1);
	EXPECT_EQ(pCounts->m_Stopped.load(), 1);
}

TEST(MusicPlayerMediaSession, DisappearingOnlySessionRequestsAuthoritativeClear)
{
	AmfMusicPlayerMediaSession::CSessionLifecycle Lifecycle;
	Lifecycle.SetEnabled(true);
	ASSERT_TRUE(Lifecycle.TakeRefreshRequest());
	const uint64_t Generation = Lifecycle.ReconcileSelection(101);
	ASSERT_TRUE(Lifecycle.CanPublish(Generation, 101, Lifecycle.EventRevision()));

	Lifecycle.ConfirmEmpty(true);
	EXPECT_FALSE(Lifecycle.CanPublish(Generation, 101, Lifecycle.EventRevision()));
	EXPECT_TRUE(Lifecycle.ConsumeAuthoritativeEmpty());
	EXPECT_FALSE(Lifecycle.ConsumeAuthoritativeEmpty());
}

TEST(MusicPlayerMediaSession, RemovingActiveSessionSelectsReplacementAndRejectsOldResult)
{
	AmfMusicPlayerMediaSession::CSessionLifecycle Lifecycle;
	Lifecycle.SetEnabled(true);
	Lifecycle.TakeRefreshRequest();
	const uint64_t OldGeneration = Lifecycle.ReconcileSelection(101);
	const uint64_t Revision = Lifecycle.EventRevision();

	Lifecycle.NotifyNativeChange(); // SessionsChanged, followed by a new active session.
	EXPECT_FALSE(Lifecycle.CanPublish(OldGeneration, 101, Revision));
	const uint64_t NewGeneration = Lifecycle.ReconcileSelection(202);
	EXPECT_TRUE(Lifecycle.CanPublish(NewGeneration, 202, Lifecycle.EventRevision()));
	EXPECT_FALSE(Lifecycle.CanPublish(OldGeneration, 101, Lifecycle.EventRevision()));
	EXPECT_FALSE(Lifecycle.ConsumeAuthoritativeEmpty());
}

TEST(MusicPlayerMediaSession, PauseDoesNotClearAnExistingSession)
{
	AmfMusicPlayerMediaSession::CSessionLifecycle Lifecycle;
	Lifecycle.SetEnabled(true);
	Lifecycle.TakeRefreshRequest();
	const uint64_t Generation = Lifecycle.ReconcileSelection(303);

	// PlaybackInfoChanged can refresh the snapshot, but a pause keeps the same
	// session identity; only an authoritative removal/reset clears it.
	Lifecycle.NotifyNativeChange();
	const uint64_t RefreshedGeneration = Lifecycle.ReconcileSelection(303);
	EXPECT_EQ(Generation, RefreshedGeneration);
	EXPECT_FALSE(Lifecycle.ConsumeAuthoritativeEmpty());
}

TEST(MusicPlayerMediaSession, EventInvalidatesLateArtworkAndQuickSwitchResults)
{
	AmfMusicPlayerMediaSession::CSessionLifecycle Lifecycle;
	Lifecycle.SetEnabled(true);
	Lifecycle.TakeRefreshRequest();
	const uint64_t FirstGeneration = Lifecycle.ReconcileSelection(404);
	const uint64_t FirstRevision = Lifecycle.EventRevision();

	Lifecycle.NotifyNativeChange();
	EXPECT_FALSE(Lifecycle.CanPublish(FirstGeneration, 404, FirstRevision));
	const uint64_t SecondGeneration = Lifecycle.ReconcileSelection(505);
	EXPECT_TRUE(Lifecycle.CanPublish(SecondGeneration, 505, Lifecycle.EventRevision()));
	EXPECT_FALSE(Lifecycle.CanPublish(FirstGeneration, 404, Lifecycle.EventRevision()));
}

TEST(MusicPlayerMediaSession, DisableInvalidatesCallbacksAndReenableRequestsRefresh)
{
	AmfMusicPlayerMediaSession::CSessionLifecycle Lifecycle;
	Lifecycle.SetEnabled(true);
	Lifecycle.TakeRefreshRequest();
	const uint64_t Generation = Lifecycle.ReconcileSelection(606);
	const uint64_t Revision = Lifecycle.EventRevision();

	Lifecycle.SetEnabled(false);
	Lifecycle.NotifyNativeChange();
	EXPECT_FALSE(Lifecycle.CanPublish(Generation, 606, Revision));
	EXPECT_FALSE(Lifecycle.TakeRefreshRequest());
	Lifecycle.SetEnabled(true);
	EXPECT_TRUE(Lifecycle.TakeRefreshRequest());
	EXPECT_TRUE(Lifecycle.ConsumeAuthoritativeEmpty());
}
