/* Copyright © 2026 BestProject Team */
#include "music_player_lyrics.h"
#include "music_player_lyrics_search.h"
#include <base/math.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/shared/http.h>
#include <engine/shared/json.h>
#include <engine/textrender.h>

#include <game/client/smooth_ui.h>
#include <game/version.h>
#include <game/client/ui.h>
#include <game/localization.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>

namespace
{
	static constexpr float LYRICS_SLOT_WIDTH = 70.0f;
	static constexpr float LYRICS_LINE_SLIDE_MS = 260.0f;
	static constexpr float LYRICS_TITLE_MARQUEE_GAP_FACTOR = 2.5f;
	static constexpr ColorRGBA LYRICS_PASSED_COLOR(1.0f, 1.0f, 1.0f, 1.0f);
	static constexpr ColorRGBA LYRICS_UPCOMING_COLOR(0.45f, 0.45f, 0.48f, 1.0f);
	static constexpr int64_t LYRICS_OFFLINE_RETRY_MS = 15000;
	static constexpr size_t LYRICS_CACHE_MAX = 64;
	static constexpr int64_t LYRICS_SEEK_BACKWARD_RESET_MS = 100;
	static constexpr size_t LYRICS_TEXT_WIDTH_CACHE_SIZE = 128;

	struct STextWidthCacheEntry
	{
		const ITextRender *m_pTextRender = nullptr;
		std::string m_Text;
		float m_FontSize = -1.0f;
		float m_LineWidth = -1.0f;
		int m_Length = -2;
		float m_Width = 0.0f;
		float m_TextHeight = 0.0f;
		float m_MaxCharacterHeight = 0.0f;
		float m_MinCharacterBearingY = 0.0f;
	};

	static std::array<STextWidthCacheEntry, LYRICS_TEXT_WIDTH_CACHE_SIZE> s_aTextWidthCache;

	static float CachedTextWidth(ITextRender *pTextRender, float FontSize, const char *pText, int Length = -1, float LineWidth = -1.0f,
		float *pTextHeight = nullptr, float *pMaxCharacterHeight = nullptr, float *pMinCharacterBearingY = nullptr)
	{
		if(pTextRender == nullptr || pText == nullptr || pText[0] == '\0')
		{
			if(pTextHeight != nullptr)
				*pTextHeight = 0.0f;
			if(pMaxCharacterHeight != nullptr)
				*pMaxCharacterHeight = 0.0f;
			if(pMinCharacterBearingY != nullptr)
				*pMinCharacterBearingY = 0.0f;
			return 0.0f;
		}

		const std::string_view Text(pText);
		size_t Hash = std::hash<std::string_view>{}(Text);
		Hash ^= std::hash<float>{}(FontSize) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		Hash ^= std::hash<int>{}(Length) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		Hash ^= std::hash<float>{}(LineWidth) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		Hash ^= std::hash<const ITextRender *>{}(pTextRender) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		STextWidthCacheEntry &Entry = s_aTextWidthCache[Hash % s_aTextWidthCache.size()];
		if(Entry.m_pTextRender == pTextRender && Entry.m_FontSize == FontSize && Entry.m_Length == Length && Entry.m_LineWidth == LineWidth && Entry.m_Text == Text)
		{
			if(pTextHeight != nullptr)
				*pTextHeight = Entry.m_TextHeight;
			if(pMaxCharacterHeight != nullptr)
				*pMaxCharacterHeight = Entry.m_MaxCharacterHeight;
			if(pMinCharacterBearingY != nullptr)
				*pMinCharacterBearingY = Entry.m_MinCharacterBearingY;
			return Entry.m_Width;
		}

		STextSizeProperties TextSizeProps{};
		TextSizeProps.m_pHeight = &Entry.m_TextHeight;
		TextSizeProps.m_pMaxCharacterHeightInLine = &Entry.m_MaxCharacterHeight;
		TextSizeProps.m_pMinCharacterBearingYInLine = &Entry.m_MinCharacterBearingY;
		Entry.m_Width = pTextRender->TextWidth(FontSize, pText, Length, LineWidth, 0, TextSizeProps);
		Entry.m_pTextRender = pTextRender;
		Entry.m_FontSize = FontSize;
		Entry.m_Length = Length;
		Entry.m_LineWidth = LineWidth;
		Entry.m_Text = Text;
		if(pTextHeight != nullptr)
			*pTextHeight = Entry.m_TextHeight;
		if(pMaxCharacterHeight != nullptr)
			*pMaxCharacterHeight = Entry.m_MaxCharacterHeight;
		if(pMinCharacterBearingY != nullptr)
			*pMinCharacterBearingY = Entry.m_MinCharacterBearingY;
		return Entry.m_Width;
	}

	static void InvalidateTextWidthCache()
	{
		for(STextWidthCacheEntry &Entry : s_aTextWidthCache)
		{
			Entry.m_pTextRender = nullptr;
			Entry.m_Text.clear();
			Entry.m_FontSize = -1.0f;
			Entry.m_LineWidth = -1.0f;
			Entry.m_Length = -2;
			Entry.m_Width = 0.0f;
			Entry.m_TextHeight = 0.0f;
			Entry.m_MaxCharacterHeight = 0.0f;
			Entry.m_MinCharacterBearingY = 0.0f;
		}
	}

	static const char *JsonStringOrEmpty(const json_value *pValue)
	{
		if(pValue == nullptr || pValue == &json_value_none || pValue->type != json_string)
			return "";
		const char *pStr = json_string_get(pValue);
		return pStr != nullptr ? pStr : "";
	}

	// LRC offset is a document-level, signed millisecond adjustment. It is
	// deliberately applied while parsing, not as a player-wide correction:
	// different lyric files can legitimately carry different offsets.
	static bool ParseLrcOffsetTag(const char *pLineStart, const char *pLineEnd, int64_t &OutOffsetMs)
	{
		static constexpr char aTag[] = "offset:";
		if(pLineStart == nullptr || pLineEnd == nullptr || pLineStart >= pLineEnd || *pLineStart != '[')
			return false;

		const char *p = pLineStart + 1;
		for(const char *pTag = aTag; *pTag != '\0'; ++pTag, ++p)
		{
			if(p >= pLineEnd || std::tolower((unsigned char)*p) != *pTag)
				return false;
		}
		while(p < pLineEnd && (*p == ' ' || *p == '\t'))
			++p;

		int Sign = 1;
		if(p < pLineEnd && (*p == '+' || *p == '-'))
		{
			Sign = *p == '-' ? -1 : 1;
			++p;
		}
		if(p >= pLineEnd || !std::isdigit((unsigned char)*p))
			return false;

		int64_t OffsetMs = 0;
		while(p < pLineEnd && std::isdigit((unsigned char)*p))
		{
			const int Digit = *p - '0';
			if(OffsetMs > (std::numeric_limits<int64_t>::max() - Digit) / 10)
				return false;
			OffsetMs = OffsetMs * 10 + Digit;
			++p;
		}
		while(p < pLineEnd && (*p == ' ' || *p == '\t'))
			++p;
		if(p >= pLineEnd || *p != ']')
			return false;
		++p;
		while(p < pLineEnd && (*p == ' ' || *p == '\t'))
			++p;
		if(p != pLineEnd)
			return false;

		OutOffsetMs = Sign > 0 ? OffsetMs : -OffsetMs;
		return true;
	}

	static int64_t ApplyLrcOffset(int64_t TimestampMs, int64_t OffsetMs)
	{
		if(OffsetMs >= 0)
			return TimestampMs > std::numeric_limits<int64_t>::max() - OffsetMs ? std::numeric_limits<int64_t>::max() : TimestampMs + OffsetMs;
		return TimestampMs < -OffsetMs ? 0 : TimestampMs + OffsetMs;
	}
} // namespace

float CMusicPlayerLyrics::LyricsTextSlotWidth(float Scale, float WidthScale)
{
	return LYRICS_SLOT_WIDTH * Scale * WidthScale;
}

void CMusicPlayerLyrics::TickDisplay(float Delta)
{
	if(m_DisplayState == EDisplayState::NotFound)
		m_NotFoundDisplayMs += std::max(0.0f, Delta) * 1000.0f;
	else if(m_DisplayState == EDisplayState::Offline)
		m_OfflineDisplayMs += std::max(0.0f, Delta) * 1000.0f;
}

