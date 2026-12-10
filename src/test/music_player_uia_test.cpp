#include <game/client/components/tclient/music_player/music_player_uia.h>
#include <game/client/components/tclient/music_player/media_session_lifecycle.h>

#include <base/detect.h>

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#if defined(CONF_FAMILY_WINDOWS)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace AmfMusicPlayerUia;

TEST(MusicPlayerSoundCloudUia, PositionEventsOnlySignalRealJumps)
{
	EXPECT_FALSE(IsPositionDiscontinuity(30000, 31000, 1000));
	EXPECT_FALSE(IsPositionDiscontinuity(30000, 30000, 1000));
	EXPECT_TRUE(IsPositionDiscontinuity(30000, 60000, 1000));
	EXPECT_TRUE(IsPositionDiscontinuity(60000, 20000, 1000));
	EXPECT_FALSE(IsPositionDiscontinuity(30000, 31000, 5000));
	EXPECT_TRUE(IsPositionDiscontinuity(60000, 20000, 15000));
	EXPECT_TRUE(IsPositionDiscontinuity(30000, 70000, 15000));
	EXPECT_FALSE(IsPositionDiscontinuity(30000, 45000, 15000));
}

TEST(MusicPlayerSoundCloudUia, ParsesRealTimeLabelFormatsStrictly)
{
	int64_t TimeMs = -1;
	EXPECT_TRUE(ParseTimeLabel("1:30", TimeMs));
	EXPECT_EQ(TimeMs, 90000);
	EXPECT_TRUE(ParseTimeLabel("1:02:03", TimeMs));
	EXPECT_EQ(TimeMs, 3723000);
	EXPECT_FALSE(ParseTimeLabel("1:60", TimeMs));
	EXPECT_FALSE(ParseTimeLabel("--:--", TimeMs));
	EXPECT_FALSE(ParseTimeLabel("3:20 / 4:10", TimeMs));
	EXPECT_FALSE(ParseTimeLabel("", TimeMs));
}

TEST(MusicPlayerSoundCloudUia, RestrictsRequestsToSoundCloudAndRejectsStaleResults)
{
	EXPECT_TRUE(IsSoundCloudSource("SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App"));
	EXPECT_FALSE(IsSoundCloudSource("SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify"));

	SRequest Request;
	Request.m_Id = 7;
	Request.m_SessionGeneration = 4;
	Request.m_SessionIdentity = 123;
	Request.m_TrackIdentity = "soundcloud|track-a|artist";
	Request.m_SourceAppId = "SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App";
	Request.m_Title = "track-a";
	Request.m_Artist = "artist";

	SResult Result;
	Result.m_Valid = true;
	Result.m_Id = Request.m_Id;
	Result.m_SessionGeneration = Request.m_SessionGeneration;
	Result.m_SessionIdentity = Request.m_SessionIdentity;
	Result.m_TrackIdentity = Request.m_TrackIdentity;
	Result.m_SourceAppId = Request.m_SourceAppId;
	Result.m_Title = Request.m_Title;
	Result.m_Artist = Request.m_Artist;
	Result.m_PositionMs = 90000;
	Result.m_DurationMs = 200000;
	EXPECT_TRUE(IsValidResult(Result, Request));
	++Result.m_SessionGeneration;
	EXPECT_FALSE(IsValidResult(Result, Request));
	--Result.m_SessionGeneration;
	Result.m_TrackIdentity = "soundcloud|previous-track|artist";
	EXPECT_FALSE(IsValidResult(Result, Request));
	Result.m_TrackIdentity = Request.m_TrackIdentity;
	Result.m_PositionMs = Result.m_DurationMs + 1;
	EXPECT_FALSE(IsValidResult(Result, Request));
}

