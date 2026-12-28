/* Copyright © 2026 BestProject Team */
#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_LYRICS_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_LYRICS_H
#include <base/color.h>

#include <engine/textrender.h>

#include <game/client/ui_rect.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace AmfMusicLyricsClockPolicy
{
inline bool SnapshotAdvancedDuringPause(int64_t SnapshotPositionMs, int64_t FrozenPositionMs, int64_t ExistingOffsetMs, int64_t PauseDurationMs)
{
	if(PauseDurationMs <= 0)
		return false;
	const int64_t SnapshotDriftMs = SnapshotPositionMs - (FrozenPositionMs + ExistingOffsetMs);
	const int64_t ToleranceMs = std::clamp(PauseDurationMs / 10, int64_t{150}, int64_t{400});
	return SnapshotDriftMs > 0 && std::llabs(SnapshotDriftMs - PauseDurationMs) <= ToleranceMs;
}

inline bool SnapshotMatchesPausedPosition(int64_t SnapshotPositionMs, int64_t FrozenPositionMs, int64_t ExistingOffsetMs)
{
	return std::llabs(SnapshotPositionMs - (FrozenPositionMs + ExistingOffsetMs)) <= 150;
}
}

namespace AmfMusicLyricsPolicy
{
inline bool HasResolvableTrack(bool HasTitle, bool HasArtist, bool HasLocalSyncedLyrics)
{
	return HasTitle && (HasArtist || HasLocalSyncedLyrics);
}
}

namespace AmfMusicLyricsLayoutPolicy
{
inline float StableCenteredLineTextX(float AreaX, float AreaWidth, float TextWidth, float PixelWidth)
{
	const float X = AreaX + (AreaWidth - TextWidth) * 0.5f;
	return PixelWidth > 0.0f ? std::round(X / PixelWidth) * PixelWidth : X;
}

inline float StableLineTextWidthLimit(float AreaWidth, float PixelWidth)
{
	const float EdgePadding = PixelWidth > 0.0f ? PixelWidth * 1.5f : 0.0f;
	return std::max(0.0f, AreaWidth - EdgePadding * 2.0f);
}

inline bool StableLineNeedsEllipsis(float TextWidth, float AreaWidth, float PixelWidth)
{
	return TextWidth > StableLineTextWidthLimit(AreaWidth, PixelWidth) + 0.001f;
}

inline float StableLineTextY(float AreaY, float AreaHeight, float TextHeight, float MaxCharacterHeight, float PixelHeight)
{
	const float Y = AreaY + (AreaHeight - MaxCharacterHeight) * 0.5f - (TextHeight - MaxCharacterHeight);
	return PixelHeight > 0.0f ? std::round(Y / PixelHeight) * PixelHeight : Y;
}
}

class CUi;
class IHttp;
class IHttpRequest;
struct SLabelProperties;

class CMusicPlayerLyrics
{
public:
	enum class EDisplayState
	{
		Idle,
		Loading,
		Ready,
		NotFound,
		Offline,
	};

	struct SLine
	{
		int64_t m_StartMs = 0;
		std::string m_Text;
	};

	struct SFixedPair
	{
		const SLine *m_pFirst = nullptr;
		const SLine *m_pSecond = nullptr;
		int m_FirstLineIndex = -1;
		int m_ActiveLineIndex = -1;
		int64_t m_PositionMs = 0;
	};

	void Reset();
	void ClearActiveTrack();
	void ClearLayoutState();
	void Disable();
	void Update(IHttp *pHttp, const char *pTitle, const char *pArtist, const char *pAlbum, int64_t DurationMs, int64_t SnapshotPositionMs, bool Playing,
		const char *pLocalSyncedLyrics = nullptr, uint64_t LocalSourceGeneration = 0);
	void ResetClockPauseCompensation();
	void AbortRequest();

	EDisplayState State() const { return m_DisplayState; }
	bool IsActive() const { return !m_ActiveKey.empty() || m_pRequest != nullptr; }
	bool HasSyncedLines() const { return !m_vLines.empty(); }
	const std::vector<SLine> &SyncedLines() const { return m_vLines; }
	int64_t CurrentPositionMs() const;
	SFixedPair CurrentFixedPair() const;

	static float LyricsTextSlotWidth(float Scale, float WidthScale);
	static bool ParseSyncedLyrics(const char *pSyncedLyrics, std::vector<SLine> &vOut);

	// Advance display timers (not-found hold). Call once per frame before PreferredTextSlotWidth.
	void TickDisplay(float Delta);
	// HUD text-slot width for the current lyrics/status/title content, clamped to MaxWidth.
	float PreferredTextSlotWidth(ITextRender *pTextRender, float FontSize, float MaxWidth, float Scale, float WidthScale) const;
	void ResetAdvancedPairAnimation(bool SkipNextPairChange = false);