int CMusicPlayerLyrics::ResolveDisplayLineIndex() const
{
	if(m_DisplayState == EDisplayState::Loading)
		return m_TrackTitle.empty() ? FALLBACK_ELLIPSIS : FALLBACK_TITLE;
	if(m_DisplayState == EDisplayState::NotFound)
		return (m_NotFoundDisplayMs < (float)NOT_FOUND_HOLD_MS) ? FALLBACK_NOT_FOUND : FALLBACK_TITLE;
	if(m_DisplayState == EDisplayState::Offline)
	{
		if(m_OfflineDisplayMs < (float)OFFLINE_HOLD_MS)
			return FALLBACK_NO_CONNECTION;
		if(!m_TrackTitle.empty())
			return FALLBACK_TITLE;
		return FALLBACK_NO_MEDIA;
	}

	if(m_DisplayState != EDisplayState::Ready)
		return LINE_NONE;

	const int64_t PositionMs = CurrentPositionMs();
	int LineIndex = FindLineIndex(PositionMs);
	if(LineIndex < 0 && !m_vLines.empty())
	{
		const int64_t CountdownRemainingMs = m_vLines.front().m_StartMs - PositionMs;
		if(CountdownRemainingMs > 2000)
			return -3;
		if(CountdownRemainingMs > 1000)
			return -2;
		if(CountdownRemainingMs > 0)
			return -1;
		return 0;
	}
	if(m_ClockPlaying && m_CurrentLineIndex >= 0 && LineIndex >= 0 && LineIndex < m_CurrentLineIndex)
		return m_CurrentLineIndex;
	return LineIndex;
}

float CMusicPlayerLyrics::PreferredTextSlotWidth(ITextRender *pTextRender, float FontSize, float MaxWidth, float Scale, float WidthScale) const
{
	const float ClampedMax = std::max(0.0f, MaxWidth);
	if(ClampedMax <= 0.0f)
		return 0.0f;

	// The no-media fallback and track title shrink to content; lyrics, errors, and countdown keep full width.
	const int LineIndex = ResolveDisplayLineIndex();
	const bool ShowNoMedia = m_DisplayState == EDisplayState::Idle || LineIndex == FALLBACK_NO_MEDIA;
	const bool ShowTitle = LineIndex == FALLBACK_TITLE;
	if(!ShowNoMedia && !ShowTitle)
		return ClampedMax;

	const char *pText = ShowNoMedia ? TCLocalize("No media", "AMF Client") : FallbackText(FALLBACK_TITLE);
	if(pTextRender == nullptr || pText == nullptr || pText[0] == '\0')
		return ClampedMax;

	const float Pad = 1.2f * Scale * WidthScale;
	const float TextW = CachedTextWidth(pTextRender, FontSize, pText);
	return std::clamp(TextW + Pad * 2.0f, 0.0f, ClampedMax);
}

void CMusicPlayerLyrics::Reset()
{
	AbortRequest();
	m_ActiveKey.clear();
	m_RequestKey.clear();
	m_DisplayState = EDisplayState::Idle;
	m_vLines.clear();
	m_OfflineRetryAt = 0;
	ClearActiveTrack();
}

void CMusicPlayerLyrics::ClearActiveTrack()
{
	InvalidateTextWidthCache();
	ResetAdvancedPairAnimation();
	m_CurrentLineIndex = LINE_NONE;
	m_OutgoingLineIndex = LINE_NONE;
	m_LineTransitionT = 1.0f;
	m_LayoutValid = false;
	m_LayoutText.clear();
	m_vCharMetrics.clear();
	m_BaseLineWidth = 0.0f;
	m_LayoutTextHeight = 0.0f;
	m_LayoutMaxCharacterHeight = 0.0f;
	m_LayoutMinCharacterBearingY = 0.0f;
	m_NotFoundDisplayMs = 0.0f;
	m_OfflineDisplayMs = 0.0f;
	m_TitleMarqueeOffset = 0.0f;
	m_ClockPositionMs = 0;
	m_ClockTick = 0;
	m_ClockPlaying = false;
	m_ClockDurationMs = 0;
	m_ClockPauseStartedAtTick = 0;
	m_ClockPauseOffsetMs = 0;
}

void CMusicPlayerLyrics::ClearLayoutState()
{
	InvalidateTextWidthCache();
	ResetAdvancedPairAnimation();
	m_CurrentLineIndex = LINE_NONE;
	m_OutgoingLineIndex = LINE_NONE;
	m_LineTransitionT = 1.0f;
	m_LayoutValid = false;
	m_LayoutText.clear();
	m_vCharMetrics.clear();
	m_BaseLineWidth = 0.0f;
	m_LayoutTextHeight = 0.0f;
	m_LayoutMaxCharacterHeight = 0.0f;
	m_LayoutMinCharacterBearingY = 0.0f;
}

void CMusicPlayerLyrics::ResetAdvancedPairAnimation(bool SkipNextPairChange)
{
	m_AdvancedPairStartIndex = LINE_NONE;
	m_AdvancedOutgoingPairStartIndex = LINE_NONE;
	m_AdvancedPairTransitionT = 1.0f;
	m_AdvancedPairSkipNextChange = SkipNextPairChange;
	m_AdvancedPairSkipFirstRender = SkipNextPairChange;
}

void CMusicPlayerLyrics::Disable()
{
	if(!IsActive() && m_DisplayState == EDisplayState::Idle)
		return;
	AbortRequest();
	m_ActiveKey.clear();
	m_DisplayState = EDisplayState::Idle;
	m_vLines.clear();
	m_OfflineRetryAt = 0;
	ClearActiveTrack();
}

void CMusicPlayerLyrics::AbortRequest()
{
	if(m_pRequest)
	{
		m_pRequest->Abort();
		m_pRequest.reset();
	}
	m_RequestKey.clear();
}

std::string CMusicPlayerLyrics::BuildCacheKey(const char *pTitle, const char *pArtist, const char *pAlbum, int64_t DurationMs)
{
	(void)pAlbum;
	(void)DurationMs;
	std::string Key;
	Key.reserve(128);
	Key += "v3|";
	Key += pArtist ? pArtist : "";
	Key += '|';
	Key += pTitle ? pTitle : "";
	return Key;
}

bool CMusicPlayerLyrics::ParseLrcTimestamp(const char *pText, int64_t &OutMs, const char **ppEnd)
{
	if(pText == nullptr || pText[0] != '[')
		return false;

	int Minutes = 0;
	int Seconds = 0;
	int Fraction = 0;
	int FractionDigits = 0;
	const char *p = pText + 1;
	if(!std::isdigit((unsigned char)*p))
		return false;

	while(std::isdigit((unsigned char)*p))
	{
		Minutes = Minutes * 10 + (*p - '0');
		++p;
	}
	if(*p != ':')
		return false;
	++p;
	if(!std::isdigit((unsigned char)*p))
		return false;
	while(std::isdigit((unsigned char)*p))
	{
		Seconds = Seconds * 10 + (*p - '0');
		++p;
	}
	if(*p == '.' || *p == ',')
	{
		++p;
		while(std::isdigit((unsigned char)*p) && FractionDigits < 3)
		{
			Fraction = Fraction * 10 + (*p - '0');
			++FractionDigits;
			++p;
		}
		while(std::isdigit((unsigned char)*p))
			++p;
	}
	if(*p != ']')
		return false;
	++p;

	while(FractionDigits > 0 && FractionDigits < 3)
	{
		Fraction *= 10;
		++FractionDigits;
	}

	OutMs = (int64_t)Minutes * 60000 + (int64_t)Seconds * 1000 + Fraction;
	if(ppEnd)
		*ppEnd = p;
	return true;
}