#if defined(CONF_FAMILY_WINDOWS) && defined(CONF_TESTS)
namespace
{
	SRequest FixtureRequest()
	{
		SRequest Request;
		Request.m_SessionGeneration = 9;
		Request.m_SessionIdentity = 5678;
		Request.m_TrackIdentity = "soundcloud|test-track|test-artist";
		Request.m_SourceAppId = "SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App";
		Request.m_Title = "test-track";
		Request.m_Artist = "test-artist";
		return Request;
	}

	std::string ReadEnvironmentUtf8(const wchar_t *pName)
	{
		const DWORD Required = GetEnvironmentVariableW(pName, nullptr, 0);
		if(Required <= 1)
			return {};
		std::wstring Wide((size_t)Required, L'\0');
		const DWORD Length = GetEnvironmentVariableW(pName, Wide.data(), Required);
		if(Length == 0 || Length >= Required)
			return {};
		Wide.resize(Length);
		const int Utf8Length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Wide.data(), (int)Wide.size(), nullptr, 0, nullptr, nullptr);
		if(Utf8Length <= 0)
			return {};
		std::string Utf8((size_t)Utf8Length, '\0');
		if(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Wide.data(), (int)Wide.size(), Utf8.data(), Utf8Length, nullptr, nullptr) != Utf8Length)
			return {};
		return Utf8;
	}
}

TEST(MusicPlayerSoundCloudUia, WorkerStartsOnlyForRequestAndReturnsAsynchronously)
{
	CWorker Worker(CWorker::ETestMode::FIXTURE);
	EXPECT_FALSE(Worker.IsStarted());
	SRequest Request = FixtureRequest();
	const std::thread::id CallerThread = std::this_thread::get_id();
	std::thread::id CallbackThread;
	std::mutex Mutex;
	std::condition_variable Cv;
	bool Completed = false;
	const auto Completion = [&](const SResult &) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			CallbackThread = std::this_thread::get_id();
			Completed = true;
		}
		Cv.notify_one();
	};
	const uint64_t Id = Worker.Request(Request, Completion);
	ASSERT_NE(Id, 0u);
	EXPECT_TRUE(Worker.IsStarted());
	Request.m_Id = Id;
	EXPECT_EQ(Worker.Request(Request, Completion), Id); // Same event does not spawn another query.
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Completed; }));
		EXPECT_NE(CallbackThread, CallerThread);
	}
	const auto Result = Worker.TryGetResult(Id);
	ASSERT_TRUE(Result.has_value());
	EXPECT_TRUE(IsValidResult(*Result, Request)) << Result->m_Error << " id=" << Result->m_Id << "/" << Request.m_Id <<
		" generation=" << Result->m_SessionGeneration << "/" << Request.m_SessionGeneration <<
		" session=" << Result->m_SessionIdentity << "/" << Request.m_SessionIdentity <<
		" track='" << Result->m_TrackIdentity << "'/'" << Request.m_TrackIdentity << "' title='" << Result->m_Title << "'";
	EXPECT_EQ(Result->m_PositionMs, 90000);
	EXPECT_EQ(Result->m_DurationMs, 200000);
	{
		std::lock_guard<std::mutex> Lock(Mutex);
		Completed = false;
	}
	++Request.m_SyncEpoch;
	const uint64_t ResyncId = Worker.Request(Request, Completion);
	ASSERT_NE(ResyncId, 0u);
	EXPECT_NE(ResyncId, Id); // Pause/resume or seek events request a new sample without walking the tree per frame.
	Request.m_Id = ResyncId;
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Completed; }));
	}
	const auto ResyncedResult = Worker.TryGetResult(ResyncId);
	ASSERT_TRUE(ResyncedResult.has_value());
	EXPECT_TRUE(IsValidResult(*ResyncedResult, Request));
	Worker.Stop();
	EXPECT_FALSE(Worker.IsStarted());
}

