#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_CONTROLS_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_CONTROLS_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace AmfMusicPlayerControls
{
	struct SSeekContext
	{
		std::string m_SourceAppId;
		std::string m_Title;
		std::string m_Artist;
		int64_t m_FallbackDurationMs = 0;
		uint64_t m_FallbackRequestId = 0;
		uintptr_t m_FallbackSessionIdentity = 0;
		std::string m_FallbackTrackIdentity;
	};

	inline bool SoundCloudSeekContextMatches(const SSeekContext &Context, std::string_view Source, std::string_view Title, std::string_view Artist, int64_t PositionMs)
	{
		return Context.m_SourceAppId == Source && Source.find("SoundcloudLtd.SoundCloud-MusicAudio_") == 0 &&
			Context.m_Title == Title && Context.m_Artist == Artist && !Title.empty() &&
			Context.m_FallbackDurationMs > 0 && PositionMs >= 0 && PositionMs <= Context.m_FallbackDurationMs;
	}
	inline bool HasSoundCloudPosition(std::string_view Source, int64_t Start, int64_t End, int64_t Position, int64_t UpdatedTicks)
	{
		return Source.find("SoundcloudLtd.SoundCloud-MusicAudio_") != 0 || Start != 0 || End != 0 || Position != 0 || UpdatedTicks != 0;
	}

	inline bool IsValidSoundCloudFallbackTimeline(std::string_view Source, int64_t PositionMs, int64_t DurationMs)
	{
		return Source.find("SoundcloudLtd.SoundCloud-MusicAudio_") == 0 && DurationMs > 0 && PositionMs >= 0 && PositionMs <= DurationMs;
	}
	template<typename TProvider, typename TAction>
	inline bool DispatchControlIfAvailable(TProvider *pProvider, bool Clicked, bool Hovered, TAction Action)
	{
		if(pProvider == nullptr || !Clicked || !Hovered)
			return false;
		Action(*pProvider);
		return true;
	}

	inline bool MouseButtonPressed(bool CurrentDown, bool PreviousDown, bool PressEvent = false)
	{
		return PressEvent || (CurrentDown && !PreviousDown);
	}

	inline bool MouseButtonHeld(bool PhysicalMouseDown, bool UiMouseDown)
	{
		return PhysicalMouseDown || UiMouseDown;
	}

	enum class ETouchHoldResult
	{
		WAITING,
		OPEN,
		SHORT_TAP,
		CANCELLED,
	};

	struct STouchHoldState
	{
		bool m_Active = false;
		bool m_Triggered = false;
		bool m_StayedInside = true;
		int64_t m_PressTimeNanos = 0;
	};

	inline ETouchHoldResult UpdateTouchHold(STouchHoldState &State, bool FingerPresent, bool Inside, int64_t NowNanos)
	{
		if(!State.m_Active)
			return ETouchHoldResult::CANCELLED;
		if(!Inside)
			State.m_StayedInside = false;

		const int64_t HeldNanos = std::max<int64_t>(0, NowNanos - State.m_PressTimeNanos);
		constexpr int64_t LONG_PRESS_NANOS = 1'000'000'000;
		if(State.m_Triggered)
		{
			if(FingerPresent)
				return ETouchHoldResult::WAITING;
			State = STouchHoldState{};
			return ETouchHoldResult::CANCELLED;
		}
		if(State.m_StayedInside && HeldNanos >= LONG_PRESS_NANOS)
		{
			State.m_Triggered = true;
			return ETouchHoldResult::OPEN;
		}
		if(FingerPresent)
			return ETouchHoldResult::WAITING;

		const bool IsShortTap = State.m_StayedInside && HeldNanos < LONG_PRESS_NANOS;
		State = STouchHoldState{};
		return IsShortTap ? ETouchHoldResult::SHORT_TAP : ETouchHoldResult::CANCELLED;
	}

	struct SSliderDragState
	{
		bool m_Active = false;
		float m_Fraction = 0.0f;
		uint64_t m_Generation = 0;
	};

	struct SSliderDragInput
	{
		bool m_Pressed = false;
		bool m_Held = false;
		bool m_Enabled = false;
		bool m_CursorAvailable = false;
		float m_CursorX = 0.0f;
		float m_CursorY = 0.0f;
		float m_TrackX = 0.0f;
		float m_TrackWidth = 0.0f;
		float m_HitboxX = 0.0f;
		float m_HitboxY = 0.0f;
		float m_HitboxWidth = 0.0f;
		float m_HitboxHeight = 0.0f;
		float m_CurrentFraction = 0.0f;
		uint64_t m_Generation = 0;
	};

	enum class ESliderDragResult
	{
		IDLE,
		STARTED,
		DRAGGING,
		RELEASED,
		CANCELLED,
	};

	inline ESliderDragResult UpdateSliderDrag(SSliderDragState &State, const SSliderDragInput &Input)
	{
		bool Started = false;
		if(State.m_Active)
		{
			if(!Input.m_Enabled || Input.m_Generation != State.m_Generation || Input.m_TrackWidth <= 0.0f)
			{
				State.m_Active = false;
				return ESliderDragResult::CANCELLED;
			}
		}
		else
		{
			const bool InsideHitbox = Input.m_CursorX >= Input.m_HitboxX &&
				Input.m_CursorX <= Input.m_HitboxX + Input.m_HitboxWidth &&
				Input.m_CursorY >= Input.m_HitboxY &&
				Input.m_CursorY <= Input.m_HitboxY + Input.m_HitboxHeight;
			if(!Input.m_Pressed || !Input.m_Enabled || !Input.m_CursorAvailable || !InsideHitbox ||
				Input.m_TrackWidth <= 0.0f || Input.m_HitboxWidth <= 0.0f || Input.m_HitboxHeight <= 0.0f)
				return ESliderDragResult::IDLE;

			State.m_Active = true;
			State.m_Generation = Input.m_Generation;
			State.m_Fraction = std::clamp(Input.m_CurrentFraction, 0.0f, 1.0f);
			Started = true;
		}

		if(Input.m_CursorAvailable)
			State.m_Fraction = std::clamp((Input.m_CursorX - Input.m_TrackX) / Input.m_TrackWidth, 0.0f, 1.0f);

		if(!Input.m_Held)
		{
			State.m_Active = false;
			return ESliderDragResult::RELEASED;
		}
		return Started ? ESliderDragResult::STARTED : ESliderDragResult::DRAGGING;
	}

	inline bool ShouldResetVolumeDrag(bool Dragging, bool SameGeneration, bool SameService)
	{
		return Dragging && (!SameGeneration || !SameService);
	}

	inline bool CanContinueVolumeDrag(bool HudInteractive, bool SnapshotValid, bool CanSetVolume, bool GeometryFits,
		bool Dragging, bool DragIdentityMatches, float TrackWidth)
	{
		return HudInteractive && SnapshotValid && GeometryFits && TrackWidth > 0.0f &&
			(CanSetVolume || (Dragging && DragIdentityMatches));
	}

	template<typename TProvider>
	inline bool DispatchSeekIfReleased(TProvider *pProvider, ESliderDragResult Result, int64_t PositionMs, uint64_t Generation, const SSeekContext &Context = {})
	{
		if(pProvider == nullptr || Result != ESliderDragResult::RELEASED)
			return false;
		pProvider->Seek(PositionMs, Generation, Context);
		return true;
	}

	template<typename TProvider>
	inline bool DispatchSourceVolumeDuringDrag(TProvider *pProvider, ESliderDragResult Result, float Volume, int &LastDispatchedPercent, uint64_t Generation)
	{
		if(Result == ESliderDragResult::IDLE || Result == ESliderDragResult::CANCELLED)
		{
			LastDispatchedPercent = -1;
			return false;
		}
		if(Result != ESliderDragResult::STARTED && Result != ESliderDragResult::DRAGGING && Result != ESliderDragResult::RELEASED)
			return false;
		if(Result == ESliderDragResult::STARTED)
			LastDispatchedPercent = -1;
		if(pProvider == nullptr)
		{
			if(Result == ESliderDragResult::RELEASED)
				LastDispatchedPercent = -1;
			return false;
		}

		const float ClampedVolume = std::clamp(Volume, 0.0f, 1.0f);
		const int Percent = (int)(ClampedVolume * 100.0f + 0.5f);
		const bool Changed = Percent != LastDispatchedPercent;
		if(Changed)
		{
			pProvider->SetSourceVolume(ClampedVolume, Generation);
			LastDispatchedPercent = Percent;
		}
		if(Result == ESliderDragResult::RELEASED)
			LastDispatchedPercent = -1;
		return Changed;
	}

	struct SSeekRange
	{
		int64_t m_StartMs = 0;
		int64_t m_EndMs = 0;
		int64_t m_MinSeekMs = 0;
		int64_t m_MaxSeekMs = 0;
		bool m_Enabled = false;
	};

	inline int64_t MinSeekOffset(const SSeekRange &Range)
	{
		return std::max<int64_t>(0, std::max(Range.m_StartMs, Range.m_MinSeekMs) - Range.m_StartMs);
	}

	inline int64_t MaxSeekOffset(const SSeekRange &Range)
	{
		return std::min(Range.m_EndMs, Range.m_MaxSeekMs) - Range.m_StartMs;
	}

	inline bool IsSeekable(const SSeekRange &Range)
	{
		return Range.m_Enabled && Range.m_EndMs > Range.m_StartMs &&
			MaxSeekOffset(Range) >= MinSeekOffset(Range);
	}

	inline std::optional<SSeekRange> BuildSoundCloudFallbackRange(std::string_view Source, int64_t PositionMs,
		int64_t DurationMs, bool PlaybackPositionEnabled)
	{
		if(!IsValidSoundCloudFallbackTimeline(Source, PositionMs, DurationMs))
			return std::nullopt;
		return SSeekRange{0, DurationMs, 0, DurationMs, PlaybackPositionEnabled};
	}

	inline bool SoundCloudFallbackSeekContextMatchesCurrent(const SSeekContext &Context, std::string_view Source,
		std::string_view Title, std::string_view Artist, int64_t PositionMs, std::string_view CurrentTrackIdentity,
		uintptr_t CurrentSessionIdentity, uint64_t CurrentRequestId, int64_t CurrentDurationMs)
	{
		return SoundCloudSeekContextMatches(Context, Source, Title, Artist, PositionMs) &&
			Context.m_FallbackRequestId != 0 && Context.m_FallbackRequestId == CurrentRequestId &&
			Context.m_FallbackSessionIdentity != 0 && Context.m_FallbackSessionIdentity == CurrentSessionIdentity &&
			!Context.m_FallbackTrackIdentity.empty() && Context.m_FallbackTrackIdentity == CurrentTrackIdentity &&
			Context.m_FallbackDurationMs == CurrentDurationMs;
	}

	inline int64_t ClampSeekOffset(const SSeekRange &Range, int64_t OffsetMs)
	{
		if(!IsSeekable(Range))
			return 0;
		return std::clamp<int64_t>(OffsetMs, MinSeekOffset(Range), MaxSeekOffset(Range));
	}

	inline int64_t ToAbsoluteSeekPosition(const SSeekRange &Range, int64_t OffsetMs)
	{
		if(!IsSeekable(Range))
			return Range.m_StartMs;
		return Range.m_StartMs + ClampSeekOffset(Range, OffsetMs);
	}

	inline int64_t InterpolatedPositionMs(int64_t AnchorPositionMs, int64_t ElapsedMs, bool Playing, int64_t DurationMs)
	{
		int64_t Position = std::max<int64_t>(0, AnchorPositionMs);
		if(Playing)
			Position += std::max<int64_t>(0, ElapsedMs);
		if(DurationMs > 0)
			Position = std::min(Position, DurationMs);
		return Position;
	}

	inline constexpr int64_t PLAYBACK_PAUSE_PREDICTION_TIMEOUT_MS = 1000;

	struct SPlaybackPausePrediction
	{
		bool m_Pending = false;
		int64_t m_PositionMs = 0;
		int64_t m_StartedAtTicks = 0;
		uint64_t m_Generation = 0;
		std::string m_TrackKey;
	};

	inline void BeginPlaybackPausePrediction(SPlaybackPausePrediction &Prediction, int64_t PositionMs,
		int64_t NowTicks, uint64_t Generation, std::string_view TrackKey)
	{
		Prediction.m_Pending = true;
		Prediction.m_PositionMs = std::max<int64_t>(0, PositionMs);
		Prediction.m_StartedAtTicks = NowTicks;
		Prediction.m_Generation = Generation;
		Prediction.m_TrackKey = TrackKey;
	}

	inline bool PlaybackPausePredictionMatchesTrack(const SPlaybackPausePrediction &Prediction,
		uint64_t Generation, std::string_view TrackKey)
	{
		return Prediction.m_Pending && Prediction.m_Generation == Generation && Prediction.m_TrackKey == TrackKey;
	}

	inline bool IsPlaybackPausePredictionActive(const SPlaybackPausePrediction &Prediction, int64_t NowTicks,
		int64_t TicksPerSecond, uint64_t Generation, std::string_view TrackKey)
	{
		return PlaybackPausePredictionMatchesTrack(Prediction, Generation, TrackKey) && TicksPerSecond > 0 &&
			NowTicks >= Prediction.m_StartedAtTicks && NowTicks - Prediction.m_StartedAtTicks < TicksPerSecond;
	}

	inline std::optional<int64_t> PlaybackPausePredictionPositionMs(const SPlaybackPausePrediction &Prediction,
		int64_t NowTicks, int64_t TicksPerSecond, uint64_t Generation, std::string_view TrackKey)
	{
		if(!IsPlaybackPausePredictionActive(Prediction, NowTicks, TicksPerSecond, Generation, TrackKey))
			return std::nullopt;
		return std::max<int64_t>(0, Prediction.m_PositionMs);
	}

	inline int64_t PlaybackPositionOnPause(int64_t ProviderPositionMs, int64_t LocalPositionMs, bool PreserveLocalPosition)
	{
		return std::max<int64_t>(0, PreserveLocalPosition ? LocalPositionMs : ProviderPositionMs);
	}

	inline bool ShouldPreserveLocalPositionOnPause(bool WasPlaying, bool IsPaused, bool SameTrack,
		bool HasPlaybackAnchor, bool PositionKnown)
	{
		return WasPlaying && IsPaused && SameTrack && HasPlaybackAnchor && PositionKnown;
	}

	inline bool IsStaleResumePosition(bool WasPaused, bool IsPlaying, bool SameTrack, bool HasPlaybackAnchor,
		int64_t ProviderPositionMs, int64_t LocalPositionMs, bool ActualBackwardSeekDetected)
	{
		return WasPaused && IsPlaying && SameTrack && HasPlaybackAnchor && ProviderPositionMs >= 0 &&
			ProviderPositionMs < LocalPositionMs && !ActualBackwardSeekDetected;
	}

	inline bool SoundCloudSeekSampleConfirmsTarget(int64_t SamplePositionMs, int64_t PredictedPositionMs, int64_t ToleranceMs)
	{
		return std::llabs(SamplePositionMs - PredictedPositionMs) <= std::max<int64_t>(0, ToleranceMs);
	}

	inline bool SoundCloudSampleMatchesPreSeekClock(int64_t SamplePositionMs, int64_t PreSeekPositionMs,
		int64_t ElapsedMs, bool WasPlaying, int64_t DurationMs, int64_t ToleranceMs)
	{
		const int64_t PreSeekExpectedPositionMs = InterpolatedPositionMs(PreSeekPositionMs, ElapsedMs, WasPlaying, DurationMs);
		return SoundCloudSeekSampleConfirmsTarget(SamplePositionMs, PreSeekExpectedPositionMs, ToleranceMs);
	}

	inline bool SoundCloudSampleIsAfterSeek(bool SeekPending, bool FreshTimelineSample, uint64_t SampleSyncEpoch, uint64_t SeekSyncEpoch)
	{
		return !SeekPending || (FreshTimelineSample && SampleSyncEpoch > SeekSyncEpoch);
	}

	inline bool IsSoundCloudTimelineDiscontinuity(int64_t PreviousPositionMs, int64_t CurrentPositionMs,
		int64_t ElapsedMs, bool PreviouslyPlaying, int64_t DurationMs, int64_t ToleranceMs = 1500)
	{
		if(PreviousPositionMs < 0 || CurrentPositionMs < 0 || ElapsedMs < 0 || ElapsedMs > 60000)
			return false;
		const int64_t ExpectedPositionMs = InterpolatedPositionMs(PreviousPositionMs, ElapsedMs, PreviouslyPlaying, DurationMs);
		return std::llabs(CurrentPositionMs - ExpectedPositionMs) > std::max<int64_t>(0, ToleranceMs);
	}

	inline bool ShouldIgnoreSoundCloudSampleDuringSeek(bool SeekPending, bool IsPostSeekSample, bool ExternalSeekDetected,
		int64_t SamplePositionMs, int64_t PredictedPositionMs, int64_t ToleranceMs)
	{
		return SeekPending && (!IsPostSeekSample || (!ExternalSeekDetected &&
			!SoundCloudSeekSampleConfirmsTarget(SamplePositionMs, PredictedPositionMs, ToleranceMs)));
	}

	inline bool IsFreshTimelineSample(bool SoundCloudFallback, uint64_t RequestId, uint64_t LastRequestId,
		int64_t UpdatedTicks, int64_t LastUpdatedTicks)
	{
		if(SoundCloudFallback)
			return RequestId != 0 && RequestId > LastRequestId;
		return UpdatedTicks == 0 || LastUpdatedTicks == 0 || UpdatedTicks != LastUpdatedTicks;
	}

	inline bool ShouldConfirmMprisPlaybackPosition(bool IsMprisSnapshot, bool NewOrResumedPlaying,
		bool AlreadyConfirmed, int64_t PositionMs, int64_t PreviousPositionMs, bool HasRealtimeSignal,
		int64_t MinimumAdvanceMs = 50)
	{
		if(!IsMprisSnapshot)
			return true;
		if(NewOrResumedPlaying)
			return false;
		if(AlreadyConfirmed)
			return true;
		return HasRealtimeSignal || (PositionMs >= PreviousPositionMs && PositionMs - PreviousPositionMs >= std::max<int64_t>(0, MinimumAdvanceMs));
	}

	inline int64_t SoundCloudTimelineCorrectionMs(int64_t DriftMs)
	{
		// Match Spotify's monotonic, bounded correction so coarse UIA labels can
		// never pull the local playback clock backwards between samples.
		return std::clamp<int64_t>(DriftMs, 0, 120);
	}

	inline bool AllowTimelineEventResync(int64_t NowMs, int64_t LastResyncMs, int64_t MinimumIntervalMs)
	{
		return LastResyncMs <= 0 || NowMs < LastResyncMs || NowMs - LastResyncMs >= std::max<int64_t>(0, MinimumIntervalMs);
	}

	inline std::string FormatTime(int64_t PositionMs)
	{
		const int64_t TotalSeconds = std::max<int64_t>(0, PositionMs) / 1000;
		const int64_t Hours = TotalSeconds / 3600;
		const int64_t Minutes = (TotalSeconds / 60) % 60;
		const int64_t Seconds = TotalSeconds % 60;
		char aBuffer[32];
		if(Hours > 0)
			std::snprintf(aBuffer, sizeof(aBuffer), "%lld:%02lld:%02lld", (long long)Hours, (long long)Minutes, (long long)Seconds);
		else
			std::snprintf(aBuffer, sizeof(aBuffer), "%02lld:%02lld", (long long)(TotalSeconds / 60), (long long)Seconds);
		return aBuffer;
	}

	inline std::string FormatVolumePercent(bool CanSetVolume, float Volume)
	{
		if(!CanSetVolume)
			return {};
		const int Percent = (int)std::lround(std::clamp(Volume, 0.0f, 1.0f) * 100.0f);
		return std::to_string(Percent) + "%";
	}

	struct SAudioSessionIdentity
	{
		std::string m_AppUserModelId;
		std::string m_PackageFamilyName;
		std::string m_ExecutablePath;
	};

	inline bool EqualInsensitive(std::string_view A, std::string_view B)
	{
		if(A.size() != B.size())
			return false;
		for(size_t i = 0; i < A.size(); ++i)
		{
			const unsigned char Ca = static_cast<unsigned char>(A[i]);
			const unsigned char Cb = static_cast<unsigned char>(B[i]);
			if(std::tolower(Ca) != std::tolower(Cb))
				return false;
		}
		return true;
	}

	inline std::string NormalizePath(std::string_view Path)
	{
		std::string Result;
		Result.reserve(Path.size());
		for(const unsigned char Character : Path)
		{
			char Value = static_cast<char>(Character);
			if(Value == '/')
				Value = '\\';
			Result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(Value))));
		}
		while(Result.size() > 3 && Result.back() == '\\')
			Result.pop_back();
		return Result;
	}

	inline std::string_view PathFilename(std::string_view Path)
	{
		const size_t Separator = Path.find_last_of("/\\");
		return Separator == std::string_view::npos ? Path : Path.substr(Separator + 1);
	}

	inline bool IsSimpleExecutableAppId(std::string_view AppId)
	{
		if(AppId.size() <= 4 || !EqualInsensitive(AppId.substr(AppId.size() - 4), ".exe") ||
			AppId.find_first_of("/\\!") != std::string_view::npos)
			return false;
		return std::all_of(AppId.begin(), AppId.end(), [](unsigned char Character) {
			return std::isalnum(Character) || Character == '.' || Character == '_' || Character == '-';
		});
	}

	inline bool MatchesSourceIdentity(std::string_view SourceAppUserModelId, std::string_view ResolvedExecutablePath, const SAudioSessionIdentity &Session)
	{
		if(SourceAppUserModelId.empty())
			return false;
		if(!Session.m_AppUserModelId.empty() && EqualInsensitive(SourceAppUserModelId, Session.m_AppUserModelId))
			return true;
		// A package family can contain multiple app identities. Matching only the
		// family prefix could bind volume control to a sibling app's audio session.
		// Require the complete AUMID or an independently resolved exact executable.
		if(!ResolvedExecutablePath.empty() && !Session.m_ExecutablePath.empty() &&
			NormalizePath(ResolvedExecutablePath) == NormalizePath(Session.m_ExecutablePath))
			return true;
		// Unpackaged desktop apps such as Spotify publish a bare executable name
		// (for example, "Spotify.exe") as their media-session AUMID. The AppsFolder
		// lookup cannot resolve that form, while the WASAPI process may have no AUMID.
		// Match only the exact executable basename; FindUniqueAudioSession rejects
		// ambiguous sessions before any per-app volume control is enabled.
		return IsSimpleExecutableAppId(SourceAppUserModelId) && !Session.m_ExecutablePath.empty() &&
			EqualInsensitive(PathFilename(SourceAppUserModelId), PathFilename(Session.m_ExecutablePath));
	}

	inline std::optional<size_t> FindUniqueAudioSession(std::string_view SourceAppUserModelId, std::string_view ResolvedExecutablePath, const std::vector<SAudioSessionIdentity> &Sessions)
	{
		std::optional<size_t> Match;
		for(size_t i = 0; i < Sessions.size(); ++i)
		{
			if(!MatchesSourceIdentity(SourceAppUserModelId, ResolvedExecutablePath, Sessions[i]))
				continue;
			if(Match)
				return std::nullopt;
			Match = i;
		}
		return Match;
	}
}

#endif