bool CMusicPlayerLyrics::ParseSyncedLyrics(const char *pSyncedLyrics, std::vector<SLine> &vOut)
{
	vOut.clear();
	if(pSyncedLyrics == nullptr || pSyncedLyrics[0] == '\0')
		return false;

	const char *p = pSyncedLyrics;
	std::vector<int64_t> vTimestamps;
	int64_t OffsetMs = 0;
	while(*p)
	{
		while(*p == '\r' || *p == '\n')
			++p;
		if(*p == '\0')
			break;

		const char *pLineStart = p;
		while(*p && *p != '\n' && *p != '\r')
			++p;
		const char *pLineEnd = p;
		int64_t ParsedOffsetMs = 0;
		if(ParseLrcOffsetTag(pLineStart, pLineEnd, ParsedOffsetMs))
		{
			OffsetMs = ParsedOffsetMs;
			continue;
		}

		vTimestamps.clear();
		const char *pCursor = pLineStart;
		while(pCursor < pLineEnd)
		{
			int64_t TimestampMs = 0;
			const char *pAfter = nullptr;
			if(!ParseLrcTimestamp(pCursor, TimestampMs, &pAfter) || pAfter == nullptr || pAfter > pLineEnd)
				break;
			vTimestamps.push_back(TimestampMs);
			pCursor = pAfter;
		}

		while(pCursor < pLineEnd && (*pCursor == ' ' || *pCursor == '\t'))
			++pCursor;

		if(vTimestamps.empty())
			continue;

		std::string Text(pCursor, pLineEnd);
		while(!Text.empty() && (Text.back() == ' ' || Text.back() == '\t'))
			Text.pop_back();

		if(Text.empty())
			continue;

		for(int64_t TimestampMs : vTimestamps)
		{
			SLine Line;
			Line.m_StartMs = TimestampMs;
			Line.m_Text = Text;
			vOut.push_back(std::move(Line));
		}
	}

	if(vOut.empty())
		return false;
	if(OffsetMs != 0)
	{
		for(SLine &Line : vOut)
			Line.m_StartMs = ApplyLrcOffset(Line.m_StartMs, OffsetMs);
	}

	std::stable_sort(vOut.begin(), vOut.end(), [](const SLine &A, const SLine &B) {
		return A.m_StartMs < B.m_StartMs;
	});
	MergeConsecutiveIdenticalLines(vOut);
	return !vOut.empty();
}

void CMusicPlayerLyrics::MergeConsecutiveIdenticalLines(std::vector<SLine> &vLines)
{
	if(vLines.size() < 2)
		return;

	// Only drop near-duplicate timestamps of the same text (e.g. [01:00.00][01:00.05]).
	// Merging repeats that span seconds makes karaoke progress crawl through one line.
	static constexpr int64_t NearDuplicateMs = 150;

	std::vector<SLine> vMerged;
	vMerged.reserve(vLines.size());
	for(SLine &Line : vLines)
	{
		if(!vMerged.empty() &&
			vMerged.back().m_Text == Line.m_Text &&
			Line.m_StartMs - vMerged.back().m_StartMs <= NearDuplicateMs)
		{
			continue;
		}
		vMerged.push_back(std::move(Line));
	}
	vLines = std::move(vMerged);
}

void CMusicPlayerLyrics::ApplyCacheEntry(const SCacheEntry &Entry)
{
	m_DisplayState = Entry.m_State;
	m_vLines = Entry.m_vLines;
	ClearLayoutState();
	if(Entry.m_State == EDisplayState::NotFound)
		m_NotFoundDisplayMs = 0.0f;
}

void CMusicPlayerLyrics::StartRequest(IHttp *pHttp, const char *pTitle, const char *pArtist, const char *pAlbum, int64_t DurationMs)
{
	if(pHttp == nullptr)
	{
		m_DisplayState = EDisplayState::Offline;
		return;
	}

	AbortRequest();

	char aEscapedTitle[512];
	char aEscapedArtist[512];
	char aEscapedAlbum[512];
	EscapeUrl(aEscapedTitle, pTitle ? pTitle : "");
	EscapeUrl(aEscapedArtist, pArtist ? pArtist : "");
	EscapeUrl(aEscapedAlbum, pAlbum ? pAlbum : "");

	const int DurationSec = (int)((std::max<int64_t>(0, DurationMs) + 500) / 1000);
	char aUrl[2048];
	if(DurationSec >= 1 && DurationSec <= 3600)
	{
		str_format(aUrl, sizeof(aUrl),
			"https://lrclib.net/api/get?track_name=%s&artist_name=%s&album_name=%s&duration=%d",
			aEscapedTitle, aEscapedArtist, aEscapedAlbum, DurationSec);
	}
	else
	{
		str_format(aUrl, sizeof(aUrl),
			"https://lrclib.net/api/get?track_name=%s&artist_name=%s&album_name=%s",
			aEscapedTitle, aEscapedArtist, aEscapedAlbum);
	}

	m_pRequest = HttpGet(aUrl);
	m_pRequest->Timeout(CTimeout{10000, 0, 500, 10});
	m_pRequest->LogProgress(HTTPLOG::FAILURE);
	m_pRequest->FailOnErrorStatus(false);
	m_pRequest->HeaderString("Lrclib-Client", "AMF Client/" AMF_CLIENT_VERSION " (https://github.com/AlyaDDNet/AMF-Client)");
	m_RequestKey = m_ActiveKey;
	m_DisplayState = EDisplayState::Loading;
	pHttp->Run(m_pRequest);
}

void CMusicPlayerLyrics::ProcessRequest(IHttp *pHttp)
{
	if(!m_pRequest || !m_pRequest->Done())
		return;

	std::shared_ptr<CHttpRequest> pFinished = m_pRequest;
	m_pRequest.reset();
	const std::string FinishedKey = m_RequestKey;
	m_RequestKey.clear();
	const bool ApplyToActive = !FinishedKey.empty() && FinishedKey == m_ActiveKey;

	auto FailOffline = [&]() {
		if(!ApplyToActive)
			return;
		m_DisplayState = EDisplayState::Offline;
		m_vLines.clear();
		ClearActiveTrack();
		m_OfflineRetryAt = time_get() + time_freq() * LYRICS_OFFLINE_RETRY_MS / 1000;
	};

	// Done() is also true for ERROR/ABORTED — must not call StatusCode() unless DONE.
	if(pFinished->State() != EHttpState::DONE)
	{
		FailOffline();
		return;
	}

	const int StatusCode = pFinished->StatusCode();
	if(StatusCode == 0 || (StatusCode != 404 && (StatusCode < 200 || StatusCode >= 300)))
	{
		FailOffline();
		return;
	}
	if(StatusCode == 404 && ApplyToActive && !m_FallbackAttempted && !m_FallbackTitle.empty() && m_FallbackDurationMs > 0)
	{
		m_FallbackAttempted = true;
		StartRequest(pHttp, m_FallbackTitle.c_str(), m_FallbackArtist.c_str(), m_FallbackAlbum.c_str(), m_FallbackDurationMs);
		return;
	}

	SCacheEntry Entry;
	Entry.m_State = EDisplayState::NotFound;
	if(StatusCode != 404)
	{
		json_value *pRoot = pFinished->ResultJson();
		if(pRoot != nullptr && pRoot != &json_value_none && pRoot->type == json_object)
		{
			bool Valid = true;
			if(m_FallbackAttempted)
			{
				const json_value *pDuration = json_object_get(pRoot, "duration");
				const double Duration = pDuration && pDuration->type == json_double ? pDuration->u.dbl :
					pDuration && pDuration->type == json_integer ? (double)pDuration->u.integer : 0.0;
				Valid = str_utf8_comp_nocase(JsonStringOrEmpty(json_object_get(pRoot, "trackName")), m_FallbackTitle.c_str()) == 0 &&
					str_utf8_comp_nocase(JsonStringOrEmpty(json_object_get(pRoot, "artistName")), m_FallbackArtist.c_str()) == 0 &&
					Duration > 0 && std::abs(Duration * 1000.0 - m_FallbackDurationMs) <= 2000.0;
			}
			const char *pSynced = JsonStringOrEmpty(json_object_get(pRoot, "syncedLyrics"));
			if(Valid && ParseSyncedLyrics(pSynced, Entry.m_vLines) &&
				(!m_FallbackAttempted || Entry.m_vLines.back().m_StartMs <= m_FallbackDurationMs + 2000))
				Entry.m_State = EDisplayState::Ready;
			else
				Entry.m_vLines.clear();
		}
		if(pRoot)
			json_value_free(pRoot);
	}

	if(!FinishedKey.empty())
	{
		if(m_Cache.size() >= LYRICS_CACHE_MAX)
			m_Cache.clear();
		m_Cache[FinishedKey] = Entry;
	}
	if(ApplyToActive)
		ApplyCacheEntry(Entry);
}