TEST(MusicPlayerSoundCloudUia, HelperEventReachesExistingWorkerWithoutAnotherQuery)
{
	CWorker Worker(CWorker::ETestMode::FIXTURE_POSITION_EVENT);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	int Samples = 0, Events = 0;
	const auto Completion = [&](const SResult &Result) {
		{ std::lock_guard<std::mutex> Lock(Mutex); if(Result.m_PositionDiscontinuity) ++Events; else if(Result.m_Valid) ++Samples; }
		Cv.notify_one();
	};
	const uint64_t Id = Worker.Request(Request, Completion);
	ASSERT_NE(Id, 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Samples == 1 && Events == 1; }));
	}
	EXPECT_EQ(Worker.Request(Request, Completion), Id);
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, HelperStructureChangeRequestsOneFreshSoundCloudSample)
{
	CWorker Worker(CWorker::ETestMode::FIXTURE_STRUCTURE_EVENT);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	int Samples = 0, StructureEvents = 0;
	const auto Completion = [&](const SResult &Result) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			if(Result.m_StructureChanged) ++StructureEvents;
			else if(Result.m_Valid) ++Samples;
		}
		Cv.notify_one();
	};
	uint64_t Id = Worker.Request(Request, Completion);
	ASSERT_NE(Id, 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Samples == 1 && StructureEvents == 1; }));
	}
	Request.m_SyncEpoch++;
	Id = Worker.Request(Request, Completion);
	ASSERT_NE(Id, 0u);
	Request.m_Id = Id;
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Samples == 2 && StructureEvents == 2; }));
	}
	const auto Result = Worker.TryGetResult(Id);
	ASSERT_TRUE(Result.has_value());
	EXPECT_TRUE(IsValidResult(*Result, Request));
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, SpotifyRequestDoesNotStartTheAutomationWorker)
{
	CWorker Worker;
	SRequest Request = FixtureRequest();
	Request.m_SourceAppId = "SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify";
	EXPECT_EQ(Worker.Request(Request, {}), 0u);
	EXPECT_FALSE(Worker.IsStarted());
}