	void Render(ITextRender *pTextRender, CUi *pUi, const CUIRect &Area, float FontSize, float Delta, float CountdownCenterX,
		float PixelWidth = 0.0f, float PixelHeight = 0.0f);
	void RenderFixedPair(ITextRender *pTextRender, CUi *pUi, const SFixedPair &Pair,
		const CUIRect &FirstArea, const CUIRect &SecondArea, float FontSize, float Delta, float Visibility,
		int AnimationDurationMs, float PixelWidth = 0.0f, float PixelHeight = 0.0f);

private:
	// Display index: -99 = none, negative values = fallback/countdown, >=0 = lyric line.
	static constexpr int LINE_NONE = -99;
	static constexpr int FALLBACK_NO_CONNECTION = -22;
	static constexpr int FALLBACK_ELLIPSIS = -21;
	static constexpr int FALLBACK_NOT_FOUND = -20;
	static constexpr int FALLBACK_TITLE = -19;
	static constexpr int FALLBACK_NO_MEDIA = -18;
	static constexpr int64_t NOT_FOUND_HOLD_MS = 5000;
	static constexpr int64_t OFFLINE_HOLD_MS = 5000;

	struct SCacheEntry
	{
		EDisplayState m_State = EDisplayState::NotFound;
		std::vector<SLine> m_vLines;
	};

	struct SCharMetric
	{
		int m_ByteOffset = 0;
		int m_ByteLength = 0;
		float m_PrefixWidth = 0.0f; // width of text[0 .. byteOffset)
	};

	static std::string BuildCacheKey(const char *pTitle, const char *pArtist, const char *pAlbum, int64_t DurationMs);
	static bool ParseLrcTimestamp(const char *pText, int64_t &OutMs, const char **ppEnd);
	static void MergeConsecutiveIdenticalLines(std::vector<SLine> &vLines);
	static bool IsCountdownIndex(int Index) { return Index >= -3 && Index <= -1; }
	static bool IsFallbackIndex(int Index)
	{
		return Index == FALLBACK_NO_CONNECTION || Index == FALLBACK_ELLIPSIS || Index == FALLBACK_NOT_FOUND || Index == FALLBACK_TITLE || Index == FALLBACK_NO_MEDIA;
	}
	static bool IsMutedFallback(int Index)
	{
		return Index == FALLBACK_NO_CONNECTION || Index == FALLBACK_ELLIPSIS || Index == FALLBACK_NOT_FOUND;
	}
	static int CountdownDigit(int Index) { return -Index; }
	const char *FallbackText(int Index) const;
	int ResolveDisplayLineIndex() const;
	void ApplyCacheEntry(const SCacheEntry &Entry);
	void StartRequest(IHttp *pHttp, const char *pTitle, const char *pArtist, const char *pAlbum, int64_t DurationMs);
	void ProcessRequest(IHttp *pHttp);
	void SyncMediaClock(int64_t SnapshotPositionMs, int64_t DurationMs, bool Playing, bool ForceReset);
	void EnsureLayout(ITextRender *pTextRender, float FontSize, int LineIndex);
	int FindLineIndex(int64_t PositionMs) const;
	float LineProgress(int LineIndex, int64_t PositionMs) const;
	float CountdownProgress(int CountdownIndex, int64_t RemainingMs) const;
	void BuildColorSplits(float ProgressChars, float Alpha, std::vector<STextColorSplit> &vOut) const;
	float PlayheadXInLine(float ProgressChars) const;
	float ComputeTextStartX(float AreaLeft, float AreaWidth, float CenterX, float PlayheadX) const;

	std::string m_ActiveKey;
	std::string m_RequestKey;
	std::string m_FallbackTitle;
	std::string m_FallbackArtist;
	std::string m_FallbackAlbum;
	int64_t m_FallbackDurationMs = 0;
	bool m_FallbackAttempted = false;
	std::string m_TrackTitle;
	EDisplayState m_DisplayState = EDisplayState::Idle;
	std::vector<SLine> m_vLines;
	std::shared_ptr<IHttpRequest> m_pRequest;
	std::unordered_map<std::string, SCacheEntry> m_Cache;
	int64_t m_OfflineRetryAt = 0;
	float m_NotFoundDisplayMs = 0.0f;
	float m_OfflineDisplayMs = 0.0f;
	float m_TitleMarqueeOffset = 0.0f;

	// Independent monotonic playback clock (media snapshots can jump backward).
	int64_t m_ClockPositionMs = 0;
	int64_t m_ClockTick = 0;
	bool m_ClockPlaying = false;
	int64_t m_ClockDurationMs = 0;
	int64_t m_ClockPauseStartedAtTick = 0;
	int64_t m_ClockPauseOffsetMs = 0;

	int m_CurrentLineIndex = LINE_NONE;
	int m_OutgoingLineIndex = LINE_NONE;
	float m_LineTransitionT = 1.0f;
	int m_AdvancedPairStartIndex = LINE_NONE;
	int m_AdvancedOutgoingPairStartIndex = LINE_NONE;
	float m_AdvancedPairTransitionT = 1.0f;
	bool m_AdvancedPairSkipNextChange = false;
	bool m_AdvancedPairSkipFirstRender = false;

	std::string m_LayoutText;
	float m_LayoutFontSize = 0.0f;
	std::vector<SCharMetric> m_vCharMetrics;
	std::vector<STextColorSplit> m_vColorSplits;
	float m_BaseLineWidth = 0.0f;
	float m_LayoutTextHeight = 0.0f;
	float m_LayoutMaxCharacterHeight = 0.0f;
	float m_LayoutMinCharacterBearingY = 0.0f;
	bool m_LayoutValid = false;
};

#endif