int64_t CMusicPlayerLyrics::CurrentPositionMs() const
{
	int64_t Position = std::max<int64_t>(0, m_ClockPositionMs);
	if(m_ClockPlaying && m_ClockTick > 0)
		Position += ((time_get() - m_ClockTick) * 1000) / time_freq();
	if(m_ClockDurationMs > 0)
		Position = std::min(Position, m_ClockDurationMs);
	return Position;
}

void CMusicPlayerLyrics::ResetClockPauseCompensation()
{
	m_ClockPauseStartedAtTick = 0;
	m_ClockPauseOffsetMs = 0;
}

CMusicPlayerLyrics::SFixedPair CMusicPlayerLyrics::CurrentFixedPair() const
{
	SFixedPair Result;
	if(m_DisplayState != EDisplayState::Ready || m_vLines.empty())
		return Result;

	Result.m_PositionMs = CurrentPositionMs();
	Result.m_ActiveLineIndex = FindLineIndex(Result.m_PositionMs);
	Result.m_FirstLineIndex = Result.m_ActiveLineIndex < 0 ? 0 : (Result.m_ActiveLineIndex / 2) * 2;
	if(Result.m_FirstLineIndex >= (int)m_vLines.size())
		return SFixedPair{};
	Result.m_pFirst = &m_vLines[Result.m_FirstLineIndex];
	if(Result.m_FirstLineIndex + 1 < (int)m_vLines.size() && !m_vLines[Result.m_FirstLineIndex + 1].m_Text.empty())
		Result.m_pSecond = &m_vLines[Result.m_FirstLineIndex + 1];
	return Result;
}

void CMusicPlayerLyrics::RenderFixedPair(ITextRender *pTextRender, CUi *pUi, const SFixedPair &Pair,
	const CUIRect &FirstArea, const CUIRect &SecondArea, float FontSize, float Delta, float Visibility,
	int AnimationDurationMs, float PixelWidth, float PixelHeight)
{
	if(pTextRender == nullptr || pUi == nullptr || Pair.m_pFirst == nullptr || Pair.m_FirstLineIndex < 0 ||
		FirstArea.w <= 0.0f || FirstArea.h <= 0.0f)
		return;
	if(m_vColorSplits.capacity() < 3)
		m_vColorSplits.reserve(3);
	const auto Snap = [](float PixelSize, float Coordinate) {
		return PixelSize > 0.0f ? roundf(Coordinate / PixelSize) * PixelSize : Coordinate;
	};
	const auto SnapArea = [&](const CUIRect &Area) {
		const float Left = Snap(PixelWidth, Area.x);
		const float Top = Snap(PixelHeight, Area.y);
		const float Right = Snap(PixelWidth, Area.x + Area.w);
		const float Bottom = Snap(PixelHeight, Area.y + Area.h);
		return CUIRect{Left, Top, std::max(PixelWidth, Right - Left), std::max(PixelHeight, Bottom - Top)};
	};

	auto DrawLine = [&](int LineIndex, const CUIRect &Area, int ColorMode, int64_t PositionMs) {
		if(LineIndex < 0 || LineIndex >= (int)m_vLines.size() || Area.w <= 0.0f || Area.h <= 0.0f)
			return;
		const CUIRect TextArea = SnapArea(Area);
		const char *pText = m_vLines[LineIndex].m_Text.c_str();
		float TextWidth = 0.0f;
		float TextHeight = 0.0f;
		float MaxCharacterHeight = 0.0f;
		float MinCharacterBearingY = 0.0f;
		if(ColorMode == 0)
		{
			EnsureLayout(pTextRender, FontSize, LineIndex);
			if(!m_LayoutValid || m_vCharMetrics.empty())
				return;
			pText = m_LayoutText.c_str();
			TextWidth = m_BaseLineWidth;
			TextHeight = m_LayoutTextHeight;
			MaxCharacterHeight = m_LayoutMaxCharacterHeight;
			MinCharacterBearingY = m_LayoutMinCharacterBearingY;
		}
		else
			TextWidth = CachedTextWidth(pTextRender, FontSize, pText, -1, -1.0f,
				&TextHeight, &MaxCharacterHeight, &MinCharacterBearingY);
		const float TextWidthLimit = AmfMusicLyricsLayoutPolicy::StableLineTextWidthLimit(TextArea.w, PixelWidth);
		const bool NeedsEllipsis = AmfMusicLyricsLayoutPolicy::StableLineNeedsEllipsis(TextWidth, TextArea.w, PixelWidth);
		if(NeedsEllipsis)
			TextWidth = pTextRender->TextWidth(FontSize, pText, -1, TextWidthLimit, TEXTFLAG_ELLIPSIS_AT_END);

		const float TextStartX = AmfMusicLyricsLayoutPolicy::StableCenteredLineTextX(
			TextArea.x, TextArea.w, TextWidth, PixelWidth);
		const float GlyphOverflow = std::max(0.0f, (MaxCharacterHeight - TextArea.h) * 0.5f);
		const float DescenderOverflow = std::max(0.0f, -MinCharacterBearingY);
		CUIRect Clip = TextArea;
		Clip.y -= GlyphOverflow;
		Clip.h += GlyphOverflow * 2.0f + DescenderOverflow;
		pUi->ClipEnable(&Clip);

		if(ColorMode == 0)
		{
			const float ProgressChars = LineProgress(LineIndex, PositionMs) * (float)m_vCharMetrics.size();
			BuildColorSplits(ProgressChars, 1.0f, m_vColorSplits);
			pTextRender->TextColor(LYRICS_UPCOMING_COLOR);
		}
		else
		{
			const ColorRGBA TextColor = ColorMode == 1 ? LYRICS_UPCOMING_COLOR.WithAlpha(0.94f * Visibility) : LYRICS_PASSED_COLOR;
			m_vColorSplits.clear();
			m_vColorSplits.emplace_back(0, -1, TextColor);
			pTextRender->TextColor(TextColor);
		}

		CTextCursor Cursor;
		Cursor.m_FontSize = FontSize;
		Cursor.m_Flags = TEXTFLAG_RENDER | (NeedsEllipsis ? TEXTFLAG_ELLIPSIS_AT_END : 0);
		Cursor.m_LineWidth = NeedsEllipsis ? TextWidthLimit : -1.0f;
		const float TextY = AmfMusicLyricsLayoutPolicy::StableLineTextY(
			TextArea.y, TextArea.h, TextHeight, MaxCharacterHeight, PixelHeight);
		Cursor.SetPosition(vec2(TextStartX, TextY));
		Cursor.m_vColorSplits = m_vColorSplits;
		pTextRender->TextEx(&Cursor, pText, -1);
		pUi->ClipDisable();
	};

	auto RenderPair = [&](const SFixedPair &RenderPairData, float YOffset, bool Completed) {
		CUIRect FirstLineArea = FirstArea;
		CUIRect SecondLineArea = SecondArea;
		FirstLineArea.y += YOffset;
		SecondLineArea.y += YOffset;
		const int FirstIndex = RenderPairData.m_FirstLineIndex;
		const int SecondIndex = FirstIndex + 1;
		if(Completed)
		{
			DrawLine(FirstIndex, FirstLineArea, 2, RenderPairData.m_PositionMs);
			DrawLine(SecondIndex, SecondLineArea, 2, RenderPairData.m_PositionMs);
		}
		else if(RenderPairData.m_ActiveLineIndex == FirstIndex)
		{
			DrawLine(FirstIndex, FirstLineArea, 0, RenderPairData.m_PositionMs);
			DrawLine(SecondIndex, SecondLineArea, 1, RenderPairData.m_PositionMs);
		}
		else if(RenderPairData.m_pSecond != nullptr && RenderPairData.m_ActiveLineIndex == SecondIndex)
		{
			DrawLine(FirstIndex, FirstLineArea, 2, RenderPairData.m_PositionMs);
			DrawLine(SecondIndex, SecondLineArea, 0, RenderPairData.m_PositionMs);
		}
		else
		{
			DrawLine(FirstIndex, FirstLineArea, 1, RenderPairData.m_PositionMs);
			DrawLine(SecondIndex, SecondLineArea, 1, RenderPairData.m_PositionMs);
		}
	};

	bool StartedTransition = false;
	if(AnimationDurationMs <= 0)
	{
		m_AdvancedPairStartIndex = Pair.m_FirstLineIndex;
		m_AdvancedOutgoingPairStartIndex = LINE_NONE;
		m_AdvancedPairTransitionT = 1.0f;
		m_AdvancedPairSkipNextChange = false;
		m_AdvancedPairSkipFirstRender = false;
	}
	else if(m_AdvancedPairStartIndex == LINE_NONE)
		m_AdvancedPairStartIndex = Pair.m_FirstLineIndex;
	else if(Pair.m_FirstLineIndex != m_AdvancedPairStartIndex)
	{
		const int PreviousPairStartIndex = m_AdvancedPairStartIndex;
		const bool SkipPairChange = m_AdvancedPairSkipNextChange;
		const bool CanAnimatePairChange = !SkipPairChange && m_AdvancedOutgoingPairStartIndex == LINE_NONE &&
			Pair.m_FirstLineIndex == PreviousPairStartIndex + 2 && Pair.m_pSecond != nullptr &&
			PreviousPairStartIndex >= 0 && PreviousPairStartIndex + 1 < (int)m_vLines.size();
		if(SkipPairChange)
		{
			m_AdvancedPairStartIndex = Pair.m_FirstLineIndex;
			m_AdvancedOutgoingPairStartIndex = LINE_NONE;
			m_AdvancedPairTransitionT = 1.0f;
			m_AdvancedPairSkipNextChange = false;
			m_AdvancedPairSkipFirstRender = false;
		}
		else if(CanAnimatePairChange)
		{
			m_AdvancedOutgoingPairStartIndex = PreviousPairStartIndex;
			m_AdvancedPairTransitionT = 0.0f;
			m_AdvancedPairStartIndex = Pair.m_FirstLineIndex;
			StartedTransition = true;
		}
		else
		{
			m_AdvancedPairStartIndex = Pair.m_FirstLineIndex;
			m_AdvancedOutgoingPairStartIndex = LINE_NONE;
			m_AdvancedPairTransitionT = 1.0f;
		}
	}
	else if(m_AdvancedPairSkipNextChange && !m_AdvancedPairSkipFirstRender)
		m_AdvancedPairSkipNextChange = false;
	if(m_AdvancedPairSkipFirstRender)
		m_AdvancedPairSkipFirstRender = false;

	if(m_AdvancedOutgoingPairStartIndex == LINE_NONE || AnimationDurationMs <= 0)
	{
		RenderPair(Pair, 0.0f, false);
		return;
	}

	if(!StartedTransition)
		m_AdvancedPairTransitionT = std::min(1.0f, m_AdvancedPairTransitionT + std::max(0.0f, Delta) * 1000.0f / AnimationDurationMs);
	if(m_AdvancedPairTransitionT >= 1.0f)
	{
		m_AdvancedOutgoingPairStartIndex = LINE_NONE;
		m_AdvancedPairTransitionT = 1.0f;
		RenderPair(Pair, 0.0f, false);
		return;
	}

	const int OutgoingIndex = m_AdvancedOutgoingPairStartIndex;
	if(OutgoingIndex < 0 || OutgoingIndex + 1 >= (int)m_vLines.size())
	{
		ResetAdvancedPairAnimation();
		m_AdvancedPairStartIndex = Pair.m_FirstLineIndex;
		RenderPair(Pair, 0.0f, false);
		return;
	}

	const float PairTop = FirstArea.y;
	const float PairBottom = SecondArea.h > 0.0f ? SecondArea.y + SecondArea.h : FirstArea.y + FirstArea.h;
	const float PairHeight = PairBottom - PairTop;
	if(PairHeight <= 0.0f || SecondArea.h <= 0.0f)
	{
		m_AdvancedOutgoingPairStartIndex = LINE_NONE;
		m_AdvancedPairTransitionT = 1.0f;
		RenderPair(Pair, 0.0f, false);
		return;
	}

	SFixedPair OutgoingPair;
	OutgoingPair.m_pFirst = &m_vLines[OutgoingIndex];
	OutgoingPair.m_pSecond = &m_vLines[OutgoingIndex + 1];
	OutgoingPair.m_FirstLineIndex = OutgoingIndex;
	OutgoingPair.m_ActiveLineIndex = OutgoingIndex + 1;
	OutgoingPair.m_PositionMs = Pair.m_PositionMs;

	const float EasedT = SmoothUiEaseOutCubic(m_AdvancedPairTransitionT);
	const float Slide = EasedT * PairHeight;
	float PairDescenderOverflow = 0.0f;
	auto GlyphOverflow = [&](const SLine *pLine, const CUIRect &Area) {
		if(pLine == nullptr || Area.h <= 0.0f)
			return 0.0f;
		float MaxCharacterHeight = 0.0f;
		float MinCharacterBearingY = 0.0f;
		CachedTextWidth(pTextRender, FontSize, pLine->m_Text.c_str(), -1, -1.0f,
			nullptr, &MaxCharacterHeight, &MinCharacterBearingY);
		PairDescenderOverflow = std::max(PairDescenderOverflow, std::max(0.0f, -MinCharacterBearingY));
		return std::max(0.0f, (MaxCharacterHeight - Area.h) * 0.5f);
	};
	const float PairClipOverflow = std::max({
		GlyphOverflow(Pair.m_pFirst, FirstArea), GlyphOverflow(Pair.m_pSecond, SecondArea),
		GlyphOverflow(OutgoingPair.m_pFirst, FirstArea), GlyphOverflow(OutgoingPair.m_pSecond, SecondArea)});
	CUIRect PairClip{FirstArea.x, PairTop - PairClipOverflow, FirstArea.w,
		PairHeight + PairClipOverflow * 2.0f + PairDescenderOverflow};
	pUi->ClipEnable(&PairClip);
	RenderPair(OutgoingPair, -Slide, true);
	RenderPair(Pair, PairHeight - Slide, false);
	pUi->ClipDisable();
}