TEST(MusicPlayerSoundCloudUia, FirstMissingTimecodeRecoversWithoutAnotherEvent)
{
	CWorker Worker(CWorker::ETestMode::FIXTURE_TRANSIENT_FAILURE);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	bool Completed = false;
	const uint64_t Id = Worker.Request(Request, [&](const SResult &) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			Completed = true;
		}
		Cv.notify_one();
	});
	ASSERT_NE(Id, 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Completed; }));
	}
	Request.m_Id = Id;
	const auto Result = Worker.TryGetResult(Id);
	ASSERT_TRUE(Result.has_value());
	ASSERT_TRUE(IsValidResult(*Result, Request)) << Result->m_Error;
	EXPECT_EQ(Result->m_PositionMs, 90000);
	EXPECT_EQ(Result->m_DurationMs, 200000);
	EXPECT_EQ(Worker.Request(Request, {}), Id);
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, ExhaustedRequestCacheRecoversOnBoundedRetryEpoch)
{
	CWorker Worker(CWorker::ETestMode::FIXTURE_INITIAL_REQUEST_FAILURE);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	bool Completed = false;
	const auto Completion = [&](const SResult &) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			Completed = true;
		}
		Cv.notify_one();
	};

	const uint64_t FailedId = Worker.Request(Request, Completion);
	ASSERT_NE(FailedId, 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Completed; }));
	}
	const auto Failed = Worker.TryGetResult(FailedId);
	ASSERT_TRUE(Failed.has_value());
	EXPECT_FALSE(IsValidResult(*Failed, Request));
	EXPECT_EQ(Failed->m_Error, "fixture-initial-uia-unavailable");
	EXPECT_EQ(Worker.Request(Request, Completion), FailedId); // A duplicate tick does not cause another UIA read.

	AmfMusicPlayerMediaSession::CSoundCloudUiaFailureRetry Retry;
	EXPECT_EQ(Retry.Schedule(10000, Request.m_SessionIdentity, Request.m_SessionGeneration, Request.m_TrackIdentity), 1);
	EXPECT_FALSE(Retry.TakeDue(10999, Request.m_SessionIdentity, Request.m_SessionGeneration, Request.m_TrackIdentity));
	ASSERT_TRUE(Retry.TakeDue(11000, Request.m_SessionIdentity, Request.m_SessionGeneration, Request.m_TrackIdentity));

	{
		std::lock_guard<std::mutex> Lock(Mutex);
		Completed = false;
	}
	++Request.m_SyncEpoch;
	const uint64_t RetryId = Worker.Request(Request, Completion);
	ASSERT_NE(RetryId, 0u);
	EXPECT_NE(RetryId, FailedId);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Completed; }));
	}
	Request.m_Id = RetryId;
	const auto Recovered = Worker.TryGetResult(RetryId);
	ASSERT_TRUE(Recovered.has_value());
	ASSERT_TRUE(IsValidResult(*Recovered, Request)) << Recovered->m_Error;
	EXPECT_EQ(Recovered->m_PositionMs, 90000);
	EXPECT_EQ(Recovered->m_DurationMs, 200000);
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, WorkerStartupFailureNotifiesRetryAndRecovers)
{
	CWorker Worker(CWorker::ETestMode::FIXTURE_INITIAL_START_FAILURE);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	int CompletionCount = 0;
	const auto Completion = [&](const SResult &) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			++CompletionCount;
		}
		Cv.notify_one();
	};

	const uint64_t FailedId = Worker.Request(Request, Completion);
	ASSERT_NE(FailedId, 0u);
	{
		std::lock_guard<std::mutex> Lock(Mutex);
		ASSERT_EQ(CompletionCount, 1);
	}
	const auto Failed = Worker.TryGetResult(FailedId);
	ASSERT_TRUE(Failed.has_value());
	EXPECT_EQ(Failed->m_Error, "fixture-worker-start-failure");
	EXPECT_EQ(Worker.Request(Request, Completion), FailedId);

	AmfMusicPlayerMediaSession::CSoundCloudUiaFailureRetry Retry;
	ASSERT_EQ(Retry.Schedule(10000, Request.m_SessionIdentity, Request.m_SessionGeneration, Request.m_TrackIdentity), 1);
	ASSERT_TRUE(Retry.TakeDue(11000, Request.m_SessionIdentity, Request.m_SessionGeneration, Request.m_TrackIdentity));
	{
		std::lock_guard<std::mutex> Lock(Mutex);
		CompletionCount = 0;
	}
	++Request.m_SyncEpoch;
	const uint64_t RetryId = Worker.Request(Request, Completion);
	ASSERT_NE(RetryId, 0u);
	EXPECT_NE(RetryId, FailedId);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return CompletionCount == 1; }));
	}
	Request.m_Id = RetryId;
	const auto Recovered = Worker.TryGetResult(RetryId);
	ASSERT_TRUE(Recovered.has_value());
	ASSERT_TRUE(IsValidResult(*Recovered, Request)) << Recovered->m_Error;
	EXPECT_EQ(Recovered->m_PositionMs, 90000);
	EXPECT_EQ(Recovered->m_DurationMs, 200000);
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, ReadsLiveSoundCloudMetadataWhenOptedIn)
{
	const std::string Source = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_SOURCE");
	const std::string Title = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_TITLE");
	const std::string Artist = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_ARTIST");
	if(Source.empty() || Title.empty())
		GTEST_SKIP() << "Set AMF_UIA_LIVE_SOURCE/TITLE/ARTIST from the active SoundCloud media session to run this live smoke test";

	SRequest Request = FixtureRequest();
	Request.m_SourceAppId = Source;
	Request.m_Title = Title;
	Request.m_Artist = Artist;
	Request.m_TrackIdentity = "live-soundcloud|" + Request.m_Title + "|" + Request.m_Artist;
	CWorker Worker;
	std::mutex Mutex;
	std::condition_variable Cv;
	bool Completed = false;
	const uint64_t RequestId = Worker.Request(Request, [&](const SResult &) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			Completed = true;
		}
		Cv.notify_one();
	});
	ASSERT_NE(RequestId, 0u);
	Request.m_Id = RequestId;
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		// The isolated helper can perform three bounded 3.5s transactions plus retry backoff.
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(15), [&]() { return Completed; }));
	}
	const auto Result = Worker.TryGetResult(RequestId);
	ASSERT_TRUE(Result.has_value());
	SCOPED_TRACE(::testing::Message() << "wire_valid=" << Result->m_Valid << " id=" << Result->m_Id
		<< " generation=" << Result->m_SessionGeneration << " session=" << Result->m_SessionIdentity
		<< " track='" << Result->m_TrackIdentity << "' source='" << Result->m_SourceAppId
		<< "' title='" << Result->m_Title << "' artist='" << Result->m_Artist
		<< "' position_ms=" << Result->m_PositionMs << " duration_ms=" << Result->m_DurationMs
		<< " error='" << Result->m_Error << "'");
	ASSERT_TRUE(IsValidResult(*Result, Request)) << Result->m_Error;
	EXPECT_GT(Result->m_DurationMs, 0);
	EXPECT_GE(Result->m_PositionMs, 0);
	EXPECT_LE(Result->m_PositionMs, Result->m_DurationMs);
	RecordProperty("soundcloud_title", Result->m_Title);
	RecordProperty("position_ms", std::to_string(Result->m_PositionMs));
	RecordProperty("duration_ms", std::to_string(Result->m_DurationMs));
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, LiveExternalPositionEventsWhenOptedIn)
{
	if(ReadEnvironmentUtf8(L"AMF_UIA_LIVE_EVENT") != "1") GTEST_SKIP();
	SRequest Request = FixtureRequest();
	Request.m_SourceAppId = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_SOURCE");
	Request.m_Title = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_TITLE");
	Request.m_Artist = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_ARTIST");
	Request.m_TrackIdentity = "live|" + Request.m_Title + "|" + Request.m_Artist;
	CWorker Worker;
	std::mutex Mutex;
	std::condition_variable Cv;
	int Samples = 0, Events = 0;
	uint64_t Id = Worker.Request(Request, [&](const SResult &Result) {
		{ std::lock_guard<std::mutex> Lock(Mutex); if(Result.m_PositionDiscontinuity || Result.m_StructureChanged) ++Events; else if(Result.m_Valid) ++Samples; }
		Cv.notify_one();
	});
	ASSERT_NE(Id, 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(8), [&]() { return Samples == 1; }));
		ASSERT_FALSE(Cv.wait_for(Lock, std::chrono::seconds(3), [&]() { return Events > 0; }));
		printf("READY_FOR_EXTERNAL_SEEKS\n"); fflush(stdout);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(40), [&]() { return Events >= 2; }));
	}
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, LivePlayerViewStructureEventsWhenOptedIn)
{
	if(ReadEnvironmentUtf8(L"AMF_UIA_LIVE_STRUCTURE") != "1") GTEST_SKIP();
	SRequest Request = FixtureRequest();
	Request.m_SourceAppId = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_SOURCE");
	Request.m_Title = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_TITLE");
	Request.m_Artist = ReadEnvironmentUtf8(L"AMF_UIA_LIVE_ARTIST");
	Request.m_TrackIdentity = "live-view|" + Request.m_Title + "|" + Request.m_Artist;
	CWorker Worker;
	std::mutex Mutex;
	std::condition_variable Cv;
	int Samples = 0, StructureEvents = 0;
	const auto Completion = [&](const SResult &Result) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			if(Result.m_StructureChanged) ++StructureEvents;
			else if(Result.m_Valid) ++Samples;
		}
		Cv.notify_one();
	};
	uint64_t Id = Worker.Request(Request, Completion);
	ASSERT_NE(Id, 0u);
	Request.m_Id = Id;
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(8), [&]() { return Samples == 1; }));
		ASSERT_FALSE(Cv.wait_for(Lock, std::chrono::seconds(3), [&]() { return StructureEvents != 0; }));
	}
	printf("READY_FOR_SOUND_CLOUD_LIST_AND_BACK\n"); fflush(stdout);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(45), [&]() { return StructureEvents != 0; }));
		// Leave time for the user to return from the list to the player before
		// requesting its time labels again.
		Cv.wait_for(Lock, std::chrono::seconds(5));
	}
	Request.m_SyncEpoch++;
	Id = Worker.Request(Request, Completion);
	ASSERT_NE(Id, 0u);
	Request.m_Id = Id;
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(8), [&]() { return Samples == 2; }));
	}
	const auto Result = Worker.TryGetResult(Id);
	ASSERT_TRUE(Result.has_value());
	EXPECT_TRUE(IsValidResult(*Result, Request)) << Result->m_Error;
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, ABlockedAutomationProcessCannotBlockClientShutdown)
{
	CWorker Worker(CWorker::ETestMode::HANG);
	SRequest Request = FixtureRequest();
	const auto Start = std::chrono::steady_clock::now();
	ASSERT_NE(Worker.Request(Request, {}), 0u);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	Worker.Stop();
	const auto Elapsed = std::chrono::steady_clock::now() - Start;
	EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(Elapsed).count(), 1500);
	EXPECT_FALSE(Worker.IsStarted());
}

