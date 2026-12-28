#include <array>
#include <cmath>
#include <utility>
#include <vector>
#include <game/client/components/tclient/music_player/music_player_controls.h>
#include <game/client/components/tclient/music_player/music_player_lyrics.h>
#include <game/client/components/tclient/music_player/music_player_lyrics_search.h>
#include <game/client/components/tclient/music_player/music_player_layout_policy.h>

#include <gtest/gtest.h>

using namespace AmfMusicPlayerControls;

TEST(MusicPlayerControls, AndroidTouchHoldOpensOnceAndNeverBecomesATap)
{
	STouchHoldState State{true, false, true, 1'000'000'000};
	EXPECT_EQ(UpdateTouchHold(State, true, true, 1'999'000'000), ETouchHoldResult::WAITING);
	EXPECT_EQ(UpdateTouchHold(State, true, true, 2'000'000'000), ETouchHoldResult::OPEN);
	EXPECT_EQ(UpdateTouchHold(State, true, true, 2'500'000'000), ETouchHoldResult::WAITING);
	EXPECT_EQ(UpdateTouchHold(State, false, true, 2'500'000'001), ETouchHoldResult::CANCELLED);
	EXPECT_FALSE(State.m_Active);
}

TEST(MusicPlayerControls, AndroidTouchTapRequiresReleaseInsideBeforeThreshold)
{
	STouchHoldState Tap{true, false, true, 5'000'000'000};
	EXPECT_EQ(UpdateTouchHold(Tap, true, true, 5'500'000'000), ETouchHoldResult::WAITING);
	EXPECT_EQ(UpdateTouchHold(Tap, false, true, 5'600'000'000), ETouchHoldResult::SHORT_TAP);

	STouchHoldState MovedOut{true, false, true, 10'000'000'000};
	EXPECT_EQ(UpdateTouchHold(MovedOut, true, false, 10'500'000'000), ETouchHoldResult::WAITING);
	EXPECT_EQ(UpdateTouchHold(MovedOut, false, false, 10'600'000'000), ETouchHoldResult::CANCELLED);

	STouchHoldState HeldOut{true, false, true, 15'000'000'000};
	EXPECT_EQ(UpdateTouchHold(HeldOut, true, false, 16'000'000'000), ETouchHoldResult::WAITING);
	EXPECT_EQ(UpdateTouchHold(HeldOut, false, false, 16'100'000'000), ETouchHoldResult::CANCELLED);
}

TEST(MusicPlayerLyricsClock, DistinguishesPausedTimelineDriftFromPausedSeek)
{
	EXPECT_TRUE(AmfMusicLyricsClockPolicy::SnapshotAdvancedDuringPause(53000, 50000, 0, 3000));
	EXPECT_TRUE(AmfMusicLyricsClockPolicy::SnapshotAdvancedDuringPause(53150, 50000, 0, 3000));
	EXPECT_FALSE(AmfMusicLyricsClockPolicy::SnapshotAdvancedDuringPause(50000, 50000, 0, 3000));
	EXPECT_FALSE(AmfMusicLyricsClockPolicy::SnapshotAdvancedDuringPause(70000, 50000, 0, 3000));
	EXPECT_FALSE(AmfMusicLyricsClockPolicy::SnapshotAdvancedDuringPause(50010, 50000, 0, 0));
	EXPECT_TRUE(AmfMusicLyricsClockPolicy::SnapshotMatchesPausedPosition(53000, 50000, 3000));
	EXPECT_FALSE(AmfMusicLyricsClockPolicy::SnapshotMatchesPausedPosition(62000, 50000, 3000));
}

TEST(MusicPlayerLyrics, LocalTimedLyricsCanResolveWithoutArtist)
{
	EXPECT_TRUE(AmfMusicLyricsPolicy::HasResolvableTrack(true, false, true));
	EXPECT_TRUE(AmfMusicLyricsPolicy::HasResolvableTrack(true, true, false));
	EXPECT_FALSE(AmfMusicLyricsPolicy::HasResolvableTrack(true, false, false));
	EXPECT_FALSE(AmfMusicLyricsPolicy::HasResolvableTrack(false, false, true));
}

TEST(MusicPlayerControls, SoundCloudSeekRejectsOtherTracksAndInvalidBounds)
{
	const SSeekContext Context{"SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App", "Song", "Artist", 120000};
	EXPECT_TRUE(SoundCloudSeekContextMatches(Context, Context.m_SourceAppId, "Song", "Artist", 60000));
	EXPECT_FALSE(SoundCloudSeekContextMatches(Context, Context.m_SourceAppId, "Other song", "Artist", 60000));
	EXPECT_FALSE(SoundCloudSeekContextMatches(Context, Context.m_SourceAppId, "Song", "Other artist", 60000));
	EXPECT_FALSE(SoundCloudSeekContextMatches(Context, "Spotify", "Song", "Artist", 60000));
	EXPECT_FALSE(SoundCloudSeekContextMatches(Context, Context.m_SourceAppId, "Song", "Artist", 120001));
	EXPECT_FALSE(SoundCloudSeekContextMatches(Context, Context.m_SourceAppId, "Song", "Artist", -1));
}

TEST(MusicPlayerControls, SoundCloudMissingTimelineDoesNotInventPosition)
{
	const std::string Source = "SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App";
	EXPECT_FALSE(HasSoundCloudPosition(Source, 0, 0, 0, 0));
	EXPECT_TRUE(HasSoundCloudPosition(Source, 0, 120000, 0, 0));
	EXPECT_TRUE(HasSoundCloudPosition(Source, 0, 0, 90000, 0));
	EXPECT_TRUE(HasSoundCloudPosition(Source, 0, 0, 0, 100));
	EXPECT_TRUE(HasSoundCloudPosition("Spotify", 0, 0, 0, 0));
}

TEST(MusicPlayerControls, SoundCloudFallbackTimelineUsesOnlyValidProviderBounds)
{
	const std::string Source = "SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App";
	EXPECT_TRUE(IsValidSoundCloudFallbackTimeline(Source, 90000, 200000));
	EXPECT_FALSE(IsValidSoundCloudFallbackTimeline(Source, 200001, 200000));
	EXPECT_FALSE(IsValidSoundCloudFallbackTimeline(Source, -1, 200000));
	EXPECT_FALSE(IsValidSoundCloudFallbackTimeline(Source, 90000, 0));
	EXPECT_FALSE(IsValidSoundCloudFallbackTimeline("Spotify", 90000, 200000));

	const auto Range = BuildSoundCloudFallbackRange(Source, 90000, 200000, true);
	ASSERT_TRUE(Range.has_value());
	EXPECT_EQ(Range->m_StartMs, 0);
	EXPECT_EQ(Range->m_EndMs, 200000);
	EXPECT_TRUE(IsSeekable(*Range));
	EXPECT_EQ(ToAbsoluteSeekPosition(*Range, 90000), 90000);
	EXPECT_EQ(ToAbsoluteSeekPosition(*Range, 200000), 200000);
	const auto DisplayOnlyRange = BuildSoundCloudFallbackRange(Source, 90000, 200000, false);
	ASSERT_TRUE(DisplayOnlyRange.has_value());
	EXPECT_FALSE(IsSeekable(*DisplayOnlyRange));
	EXPECT_FALSE(BuildSoundCloudFallbackRange("Spotify", 90000, 200000, true).has_value());
}

TEST(MusicPlayerControls, SoundCloudFallbackSeekRejectsStaleRequestSessionAndTrack)
{
	SSeekContext Context{"SoundcloudLtd.SoundCloud-MusicAudio_2xc63xn306dnw!App", "Song", "Artist", 200000};
	Context.m_FallbackRequestId = 42;
	Context.m_FallbackSessionIdentity = 1234;
	Context.m_FallbackTrackIdentity = "soundcloud|Song|Artist|Album";
	const auto Matches = [&](uint64_t RequestId, uintptr_t SessionIdentity, std::string_view TrackIdentity, int64_t Duration) {
		return SoundCloudFallbackSeekContextMatchesCurrent(Context, Context.m_SourceAppId, "Song", "Artist", 90000,
			TrackIdentity, SessionIdentity, RequestId, Duration);
	};
	EXPECT_TRUE(Matches(42, 1234, Context.m_FallbackTrackIdentity, 200000));
	EXPECT_FALSE(Matches(41, 1234, Context.m_FallbackTrackIdentity, 200000));
	EXPECT_FALSE(Matches(42, 5678, Context.m_FallbackTrackIdentity, 200000));
	EXPECT_FALSE(Matches(42, 1234, "soundcloud|Other song|Artist|Album", 200000));
	EXPECT_FALSE(Matches(42, 1234, Context.m_FallbackTrackIdentity, 300000));
}

TEST(MusicPlayerControls, StaleSnapshotControlsDoNotDispatchWithoutProvider)
{
	struct SProvider
	{
		int m_Calls = 0;
	};
	SProvider Provider;
	auto Action = [](SProvider &pProvider) { ++pProvider.m_Calls; };

	// A previously valid snapshot can still advertise controls after provider
	// teardown. A click must not dereference a missing provider in that state.
	EXPECT_FALSE(DispatchControlIfAvailable(static_cast<SProvider *>(nullptr), true, true, Action));
	EXPECT_EQ(Provider.m_Calls, 0);
	EXPECT_FALSE(DispatchControlIfAvailable(&Provider, false, true, Action));
	EXPECT_FALSE(DispatchControlIfAvailable(&Provider, true, false, Action));
	EXPECT_EQ(Provider.m_Calls, 0);
	EXPECT_TRUE(DispatchControlIfAvailable(&Provider, true, true, Action));
	EXPECT_EQ(Provider.m_Calls, 1);
}

TEST(MusicPlayerControls, SeekUsesTimelineBoundsAndClamps)
{
	const SSeekRange Range{5000, 65000, 5000, 65000, true};
	EXPECT_TRUE(IsSeekable(Range));
	EXPECT_EQ(ToAbsoluteSeekPosition(Range, 12000), 17000);
	EXPECT_EQ(ToAbsoluteSeekPosition(Range, -1), 5000);
	EXPECT_EQ(ToAbsoluteSeekPosition(Range, 90000), 65000);
}

TEST(MusicPlayerControls, SeekHonorsCurrentMinAndMaxSeekTime)
{
	const SSeekRange Range{5000, 65000, 15000, 45000, true};
	EXPECT_TRUE(IsSeekable(Range));
	EXPECT_EQ(ClampSeekOffset(Range, 0), 10000);
	EXPECT_EQ(ToAbsoluteSeekPosition(Range, 0), 15000);
	EXPECT_EQ(ToAbsoluteSeekPosition(Range, 60000), 45000);
	EXPECT_FALSE(IsSeekable({5000, 65000, 70000, 90000, true}));
}

TEST(MusicPlayerControls, MouseTimelinePressHoldReleaseDispatchesOneSeek)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::SRect;
	struct SRecordingProvider
	{
		int m_SeekCalls = 0;
		int64_t m_PositionMs = -1;
		uint64_t m_Generation = 0;
		void Seek(int64_t PositionMs, uint64_t Generation, const SSeekContext &)
		{
			++m_SeekCalls;
			m_PositionMs = PositionMs;
			m_Generation = Generation;
		}
	};

	const SRect View{100.0f, 50.0f, 104.0f, 37.5f};
	const SRect Content{View.m_X + 1.7f, View.m_Y + 1.7f, View.m_W - 3.4f, View.m_H - 3.4f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f, 1.0f, 1.0f, 0.0f, 1.0f);
	ASSERT_TRUE(Geometry.m_ControlsFit);
	const SSeekRange Range{0, 60000, 0, 60000, true};
	SSliderDragState State;
	SRecordingProvider Provider;
	auto Frame = [&](bool Down, bool PreviousDown, float X, float Y) {
		return SSliderDragInput{
			MouseButtonPressed(Down, PreviousDown), Down, true, true, X, Y,
			Geometry.m_SeekBar.m_X, Geometry.m_SeekBar.m_W,
			Geometry.m_SeekHitbox.m_X, Geometry.m_SeekHitbox.m_Y,
			Geometry.m_SeekHitbox.m_W, Geometry.m_SeekHitbox.m_H,
			0.25f, 47};
	};

	const float HitY = Geometry.m_SeekHitbox.m_Y + Geometry.m_SeekHitbox.m_H * 0.5f;
	const auto Press = UpdateSliderDrag(State, Frame(true, false, Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W * 0.15f, HitY));
	EXPECT_EQ(Press, ESliderDragResult::STARTED);
	EXPECT_TRUE(State.m_Active);
	EXPECT_NEAR(State.m_Fraction, 0.15f, 0.001f);
	EXPECT_EQ(Provider.m_SeekCalls, 0);

	const auto MoveA = UpdateSliderDrag(State, Frame(true, true, Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W * 0.80f, HitY));
	EXPECT_EQ(MoveA, ESliderDragResult::DRAGGING);
	EXPECT_NEAR(State.m_Fraction, 0.80f, 0.001f);
	const auto MoveB = UpdateSliderDrag(State, Frame(true, true, Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W * 0.40f, HitY));
	EXPECT_EQ(MoveB, ESliderDragResult::DRAGGING);
	EXPECT_NEAR(State.m_Fraction, 0.40f, 0.001f);
	const auto MoveC = UpdateSliderDrag(State, Frame(true, true, Geometry.m_SeekBar.m_X, HitY));
	EXPECT_EQ(MoveC, ESliderDragResult::DRAGGING);
	EXPECT_FLOAT_EQ(State.m_Fraction, 0.0f);
	const auto MoveD = UpdateSliderDrag(State, Frame(true, true, Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W * 1.3f, HitY));
	EXPECT_EQ(MoveD, ESliderDragResult::DRAGGING);
	EXPECT_FLOAT_EQ(State.m_Fraction, 1.0f);
	EXPECT_EQ(Provider.m_SeekCalls, 0);

	// The captured drag still updates and clamps after the pointer leaves both
	// the visible rail and its hitbox; it commits once on release.
	const auto Release = UpdateSliderDrag(State, Frame(false, true, Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W * 1.2f, HitY + 100.0f));
	EXPECT_EQ(Release, ESliderDragResult::RELEASED);
	EXPECT_FALSE(State.m_Active);
	EXPECT_FLOAT_EQ(State.m_Fraction, 1.0f);
	const int64_t Target = ClampSeekOffset(Range, (int64_t)std::llround(Range.m_EndMs * State.m_Fraction));
	EXPECT_TRUE(DispatchSeekIfReleased(&Provider, Release, Target, State.m_Generation));
	const auto Idle = UpdateSliderDrag(State, Frame(false, false, Geometry.m_SeekBar.m_X, HitY));
	EXPECT_EQ(Idle, ESliderDragResult::IDLE);
	EXPECT_FALSE(DispatchSeekIfReleased(&Provider, Idle, Target, State.m_Generation));
	EXPECT_EQ(Provider.m_SeekCalls, 1);
	EXPECT_EQ(Provider.m_PositionMs, 60000);
	EXPECT_EQ(Provider.m_Generation, 47);
}

TEST(MusicPlayerControls, VolumeDragDispatchesEveryChangedValueDuringOneHold)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::SRect;
	struct SRecordingProvider
	{
		std::vector<float> m_vVolumes;
		std::vector<uint64_t> m_vGenerations;
		void SetSourceVolume(float Volume, uint64_t Generation)
		{
			m_vVolumes.push_back(Volume);
			m_vGenerations.push_back(Generation);
		}
	};

	const SRect View{100.0f, 50.0f, 104.0f, 37.5f};
	const SRect Content{View.m_X + 1.7f, View.m_Y + 1.7f, View.m_W - 3.4f, View.m_H - 3.4f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f, 1.0f, 1.0f, 0.0f, 1.0f);
	ASSERT_TRUE(Geometry.m_ControlsFit);

	SSliderDragState State;
	SRecordingProvider Provider;
	int LastDispatchedPercent = -1;
	const uint64_t Generation = 51;
	const float HitY = Geometry.m_VolumeHitbox.m_Y + Geometry.m_VolumeHitbox.m_H * 0.5f;
	auto Frame = [&](bool PhysicalDown, bool PreviousDown, float Fraction, bool SnapshotCanSetVolume) {
		const bool SameDragIdentity = !State.m_Active || State.m_Generation == Generation;
		const bool DragEnabled = CanContinueVolumeDrag(true, true, SnapshotCanSetVolume, true,
			State.m_Active, SameDragIdentity, Geometry.m_VolumeBar.m_W);
		// The production CUi button state can be absent/stale while the physical
		// mouse is held. Production therefore combines raw input and UI hold state.
		const bool UiDown = false;
		const bool Held = MouseButtonHeld(PhysicalDown, UiDown);
		const bool Pressed = MouseButtonPressed(UiDown, false, PhysicalDown && !PreviousDown);
		return SSliderDragInput{
			Pressed, Held, DragEnabled, true,
			Geometry.m_VolumeBar.m_X + Geometry.m_VolumeBar.m_W * Fraction, HitY,
			Geometry.m_VolumeBar.m_X, Geometry.m_VolumeBar.m_W,
			Geometry.m_VolumeHitbox.m_X, Geometry.m_VolumeHitbox.m_Y,
			Geometry.m_VolumeHitbox.m_W, Geometry.m_VolumeHitbox.m_H,
			0.5f, Generation};
	};
	auto ProcessFrame = [&](bool Down, bool PreviousDown, float Fraction, bool SnapshotCanSetVolume) {
		const auto Result = UpdateSliderDrag(State, Frame(Down, PreviousDown, Fraction, SnapshotCanSetVolume));
		DispatchSourceVolumeDuringDrag(&Provider, Result, State.m_Fraction, LastDispatchedPercent, State.m_Generation);
		return Result;
	};

	EXPECT_EQ(ProcessFrame(true, false, 0.20f, true), ESliderDragResult::STARTED);
	EXPECT_TRUE(State.m_Active);
	// A transient Windows volume readback failure after the first set must not
	// break the captured pointer gesture or drop later updates.
	EXPECT_EQ(ProcessFrame(true, true, 0.80f, false), ESliderDragResult::DRAGGING);
	EXPECT_TRUE(State.m_Active);
	EXPECT_EQ(ProcessFrame(true, true, 0.40f, false), ESliderDragResult::DRAGGING);
	EXPECT_TRUE(State.m_Active);
	EXPECT_EQ(ProcessFrame(true, true, 1.30f, false), ESliderDragResult::DRAGGING);
	EXPECT_FLOAT_EQ(State.m_Fraction, 1.0f);
	EXPECT_TRUE(State.m_Active);
	EXPECT_EQ(ProcessFrame(true, true, -0.30f, false), ESliderDragResult::DRAGGING);
	EXPECT_FLOAT_EQ(State.m_Fraction, 0.0f);
	EXPECT_TRUE(State.m_Active);
	EXPECT_EQ(ProcessFrame(true, true, 0.50f, false), ESliderDragResult::DRAGGING);
	EXPECT_NEAR(State.m_Fraction, 0.50f, 0.001f);
	EXPECT_TRUE(State.m_Active);
	EXPECT_EQ(ProcessFrame(false, true, 0.50f, false), ESliderDragResult::RELEASED);
	EXPECT_FALSE(State.m_Active);
	EXPECT_EQ(LastDispatchedPercent, -1);
	EXPECT_EQ(ProcessFrame(false, false, 0.50f, false), ESliderDragResult::IDLE);

	ASSERT_EQ(Provider.m_vVolumes.size(), 6u);
	const std::array<float, 6> aExpected{{0.20f, 0.80f, 0.40f, 1.0f, 0.0f, 0.50f}};
	for(size_t i = 0; i < aExpected.size(); ++i)
	{
		EXPECT_NEAR(Provider.m_vVolumes[i], aExpected[i], 0.001f);
		EXPECT_EQ(Provider.m_vGenerations[i], Generation);
	}
}

TEST(MusicPlayerControls, VolumeDragEndsWhenSourceIdentityChanges)
{
	EXPECT_TRUE(ShouldResetVolumeDrag(true, false, true));
	EXPECT_TRUE(ShouldResetVolumeDrag(true, true, false));
	EXPECT_FALSE(ShouldResetVolumeDrag(true, true, true));
	EXPECT_FALSE(CanContinueVolumeDrag(true, true, false, true, true, false, 100.0f));
}

TEST(MusicPlayerControls, SliderDragRejectsInvalidPressAndCancelsStaleGeneration)
{
	SSliderDragState State;
	const SSliderDragInput Outside{true, true, true, true, 5.0f, 5.0f, 10.0f, 100.0f, 10.0f, 0.0f, 100.0f, 10.0f, 0.5f, 8};
	EXPECT_EQ(UpdateSliderDrag(State, Outside), ESliderDragResult::IDLE);
	EXPECT_FALSE(State.m_Active);

	SSliderDragInput Inside = Outside;
	Inside.m_CursorX = 20.0f;
	Inside.m_CursorY = 5.0f;
	EXPECT_EQ(UpdateSliderDrag(State, Inside), ESliderDragResult::STARTED);
	SSliderDragInput Stale = Inside;
	Stale.m_Pressed = false;
	Stale.m_Generation = 9;
	EXPECT_EQ(UpdateSliderDrag(State, Stale), ESliderDragResult::CANCELLED);
	EXPECT_FALSE(State.m_Active);
}

TEST(MusicPlayerLayout, LyricsTimerFollowsTextColumnCenter)
{
	const float TabX = AmfMusicPlayerLayoutPolicy::LyricsTimerTabX(100.0f, 100.0f, 20.0f, 120.0f, 40.0f, true);
	EXPECT_FLOAT_EQ(TabX, 130.0f);
	EXPECT_FLOAT_EQ(TabX + 10.0f, 140.0f);
}

TEST(MusicPlayerLayout, NonLyricsFooterKeepsPanelCenter)
{
	const float TabX = AmfMusicPlayerLayoutPolicy::LyricsTimerTabX(100.0f, 100.0f, 20.0f, 110.0f, 10.0f, false);
	EXPECT_FLOAT_EQ(TabX, 140.0f);
	EXPECT_FLOAT_EQ(TabX + 10.0f, 150.0f);
}

TEST(MusicPlayerLayout, LyricsTimerMovesContinuouslyBetweenCenters)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	EXPECT_FLOAT_EQ(LyricsTimerTabX(100.0f, 100.0f, 20.0f, 120.0f, 40.0f, 0.0f), 140.0f);
	EXPECT_FLOAT_EQ(LyricsTimerTabX(100.0f, 100.0f, 20.0f, 120.0f, 40.0f, 0.5f), 135.0f);
	EXPECT_FLOAT_EQ(LyricsTimerTabX(100.0f, 100.0f, 20.0f, 120.0f, 40.0f, 1.0f), 130.0f);

	SAnimatedScalar Follow;
	AdvanceAnimatedScalar(Follow, 0.0f, 0.0f, 220);
	const float FirstFrame = AdvanceAnimatedScalar(Follow, 1.0f, 1.0f / 60.0f, 220);
	EXPECT_GT(FirstFrame, 0.0f);
	EXPECT_LT(FirstFrame, 1.0f);
	const float Reversed = AdvanceAnimatedScalar(Follow, 0.0f, 1.0f / 60.0f, 220);
	EXPECT_GE(Reversed, 0.0f);
	EXPECT_LE(Reversed, FirstFrame);
}

TEST(MusicPlayerLayout, LargeArtistTextDoesNotHideTransport)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	const SRect View{100.0f, 50.0f, 104.0f, FullSizeExpandedHeight(1.0f)};
	const SRect Content{101.7f, 51.7f, 100.6f, View.m_H - 3.4f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 20.2f, 1.0f, 1.0f, 0.0f, 300.0f / 1440.0f);
	EXPECT_TRUE(Geometry.m_TransportFits);
	EXPECT_TRUE(TransportGroupVisible(1.0f, false, false, Geometry.m_TransportFits));
	EXPECT_GT(Geometry.m_PlayPauseHitbox.m_H, 0.0f);
}

TEST(MusicPlayerLayout, LyricsTimerTabStaysInsideViewAtEdges)
{
	EXPECT_FLOAT_EQ(
		AmfMusicPlayerLayoutPolicy::LyricsTimerTabX(50.0f, 100.0f, 40.0f, 145.0f, 10.0f, true),
		110.0f);
	EXPECT_FLOAT_EQ(
		AmfMusicPlayerLayoutPolicy::LyricsTimerTabX(50.0f, 20.0f, 40.0f, 50.0f, 0.0f, true),
		50.0f);
}

TEST(MusicPlayerControls, MissingDurationOrCapabilityDisablesSeek)
{
	EXPECT_FALSE(IsSeekable({1000, 1000, 1000, 1000, true}));
	EXPECT_FALSE(IsSeekable({0, 10000, 0, 10000, false}));
	EXPECT_EQ(ToAbsoluteSeekPosition({0, 10000, 0, 10000, false}, 5000), 0);
}

TEST(MusicPlayerControls, MissingTimelineMetadataDoesNotDispatchSeek)
{
	struct SRecordingProvider
	{
		int m_SeekCalls = 0;
		void Seek(int64_t, uint64_t, const SSeekContext &) { ++m_SeekCalls; }
	} Provider;
	SSliderDragState State;
	const SSliderDragInput Input{true, true, false, true, 25.0f, 5.0f, 0.0f, 100.0f, 0.0f, 0.0f, 100.0f, 10.0f, 0.0f, 12};
	const auto Result = UpdateSliderDrag(State, Input);
	EXPECT_EQ(Result, ESliderDragResult::IDLE);
	EXPECT_FALSE(DispatchSeekIfReleased(&Provider, Result, 0, 12));
	EXPECT_EQ(Provider.m_SeekCalls, 0);
}

TEST(MusicPlayerControls, TimeFormattingUsesMinutesAndHours)
{
	EXPECT_EQ(FormatTime(0), "00:00");
	EXPECT_EQ(FormatTime(75400), "01:15");
	EXPECT_EQ(FormatTime(3661000), "1:01:01");
}

TEST(MusicPlayerControls, UnavailableVolumeDoesNotRenderPlaceholderAndValuesClamp)
{
	EXPECT_TRUE(FormatVolumePercent(false, 0.5f).empty());
	EXPECT_EQ(FormatVolumePercent(true, 0.537f), "54%");
	EXPECT_EQ(FormatVolumePercent(true, 1.5f), "100%");
	EXPECT_EQ(FormatVolumePercent(true, -0.5f), "0%");
}

TEST(MusicPlayerControls, TimelineInterpolationPausesAndClampsWithoutProviderPolling)
{
	EXPECT_EQ(InterpolatedPositionMs(42000, 5000, false, 180000), 42000);
	EXPECT_EQ(InterpolatedPositionMs(42000, 5000, true, 180000), 47000);
	EXPECT_EQ(InterpolatedPositionMs(179000, 5000, true, 180000), 180000);
	EXPECT_EQ(InterpolatedPositionMs(0, -10, true, 0), 0);
}

TEST(MusicPlayerControls, PausePredictionFreezesTimelineAndLyricsThenRecoversIfUnconfirmed)
{
	SPlaybackPausePrediction Prediction;
	BeginPlaybackPausePrediction(Prediction, 42000, 1000, 7, "soundcloud|track-a");

	const auto FrozenPosition = PlaybackPausePredictionPositionMs(Prediction, 1999, 1000, 7, "soundcloud|track-a");
	ASSERT_TRUE(FrozenPosition.has_value());
	EXPECT_EQ(*FrozenPosition, 42000);
	EXPECT_FALSE(PlaybackPausePredictionPositionMs(Prediction, 2000, 1000, 7, "soundcloud|track-a").has_value());
	EXPECT_FALSE(PlaybackPausePredictionPositionMs(Prediction, 1500, 1000, 8, "soundcloud|track-a").has_value());
	EXPECT_FALSE(PlaybackPausePredictionPositionMs(Prediction, 1500, 1000, 7, "soundcloud|track-b").has_value());

	// A stale provider position after pause confirmation must not move the shared
	// Timeline/Lyrics clock backwards; an unconfirmed command resumes locally.
	EXPECT_EQ(PlaybackPositionOnPause(41400, *FrozenPosition, true), 42000);
	EXPECT_TRUE(ShouldPreserveLocalPositionOnPause(true, true, true, true, true));
	EXPECT_FALSE(ShouldPreserveLocalPositionOnPause(true, true, false, true, true));
	EXPECT_TRUE(IsStaleResumePosition(true, true, true, true, 41400, 42000, false));
	EXPECT_FALSE(IsStaleResumePosition(true, true, true, true, 41400, 42000, true));
	EXPECT_FALSE(IsStaleResumePosition(true, true, false, true, 41400, 42000, false));
	EXPECT_EQ(InterpolatedPositionMs(42000, 1400, true, 180000), 43400);
}

TEST(MusicPlayerControls, LyricsFallbackRemovesOnlyExplicitVideoLabels)
{
	EXPECT_EQ(AmfLyricsSearch::RemoveOfficialSuffix("Песня (Official Music Video)"), "Песня");
	EXPECT_EQ(AmfLyricsSearch::RemoveOfficialSuffix("Song [OFFICIAL AUDIO]"), "Song");
	EXPECT_EQ(AmfLyricsSearch::RemoveOfficialSuffix("Song (Live)"), "Song (Live)");
	EXPECT_EQ(AmfLyricsSearch::RemoveOfficialSuffix("Song (Remix)"), "Song (Remix)");
	EXPECT_EQ(AmfLyricsSearch::RemoveOfficialSuffix("Song (Slowed) (Official Video)"), "Song (Slowed)");
	EXPECT_EQ(AmfLyricsSearch::RemoveOfficialSuffix("Official Video"), "Official Video");
}

TEST(MusicPlayerControls, SoundCloudSampleAgeFeedsTheSameLocalPlaybackClock)
{
	EXPECT_EQ(InterpolatedPositionMs(90000, 1300, true, 200000), 91300);
	EXPECT_EQ(InterpolatedPositionMs(90000, 1300, false, 200000), 90000);
	EXPECT_EQ(InterpolatedPositionMs(199000, 1300, true, 200000), 200000);
}

TEST(MusicPlayerControls, SoundCloudDiscontinuityDetectionIgnoresNormalTicksAndFindsBothSeekDirections)
{
	EXPECT_FALSE(IsSoundCloudTimelineDiscontinuity(90000, 91000, 1000, true, 200000));
	EXPECT_FALSE(IsSoundCloudTimelineDiscontinuity(90000, 90000, 5000, false, 200000));
	EXPECT_TRUE(IsSoundCloudTimelineDiscontinuity(90000, 88000, 1000, true, 200000));
	EXPECT_TRUE(IsSoundCloudTimelineDiscontinuity(90000, 150000, 1000, true, 200000));
	EXPECT_TRUE(IsSoundCloudTimelineDiscontinuity(90000, 20000, 1000, true, 200000));
}

TEST(MusicPlayerControls, SoundCloudSeekIgnoresStaleSamplesUntilLocalTargetIsConfirmed)
{
	EXPECT_TRUE(ShouldIgnoreSoundCloudSampleDuringSeek(true, true, false, 90000, 20000, 1800));
	EXPECT_FALSE(ShouldIgnoreSoundCloudSampleDuringSeek(true, true, false, 21000, 20000, 1800));
	EXPECT_FALSE(ShouldIgnoreSoundCloudSampleDuringSeek(true, true, true, 90000, 20000, 1800));
	EXPECT_FALSE(ShouldIgnoreSoundCloudSampleDuringSeek(false, false, false, 90000, 20000, 1800));
}

TEST(MusicPlayerControls, SoundCloudIgnoresPreSeekUiAutomationReplies)
{
	EXPECT_FALSE(SoundCloudSampleIsAfterSeek(true, true, 12, 12));
	EXPECT_FALSE(SoundCloudSampleIsAfterSeek(true, false, 13, 12));
	EXPECT_TRUE(SoundCloudSampleIsAfterSeek(true, true, 13, 12));
	EXPECT_TRUE(SoundCloudSampleIsAfterSeek(false, false, 0, 0));
}

TEST(MusicPlayerControls, SoundCloudRejectsOldPositionEvenInPostSeekSyncEpoch)
{
	EXPECT_TRUE(SoundCloudSampleMatchesPreSeekClock(93000, 90000, 3000, true, 240000, 1800));
	EXPECT_TRUE(SoundCloudSampleMatchesPreSeekClock(90000, 90000, 3000, false, 240000, 1800));
	EXPECT_FALSE(SoundCloudSampleMatchesPreSeekClock(150000, 90000, 3000, true, 240000, 1800));
	EXPECT_TRUE(ShouldIgnoreSoundCloudSampleDuringSeek(true, true, false, 93000, 20000, 1800));
}

TEST(MusicPlayerControls, SoundCloudTimelineCorrectionMatchesSpotifyMonotonicSmoothing)
{
	EXPECT_EQ(SoundCloudTimelineCorrectionMs(-900), 0);
	EXPECT_EQ(SoundCloudTimelineCorrectionMs(40), 40);
	EXPECT_EQ(SoundCloudTimelineCorrectionMs(500), 120);
}

TEST(MusicPlayerControls, SoundCloudFallbackRefreshIdentityDoesNotResyncEveryFrame)
{
	EXPECT_TRUE(IsFreshTimelineSample(true, 10, 9, 0, 0));
	EXPECT_FALSE(IsFreshTimelineSample(true, 10, 10, 0, 0));
	EXPECT_FALSE(IsFreshTimelineSample(true, 9, 10, 0, 0));
	EXPECT_FALSE(IsFreshTimelineSample(true, 0, 0, 0, 0));
	EXPECT_FALSE(IsFreshTimelineSample(false, 0, 0, 100, 100));
	EXPECT_FALSE(IsFreshTimelineSample(false, 100, 0, 100, 100));
	EXPECT_TRUE(IsFreshTimelineSample(false, 100, 101, 102, 101));
}

TEST(MusicPlayerControls, MprisClockWaitsForPositionAdvanceAfterStartOrResume)
{
	EXPECT_FALSE(ShouldConfirmMprisPlaybackPosition(true, true, false, 42000, 0, false));
	EXPECT_FALSE(ShouldConfirmMprisPlaybackPosition(true, false, false, 42000, 42000, false));
	EXPECT_FALSE(ShouldConfirmMprisPlaybackPosition(true, false, false, 41400, 42000, false));
	EXPECT_TRUE(ShouldConfirmMprisPlaybackPosition(true, false, false, 42050, 42000, false));
	EXPECT_TRUE(ShouldConfirmMprisPlaybackPosition(true, false, false, 42000, 42000, true));
	EXPECT_TRUE(ShouldConfirmMprisPlaybackPosition(true, false, true, 1000, 42000, false));
	EXPECT_TRUE(ShouldConfirmMprisPlaybackPosition(false, true, false, 0, 0, false));
}

TEST(MusicPlayerControls, TimelineEventsAreCoalescedWithoutPeriodicResync)
{
	EXPECT_TRUE(AllowTimelineEventResync(10000, 0, 1000));
	EXPECT_FALSE(AllowTimelineEventResync(10500, 10000, 1000));
	EXPECT_TRUE(AllowTimelineEventResync(11000, 10000, 1000));
	EXPECT_TRUE(AllowTimelineEventResync(100, 500, 1000)); // Monotonic source reset.
}

TEST(MusicPlayerControls, VolumeMatchRequiresExactIdentity)
{
	const std::vector<SAudioSessionIdentity> Sessions{{"", "", "C:/Apps/Spotify/Spotify.exe"}};
	EXPECT_EQ(FindUniqueAudioSession("SpotifyDesktop", "c:\\apps\\spotify\\spotify.exe", Sessions), 0);
	EXPECT_FALSE(FindUniqueAudioSession("OtherApp", "C:\\Apps\\Other.exe", Sessions));
	EXPECT_FALSE(FindUniqueAudioSession("", "C:\\Apps\\Spotify\\Spotify.exe", Sessions));
}

TEST(MusicPlayerControls, DesktopExecutableAumidMatchesUniqueWasapiSession)
{
	const std::vector<SAudioSessionIdentity> Sessions{
		{"", "", "C:\\Users\\Player\\AppData\\Roaming\\Spotify\\Spotify.exe"},
		{"", "", "C:/Games/DDNet/DDNet.exe"},
	};
	EXPECT_EQ(FindUniqueAudioSession("Spotify.exe", "", Sessions), 0);
	EXPECT_FALSE(FindUniqueAudioSession("Spotify.exe", "", {
		{"", "", "C:\\Spotify\\Spotify.exe"},
		{"", "", "D:\\Spotify\\Spotify.exe"},
	}));
	EXPECT_FALSE(FindUniqueAudioSession("Spotify!Other.exe", "", Sessions));
}

TEST(MusicPlayerControls, MultipleMatchingAudioSessionsAreAmbiguous)
{
	const std::vector<SAudioSessionIdentity> Sessions{
		{"", "", "C:\\Browser\\browser.exe"},
		{"", "", "c:/browser/BROWSER.exe"},
	};
	EXPECT_FALSE(FindUniqueAudioSession("BrowserApp", "C:\\Browser\\browser.exe", Sessions));
}

TEST(MusicPlayerControls, PackagedAppsMatchTheirExactFamily)
{
	const std::vector<SAudioSessionIdentity> Sessions{
		{"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify", "SpotifyAB.SpotifyMusic_zpdnekdrzrea0", ""},
		{"", "OtherPackage_123", ""},
	};
	EXPECT_EQ(FindUniqueAudioSession("SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify", "", Sessions), 0);
	EXPECT_FALSE(FindUniqueAudioSession("SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Other", "", {{"", "SpotifyAB.SpotifyMusic_zpdnekdrzrea0", ""}}));
}

TEST(MusicPlayerLayout, FullSizeControlsDoNotOverlapAcrossWindowShapes)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::FullSizeExpandedHeight;
	using AmfMusicPlayerLayoutPolicy::RectanglesOverlap;
	using AmfMusicPlayerLayoutPolicy::SRect;
	const std::array<std::pair<float, float>, 3> aResolutions{{{1920.0f, 1080.0f}, {2560.0f, 1440.0f}, {1920.0f, 1440.0f}}};
	const std::array<float, 3> aScales{{0.85f, 1.0f, 1.2f}};
	for(const auto &[WindowW, WindowH] : aResolutions)
	{
		const float CanvasH = 300.0f;
		const float CanvasW = CanvasH * WindowW / WindowH;
		const float WidthScale = CanvasW / 500.0f;
		for(const float Scale : aScales)
		{
			const float ExpandedHeight = FullSizeExpandedHeight(Scale);
			const float ViewW = 104.0f * Scale * WidthScale;
			const SRect View{(CanvasW - ViewW) * 0.5f, 100.0f, ViewW, ExpandedHeight};
			const SRect Content{View.m_X + 1.7f * Scale, View.m_Y + 1.7f * Scale, View.m_W - 3.4f * Scale, View.m_H - 3.4f * Scale};
			const float ArtistBottom = View.m_Y + 16.55f * Scale;
			const std::array<float, 2> aControlsYOffsets{{0.0f, 0.75f * Scale}};
			for(const float ControlsYOffset : aControlsYOffsets)
			{
				SCOPED_TRACE(testing::Message() << "resolution=" << WindowW << 'x' << WindowH << " scale=" << Scale << " controls_y=" << ControlsYOffset);
				const auto Geometry = ComputeFullSizeControlGeometry(View, Content, ArtistBottom,
					Scale, WidthScale, ControlsYOffset, CanvasH / WindowH);
				ASSERT_TRUE(Geometry.m_ControlsFit);
				EXPECT_TRUE(Geometry.m_TransportFits);
				EXPECT_TRUE(Geometry.m_SeekFits);
				EXPECT_TRUE(Geometry.m_VolumeFits);
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_PreviousHitbox, Geometry.m_PlayPauseHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_PlayPauseHitbox, Geometry.m_NextHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_PreviousHitbox, Geometry.m_CurrentTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_PreviousHitbox, Geometry.m_TotalTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_PlayPauseHitbox, Geometry.m_CurrentTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_PlayPauseHitbox, Geometry.m_TotalTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_NextHitbox, Geometry.m_CurrentTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_NextHitbox, Geometry.m_TotalTime));
				EXPECT_GE(Geometry.m_PreviousHitbox.m_Y, ArtistBottom + 0.1f * Scale - 0.001f);
				EXPECT_GE(Geometry.m_PlayPauseHitbox.m_Y, ArtistBottom + 0.1f * Scale - 0.001f);
				EXPECT_LE(Geometry.m_PreviousHitbox.m_Y + Geometry.m_PreviousHitbox.m_H, Geometry.m_CurrentTime.m_Y - 0.1f * Scale + 0.001f);
				EXPECT_LE(Geometry.m_PlayPauseHitbox.m_Y + Geometry.m_PlayPauseHitbox.m_H, Geometry.m_CurrentTime.m_Y - 0.1f * Scale + 0.001f);
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_SeekHitbox, Geometry.m_PreviousHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_SeekHitbox, Geometry.m_PlayPauseHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_SeekHitbox, Geometry.m_NextHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_SeekHitbox, Geometry.m_CurrentTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_SeekHitbox, Geometry.m_TotalTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_MuteHitbox, Geometry.m_VolumeHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_MuteHitbox, Geometry.m_PreviousHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_MuteHitbox, Geometry.m_PlayPauseHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_MuteHitbox, Geometry.m_NextHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeHitbox, Geometry.m_PreviousHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeHitbox, Geometry.m_PlayPauseHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeHitbox, Geometry.m_NextHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeValue, Geometry.m_VolumeHitbox));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeValue, Geometry.m_CurrentTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeValue, Geometry.m_TotalTime));
				EXPECT_FALSE(RectanglesOverlap(Geometry.m_VolumeHitbox, Geometry.m_SeekHitbox));
				EXPECT_GE(Geometry.m_VolumeHitbox.m_Y, ArtistBottom);
				EXPECT_LE(Geometry.m_VolumeHitbox.m_Y + Geometry.m_VolumeHitbox.m_H, Geometry.m_CurrentTime.m_Y);
				const float TransportCenterY = (std::min({Geometry.m_Previous.m_Y, Geometry.m_PlayPause.m_Y, Geometry.m_Next.m_Y}) +
					std::max({Geometry.m_Previous.m_Y + Geometry.m_Previous.m_H,
						Geometry.m_PlayPause.m_Y + Geometry.m_PlayPause.m_H,
						Geometry.m_Next.m_Y + Geometry.m_Next.m_H})) * 0.5f;
				EXPECT_NEAR(Geometry.m_Mute.m_Y + Geometry.m_Mute.m_H * 0.5f, TransportCenterY, 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeBar.m_Y + Geometry.m_VolumeBar.m_H * 0.5f, TransportCenterY, 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeValue.m_Y + Geometry.m_VolumeValue.m_H * 0.5f, TransportCenterY, 0.001f);
				EXPECT_NEAR(Geometry.m_Mute.m_X - View.m_X, View.m_W * ((224.0f - 15.0f) / 310.0f), 0.001f);
				EXPECT_NEAR(Geometry.m_Mute.m_W, View.m_W * (9.0f / 310.0f), 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeBar.m_X - View.m_X, View.m_W * ((239.0f - 15.0f) / 310.0f), 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeBar.m_W, View.m_W * (49.0f / 310.0f), 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeValue.m_X + Geometry.m_VolumeValue.m_W * 0.5f - View.m_X,
					View.m_W * ((309.0f - 15.0f) / 310.0f), 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeValue.m_X - (Geometry.m_VolumeBar.m_X + Geometry.m_VolumeBar.m_W),
					View.m_W * (9.0f / 310.0f), 0.001f);
				EXPECT_NEAR(View.m_Y + View.m_H - (Geometry.m_CurrentTime.m_Y + Geometry.m_CurrentTime.m_H), 2.8f * Scale, 0.001f);
				EXPECT_LE(Geometry.m_SeekHitbox.m_X, Geometry.m_SeekBar.m_X);
				EXPECT_LE(Geometry.m_SeekHitbox.m_X + Geometry.m_SeekHitbox.m_W, View.m_X + View.m_W);
				EXPECT_LE(Geometry.m_VolumeValue.m_X + Geometry.m_VolumeValue.m_W, View.m_X + View.m_W);
				EXPECT_GE(Geometry.m_VolumeValue.m_X, View.m_X + View.m_W * ((309.0f - 15.0f - 12.0f) / 310.0f) - 0.001f);
				EXPECT_LE(Geometry.m_VolumeValue.m_X + Geometry.m_VolumeValue.m_W,
					View.m_X + View.m_W - View.m_W * (4.0f / 310.0f) + 0.001f);
				EXPECT_NEAR(Geometry.m_SeekBar.m_X - View.m_X, View.m_W * (15.0f / 310.0f), 0.001f);
				EXPECT_NEAR(View.m_X + View.m_W - (Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W), View.m_W * (15.0f / 310.0f), 0.001f);
				EXPECT_GE(Geometry.m_SeekBar.m_W, View.m_W * 0.9f);
				EXPECT_NEAR(Geometry.m_SeekBar.m_X + Geometry.m_SeekBar.m_W * 0.5f - View.m_X,
					View.m_W * (155.0f / 310.0f), 0.001f);
				EXPECT_NEAR(Geometry.m_SeekBar.m_Y - View.m_Y, View.m_H * (72.5f / 97.0f), 0.001f);
				const float SeekToTimeGap = Geometry.m_CurrentTime.m_Y - (Geometry.m_SeekBar.m_Y + Geometry.m_SeekBar.m_H);
				EXPECT_GT(SeekToTimeGap, 2.0f * Scale);
				EXPECT_LT(SeekToTimeGap, 3.0f * Scale);
				EXPECT_NEAR(Geometry.m_SeekBar.m_H, std::max(CanvasH / WindowH, View.m_H * (4.0f / 97.0f)), 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeBar.m_H, std::max(CanvasH / WindowH, View.m_H * (4.0f / 97.0f)), 0.001f);
				EXPECT_GE(Geometry.m_VolumeHitbox.m_H, 4.1f * Scale - 0.001f);
				EXPECT_NEAR(Geometry.m_VolumeValue.m_W, View.m_W * (24.0f / 310.0f), 0.001f);
			}
		}
}

}

TEST(MusicPlayerLayout, ProductionExpandedHeightEnablesActualRenderPredicates)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::FullSizeGroupVisible;
	using AmfMusicPlayerLayoutPolicy::MaximumExpandedPanelHeight;
	using AmfMusicPlayerLayoutPolicy::SRect;
	using AmfMusicPlayerLayoutPolicy::TransportGroupVisible;
	const float Scale = 1.0f;
	const float CanvasH = 300.0f;
	const float CanvasW = CanvasH * 1920.0f / 1080.0f;
	const float WidthScale = CanvasW / 500.0f;
	const float ViewW = 104.0f * Scale * WidthScale;
	const SRect View{(CanvasW - ViewW) * 0.5f, 100.0f, ViewW, MaximumExpandedPanelHeight(Scale, 1.1f)};
	const SRect Content{View.m_X + 1.7f, View.m_Y + 1.7f, View.m_W - 3.4f, View.m_H - 3.4f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f, Scale, WidthScale, 0.0f, CanvasH / 1080.0f);
	ASSERT_TRUE(Geometry.m_TransportFits);
	ASSERT_TRUE(Geometry.m_SeekFits);
	ASSERT_TRUE(Geometry.m_VolumeFits);
	EXPECT_TRUE(TransportGroupVisible(1.0f, false, false, Geometry.m_TransportFits));
	EXPECT_TRUE(FullSizeGroupVisible(1.0f, Geometry.m_SeekFits, true));
	EXPECT_TRUE(FullSizeGroupVisible(1.0f, Geometry.m_VolumeFits, true));
}

TEST(MusicPlayerLayout, MiniHoverContainsBodyAndVisibleTimerTabOnly)
{
	using AmfMusicPlayerLayoutPolicy::PointInsideBodyOrFooter;
	using AmfMusicPlayerLayoutPolicy::SRect;
	const SRect Body{10.0f, 10.0f, 100.0f, 30.0f};
	const SRect Footer{40.0f, 40.0f, 40.0f, 10.0f};
	EXPECT_TRUE(PointInsideBodyOrFooter(Body, Footer, true, 11.0f, 11.0f));
	EXPECT_TRUE(PointInsideBodyOrFooter(Body, Footer, true, 50.0f, 45.0f));
	EXPECT_FALSE(PointInsideBodyOrFooter(Body, Footer, true, 30.0f, 45.0f));
	EXPECT_FALSE(PointInsideBodyOrFooter(Body, Footer, true, 90.0f, 45.0f));
	EXPECT_FALSE(PointInsideBodyOrFooter(Body, Footer, false, 50.0f, 45.0f));
}

TEST(MusicPlayerLayout, InvalidTimelineGeometryDoesNotHideOtherFullSizeGroups)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::FullSizeGroupVisible;
	using AmfMusicPlayerLayoutPolicy::FullSizeExpandedHeight;
	using AmfMusicPlayerLayoutPolicy::SRect;
	using AmfMusicPlayerLayoutPolicy::TransportGroupVisible;
	const float Scale = 1.0f;
	const SRect View{100.0f, 50.0f, 104.0f, FullSizeExpandedHeight(Scale)};
	const SRect Content{View.m_X + 1.7f, View.m_Y + View.m_H - 0.5f, View.m_W - 3.4f, 0.1f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f, Scale, 1.0f, 0.0f, 1.0f);
	EXPECT_FALSE(Geometry.m_SeekFits);
	EXPECT_TRUE(Geometry.m_TransportFits);
	EXPECT_TRUE(Geometry.m_VolumeFits);
	EXPECT_FALSE(Geometry.m_ControlsFit);
	EXPECT_FALSE(FullSizeGroupVisible(1.0f, Geometry.m_SeekFits, true));
	EXPECT_TRUE(FullSizeGroupVisible(1.0f, Geometry.m_VolumeFits, true));
	EXPECT_TRUE(TransportGroupVisible(1.0f, false, false, Geometry.m_TransportFits));
}

TEST(MusicPlayerLayout, InvalidVolumeGeometryDoesNotHideTransportOrTimeline)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::FullSizeGroupVisible;
	using AmfMusicPlayerLayoutPolicy::FullSizeExpandedHeight;
	using AmfMusicPlayerLayoutPolicy::SRect;
	using AmfMusicPlayerLayoutPolicy::TransportGroupVisible;
	const float Scale = 1.0f;
	const SRect View{100.0f, 50.0f, 30.0f, FullSizeExpandedHeight(Scale)};
	const SRect Content{View.m_X + 1.7f, View.m_Y + 1.7f, View.m_W - 3.4f, View.m_H - 3.4f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f, Scale, 1.0f, 0.0f, 1.0f);
	EXPECT_FALSE(Geometry.m_VolumeFits);
	EXPECT_TRUE(Geometry.m_TransportFits);
	EXPECT_TRUE(Geometry.m_SeekFits);
	EXPECT_FALSE(Geometry.m_ControlsFit);
	EXPECT_FALSE(FullSizeGroupVisible(1.0f, Geometry.m_VolumeFits, true));
	EXPECT_TRUE(FullSizeGroupVisible(1.0f, Geometry.m_SeekFits, true));
	EXPECT_TRUE(TransportGroupVisible(1.0f, false, false, Geometry.m_TransportFits));
}

TEST(MusicPlayerLayout, FullSizeControlsStayHiddenUntilExpandedGeometryFits)
{
	using AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry;
	using AmfMusicPlayerLayoutPolicy::SRect;
	const SRect View{100.0f, 50.0f, 104.0f, 25.0f};
	const SRect Content{View.m_X + 1.7f, View.m_Y + 1.7f, View.m_W - 3.4f, View.m_H - 3.4f};
	const auto Geometry = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f, 1.0f, 1.0f, 0.0f, 1.0f);
	EXPECT_FALSE(Geometry.m_ControlsFit);
}

TEST(MusicPlayerLayout, CenterRemainsFixedAcrossContentStyleAndExpansion)
{
	for(const float CanvasWidth : {400.0f, 533.333f, 711.111f})
	{
		for(const float CenterX : {0.0f, CanvasWidth * 0.5f, CanvasWidth})
		{
			for(const float CenterY : {25.75f, 300.0f, 590.0f})
			{
				for(const float CompactWidth : {30.0f, 104.0f, 250.0f})
				{
					for(const float CompactHeight : {10.0f, 18.0f, 25.0f})
					{
						for(const float Footer : {0.0f, 9.0f, 18.0f})
						{
							for(const float Height : {CompactHeight, 35.5f, 60.0f})
							{
								auto Rect = AmfMusicPlayerLayoutPolicy::CenteredRect(CenterX, CenterY, CompactWidth, Height, Footer);
								EXPECT_NEAR(Rect.m_X + Rect.m_W * 0.5f, CenterX, 0.0001f);
								EXPECT_NEAR(Rect.m_Y + (Rect.m_H + Footer) * 0.5f, CenterY, 0.0001f);
								AmfMusicPlayerLayoutPolicy::SnapCenteredRectXToPixelGrid(CanvasWidth / 1920.0f, CenterX, Rect.m_X, Rect.m_W);
								EXPECT_NEAR(Rect.m_X + Rect.m_W * 0.5f, CenterX, 0.0001f);
							}
						}
					}
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, HoverExpansionAndCollapseKeepTopAndHorizontalCenterFixed)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	constexpr float CenterX = 266.0f;
	constexpr float TopY = 106.0f;
	constexpr float CompactWidth = 112.0f;
	constexpr float CompactHeight = 18.0f;
	for(const float Progress : {0.0f, 0.1f, 0.35f, 0.7f, 1.0f, 0.7f, 0.35f, 0.1f, 0.0f})
	{
		const float Height = mix(CompactHeight, 45.0f, Progress);
		const float Width = mix(CompactWidth, 205.0f, Progress);
		SRect Rect = TopAnchoredRect(CenterX, TopY, Width, Height);
		SnapCenteredRectXToPixelGrid(0.5f, CenterX, Rect.m_X, Rect.m_W);
		EXPECT_NEAR(Rect.m_X + Rect.m_W * 0.5f, CenterX, 0.0001f);
		EXPECT_FLOAT_EQ(Rect.m_Y, TopY);
	}
}

TEST(MusicPlayerLayout, HoverTopAndHorizontalCenterRemainFixedForBothStylesAndSmoothHudSettings)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	for(const bool MiniMode : {false, true})
	{
		for(const bool NewStyle : {false, true})
		{
			for(const bool SmoothHud : {false, true})
			{
				(void)SmoothHud; // Player geometry uses its local transition in either HUD mode.
				const float CompactHeight = MiniMode ? (NewStyle ? 24.0f : 10.0f) : (NewStyle ? 25.0f : 15.5f);
				const float ExpandedHeight = MaximumExpandedPanelHeight(1.0f, 1.1f);
				constexpr float TopY = 131.0f;
				for(const float Progress : {0.0f, 0.08f, 0.25f, 0.5f, 0.86f, 1.0f, 0.6f, 0.2f, 0.0f})
				{
					const float CurrentHeight = mix(CompactHeight, ExpandedHeight, Progress);
					const float CurrentWidth = mix(NewStyle ? 138.0f : 112.0f, 205.0f, Progress);
					const SRect Current = TopAnchoredRect(260.0f, TopY, CurrentWidth, CurrentHeight);
					EXPECT_NEAR(Current.m_X + Current.m_W * 0.5f, 260.0f, 0.0001f);
					EXPECT_FLOAT_EQ(Current.m_Y, TopY);
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, LyricsRowTransitionsKeepTheCompletePanelCentered)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	for(const bool MiniMode : {false, true})
	{
		for(const bool NewStyle : {false, true})
		{
			for(const bool SmoothHud : {false, true})
			{
				(void)SmoothHud;
				SAnimatedScalar Rows;
				SAnimatedScalar Footer;
				AdvanceAnimatedScalar(Rows, 0.0f, 0.0f, 220);
				AdvanceAnimatedScalar(Footer, 0.0f, 0.0f, 220);
				for(const float TargetRows : {0.0f, 1.0f, 2.0f, 0.0f})
				{
					for(int Frame = 0; Frame < 24; ++Frame)
					{
						const float CurrentRows = AdvanceAnimatedScalar(Rows, TargetRows, 1.0f / 60.0f, 220);
						const float CurrentFooter = AdvanceAnimatedScalar(Footer, TargetRows > 0.0f ? 8.0f : 0.0f, 1.0f / 60.0f, 220);
						const float LyricsHeight = NewStyle ? CurrentRows * 6.2f : 0.0f;
						const float Width = (MiniMode ? 112.0f : 164.0f) + CurrentRows * 18.0f;
						const float Height = (MiniMode ? 10.0f : 15.5f) + LyricsHeight;
						const SRect Panel = CenteredRect(260.0f, 140.0f, Width, Height, CurrentFooter);
						EXPECT_NEAR(Panel.m_X + Panel.m_W * 0.5f, 260.0f, 0.0001f);
						EXPECT_NEAR(Panel.m_Y + (Panel.m_H + CurrentFooter) * 0.5f, 140.0f, 0.0001f);
						const float ExpandedHeight = MaximumExpandedPanelHeight(1.0f, 1.1f);
						for(const float ExpandT : {0.0f, 0.2f, 0.5f, 0.8f, 1.0f})
						{
							const float ExpandedWidth = mix(Width, Width + 24.0f, ExpandT);
							const float AnimatedHeight = mix(Height, ExpandedHeight, ExpandT);
							const SRect AnimatedPanel = CenteredRect(260.0f, 140.0f, ExpandedWidth, AnimatedHeight, CurrentFooter);
							EXPECT_NEAR(AnimatedPanel.m_X + AnimatedPanel.m_W * 0.5f, 260.0f, 0.0001f);
							EXPECT_NEAR(AnimatedPanel.m_Y + (AnimatedPanel.m_H + CurrentFooter) * 0.5f, 140.0f, 0.0001f);
						}
					}
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, LyricsResizeAndQuickHoverReversalKeepTopAndHorizontalCenterFixed)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	constexpr float AnchorX = 260.0f;
	constexpr float TopY = 130.0f;
	for(const bool MiniMode : {false, true})
	{
		for(const bool NewStyle : {false, true})
		{
			for(const bool SmoothHud : {false, true})
			{
				(void)SmoothHud;
				SAnimatedScalar Expand;
				SAnimatedScalar Rows;
				SAnimatedScalar Footer;
				AdvanceAnimatedScalar(Expand, 0.0f, 0.0f, 220);
				AdvanceAnimatedScalar(Rows, 0.0f, 0.0f, 220);
				AdvanceAnimatedScalar(Footer, 0.0f, 0.0f, 220);
				float PreviousBottom = -1.0f;
				const auto CheckFrame = [&](float ExpandTarget, float RowsTarget, int Frames) {
					for(int Frame = 0; Frame < Frames; ++Frame)
					{
						const float ExpandT = AdvanceAnimatedScalar(Expand, ExpandTarget, 1.0f / 60.0f, 220);
						const float LyricsRows = AdvanceAnimatedScalar(Rows, RowsTarget, 1.0f / 60.0f, 220);
						const float FooterHeight = AdvanceAnimatedScalar(Footer, RowsTarget > 0.0f ? 8.0f : 0.0f, 1.0f / 60.0f, 220);
						const float CompactWidth = (MiniMode ? 112.0f : 164.0f) + LyricsRows * 16.0f;
						const float CompactHeight = (MiniMode ? 10.0f : 15.5f) + (NewStyle ? LyricsRows * 6.2f : 0.0f);
						const float ExpandedWidth = (NewStyle ? 205.0f : 190.0f) + LyricsRows * 16.0f;
						const float ExpandedHeight = MaximumExpandedPanelHeight(1.0f, 1.1f);
						const float Width = mix(CompactWidth, ExpandedWidth, ExpandT);
						const float Height = mix(CompactHeight, ExpandedHeight, ExpandT);
						SRect Panel = TopAnchoredRect(AnchorX, TopY, Width, Height);
						SnapCenteredRectXToPixelGrid(0.5f, AnchorX, Panel.m_X, Panel.m_W);
						EXPECT_NEAR(Panel.m_X + Panel.m_W * 0.5f, AnchorX, 0.0001f);
						EXPECT_FLOAT_EQ(Panel.m_Y, TopY);
						EXPECT_GE(Panel.m_H, 0.0f);
						const float Bottom = Panel.m_Y + Panel.m_H + FooterHeight;
						if(PreviousBottom >= 0.0f)
							EXPECT_LT(std::abs(Bottom - PreviousBottom), 4.0f);
						PreviousBottom = Bottom;
					}
				};
				CheckFrame(1.0f, 0.0f, 12);
				CheckFrame(1.0f, 1.0f, 12);
				CheckFrame(1.0f, 2.0f, 12);
				CheckFrame(1.0f, 0.0f, 12);
				CheckFrame(0.0f, 0.0f, 3); // Cursor leaves during the transition.
				CheckFrame(1.0f, 1.0f, 3); // Fast re-hover reverses it in place.
				CheckFrame(0.0f, 1.0f, 20);
			}
		}
	}
}

TEST(MusicPlayerLayout, ExpandedTrackGeometryKeepsHudAnchorAcrossWindowShapes)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	struct SResolution
	{
		float m_Width;
		float m_Height;
	};
	const std::array<SResolution, 4> aResolutions{{{2560.0f, 1440.0f}, {1920.0f, 1080.0f}, {1920.0f, 1440.0f}, {1280.0f, 720.0f}}};
	struct STrackShape
	{
		float m_TextSlotWidth;
		float m_LyricsRows;
	};
	const std::array<STrackShape, 5> aTrackShapes{{{38.0f, 0.0f}, {132.0f, 0.0f}, {104.0f, 1.0f}, {148.0f, 2.0f}, {42.0f, 0.0f}}};

	for(const SResolution &Resolution : aResolutions)
	{
		const float HudWidth = 600.0f * Resolution.m_Width / Resolution.m_Height;
		const float PixelWidth = HudWidth / Resolution.m_Width;
		const float Scale = 1.0f;
		const float WidthScale = HudWidth / 500.0f;
		const float AnchorX = std::min(206.312f, HudWidth);
		constexpr float AnchorY = 80.0f;
		for(const int VisualizerColumns : {5, 10})
		{
			SAnimatedScalar TextSlot;
			SAnimatedScalar LyricsRows;
			AdvanceAnimatedScalar(TextSlot, aTrackShapes.front().m_TextSlotWidth, 0.0f, 220);
			AdvanceAnimatedScalar(LyricsRows, aTrackShapes.front().m_LyricsRows, 0.0f, 220);
			float PreviousWidth = -1.0f;
			float PreviousHeight = -1.0f;
			float PreviousTextCenter = -1.0f;
			float PreviousArtInset = -1.0f;

			for(size_t ShapeIndex = 0; ShapeIndex < aTrackShapes.size(); ++ShapeIndex)
			{
				const STrackShape &Shape = aTrackShapes[ShapeIndex];
				for(int Frame = 0; Frame < 16; ++Frame)
				{
					const float AnimatedSlot = AdvanceAnimatedScalar(TextSlot, Shape.m_TextSlotWidth, 1.0f / 60.0f, 220);
					const float AnimatedRows = AdvanceAnimatedScalar(LyricsRows, Shape.m_LyricsRows, 1.0f / 60.0f, 220);
					const float ExpandedHeight = MaximumExpandedPanelHeight(Scale, 1.1f);
					const float ArtSize = std::min(ExpandedHeight - 1.6f * Scale, 15.4f * Scale);
					const float TextLeftInset = 1.7f * Scale * WidthScale + ArtSize + 1.25f * Scale * WidthScale;
					const float VisualizerWidth = (0.8f + 2.65f * VisualizerColumns) * Scale * WidthScale;
					const float TextRightInset = 3.1f * Scale * WidthScale + VisualizerWidth;
					const float ExpandedWidth = ExpandedPanelWidth(104.0f * Scale * WidthScale, AnimatedSlot,
						TextLeftInset, TextRightInset, 4.0f * Scale * WidthScale);
					SRect View = CenteredRect(AnchorX, AnchorY, ExpandedWidth, ExpandedHeight);
					SnapCenteredRectXToPixelGrid(PixelWidth, AnchorX, View.m_X, View.m_W);

					EXPECT_NEAR(View.m_X + View.m_W * 0.5f, AnchorX, 0.0001f);
					EXPECT_NEAR(View.m_Y + View.m_H * 0.5f, AnchorY, 0.0001f);
					if(PreviousWidth >= 0.0f && ShapeIndex > 0 && Frame > 0)
					{
						const float PreviousTarget = aTrackShapes[ShapeIndex - 1].m_TextSlotWidth;
						if(Shape.m_TextSlotWidth >= PreviousTarget)
							EXPECT_GE(View.m_W + 0.0001f, PreviousWidth);
						else
							EXPECT_LE(View.m_W - 0.0001f, PreviousWidth);
					}
					if(PreviousHeight >= 0.0f)
						EXPECT_FLOAT_EQ(View.m_H, PreviousHeight);

					const SRect Content{View.m_X + 1.7f * Scale, View.m_Y + 1.7f * Scale,
						View.m_W - 3.4f * Scale, View.m_H - 3.4f * Scale};
					const float ArtX = Content.m_X + 0.1f * Scale * WidthScale;
					const float TextCenterX = View.m_X + View.m_W * 0.5f;
					const auto Controls = ComputeFullSizeControlGeometry(View, Content, View.m_Y + 16.55f,
						Scale, WidthScale, 0.0f, PixelWidth, AdvancedControlsOffset(Scale, 1.1f, AnimatedRows, false), true);
					const float ControlCenterX = Controls.m_PlayPause.m_X + Controls.m_PlayPause.m_W * 0.5f;
					EXPECT_NEAR(ControlCenterX, TextCenterX, 0.0001f);
					const float TextCenterScreenX = TextCenterX * Resolution.m_Width / HudWidth;
					if(PreviousTextCenter >= 0.0f)
						EXPECT_LT(std::abs(TextCenterScreenX - PreviousTextCenter), 30.0f);
					if(PreviousArtInset >= 0.0f)
						EXPECT_NEAR(ArtX - View.m_X, PreviousArtInset, 0.0001f);
					PreviousWidth = View.m_W;
					PreviousHeight = View.m_H;
					PreviousTextCenter = TextCenterScreenX;
					PreviousArtInset = ArtX - View.m_X;
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, LocalGeometryRetargetsWithoutJumpsAndReachesTarget)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	SAnimatedScalar Animation;
	EXPECT_FLOAT_EQ(AdvanceAnimatedScalar(Animation, 40.0f, 0.0f, 220), 40.0f);
	const float FirstFrame = AdvanceAnimatedScalar(Animation, 140.0f, 1.0f / 60.0f, 220);
	EXPECT_GT(FirstFrame, 40.0f);
	EXPECT_LT(FirstFrame, 45.0f);
	float Previous = FirstFrame;
	for(int Frame = 0; Frame < 4; ++Frame)
	{
		const float Current = AdvanceAnimatedScalar(Animation, 140.0f, 1.0f / 60.0f, 220);
		EXPECT_GE(Current, Previous);
		EXPECT_LE(Current, 140.0f);
		Previous = Current;
	}
	const float Retargeted = AdvanceAnimatedScalar(Animation, 60.0f, 1.0f / 60.0f, 220);
	EXPECT_LT(Retargeted, Previous);
	EXPECT_GT(Retargeted, 60.0f);
	for(int Frame = 0; Frame < 15; ++Frame)
		AdvanceAnimatedScalar(Animation, 60.0f, 1.0f / 60.0f, 220);
	EXPECT_FLOAT_EQ(Animation.m_Value, 60.0f);
	EXPECT_FLOAT_EQ(Animation.m_Progress, 1.0f);

	SAnimatedScalar Rows;
	AdvanceAnimatedScalar(Rows, 0.0f, 0.0f, 220);
	const float FirstLyricsFrame = AdvanceAnimatedScalar(Rows, 2.0f, 1.0f / 60.0f, 220);
	const float HeightAtFirstLyricsFrame = AdvancedStackHeight(1.0f, 1.1f, FirstLyricsFrame, false);
	EXPECT_GT(HeightAtFirstLyricsFrame, AdvancedStackHeight(1.0f, 1.1f, 0.0f, false));
	EXPECT_LT(HeightAtFirstLyricsFrame, AdvancedStackHeight(1.0f, 1.1f, 1.0f, false));
	for(int Frame = 0; Frame < 15; ++Frame)
		AdvanceAnimatedScalar(Rows, 2.0f, 1.0f / 60.0f, 220);
	EXPECT_FLOAT_EQ(Rows.m_Value, 2.0f);
	EXPECT_NEAR(AdvancedControlsOffset(1.0f, 1.1f, 1.0f, false) - AdvancedControlsOffset(1.0f, 1.1f, 0.0f, false), 1.045f, 0.001f);
	EXPECT_NEAR(AdvancedControlsOffset(1.0f, 1.1f, 2.0f, false) - AdvancedControlsOffset(1.0f, 1.1f, 1.0f, false), 6.285f, 0.001f);
}

TEST(MusicPlayerLayout, FullSizeTextKeepsOneRasterSizeAndPixelAlignedGeometry)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	const float ExpandedFont = 15.75f;
	for(const float Progress : {0.0f, 0.03f, 0.15f, 0.5f, 0.92f, 1.0f})
		EXPECT_FLOAT_EQ(StableTransitionFont(19.0f, ExpandedFont, Progress), ExpandedFont);

	for(const std::pair<float, float> Resolution : {std::pair<float, float>{2560.0f, 1440.0f}, {1920.0f, 1080.0f}, {1920.0f, 1440.0f}, {1280.0f, 720.0f}})
	{
		const float PixelWidth = 900.0f / Resolution.first;
		const float PixelHeight = 500.0f / Resolution.second;
		const float Font = SnapFontToPixelGrid(PixelHeight, 15.731f);
		EXPECT_NEAR(Font / PixelHeight, roundf(Font / PixelHeight), 0.0001f);
		SRect TextRect{100.123f, 61.456f, 137.789f, 11.345f};
		TextRect = SnapRectToPixelGrid(PixelWidth, PixelHeight, TextRect);
		EXPECT_NEAR(TextRect.m_X / PixelWidth, roundf(TextRect.m_X / PixelWidth), 0.0001f);
		EXPECT_NEAR(TextRect.m_Y / PixelHeight, roundf(TextRect.m_Y / PixelHeight), 0.0001f);
		EXPECT_NEAR((TextRect.m_X + TextRect.m_W) / PixelWidth, roundf((TextRect.m_X + TextRect.m_W) / PixelWidth), 0.0001f);
		EXPECT_NEAR((TextRect.m_Y + TextRect.m_H) / PixelHeight, roundf((TextRect.m_Y + TextRect.m_H) / PixelHeight), 0.0001f);
	}
}

TEST(MusicPlayerLyrics, ActiveLineKeepsItsDrawAnchorWhenItBecomesPassed)
{
	using namespace AmfMusicLyricsLayoutPolicy;
	const std::array<std::pair<float, float>, 4> aResolutions{{{2560.0f, 1440.0f}, {1920.0f, 1080.0f}, {1920.0f, 1440.0f}, {1280.0f, 720.0f}}};
	for(const auto &Resolution : aResolutions)
	{
		const float PixelWidth = 900.0f / Resolution.first;
		const float PixelHeight = 500.0f / Resolution.second;
		for(const float TextWidth : {24.0f, 68.25f, 137.5f})
		{
			const float AreaX = 173.123f;
			const float AreaWidth = 154.75f;
			const float TextX = StableCenteredLineTextX(AreaX, AreaWidth, TextWidth, PixelWidth);
			const float TextY = StableLineTextY(82.123f, 8.75f, 6.8f, 5.9f, PixelHeight);

			// Active karaoke and the completed/passed state now share the same
			// production geometry, independent of playback progress or color state.
			for(const float Progress : {0.0f, 0.35f, 0.8f, 1.0f})
			{
				(void)Progress;
				EXPECT_FLOAT_EQ(StableCenteredLineTextX(AreaX, AreaWidth, TextWidth, PixelWidth), TextX);
				EXPECT_FLOAT_EQ(StableLineTextY(82.123f, 8.75f, 6.8f, 5.9f, PixelHeight), TextY);
			}
			EXPECT_NEAR(TextX / PixelWidth, std::round(TextX / PixelWidth), 0.0001f);
			EXPECT_NEAR(TextY / PixelHeight, std::round(TextY / PixelHeight), 0.0001f);
		}
	}
}

TEST(MusicPlayerLyrics, LongLinesUseEllipsisBeforeReachingClipEdges)
{
	using namespace AmfMusicLyricsLayoutPolicy;
	for(const auto &Resolution : {std::pair{2560.0f, 1440.0f}, std::pair{1920.0f, 1080.0f},
			std::pair{1920.0f, 1440.0f}, std::pair{1280.0f, 720.0f}})
	{
		const float PixelWidth = 900.0f / Resolution.first;
		const float AreaWidth = 140.0f;
		const float TextWidthLimit = StableLineTextWidthLimit(AreaWidth, PixelWidth);
		EXPECT_LT(TextWidthLimit, AreaWidth);
		EXPECT_FALSE(StableLineNeedsEllipsis(TextWidthLimit, AreaWidth, PixelWidth));
		EXPECT_TRUE(StableLineNeedsEllipsis(TextWidthLimit + PixelWidth, AreaWidth, PixelWidth));
		EXPECT_TRUE(StableLineNeedsEllipsis(AreaWidth + 12.0f, AreaWidth, PixelWidth));
	}
}

TEST(MusicPlayerLayout, ExpansionEasesContinuouslyAndCanReverseQuickly)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	SExpansionAnimation Expansion;
	EXPECT_FLOAT_EQ(AdvanceExpansionAnimation(Expansion, 0.0f, 0.0f, 0.0f, 220), 0.0f);
	const SCurtainTopAnchor Curtain{109.0f, true};
	const auto CheckFrameAnchor = [&](float Progress) {
		const SRect Frame = ComputePlayerFrameRect(261.0f, 120.0f, 112.0f, 18.0f, 205.0f, 55.0f,
			Progress, 0.0f, Curtain);
		EXPECT_NEAR(Frame.m_X + Frame.m_W * 0.5f, 261.0f, 0.0001f);
		EXPECT_FLOAT_EQ(Frame.m_Y, Curtain.m_TopY);
	};
	float Previous = Expansion.m_Value;
	for(int Frame = 0; Frame < 7; ++Frame)
	{
		const float Current = AdvanceExpansionAnimation(Expansion, Previous, 1.0f, 1.0f / 60.0f, 220);
		EXPECT_GE(Current, Previous);
		EXPECT_LE(Current - Previous, 0.16f);
		EXPECT_GE(Expansion.m_Velocity, 0.0f);
		CheckFrameAnchor(Current);
		Previous = Current;
	}
	const float BeforeReverse = Expansion.m_Value;
	const float VelocityBeforeReverse = Expansion.m_Velocity;
	const float FirstReverseFrame = AdvanceExpansionAnimation(Expansion, BeforeReverse, 0.0f, 1.0f / 60.0f, 220);
	EXPECT_LE(std::abs(FirstReverseFrame - BeforeReverse), 0.16f);
	EXPECT_LE(std::abs(Expansion.m_Velocity - VelocityBeforeReverse), 6.0f);
	EXPECT_GE(FirstReverseFrame, 0.0f);
	EXPECT_LE(FirstReverseFrame, 1.0f);
	CheckFrameAnchor(FirstReverseFrame);
	Previous = FirstReverseFrame;
	bool ReversedDirection = false;
	for(int Frame = 0; Frame < 90; ++Frame)
	{
		const float Current = AdvanceExpansionAnimation(Expansion, Previous, 0.0f, 1.0f / 60.0f, 220);
		EXPECT_LE(Current, 1.0f);
		EXPECT_GE(Current, 0.0f);
		EXPECT_LE(std::abs(Current - Previous), 0.16f);
		CheckFrameAnchor(Current);
		if(Current < Previous)
			ReversedDirection = true;
		Previous = Current;
	}
	EXPECT_TRUE(ReversedDirection);
	EXPECT_FLOAT_EQ(Expansion.m_Value, 0.0f);
	EXPECT_FLOAT_EQ(Expansion.m_Velocity, 0.0f);

	for(int Frame = 0; Frame < 90; ++Frame)
	{
		AdvanceExpansionAnimation(Expansion, Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
		CheckFrameAnchor(Expansion.m_Value);
	}
	EXPECT_FLOAT_EQ(Expansion.m_Value, 1.0f);
	EXPECT_FLOAT_EQ(Expansion.m_Velocity, 0.0f);
}

TEST(MusicPlayerLayout, ProductionFrameCycleKeepsAnchorAndInteractiveBoundsAcrossResolutions)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	struct SResolution
	{
		float m_Width;
		float m_Height;
	};
	const std::array<SResolution, 4> aResolutions{{{2560.0f, 1440.0f}, {1920.0f, 1080.0f}, {1920.0f, 1440.0f}, {1280.0f, 720.0f}}};

	for(const SResolution &Resolution : aResolutions)
	{
		const float CanvasWidth = 600.0f * Resolution.m_Width / Resolution.m_Height;
		const float PixelWidth = CanvasWidth / Resolution.m_Width;
		for(const float AnchorFraction : {0.08f, 0.5f, 0.92f})
		{
			for(const float AnchorY : {28.0f, 300.0f, 572.0f})
			{
				for(const bool MiniMode : {false, true})
				{
					for(const bool InitialNewStyle : {false, true})
					for(const bool SmoothHud : {false, true})
					{
						(void)SmoothHud; // Music Player geometry uses local transition state in both HUD modes.
						const float AnchorX = CanvasWidth * AnchorFraction;
						const float Scale = 0.8f;
						const float WidthScale = CanvasWidth / 600.0f;
						const float TextScale = 1.1f;
						const bool ShowCover = true;
						SAnimatedScalar Expansion;
						SAnimatedScalar TextSlot;
						SAnimatedScalar LyricsRows;
						SAnimatedScalar Footer;
						SAnimatedScalar Style;
						AdvanceExpansion(0.0f, 0.0f, 0.0f, 220);
						AdvanceAnimatedScalar(TextSlot, 42.0f, 0.0f, 220);
						AdvanceAnimatedScalar(LyricsRows, 0.0f, 0.0f, 220);
						AdvanceAnimatedScalar(Footer, 8.0f, 0.0f, 220);
						AdvanceAnimatedScalar(Style, InitialNewStyle ? 1.0f : 0.0f, 0.0f, 220);
						SCurtainTopAnchor Curtain;

						const auto GetMetrics = [&]() {
							const float CompactWidth = (MiniMode ? 25.0f : 42.0f) * WidthScale + TextSlot.m_Value + (ShowCover ? 12.0f * WidthScale : 0.0f);
							const float ClassicCompactHeight = (MiniMode ? 10.0f : 15.5f) * Scale;
							const float AdvancedCompactHeight = std::max(ClassicCompactHeight,
								AdvancedStackHeight(Scale, TextScale, LyricsRows.m_Value, MiniMode));
							const float CompactHeight = ClassicCompactHeight + (AdvancedCompactHeight - ClassicCompactHeight) * Style.m_Value;
							const float ExpandedWidth = ExpandedPanelWidth(104.0f * Scale * WidthScale, TextSlot.m_Value,
								(ShowCover ? 18.0f : 4.0f) * Scale * WidthScale, 16.0f * Scale * WidthScale, 4.0f * Scale * WidthScale * Style.m_Value);
							const float ExpandedHeight = MaximumExpandedPanelHeight(Scale, TextScale);
							return std::array<float, 4>{{CompactWidth, CompactHeight, ExpandedWidth, ExpandedHeight}};
						};
					const auto GetFrame = [&](float ExpansionT) {
						const auto aMetrics = GetMetrics();
						SRect Rect = ComputePlayerFrameRect(AnchorX, AnchorY, aMetrics[0], aMetrics[1], aMetrics[2], aMetrics[3], ExpansionT, Footer.m_Value, Curtain);
						SnapCenteredRectXToPixelGrid(PixelWidth, AnchorX, Rect.m_X, Rect.m_W);
						return Rect;
					};

					SRect Previous = GetFrame(0.0f);
					EXPECT_NEAR(Previous.m_X + Previous.m_W * 0.5f, AnchorX, 0.001f);
					EXPECT_NEAR(Previous.m_Y + (Previous.m_H + Footer.m_Value) * 0.5f, AnchorY, 0.001f);
					const float InitialTop = Previous.m_Y;
					BeginCurtainIfNeeded(Curtain, true, Previous.m_Y, false);
					for(int Frame = 0; Frame < 18; ++Frame)
					{
						// Simulate a style switch and a long-to-short slot change while
						// the expansion is in flight, then return to the starting style.
						const float StyleTarget = (Frame >= 5 && Frame < 12) ? (InitialNewStyle ? 0.0f : 1.0f) : (InitialNewStyle ? 1.0f : 0.0f);
						const float TextTarget = (Frame >= 7 && Frame < 13) ? 132.0f : 42.0f;
						AdvanceAnimatedScalar(Style, StyleTarget, 1.0f / 60.0f, 220);
						AdvanceAnimatedScalar(TextSlot, TextTarget, 1.0f / 60.0f, 220);
						const float Expand = AdvanceExpansion(Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
						Expansion.m_Value = Expand;
						Previous = GetFrame(ExpansionProgress(Expand));
						EXPECT_NEAR(Previous.m_X + Previous.m_W * 0.5f, AnchorX, 0.001f);
						EXPECT_FLOAT_EQ(Previous.m_Y, InitialTop);
					}

					// A full expanded interaction uses the same body/footer geometry as
					// the rendered frame, so hover and input never test stale bounds.
					const float TabWidth = std::min(Previous.m_W * 0.6f, 40.0f * WidthScale);
					const float TabX = LyricsTimerTabX(Previous.m_X, Previous.m_W, TabWidth,
						Previous.m_X + Previous.m_W * 0.22f, Previous.m_W * 0.56f, 1.0f);
					const SRect FooterRect{TabX, Previous.m_Y + Previous.m_H, TabWidth, Footer.m_Value};
					EXPECT_TRUE(PointInsideBodyOrFooter(Previous, FooterRect, true, Previous.m_X + Previous.m_W * 0.5f, Previous.m_Y + Previous.m_H * 0.5f));
					EXPECT_TRUE(PointInsideBodyOrFooter(Previous, FooterRect, true, FooterRect.m_X + FooterRect.m_W * 0.5f, FooterRect.m_Y + FooterRect.m_H * 0.5f));
					EXPECT_FALSE(PointInsideBodyOrFooter(Previous, FooterRect, true, Previous.m_X - PixelWidth * 3.0f, Previous.m_Y + Previous.m_H * 0.5f));

					// Retarget in the opposite direction, reverse quickly, then finish
					// the close. Width changes with the content slot, while the top and
					// the saved horizontal center stay fixed throughout the curtain.
					for(int Frame = 0; Frame < 3; ++Frame)
						Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 0.0f, 1.0f / 60.0f, 220);
					for(int Frame = 0; Frame < 3; ++Frame)
						Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
					for(int Frame = 0; Frame < 30; ++Frame)
					{
						AdvanceAnimatedScalar(Style, InitialNewStyle ? 1.0f : 0.0f, 1.0f / 60.0f, 220);
						AdvanceAnimatedScalar(TextSlot, 42.0f, 1.0f / 60.0f, 220);
						Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 0.0f, 1.0f / 60.0f, 220);
						Previous = GetFrame(ExpansionProgress(Expansion.m_Value));
						EXPECT_NEAR(Previous.m_X + Previous.m_W * 0.5f, AnchorX, 0.001f);
						EXPECT_FLOAT_EQ(Previous.m_Y, InitialTop);
					}
					EXPECT_FLOAT_EQ(Expansion.m_Value, 0.0f);
					EXPECT_TRUE(Curtain.m_Active);
					EXPECT_FLOAT_EQ(Previous.m_Y, InitialTop);
				}
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, ProductionIdleContentChangesKeepTopAndHorizontalAnchorStable)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	for(const bool MiniMode : {false, true})
	{
		for(const bool NewStyle : {false, true})
		{
			for(const bool SmoothHud : {false, true})
			{
				(void)SmoothHud;
				SAnimatedScalar TextSlot;
				SAnimatedScalar LyricsRows;
				SAnimatedScalar Footer;
				AdvanceAnimatedScalar(TextSlot, 42.0f, 0.0f, 180);
				AdvanceAnimatedScalar(LyricsRows, 0.0f, 0.0f, 180);
				AdvanceAnimatedScalar(Footer, 0.0f, 0.0f, 180);
				SCurtainTopAnchor Curtain;
				const float InitialCompactHeight = NewStyle ? std::max(MiniMode ? 10.0f : 15.5f,
					AdvancedStackHeight(1.0f, 1.1f, LyricsRows.m_Value, MiniMode)) : (MiniMode ? 10.0f : 15.5f);
				const SRect InitialPanel = PositionPlayerPanel(260.0f, 300.0f, 80.0f + TextSlot.m_Value,
					InitialCompactHeight, Footer.m_Value, Curtain);
				CaptureCurtainTop(Curtain, InitialPanel.m_Y);
				const float StableTop = InitialPanel.m_Y;
				for(const std::array<float, 3> Target : {std::array<float, 3>{132.0f, 1.0f, 8.0f}, {42.0f, 2.0f, 16.0f}, {24.0f, 0.0f, 0.0f}})
				{
					for(int Frame = 0; Frame < 18; ++Frame)
					{
						AdvanceAnimatedScalar(TextSlot, Target[0], 1.0f / 60.0f, 180);
						AdvanceAnimatedScalar(LyricsRows, Target[1], 1.0f / 60.0f, 180);
						AdvanceAnimatedScalar(Footer, Target[2], 1.0f / 60.0f, 180);
						const float Scale = 1.0f;
						const float CompactHeight = NewStyle ? std::max(MiniMode ? 10.0f : 15.5f,
							AdvancedStackHeight(Scale, 1.1f, LyricsRows.m_Value, MiniMode)) : (MiniMode ? 10.0f : 15.5f);
						SRect Panel = PositionPlayerPanel(260.0f, 300.0f, 80.0f + TextSlot.m_Value,
							CompactHeight, Footer.m_Value, Curtain);
						EXPECT_NEAR(Panel.m_X + Panel.m_W * 0.5f, 260.0f, 0.001f);
						EXPECT_FLOAT_EQ(Panel.m_Y, StableTop);
					}
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, HudEditorEntryResetsStaleHoverGeometry)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	SCurtainTopAnchor Curtain;
	Curtain.m_TopY = 72.0f;
	Curtain.m_Active = true;
	float Expansion = 0.74f;
	float Hover = 0.82f;
	ResetPlayerHoverGeometry(Expansion, Hover, Curtain);
	EXPECT_FLOAT_EQ(Expansion, 0.0f);
	EXPECT_FLOAT_EQ(Hover, 0.0f);
	EXPECT_FALSE(Curtain.m_Active);

	const SRect EditorMovedPanel = ComputePlayerFrameRect(260.0f, 220.0f, 80.0f, 18.0f, 180.0f, 42.0f,
		ExpansionProgress(Expansion), 0.0f, Curtain);
	EXPECT_NEAR(EditorMovedPanel.m_X + EditorMovedPanel.m_W * 0.5f, 260.0f, 0.001f);
	EXPECT_NEAR(EditorMovedPanel.m_Y + EditorMovedPanel.m_H * 0.5f, 220.0f, 0.001f);
	BeginCurtainIfNeeded(Curtain, true, EditorMovedPanel.m_Y, false);
	EXPECT_FLOAT_EQ(Curtain.m_TopY, EditorMovedPanel.m_Y);
}

TEST(MusicPlayerLayout, LyricsAndHoverCyclesKeepTheCapturedTopAnchor)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	constexpr float AnchorX = 260.0f;
	constexpr float AnchorY = 300.0f;
	constexpr float Scale = 1.0f;
	constexpr float TextScale = 1.1f;
	SAnimatedScalar Expansion;
	SAnimatedScalar LyricsRows;
	SAnimatedScalar Footer;
	SAnimatedScalar TextSlot;
	AdvanceAnimatedScalar(LyricsRows, 0.0f, 0.0f, 220);
	AdvanceAnimatedScalar(Footer, 8.35f, 0.0f, 220); // One live timer row at scale 1 and text scale 1.1.
	AdvanceAnimatedScalar(TextSlot, 42.0f, 0.0f, 220);
	SCurtainTopAnchor Curtain;

	const auto FrameRect = [&]() {
		const float CompactHeight = std::max(15.5f, AdvancedStackHeight(Scale, TextScale, LyricsRows.m_Value, true));
		const float ExpandedHeight = MaximumExpandedPanelHeight(Scale, TextScale);
		const float CompactWidth = 80.0f + TextSlot.m_Value + LyricsRows.m_Value * 8.0f;
		const float ExpandedWidth = ExpandedPanelWidth(104.0f, TextSlot.m_Value, 18.0f, 16.0f, 4.0f);
		return ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight, ExpandedWidth, ExpandedHeight,
			ExpansionProgress(Expansion.m_Value), Footer.m_Value, Curtain);
	};

	SRect Visible = FrameRect();
	CaptureCurtainTop(Curtain, Visible.m_Y);
	const float StableTop = Visible.m_Y;
	BeginCurtainIfNeeded(Curtain, true, Visible.m_Y, false);
	for(int Frame = 0; Frame < 18; ++Frame)
	{
		Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
		Visible = FrameRect();
		EXPECT_FLOAT_EQ(Visible.m_Y, StableTop);
		EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
	}

	// Exercise 0 -> 1 -> 2 -> 0 lyric rows while Expanded remains open.
	for(const float TargetRows : {1.0f, 2.0f, 0.0f})
	{
		for(int Frame = 0; Frame < 18; ++Frame)
		{
			AdvanceAnimatedScalar(LyricsRows, TargetRows, 1.0f / 60.0f, 220);
			AdvanceAnimatedScalar(TextSlot, TargetRows > 0.0f ? 132.0f : 42.0f, 1.0f / 60.0f, 220);
			Visible = FrameRect();
			EXPECT_FLOAT_EQ(Visible.m_Y, StableTop);
			EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
			if(ExpansionProgress(Expansion.m_Value) > 0.999f)
				EXPECT_FLOAT_EQ(Visible.m_H, MaximumExpandedPanelHeight(Scale, TextScale));
		}
	}

	for(int Frame = 0; Frame < 24; ++Frame)
	{
		Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 0.0f, 1.0f / 60.0f, 220);
		Visible = FrameRect();
		EXPECT_FLOAT_EQ(Visible.m_Y, StableTop);
		EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
	}
	ASSERT_FLOAT_EQ(Expansion.m_Value, 0.0f);
	ASSERT_TRUE(Curtain.m_Active);
	EXPECT_FLOAT_EQ(Visible.m_Y, StableTop);

	// A later hover cycle reuses the same top instead of recapturing a lyrics-
	// dependent compact top after collapse.
	BeginCurtainIfNeeded(Curtain, true, Visible.m_Y + 20.0f, false);
	for(int Frame = 0; Frame < 18; ++Frame)
	{
		Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
		Visible = FrameRect();
		EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
		EXPECT_FLOAT_EQ(Visible.m_Y, StableTop);
	}
	EXPECT_FLOAT_EQ(Visible.m_H, MaximumExpandedPanelHeight(Scale, TextScale));
}

TEST(MusicPlayerLayout, HoverWithExistingLyricsKeepsTheCurrentTopFixed)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	struct SResolution
	{
		float m_Width;
		float m_Height;
	};
	const std::array<SResolution, 4> aResolutions{{{2560.0f, 1440.0f}, {1920.0f, 1080.0f}, {1920.0f, 1440.0f}, {1280.0f, 720.0f}}};
	constexpr float Scale = 0.8f;
	constexpr float TextScale = 1.1f;

	for(const SResolution &Resolution : aResolutions)
	{
		const float CanvasWidth = 600.0f * Resolution.m_Width / Resolution.m_Height;
		const float PixelWidth = CanvasWidth / Resolution.m_Width;
		const float WidthScale = CanvasWidth / 600.0f;
		for(const float AnchorFraction : {0.08f, 0.5f, 0.92f})
		{
			const float AnchorX = CanvasWidth * AnchorFraction;
			for(const float AnchorY : {28.0f, 150.0f, 272.0f})
			{
				for(const bool MiniMode : {false, true})
				{
					for(const bool NewStyle : {false, true})
					{
						for(const bool SmoothHud : {false, true})
						{
							(void)SmoothHud; // Player geometry is independent of global Smooth HUD.
							for(const float LyricsRows : {0.0f, 1.0f, 2.0f})
							{
								const float CompactBaseHeight = MiniMode ?
									std::max(9.0f * Scale, 6.0f * Scale * TextScale + 3.0f * Scale) : 15.5f * Scale;
								const float CompactHeight = NewStyle ? std::max(CompactBaseHeight,
									AdvancedStackHeight(Scale, TextScale, LyricsRows, MiniMode)) : CompactBaseHeight;
								const float ExpandedHeight = MaximumExpandedPanelHeight(Scale, TextScale);
								const float CompactWidth = std::min(CanvasWidth, (42.0f + LyricsRows * 8.0f) * WidthScale + 64.0f);
								const float ExpandedWidth = std::min(CanvasWidth, ExpandedPanelWidth(104.0f * Scale * WidthScale,
									70.0f + LyricsRows * 16.0f, 18.0f * Scale * WidthScale, 16.0f * Scale * WidthScale,
									4.0f * Scale * WidthScale * (NewStyle ? 1.0f : 0.0f)));
								constexpr float FooterHeight = 8.0f;
								SCurtainTopAnchor Curtain;
								SAnimatedScalar Expansion;
								SRect Compact = ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight,
									ExpandedWidth, ExpandedHeight, ExpansionProgress(Expansion.m_Value), FooterHeight, Curtain);
								EXPECT_NEAR(Compact.m_X + Compact.m_W * 0.5f, AnchorX, 0.001f);
								EXPECT_NEAR(Compact.m_Y + (Compact.m_H + FooterHeight) * 0.5f, AnchorY, 0.001f);
								const float CapturedTop = Compact.m_Y;

								BeginCurtainIfNeeded(Curtain, true, Compact.m_Y, false);
								for(int Frame = 0; Frame < 20; ++Frame)
								{
									Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
									SRect Visible = ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight,
										ExpandedWidth, ExpandedHeight, ExpansionProgress(Expansion.m_Value), FooterHeight, Curtain);
									SnapCenteredRectXToPixelGrid(PixelWidth, AnchorX, Visible.m_X, Visible.m_W);
									EXPECT_FLOAT_EQ(Visible.m_Y, CapturedTop);
									EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
									EXPECT_TRUE(PointInsideBodyOrFooter(Visible,
										{Visible.m_X, Visible.m_Y + Visible.m_H, Visible.m_W, FooterHeight}, true,
										Visible.m_X + Visible.m_W * 0.5f, Visible.m_Y + Visible.m_H + FooterHeight * 0.5f));
								}
								EXPECT_FLOAT_EQ(Expansion.m_Value, 1.0f);
								EXPECT_TRUE(Curtain.m_Active);
							}
						}
					}
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, ExpandedHeightAlwaysReservesTwoLyricsLines)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	struct SContentState
	{
		bool m_HasMedia;
		int m_PlaybackState; // stopped, playing, paused
		float m_LyricsRows;
	};
	const std::array<SContentState, 5> aStates{{
		{false, 0, 0.0f}, // No Media
		{true, 1, 0.0f},  // Play, no lyrics
		{true, 2, 0.0f},  // Pause, no lyrics
		{true, 1, 1.0f},
		{true, 1, 2.0f},
	}};
	for(const float Scale : {0.5f, 0.8f, 1.0f, 1.5f})
	{
		for(const float TextScale : {0.7f, 1.0f, 1.5f})
		{
			const float ExpectedMaximum = FullSizeExpandedHeight(Scale) + std::max(
				AdvancedControlsOffset(Scale, TextScale, 2.0f, true),
				AdvancedControlsOffset(Scale, TextScale, 2.0f, false));
			for(const bool MiniMode : {false, true})
			{
				for(const bool NewStyle : {false, true})
				{
					for(const bool SmoothHud : {false, true})
					{
						(void)SmoothHud;
						float PreviousExpandedHeight = -1.0f;
						for(const SContentState &State : aStates)
						{
							const float ExpandedHeight = MaximumExpandedPanelHeight(Scale, TextScale);
							EXPECT_FLOAT_EQ(ExpandedHeight, ExpectedMaximum);
							if(PreviousExpandedHeight >= 0.0f)
								EXPECT_FLOAT_EQ(ExpandedHeight, PreviousExpandedHeight);
							PreviousExpandedHeight = ExpandedHeight;

							const float CompactBaseHeight = MiniMode ?
								std::max(9.0f * Scale, 6.0f * Scale * TextScale + 3.0f * Scale) : 15.5f * Scale;
							const float CompactHeight = NewStyle ? std::max(CompactBaseHeight,
								AdvancedStackHeight(Scale, TextScale, State.m_LyricsRows, MiniMode)) : CompactBaseHeight;
							EXPECT_LT(CompactHeight, ExpandedHeight);
							EXPECT_EQ(State.m_HasMedia, State.m_PlaybackState != 0);
						}
					}
				}
			}
		}
	}
}

TEST(MusicPlayerLayout, ExpandedMaximumCurtainOpensDownAndClosesUpSmoothly)
{
	using namespace AmfMusicPlayerLayoutPolicy;
	for(const bool MiniMode : {false, true})
	{
		for(const bool NewStyle : {false, true})
		{
			for(const bool SmoothHud : {false, true})
			{
				(void)SmoothHud;
				for(const float LyricsRows : {0.0f, 1.0f, 2.0f})
				{
					const float Scale = 0.8f;
					const float TextScale = 1.1f;
					const float AnchorX = 260.0f;
					const float AnchorY = 150.0f;
					const float CompactBaseHeight = MiniMode ?
						std::max(9.0f * Scale, 6.0f * Scale * TextScale + 3.0f * Scale) : 15.5f * Scale;
					const float CompactHeight = NewStyle ? std::max(CompactBaseHeight,
						AdvancedStackHeight(Scale, TextScale, LyricsRows, MiniMode)) : CompactBaseHeight;
					const float ExpandedHeight = MaximumExpandedPanelHeight(Scale, TextScale);
					const float FooterHeight = 8.0f * Scale;
					const float CompactWidth = 110.0f * Scale;
					const float ExpandedWidth = 205.0f * Scale;
					SAnimatedScalar Expansion;
					SCurtainTopAnchor Curtain;
					const SRect Compact = ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight,
						ExpandedWidth, ExpandedHeight, ExpansionProgress(Expansion.m_Value), FooterHeight, Curtain);
					const float CapturedTop = Compact.m_Y;
					BeginCurtainIfNeeded(Curtain, true, CapturedTop, false);
					float PreviousHeight = Compact.m_H;
					float PreviousBottom = CapturedTop + Compact.m_H + FooterHeight;
					for(int Frame = 0; Frame < 20; ++Frame)
					{
						Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 1.0f, 1.0f / 60.0f, 220);
						const SRect Visible = ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight,
							ExpandedWidth, ExpandedHeight, ExpansionProgress(Expansion.m_Value), FooterHeight, Curtain);
						EXPECT_FLOAT_EQ(Visible.m_Y, CapturedTop);
						EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
						EXPECT_GE(Visible.m_H, PreviousHeight);
						const float Bottom = Visible.m_Y + Visible.m_H + FooterHeight;
						EXPECT_GE(Bottom, PreviousBottom);
						PreviousBottom = Bottom;
						PreviousHeight = Visible.m_H;
					}
					ASSERT_FLOAT_EQ(Expansion.m_Value, 1.0f);
					EXPECT_FLOAT_EQ(PreviousHeight, ExpandedHeight);

					PreviousHeight = ExpandedHeight;
					PreviousBottom = CapturedTop + ExpandedHeight + FooterHeight;
					for(int Frame = 0; Frame < 20; ++Frame)
					{
						Expansion.m_Value = AdvanceExpansion(Expansion.m_Value, 0.0f, 1.0f / 60.0f, 220);
						const SRect Visible = ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight,
							ExpandedWidth, ExpandedHeight, ExpansionProgress(Expansion.m_Value), FooterHeight, Curtain);
						EXPECT_NEAR(Visible.m_X + Visible.m_W * 0.5f, AnchorX, 0.001f);
						EXPECT_LE(Visible.m_H, PreviousHeight);
						const float Bottom = Visible.m_Y + Visible.m_H + FooterHeight;
						EXPECT_LE(Bottom, PreviousBottom);
						EXPECT_FLOAT_EQ(Visible.m_Y, CapturedTop);
						PreviousBottom = Bottom;
						PreviousHeight = Visible.m_H;
					}
					EXPECT_FLOAT_EQ(Expansion.m_Value, 0.0f);
					EXPECT_TRUE(Curtain.m_Active);
					EXPECT_NEAR(PreviousHeight, CompactHeight, 0.001f);
					const SRect FinalCompact = ComputePlayerFrameRect(AnchorX, AnchorY, CompactWidth, CompactHeight,
						ExpandedWidth, ExpandedHeight, ExpansionProgress(Expansion.m_Value), FooterHeight, Curtain);
					EXPECT_FLOAT_EQ(FinalCompact.m_Y, CapturedTop);
				}
			}
		}
	}
}

TEST(MusicPlayerControls, MprisFullDurationSeek)
{
	const SSeekRange Range{0, 100000, 0, 100000, true};
	for(int Percent : {25, 50, 90})
		EXPECT_EQ(ClampSeekOffset(Range, 1000 * Percent), 1000 * Percent);
}