void CMusicPlayerLyrics::SyncMediaClock(int64_t SnapshotPositionMs, int64_t DurationMs, bool Playing, bool ForceReset)
{
	SnapshotPositionMs = std::max<int64_t>(0, SnapshotPositionMs);
	m_ClockDurationMs = std::max<int64_t>(0, DurationMs);
	const int64_t Now = time_get();
	const int64_t PreviousPositionMs = CurrentPositionMs();
	if(ForceReset || m_ClockTick == 0)
	{
		m_ClockPositionMs = SnapshotPositionMs;
		m_ClockTick = Now;
		m_ClockPlaying = Playing;
		m_ClockPauseStartedAtTick = 0;
		m_ClockPauseOffsetMs = 0;
		return;
	}
	if(!Playing)
	{
		if(m_ClockPlaying)
		{
			// Freeze at the last locally interpolated character position. Provider
			// snapshots can still advance for the duration of a pause command.
			m_ClockPositionMs = PreviousPositionMs;
			m_ClockPauseStartedAtTick = Now;
		}
		else if(m_ClockPauseStartedAtTick == 0)
			m_ClockPauseStartedAtTick = Now;
		m_ClockTick = Now;
		m_ClockPlaying = false;
		return;
	}

	if(!m_ClockPlaying && m_ClockPauseStartedAtTick > 0)
	{
		const int64_t PauseTicks = std::max<int64_t>(0, Now - m_ClockPauseStartedAtTick);
		const int64_t PauseDurationMs = (PauseTicks / time_freq()) * 1000 + ((PauseTicks % time_freq()) * 1000) / time_freq();
		if(AmfMusicLyricsClockPolicy::SnapshotAdvancedDuringPause(SnapshotPositionMs, PreviousPositionMs, m_ClockPauseOffsetMs, PauseDurationMs))
			m_ClockPauseOffsetMs += SnapshotPositionMs - (PreviousPositionMs + m_ClockPauseOffsetMs);
		else if(!AmfMusicLyricsClockPolicy::SnapshotMatchesPausedPosition(SnapshotPositionMs, PreviousPositionMs, m_ClockPauseOffsetMs))
			m_ClockPauseOffsetMs = 0;
		m_ClockPauseStartedAtTick = 0;
	}

	int64_t CorrectedPositionMs = std::max<int64_t>(0, SnapshotPositionMs - m_ClockPauseOffsetMs);
	if(m_ClockPauseOffsetMs > 0 && std::llabs(SnapshotPositionMs - (PreviousPositionMs + m_ClockPauseOffsetMs)) > 350)
	{
		// A discontinuity after pause compensation is a seek or provider correction.
		m_ClockPauseOffsetMs = 0;
		CorrectedPositionMs = SnapshotPositionMs;
	}
	const int64_t PositionCorrectionMs = CorrectedPositionMs - PreviousPositionMs;
	if(PositionCorrectionMs > LYRICS_SEEK_BACKWARD_RESET_MS || PositionCorrectionMs < -LYRICS_SEEK_BACKWARD_RESET_MS)
		ResetAdvancedPairAnimation();
	if(m_ClockPlaying && CorrectedPositionMs + LYRICS_SEEK_BACKWARD_RESET_MS < PreviousPositionMs)
		ClearLayoutState();

	// Follow extrapolated media position 1:1. ApplySnapshot no longer sawtooths
	// backwards on stale polls, so this stays smooth and on timing.
	m_ClockPositionMs = CorrectedPositionMs;
	m_ClockTick = Now;
	m_ClockPlaying = true;
	if(m_ClockDurationMs > 0)
		m_ClockPositionMs = std::min(m_ClockPositionMs, m_ClockDurationMs);
}