TEST(MusicPlayerSoundCloudUia, ABlockedAutomationRequestHasABoundedLifetime)
{
	CWorker Worker(CWorker::ETestMode::HANG);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	bool Completed = false;
	const uint64_t Id = Worker.Request(Request, [&](const SResult &) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			Completed = true;
		}
		Cv.notify_one();
	});
	ASSERT_NE(Id, 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(6), [&]() { return Completed; }));
	}
	const auto Result = Worker.TryGetResult(Id);
	ASSERT_TRUE(Result.has_value());
	EXPECT_FALSE(Result->m_Valid);
	EXPECT_NE(Result->m_Error.find("timeout"), std::string::npos) << Result->m_Error;
	Worker.Stop();
}

TEST(MusicPlayerSoundCloudUia, WorkerRecoversForNextTrackAfterAutomationTimeout)
{
	CWorker Worker(CWorker::ETestMode::HANG_FIRST_REQUEST_THEN_FIXTURE);
	SRequest Request = FixtureRequest();
	std::mutex Mutex;
	std::condition_variable Cv;
	std::vector<SResult> Results;
	const auto Completion = [&](const SResult &Result) {
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			Results.push_back(Result);
		}
		Cv.notify_one();
	};

	ASSERT_NE(Worker.Request(Request, Completion), 0u);
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(7), [&]() { return Results.size() == 1; }));
	}
	EXPECT_FALSE(Results[0].m_Valid);
	EXPECT_NE(Results[0].m_Error.find("timeout"), std::string::npos) << Results[0].m_Error;

	Request.m_Title = "test-track-b";
	Request.m_TrackIdentity = "soundcloud|test-track-b|test-artist";
	const uint64_t RecoveryId = Worker.Request(Request, Completion);
	ASSERT_NE(RecoveryId, 0u);
	Request.m_Id = RecoveryId;
	{
		std::unique_lock<std::mutex> Lock(Mutex);
		ASSERT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&]() { return Results.size() == 2; }));
	}
	EXPECT_TRUE(IsValidResult(Results[1], Request)) << Results[1].m_Error;
	EXPECT_TRUE(Worker.IsStarted());
	Worker.Stop();
	EXPECT_FALSE(Worker.IsStarted());
}
#endif