void CMusicPlayerLyrics::Update(IHttp *pHttp, const char *pTitle, const char *pArtist, const char *pAlbum, int64_t DurationMs, int64_t SnapshotPositionMs, bool Playing,
	const char *pLocalSyncedLyrics, uint64_t LocalSourceGeneration)
{
	ProcessRequest(pHttp);

	m_TrackTitle = (pTitle != nullptr && pTitle[0] != '\0') ? pTitle : "";

	const bool HasTitle = pTitle && pTitle[0] != '\0';
	const bool HasIdentity = pTitle && pTitle[0] != '\0' && pArtist && pArtist[0] != '\0';
	const bool HasLocalLyrics = pLocalSyncedLyrics && pLocalSyncedLyrics[0] != '\0';
	if(!AmfMusicLyricsPolicy::HasResolvableTrack(HasTitle, pArtist && pArtist[0] != '\0', HasLocalLyrics))
	{
		if(!m_ActiveKey.empty())
		{
			AbortRequest();
			m_ActiveKey.clear();
			m_DisplayState = EDisplayState::Idle;
			m_vLines.clear();
			m_TrackTitle.clear();
			ClearActiveTrack();
		}
		return;
	}

	std::string Key = BuildCacheKey(pTitle, pArtist, pAlbum, DurationMs);
	if(HasLocalLyrics)
		Key += "|local:" + std::to_string(LocalSourceGeneration);
	const bool NewTrack = Key != m_ActiveKey;
	if(NewTrack)
	{
		AbortRequest();
		m_FallbackAttempted = false;
		m_FallbackTitle = AmfLyricsSearch::RemoveOfficialSuffix(pTitle);
		if(m_FallbackTitle == pTitle) m_FallbackTitle.clear();
		m_FallbackArtist = pArtist;
		m_FallbackAlbum = pAlbum ? pAlbum : "";
		m_FallbackDurationMs = DurationMs;
		m_ActiveKey = Key;
		m_vLines.clear();
		ClearActiveTrack();
		m_OfflineRetryAt = 0;
		SyncMediaClock(SnapshotPositionMs, DurationMs, Playing, true);
		if(HasLocalLyrics)
		{
			std::vector<SLine> vLocalLines;
			if(ParseSyncedLyrics(pLocalSyncedLyrics, vLocalLines))
			{
				m_DisplayState = EDisplayState::Ready;
				m_vLines = std::move(vLocalLines);
				return;
			}
		}
		if(!HasIdentity)
		{
			m_DisplayState = EDisplayState::NotFound;
			return;
		}

		const auto It = m_Cache.find(Key);
		if(It != m_Cache.end())
		{
			ApplyCacheEntry(It->second);
			return;
		}

		m_DisplayState = EDisplayState::Loading;
		StartRequest(pHttp, pTitle, pArtist, pAlbum, DurationMs);
		return;
	}

	SyncMediaClock(SnapshotPositionMs, DurationMs, Playing, false);

	if(m_DisplayState == EDisplayState::Offline && !m_pRequest)
	{
		if(m_OfflineRetryAt == 0 || time_get() >= m_OfflineRetryAt)
		{
			m_FallbackAttempted = false;
			StartRequest(pHttp, pTitle, pArtist, pAlbum, DurationMs);
		}
	}
}

int CMusicPlayerLyrics::FindLineIndex(int64_t PositionMs) const
{
	if(m_vLines.empty())
		return -1;
	if(PositionMs < m_vLines.front().m_StartMs)
		return -1;

	int Lo = 0;
	int Hi = (int)m_vLines.size() - 1;
	int Best = 0;
	while(Lo <= Hi)
	{
		const int Mid = Lo + (Hi - Lo) / 2;
		if(m_vLines[Mid].m_StartMs <= PositionMs)
		{
			Best = Mid;
			Lo = Mid + 1;
		}
		else
		{
			Hi = Mid - 1;
		}
	}
	return Best;
}

float CMusicPlayerLyrics::LineProgress(int LineIndex, int64_t PositionMs) const
{
	if(LineIndex < 0 || LineIndex >= (int)m_vLines.size())
		return 0.0f;

	const int64_t StartMs = m_vLines[LineIndex].m_StartMs;
	int64_t EndMs = StartMs + 4000;
	if(LineIndex + 1 < (int)m_vLines.size())
		EndMs = std::max(StartMs + 1, m_vLines[LineIndex + 1].m_StartMs);

	if(PositionMs <= StartMs)
		return 0.0f;
	if(PositionMs >= EndMs)
		return 1.0f;
	return (float)(PositionMs - StartMs) / (float)(EndMs - StartMs);
}

float CMusicPlayerLyrics::CountdownProgress(int CountdownIndex, int64_t RemainingMs) const
{
	if(CountdownIndex == -3)
	{
		if(RemainingMs >= 3000)
			return 0.0f;
		return std::clamp((3000.0f - (float)RemainingMs) / 1000.0f, 0.0f, 1.0f);
	}
	if(CountdownIndex == -2)
		return std::clamp((2000.0f - (float)RemainingMs) / 1000.0f, 0.0f, 1.0f);
	if(CountdownIndex == -1)
		return std::clamp((1000.0f - (float)RemainingMs) / 1000.0f, 0.0f, 1.0f);
	return 0.0f;
}

const char *CMusicPlayerLyrics::FallbackText(int Index) const
{
	if(Index == FALLBACK_NO_CONNECTION)
		return "No connection";
	if(Index == FALLBACK_ELLIPSIS)
		return "…";
	if(Index == FALLBACK_NOT_FOUND)
		return "Lyrics not found";
	if(Index == FALLBACK_TITLE)
		return m_TrackTitle.empty() ? "Unknown title" : m_TrackTitle.c_str();
	if(Index == FALLBACK_NO_MEDIA)
		return TCLocalize("No media", "AMF Client");
	return "";
}

void CMusicPlayerLyrics::EnsureLayout(ITextRender *pTextRender, float FontSize, int LineIndex)
{
	if(pTextRender == nullptr)
	{
		m_LayoutValid = false;
		return;
	}

	std::string Text;
	if(IsCountdownIndex(LineIndex))
	{
		char aDigit[4];
		str_format(aDigit, sizeof(aDigit), "%d", CountdownDigit(LineIndex));
		Text = aDigit;
	}
	else if(IsFallbackIndex(LineIndex))
	{
		Text = FallbackText(LineIndex);
	}
	else if(LineIndex >= 0 && LineIndex < (int)m_vLines.size())
	{
		Text = m_vLines[LineIndex].m_Text;
	}
	else
	{
		m_LayoutValid = false;
		m_LayoutMinCharacterBearingY = 0.0f;
		return;
	}

	if(Text.empty())
	{
		m_LayoutValid = false;
		m_LayoutMinCharacterBearingY = 0.0f;
		return;
	}

	if(m_LayoutValid && m_LayoutText == Text && std::fabs(m_LayoutFontSize - FontSize) < 0.01f)
		return;

	m_LayoutText = Text;
	m_LayoutFontSize = FontSize;
	m_vCharMetrics.clear();
	m_BaseLineWidth = CachedTextWidth(pTextRender, FontSize, Text.c_str(), -1, -1.0f,
		&m_LayoutTextHeight, &m_LayoutMaxCharacterHeight, &m_LayoutMinCharacterBearingY);

	// Prefix widths via full-string slices so kerning/bearing match the final draw.
	const char *p = Text.c_str();
	while(*p)
	{
		const char *pPrev = p;
		const int Code = str_utf8_decode(&p);
		if(Code == 0)
			break;

		SCharMetric Metric;
		Metric.m_ByteOffset = (int)(pPrev - Text.c_str());
		Metric.m_ByteLength = (int)(p - pPrev);
		Metric.m_PrefixWidth = CachedTextWidth(pTextRender, FontSize, Text.c_str(), Metric.m_ByteOffset);
		m_vCharMetrics.push_back(Metric);
	}

	m_LayoutValid = !m_vCharMetrics.empty();
}

void CMusicPlayerLyrics::BuildColorSplits(float ProgressChars, float Alpha, std::vector<STextColorSplit> &vOut) const
{
	vOut.clear();
	if(m_vCharMetrics.empty())
		return;

	const int CharCount = (int)m_vCharMetrics.size();
	const float Clamped = std::clamp(ProgressChars, 0.0f, (float)CharCount);
	const int FullyPassed = (int)Clamped;
	const float Frac = Clamped - (float)FullyPassed;

	auto WithA = [Alpha](ColorRGBA Color) {
		return Color.WithAlpha(Color.a * Alpha);
	};

	if(FullyPassed <= 0 && Frac <= 0.001f)
	{
		vOut.emplace_back(0, -1, WithA(LYRICS_UPCOMING_COLOR));
		return;
	}

	if(FullyPassed >= CharCount)
	{
		vOut.emplace_back(0, -1, WithA(LYRICS_PASSED_COLOR));
		return;
	}

	const int PassedEndByte = m_vCharMetrics[FullyPassed].m_ByteOffset;
	if(PassedEndByte > 0)
		vOut.emplace_back(0, PassedEndByte, WithA(LYRICS_PASSED_COLOR));

	const SCharMetric &Current = m_vCharMetrics[FullyPassed];
	if(Frac > 0.001f && Frac < 0.999f)
	{
		const ColorRGBA Blend(
			LYRICS_PASSED_COLOR.r + (LYRICS_UPCOMING_COLOR.r - LYRICS_PASSED_COLOR.r) * (1.0f - Frac),
			LYRICS_PASSED_COLOR.g + (LYRICS_UPCOMING_COLOR.g - LYRICS_PASSED_COLOR.g) * (1.0f - Frac),
			LYRICS_PASSED_COLOR.b + (LYRICS_UPCOMING_COLOR.b - LYRICS_PASSED_COLOR.b) * (1.0f - Frac),
			1.0f);
		vOut.emplace_back(Current.m_ByteOffset, Current.m_ByteLength, WithA(Blend));
		const int Next = FullyPassed + 1;
		if(Next < CharCount)
			vOut.emplace_back(m_vCharMetrics[Next].m_ByteOffset, -1, WithA(LYRICS_UPCOMING_COLOR));
	}
	else if(Frac >= 0.999f)
	{
		vOut.emplace_back(Current.m_ByteOffset, Current.m_ByteLength, WithA(LYRICS_PASSED_COLOR));
		const int Next = FullyPassed + 1;
		if(Next < CharCount)
			vOut.emplace_back(m_vCharMetrics[Next].m_ByteOffset, -1, WithA(LYRICS_UPCOMING_COLOR));
	}
	else
	{
		vOut.emplace_back(Current.m_ByteOffset, -1, WithA(LYRICS_UPCOMING_COLOR));
	}
}

float CMusicPlayerLyrics::PlayheadXInLine(float ProgressChars) const
{
	if(m_vCharMetrics.empty())
		return 0.0f;

	const int CharCount = (int)m_vCharMetrics.size();
	const float Clamped = std::clamp(ProgressChars, 0.0f, (float)CharCount);
	const int Index = std::min((int)Clamped, CharCount - 1);
	const float Frac = Clamped - (float)Index;

	const float Prefix = m_vCharMetrics[Index].m_PrefixWidth;
	float CharWidth = 0.0f;
	if(Index + 1 < CharCount)
		CharWidth = m_vCharMetrics[Index + 1].m_PrefixWidth - Prefix;
	else
		CharWidth = std::max(0.0f, m_BaseLineWidth - Prefix);

	return Prefix + CharWidth * std::clamp(Frac, 0.0f, 1.0f);
}

float CMusicPlayerLyrics::ComputeTextStartX(float AreaLeft, float AreaWidth, float CenterX, float PlayheadX) const
{
	const float IdealStartX = CenterX - PlayheadX;

	if(m_BaseLineWidth <= AreaWidth)
	{
		// Short line: keep whole line inside the area; playhead walks inside it.
		const float MinStartX = AreaLeft + AreaWidth - m_BaseLineWidth;
		const float MaxStartX = AreaLeft;
		if(MinStartX >= MaxStartX)
			return AreaLeft + (AreaWidth - m_BaseLineWidth) * 0.5f;
		return std::clamp(IdealStartX, MinStartX, MaxStartX);
	}

	// Long line: start pinned at center, end pinned so last glyph stays on the right.
	const float MaxStartX = CenterX; // progress 0: first char at center
	const float MinStartX = AreaLeft + AreaWidth - m_BaseLineWidth; // progress 1: last char at right edge
	return std::clamp(IdealStartX, MinStartX, MaxStartX);
}

void CMusicPlayerLyrics::Render(ITextRender *pTextRender, CUi *pUi, const CUIRect &Area, float FontSize, float Delta, float CountdownCenterX,
	float PixelWidth, float PixelHeight)
{
	if(pTextRender == nullptr || pUi == nullptr || Area.w <= 0.0f || Area.h <= 0.0f)
		return;
	if(m_vColorSplits.capacity() < 3)
		m_vColorSplits.reserve(3);

	const char *pStatusText = nullptr;
	bool WhiteStatusText = false;
	switch(m_DisplayState)
	{
	case EDisplayState::Idle:
		pStatusText = TCLocalize("No media", "AMF Client");
		WhiteStatusText = true;
		break;
	case EDisplayState::Loading:
		break;
	case EDisplayState::NotFound:
		break;
	case EDisplayState::Offline:
		break;
	case EDisplayState::Ready:
		break;
	}

	if(pStatusText != nullptr)
	{
		pTextRender->TextColor(WhiteStatusText ? LYRICS_PASSED_COLOR : LYRICS_UPCOMING_COLOR);
		const float Width = CachedTextWidth(pTextRender, FontSize, pStatusText);
		pTextRender->Text(Area.x + (Area.w - Width) * 0.5f, Area.y + (Area.h - FontSize) * 0.5f, FontSize, pStatusText, -1.0f);
		return;
	}

	const int64_t PositionMs = CurrentPositionMs();
	int LineIndex = ResolveDisplayLineIndex();
	int64_t CountdownRemainingMs = 0;
	if(IsCountdownIndex(LineIndex) && !m_vLines.empty())
		CountdownRemainingMs = m_vLines.front().m_StartMs - PositionMs;

	if(LineIndex != m_CurrentLineIndex)
	{
		const bool SequentialForward =
			m_CurrentLineIndex != LINE_NONE && LineIndex == m_CurrentLineIndex + 1;
		const bool MessageToResult =
			(m_CurrentLineIndex == FALLBACK_NOT_FOUND || m_CurrentLineIndex == FALLBACK_NO_CONNECTION) &&
			(LineIndex == FALLBACK_TITLE || LineIndex == FALLBACK_NO_MEDIA);
		if(SequentialForward || MessageToResult)
		{
			m_OutgoingLineIndex = m_CurrentLineIndex;
			m_LineTransitionT = 0.0f;
		}
		else
		{
			m_OutgoingLineIndex = LINE_NONE;
			m_LineTransitionT = 1.0f;
		}
		m_CurrentLineIndex = LineIndex;
		m_LayoutValid = false;
	}

	if(m_LineTransitionT < 1.0f)
	{
		m_LineTransitionT = std::clamp(m_LineTransitionT + Delta * 1000.0f / LYRICS_LINE_SLIDE_MS, 0.0f, 1.0f);
		if(m_LineTransitionT >= 1.0f)
			m_OutgoingLineIndex = LINE_NONE;
	}

	if(m_CurrentLineIndex == LINE_NONE)
		return;
	const auto Snap = [](float PixelSize, float Coordinate) {
		return PixelSize > 0.0f ? roundf(Coordinate / PixelSize) * PixelSize : Coordinate;
	};

	EnsureLayout(pTextRender, FontSize, m_CurrentLineIndex);
	if(!m_LayoutValid || m_vCharMetrics.empty())
		return;

	const bool FallbackMode = IsFallbackIndex(m_CurrentLineIndex);
	const bool TitleMarquee = m_CurrentLineIndex == FALLBACK_TITLE && m_LineTransitionT >= 1.0f && m_BaseLineWidth > Area.w + 0.5f;
	if(TitleMarquee)
	{
		const float Gap = FontSize * LYRICS_TITLE_MARQUEE_GAP_FACTOR;
		const float LoopW = m_BaseLineWidth + Gap;
		const float Speed = std::max(22.0f, FontSize * 2.8f);
		m_TitleMarqueeOffset += Delta * Speed;
		if(m_TitleMarqueeOffset >= LoopW)
			m_TitleMarqueeOffset = fmodf(m_TitleMarqueeOffset, LoopW);
	}
	else if(m_CurrentLineIndex != FALLBACK_TITLE)
	{
		m_TitleMarqueeOffset = 0.0f;
	}

	const float Progress = IsCountdownIndex(m_CurrentLineIndex) ?
				       CountdownProgress(m_CurrentLineIndex, CountdownRemainingMs) :
				       (FallbackMode ? 0.0f : LineProgress(m_CurrentLineIndex, PositionMs));
	const float ProgressChars = Progress * (float)m_vCharMetrics.size();
	const float CenterX = Area.x + Area.w * 0.5f;
	const float CountdownTextCenterX = std::isfinite(CountdownCenterX) ? CountdownCenterX : CenterX;
	float TextStartX;
	if(TitleMarquee)
	{
		TextStartX = Area.x - m_TitleMarqueeOffset;
	}
	else if(IsCountdownIndex(m_CurrentLineIndex))
	{
		TextStartX = CountdownTextCenterX - m_BaseLineWidth * 0.5f;
	}
	else if(FallbackMode)
	{
		TextStartX = CenterX - m_BaseLineWidth * 0.5f;
	}
	else
	{
		const float PlayheadX = PlayheadXInLine(ProgressChars);
		TextStartX = ComputeTextStartX(Area.x, Area.w, CenterX, PlayheadX);
	}

	const float SlideT = SmoothUiEaseOutCubic(m_LineTransitionT);
	const float BaseY = Area.y + (Area.h - FontSize) * 0.5f;
	const float IncomingY = BaseY + (1.0f - SlideT) * Area.h;
	const float OutgoingY = BaseY - SlideT * Area.h;

	auto DrawDisplay = [&](int DrawIndex, float X, float Y, float ProgressCharsForColor, float Alpha, int ColorMode) {
		// ColorMode: 0=karaoke wipe, 1=all upcoming (gray), 2=all passed (white)
		if(DrawIndex == LINE_NONE || Alpha <= 0.001f)
			return;
		if(!IsCountdownIndex(DrawIndex) && !IsFallbackIndex(DrawIndex) && (DrawIndex < 0 || DrawIndex >= (int)m_vLines.size()))
			return;

		const char *pText = nullptr;
		char aDigit[4];
		float TextW = 0.0f;
		if(IsCountdownIndex(DrawIndex))
		{
			if(DrawIndex == m_CurrentLineIndex)
			{
				pText = m_LayoutText.c_str();
				TextW = m_BaseLineWidth;
			}
			else
			{
				str_format(aDigit, sizeof(aDigit), "%d", CountdownDigit(DrawIndex));
				pText = aDigit;
				TextW = CachedTextWidth(pTextRender, FontSize, aDigit);
			}
		}
		else if(IsFallbackIndex(DrawIndex))
		{
			pText = (DrawIndex == m_CurrentLineIndex) ? m_LayoutText.c_str() : FallbackText(DrawIndex);
			TextW = (DrawIndex == m_CurrentLineIndex) ? m_BaseLineWidth : CachedTextWidth(pTextRender, FontSize, pText);
		}
		else
		{
			pText = m_vLines[DrawIndex].m_Text.c_str();
			TextW = m_BaseLineWidth;
		}

		CUIRect Clip = Area;
		pUi->ClipEnable(&Clip);

		m_vColorSplits.clear();
		if(ColorMode == 1)
			m_vColorSplits.emplace_back(0, -1, LYRICS_UPCOMING_COLOR.WithAlpha(Alpha));
		else if(ColorMode == 2)
			m_vColorSplits.emplace_back(0, -1, LYRICS_PASSED_COLOR.WithAlpha(Alpha));
		else if(IsCountdownIndex(DrawIndex) && DrawIndex == m_CurrentLineIndex)
			BuildColorSplits(ProgressCharsForColor, Alpha, m_vColorSplits);
		else if(IsCountdownIndex(DrawIndex) || IsFallbackIndex(DrawIndex))
			m_vColorSplits.emplace_back(0, -1, LYRICS_PASSED_COLOR.WithAlpha(Alpha));
		else
			BuildColorSplits(ProgressCharsForColor, Alpha, m_vColorSplits);

		auto DrawOnce = [&](float DrawX) {
			CTextCursor Cursor;
			Cursor.m_FontSize = FontSize;
			Cursor.m_Flags = TEXTFLAG_RENDER;
			Cursor.SetPosition(vec2(Snap(PixelWidth, DrawX), Snap(PixelHeight, Y)));
			Cursor.m_vColorSplits = m_vColorSplits;
			pTextRender->TextColor(LYRICS_UPCOMING_COLOR.WithAlpha(Alpha));
			pTextRender->TextEx(&Cursor, pText, -1);
		};

		const bool MarqueeCopy = DrawIndex == FALLBACK_TITLE && TextW > Area.w + 0.5f;
		DrawOnce(X);
		if(MarqueeCopy)
			DrawOnce(X + TextW + FontSize * LYRICS_TITLE_MARQUEE_GAP_FACTOR);

		pUi->ClipDisable();
	};

	if(m_OutgoingLineIndex != LINE_NONE && m_LineTransitionT < 1.0f)
	{
		float OutWidth;
		if(IsCountdownIndex(m_OutgoingLineIndex))
		{
			char aDigit[4];
			str_format(aDigit, sizeof(aDigit), "%d", CountdownDigit(m_OutgoingLineIndex));
			OutWidth = CachedTextWidth(pTextRender, FontSize, aDigit);
		}
		else if(IsFallbackIndex(m_OutgoingLineIndex))
		{
			OutWidth = CachedTextWidth(pTextRender, FontSize, FallbackText(m_OutgoingLineIndex));
		}
		else
		{
			OutWidth = CachedTextWidth(pTextRender, FontSize, m_vLines[m_OutgoingLineIndex].m_Text.c_str());
		}
		const float OutX = IsCountdownIndex(m_OutgoingLineIndex) ? CountdownTextCenterX - OutWidth * 0.5f : CenterX - OutWidth * 0.5f;
		const int OutColorMode = IsMutedFallback(m_OutgoingLineIndex) ? 1 : 2;
		DrawDisplay(m_OutgoingLineIndex, OutX, OutgoingY, 0.0f, 1.0f - SlideT, OutColorMode);
	}

	const float ActiveAlpha = m_OutgoingLineIndex != LINE_NONE ? SlideT : 1.0f;
	int ActiveColorMode = 0;
	if(IsMutedFallback(m_CurrentLineIndex))
		ActiveColorMode = 1;
	else if(m_CurrentLineIndex == FALLBACK_TITLE || m_CurrentLineIndex == FALLBACK_NO_MEDIA)
		ActiveColorMode = 2;
	DrawDisplay(m_CurrentLineIndex, TextStartX, IncomingY, ProgressChars, ActiveAlpha, ActiveColorMode);
}
