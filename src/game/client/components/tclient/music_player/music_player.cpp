/* Copyright © 2026 BestProject Team */
#include "music_player.h"

#include "music_player_artwork.h"
#include "music_player_controls.h"
#include "music_player_layout_policy.h"
#include "music_player_lyrics.h"
#include "music_player_uia.h"
#include "media_session_lifecycle.h"

#include <game/client/components/tclient/amf_font_policy.h>

#include "visualizer/analyzer.h"
#include "visualizer/service.h"
#include "visualizer/source_priority.h"

#include <base/color.h>
#include <base/dbg.h>
#include <base/math.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/font_icons.h>
#include <engine/graphics.h>
#include <engine/image.h>
#include <engine/shared/config.h>
#include <engine/shared/http.h>
#include <engine/shared/jobs.h>
#include <engine/storage.h>
#include <engine/textrender.h>

#include <generated/client_data.h>

#include <game/client/components/chat.h>
#include <game/client/components/hud_layout.h>
#include "media_decoder.h"
#include <game/client/components/scoreboard.h>
#include <game/client/gameclient.h>
#include <game/client/lineinput.h>
#include <game/client/smooth_ui.h>
#include <game/client/ui.h>
#include <game/client/ui_scrollregion.h>
#include <game/localization.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(CONF_PLATFORM_ANDROID)
#include <SDL.h>
#include <jni.h>
#endif

#if !defined(BC_MUSICPLAYER_HAS_DBUS)
#define BC_MUSICPLAYER_HAS_DBUS 0
#endif

#if defined(CONF_PLATFORM_LINUX) && BC_MUSICPLAYER_HAS_DBUS
#include <dbus/dbus.h>
#endif

#if defined(CONF_FAMILY_WINDOWS) && __has_include(<winrt/Windows.Media.Control.h>)
#define BC_MUSICPLAYER_HAS_WINRT 1
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOBITMAP
#define NOBITMAP
#endif
#define IStorage BCMusicPlayerIStorage
#include <windows.h>
#include <appmodel.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <propkey.h>
#include <propsys.h>
#include <shlobj_core.h>
#undef IStorage
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/base.h>
#else
#define BC_MUSICPLAYER_HAS_WINRT 0
#endif

namespace
{
	static constexpr int MUSIC_ART_MAX_DIMENSION = 512;
	static constexpr int MUSIC_ART_MAX_FRAMES = 60;
	static constexpr int64_t MUSIC_ART_TEXTURE_UPLOAD_BUDGET_US = 1500;
	static constexpr int MUSIC_ART_MAX_TEXTURE_UPLOADS_PER_FRAME = 1;
	static constexpr int MUSIC_PLAYER_MAX_VISUALIZER_BARS = 12;
	static constexpr int COVER_BAR_SEGMENTS = 10;
	static constexpr size_t COVER_TINT_TARGET_SAMPLES = 4096u;
	static constexpr int COVER_BAR_TINT_X_SAMPLES = 18;
	static constexpr int COVER_BAR_TINT_Y_SAMPLES = 28;
	static constexpr float VISUALIZER_ATTACK_RATE = 46.0f;
	static constexpr float VISUALIZER_RELEASE_RATE = 19.0f;
	static constexpr int COVER_BAR_TINT_CELLS = MUSIC_PLAYER_MAX_VISUALIZER_BARS * COVER_BAR_SEGMENTS;
	// Update runs with the gameplay aspect enabled, while the HUD may use the
	// physical window aspect. Use the same canvas in both passes.
	static float MusicPlayerHudWidth(CGameClient *pGameClient, IGraphics *pGraphics, IClient *pClient)
	{
		const bool Active = pClient->State() == IClient::STATE_ONLINE || pClient->State() == IClient::STATE_DEMOPLAYBACK;
		if(Active && !pGameClient->IsAspectRatioBlocked() && g_Config.m_AmfCustomAspectRatioApplyMode == 2 &&
			pGraphics->ScreenWidth() > 0 && pGraphics->ScreenHeight() > 0)
			return HudLayout::CANVAS_HEIGHT * pGraphics->ScreenWidth() / pGraphics->ScreenHeight();
		return HudLayout::CANVAS_HEIGHT * pGraphics->ScreenAspect();
	}
	static CUIRect HudToUiRect(const CUIRect &HudRect, const CUIRect &UiScreen, float HudWidth, float HudHeight)
	{
		CUIRect UiRect;
		UiRect.x = UiScreen.x + HudRect.x * UiScreen.w / HudWidth;
		UiRect.y = UiScreen.y + HudRect.y * UiScreen.h / HudHeight;
		UiRect.w = HudRect.w * UiScreen.w / HudWidth;
		UiRect.h = HudRect.h * UiScreen.h / HudHeight;
		return UiRect;
	}

	struct SMusicPlayerCursor
	{
		bool m_Available = false;
		vec2 m_HudPos{};
	};

	// The chat and console render their cursor from NativeMousePos while in
	// absolute-mouse mode. The scoreboard owns the regular UI cursor instead.
	// Normalize both sources once to the HUD canvas; every Music Player hit test
	// then uses this one coordinate space and the rect that was actually drawn.
	static SMusicPlayerCursor GetMusicPlayerCursor(CGameClient *pGameClient, IGraphics *pGraphics, IInput *pInput, CUi *pUi, float HudWidth, float HudHeight)
	{
		const bool ChatCursor = pGameClient->m_Chat.IsActive();
		const bool ConsoleCursor = pGameClient->m_GameConsole.IsActive();
		const bool ScoreboardCursor = pGameClient->m_Scoreboard.IsMouseUnlocked();
		if(!ChatCursor && !ConsoleCursor && !ScoreboardCursor)
			return {};

		const vec2 WindowSize(std::max(1.0f, (float)pGraphics->WindowWidth()), std::max(1.0f, (float)pGraphics->WindowHeight()));
		const vec2 ScreenMousePos = (ChatCursor || ConsoleCursor) ?
			pInput->NativeMousePos() :
			pUi->UpdatedMousePos();
		return {true, ScreenMousePos * vec2(HudWidth, HudHeight) / WindowSize};
	}

	static std::atomic<int> s_MusicPlayerDebugLevel{0};

	static bool MusicPlayerDebugEnabled(int Level)
	{
		const int CurrentLevel = g_Config.m_AmfMusicPlayerDebug;
		s_MusicPlayerDebugLevel.store(CurrentLevel, std::memory_order_relaxed);
		return CurrentLevel >= Level;
	}

#if BC_MUSICPLAYER_HAS_WINRT
	[[gnu::format(printf, 4, 5)]]
	static void MusicPlayerDebugLogAtLevel(int CurrentLevel, int Level, const char *pSubsystem, const char *pFmt, ...)
	{
		if(CurrentLevel < Level)
			return;

		char aMsg[1024];
		va_list Args;
		va_start(Args, pFmt);
		str_format_v(aMsg, sizeof(aMsg), pFmt, Args);
		va_end(Args);
		dbg_msg("music_player", "[%s] %s", pSubsystem, aMsg);
	}
#endif

	[[gnu::format(printf, 3, 4)]]
	static void MusicPlayerDebugLog(int Level, const char *pSubsystem, const char *pFmt, ...)
	{
		const int CurrentLevel = g_Config.m_AmfMusicPlayerDebug;
		s_MusicPlayerDebugLevel.store(CurrentLevel, std::memory_order_relaxed);
		if(CurrentLevel < Level)
			return;

		char aMsg[1024];
		va_list Args;
		va_start(Args, pFmt);
		str_format_v(aMsg, sizeof(aMsg), pFmt, Args);
		va_end(Args);
		dbg_msg("music_player", "[%s] %s", pSubsystem, aMsg);
	}

	enum class EMusicPlaybackState
	{
		STOPPED,
		PAUSED,
		PLAYING,
	};

	static const char *MusicPlaybackStateName(EMusicPlaybackState State)
	{
		switch(State)
		{
		case EMusicPlaybackState::STOPPED: return "stopped";
		case EMusicPlaybackState::PAUSED: return "paused";
		case EMusicPlaybackState::PLAYING: return "playing";
		}
		return "unknown";
	}

	struct SMusicArt
	{
		enum class EType
		{
			NONE,
			URL,
			BYTES,
		};

		EType m_Type = EType::NONE;
		enum class EThumbnailReadState
		{
			NOT_QUERIED,
			NO_REFERENCE,
			EMPTY,
			TOO_LARGE,
			FAILED,
			READY,
		};
		EThumbnailReadState m_ThumbnailReadState = EThumbnailReadState::NOT_QUERIED;
		std::string m_Key;
		std::string m_Url;
		std::string m_MimeType;
		std::shared_ptr<const std::vector<unsigned char>> m_pBytes;

		size_t ByteSize() const { return m_pBytes ? m_pBytes->size() : 0; }
		const unsigned char *ByteData() const { return m_pBytes && !m_pBytes->empty() ? m_pBytes->data() : nullptr; }
	};

	static std::string MusicVisualizerBinsSummary(const BestClientVisualizer::SVisualizerFrame &Visualizer)
	{
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "%.2f,%.2f,%.2f,%.2f",
			Visualizer.m_aBands[0],
			Visualizer.m_aBands[1],
			Visualizer.m_aBands[2],
			Visualizer.m_aBands[3]);
		return aBuf;
	}

	struct SNowPlayingSnapshot
	{
		bool m_Valid = false;
		std::string m_ServiceId;
		std::string m_MprisTrackId;
		std::string m_Title;
		std::string m_Artist;
		std::string m_Album;
		std::string m_LocalSyncedLyrics;
		int64_t m_DurationMs = 0;
		int64_t m_PositionMs = 0;
		int64_t m_TimelineStartMs = 0;
		int64_t m_TimelineEndMs = 0;
		int64_t m_MinSeekMs = 0;
		int64_t m_MaxSeekMs = 0;
		int64_t m_TimelineAgeMs = -1;
		bool m_IsPlaybackPositionEnabled = false;
		// Windows reports the media timeline together with this FileTime timestamp.
		// It lets the HUD distinguish a fresh seek/update from the same stale
		// timeline sample being returned again by a media provider.
		int64_t m_TimelineUpdatedTicks = 0;
		uint64_t m_Generation = 0;
		EMusicPlaybackState m_PlaybackState = EMusicPlaybackState::STOPPED;
		bool m_CanPrev = false;
		bool m_CanPlayPause = false;
		bool m_CanNext = false;
		bool m_CanSeek = false;
		bool m_CanControl = false;
		bool m_CanControlKnown = false;
		bool m_SoundCloudFallbackTimeline = false;
		// UI Automation data is accepted only as a SoundCloud fallback when the
		// Windows media session has no usable timeline.
		bool m_HasSoundCloudUiaMetadata = false;
		int64_t m_SoundCloudUiaPositionMs = 0;
		int64_t m_SoundCloudUiaDurationMs = 0;
		uint64_t m_SoundCloudUiaRequestId = 0;
		uint64_t m_SoundCloudUiaSyncEpoch = 0;
		int64_t m_SoundCloudUiaSampleAtTick = 0;
		uintptr_t m_SoundCloudUiaSessionIdentity = 0;
		std::string m_SoundCloudUiaTrackIdentity;
		std::string m_SourceAppUserModelId;
		bool m_CanSetVolume = false;
		float m_SourceVolume = 1.0f;
		bool m_SourceMuted = false;
		bool m_HasVisualizer = false;
		SMusicArt m_Art;
		BestClientVisualizer::SVisualizerFrame m_Visualizer;
	};

#if (defined(CONF_PLATFORM_LINUX) && BC_MUSICPLAYER_HAS_DBUS) || BC_MUSICPLAYER_HAS_WINRT
	static bool ShouldForceOrderedNavigation(const SNowPlayingSnapshot &Snapshot)
	{
		if(!Snapshot.m_Valid)
			return false;
		const bool HasAlbumContext = !Snapshot.m_Album.empty();
		const bool HasQueueContext = Snapshot.m_CanPrev && Snapshot.m_CanNext && Snapshot.m_DurationMs > 0;
		return HasAlbumContext || HasQueueContext;
	}
#endif

	static uint32_t HashBytes(std::string_view Value)
	{
		uint32_t Hash = 2166136261u;
		for(const unsigned char Byte : Value)
		{
			Hash ^= Byte;
			Hash *= 16777619u;
		}
		return Hash;
	}

	static uint32_t TrackAnimationSeed(const SNowPlayingSnapshot &Snapshot)
	{
		uint32_t Hash = HashBytes(Snapshot.m_ServiceId);
		Hash ^= HashBytes(Snapshot.m_Title) + 0x9e3779b9u + (Hash << 6) + (Hash >> 2);
		Hash ^= HashBytes(Snapshot.m_Artist) + 0x9e3779b9u + (Hash << 6) + (Hash >> 2);
		return Hash;
	}

	static float VisualizerBarPhase(const SNowPlayingSnapshot &Snapshot, int BarIndex)
	{
		uint32_t Seed = TrackAnimationSeed(Snapshot) ^ ((uint32_t)(BarIndex + 1) * 0x9e3779b9u);
		Seed ^= Seed >> 16;
		return (Seed & 0xffffu) / 65535.0f * 2.0f * pi;
	}

	static float VisualizerBarTargetLevel(const SNowPlayingSnapshot &Snapshot, float TimeSeconds, float TrackProgress, int BarIndex, int NumBars)
	{
		const float BarT = BarIndex / std::max(1.0f, (float)(NumBars - 1));
		const float Centered = BarT * 2.0f - 1.0f;
		const float Distance = absolute(Centered);
		const float Arch = powf(std::max(0.0f, 1.0f - Distance), 0.58f);
		const float Shoulder = powf(std::max(0.0f, 1.0f - Distance * Distance), 1.15f);
		const uint32_t Seed = TrackAnimationSeed(Snapshot);
		const float SeedPhase = (Seed & 0xffffu) / 65535.0f * 2.0f * pi;
		const float DriftPhase = ((Seed >> 16) & 0xffffu) / 65535.0f * 2.0f * pi;
		const float BarPhase = VisualizerBarPhase(Snapshot, BarIndex);

		if(Snapshot.m_PlaybackState != EMusicPlaybackState::PLAYING)
		{
			const float Breathe = 0.5f + 0.5f * sinf(TimeSeconds * 0.68f * 2.0f * pi + SeedPhase * 0.45f + BarPhase * 0.65f);
			const float Ripple = 0.5f + 0.5f * sinf(TimeSeconds * (0.30f + 0.035f * BarIndex) * 2.0f * pi - Distance * 2.2f + DriftPhase + BarPhase);
			const float Calm = 0.34f + Arch * 0.18f + Shoulder * 0.06f + Breathe * (0.12f + Arch * 0.10f) + Ripple * (0.10f + Shoulder * 0.08f);
			return std::clamp(Calm, 0.38f, 0.88f);
		}

		const float Pulse = 0.5f + 0.5f * sinf(TimeSeconds * (1.08f + 0.05f * BarIndex) * 2.0f * pi + TrackProgress * 6.0f * pi + SeedPhase + BarPhase * 0.5f);
		const float Sweep = 0.5f + 0.5f * sinf(TimeSeconds * 1.78f * 2.0f * pi + Centered * 3.0f + DriftPhase + TrackProgress * 4.2f * pi + BarPhase * 0.7f);
		const float Crest = 0.5f + 0.5f * sinf(TimeSeconds * (2.45f + 0.09f * BarIndex) * 2.0f * pi - Distance * 3.1f + SeedPhase * 1.15f + BarPhase);
		const float Texture = 0.5f + 0.5f * sinf(TimeSeconds * 3.40f * 2.0f * pi + Centered * 5.0f - DriftPhase * 0.55f - BarPhase * 0.8f);
		const float Bounce = 0.5f + 0.5f * sinf(TimeSeconds * (1.36f + 0.12f * BarIndex) * 2.0f * pi + BarPhase * 1.7f - Centered * 1.8f);
		const float Motion = Pulse * (0.28f + 0.26f * Arch) + Sweep * 0.20f + Crest * 0.18f * Shoulder + Texture * 0.10f + Bounce * 0.24f;
		const float Level = 0.16f + Arch * 0.22f + Shoulder * 0.08f + Motion * (0.42f + 0.28f * Arch);
		return std::clamp(Level, 0.16f, 1.0f);
	}

	static float ApproachAnim(float Current, float Target, float Delta, float Speed);

	struct SVisualizerLevelInput
	{
		bool m_Valid = false;
		EMusicPlaybackState m_PlaybackState = EMusicPlaybackState::STOPPED;
		bool m_HasVisualizer = false;
		BestClientVisualizer::SVisualizerFrame m_Visualizer;
		int64_t m_DurationMs = 0;
		int64_t m_PositionMs = 0;
		std::string m_ServiceId;
		std::string m_Title;
		std::string m_Artist;
		int m_RequestedBars = 2;
		float m_TimeSeconds = 0.0f;
		float m_Smoothing = 0.5f;
	};

	static void AdvanceVisualizerLevels(std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> &aLevels, const SVisualizerLevelInput &Input, float Delta)
	{
		const int RequestedBars = std::clamp(Input.m_RequestedBars, 2, MUSIC_PLAYER_MAX_VISUALIZER_BARS);
		SNowPlayingSnapshot Snapshot;
		Snapshot.m_Valid = Input.m_Valid;
		Snapshot.m_PlaybackState = Input.m_PlaybackState;
		Snapshot.m_HasVisualizer = Input.m_HasVisualizer;
		Snapshot.m_Visualizer = Input.m_Visualizer;
		Snapshot.m_DurationMs = Input.m_DurationMs;
		Snapshot.m_PositionMs = Input.m_PositionMs;
		Snapshot.m_ServiceId = Input.m_ServiceId;
		Snapshot.m_Title = Input.m_Title;
		Snapshot.m_Artist = Input.m_Artist;

		const float Smoothing = std::clamp(Input.m_Smoothing, 0.0f, 1.0f);
		const float FallbackReleaseSpeed = mix(18.0f, 7.5f, Smoothing);
		const bool UseRealtimeVisualizer =
			Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING &&
			Snapshot.m_HasVisualizer &&
			Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::LIVE;
		if(UseRealtimeVisualizer)
		{
			std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> aTarget{};
			BestClientVisualizer::BuildRenderBars(Snapshot.m_Visualizer, aTarget.data(), RequestedBars);

			std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> aShaped{};
			for(int i = 0; i < RequestedBars; ++i)
			{
				const float Prev = i > 0 ? aTarget[i - 1] : aTarget[i];
				const float Next = i + 1 < RequestedBars ? aTarget[i + 1] : aTarget[i];
				aShaped[i] = std::clamp(Prev * 0.02f + aTarget[i] * 0.96f + Next * 0.02f, 0.0f, 1.0f);
			}

			float LevelMin = 1.0f;
			float LevelMax = 0.0f;
			for(int i = 0; i < RequestedBars; ++i)
			{
				LevelMin = std::min(LevelMin, aShaped[i]);
				LevelMax = std::max(LevelMax, aShaped[i]);
			}
			const float LevelRange = LevelMax - LevelMin;
			if(LevelRange > 0.02f)
			{
				for(int i = 0; i < RequestedBars; ++i)
				{
					const float T = (aShaped[i] - LevelMin) / LevelRange;
					aShaped[i] = std::clamp(0.18f + T * 0.82f, 0.0f, 1.0f);
				}
			}

			const float BarsAttack = 1.0f - std::exp(-Delta * VISUALIZER_ATTACK_RATE);
			const float BarsRelease = 1.0f - std::exp(-Delta * VISUALIZER_RELEASE_RATE);
			for(int i = 0; i < MUSIC_PLAYER_MAX_VISUALIZER_BARS; ++i)
			{
				const float Target = i < RequestedBars ? aShaped[i] : 0.0f;
				const float Blend = Target > aLevels[i] ? BarsAttack : BarsRelease;
				aLevels[i] += (Target - aLevels[i]) * Blend;
			}
			return;
		}

		const bool BackendConnecting = Snapshot.m_HasVisualizer && Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::CONNECTING;
		const bool BackendSilent = Snapshot.m_HasVisualizer && Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::SILENT;
		if(BackendConnecting || BackendSilent)
		{
			for(float &Level : aLevels)
				Level = ApproachAnim(Level, 0.0f, Delta, BackendSilent ? FallbackReleaseSpeed * 0.42f : FallbackReleaseSpeed * 0.70f);
			return;
		}

		if(Snapshot.m_PlaybackState != EMusicPlaybackState::PLAYING)
		{
			for(int i = 0; i < MUSIC_PLAYER_MAX_VISUALIZER_BARS; ++i)
			{
				const float Drift = i < RequestedBars ? (0.18f + 0.06f * (0.5f + 0.5f * sinf(Input.m_TimeSeconds * (0.55f + 0.03f * i) * 2.0f * pi + 0.35f * i))) : 0.0f;
				aLevels[i] = ApproachAnim(aLevels[i], Drift, Delta, 4.0f);
			}
			return;
		}

		const float TrackProgress = Snapshot.m_DurationMs > 0 ? std::clamp(Input.m_PositionMs / (float)Snapshot.m_DurationMs, 0.0f, 1.0f) : 0.0f;
		for(int i = 0; i < RequestedBars; ++i)
		{
			const float Target = VisualizerBarTargetLevel(Snapshot, Input.m_TimeSeconds, TrackProgress, i, RequestedBars);
			const float Speed = Target > aLevels[i] ? 11.0f : 6.0f;
			aLevels[i] = ApproachAnim(aLevels[i], Target, Delta, Speed);
		}
		for(int i = RequestedBars; i < MUSIC_PLAYER_MAX_VISUALIZER_BARS; ++i)
			aLevels[i] = ApproachAnim(aLevels[i], 0.0f, Delta, 8.0f);

		std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> aSmoothed = aLevels;
		for(int i = 0; i < RequestedBars; ++i)
		{
			const float Prev = i > 0 ? aLevels[i - 1] : aLevels[i];
			const float Next = i + 1 < RequestedBars ? aLevels[i + 1] : aLevels[i];
			aSmoothed[i] = Prev * 0.24f + aLevels[i] * 0.52f + Next * 0.24f;
		}
		std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> aFinal = aSmoothed;
		for(int i = 0; i < RequestedBars; ++i)
		{
			const float Prev = i > 0 ? aSmoothed[i - 1] : aSmoothed[i];
			const float Next = i + 1 < RequestedBars ? aSmoothed[i + 1] : aSmoothed[i];
			aFinal[i] = Prev * 0.20f + aSmoothed[i] * 0.60f + Next * 0.20f;
		}
		for(int i = RequestedBars; i < MUSIC_PLAYER_MAX_VISUALIZER_BARS; ++i)
			aFinal[i] = aLevels[i];
		aLevels = aFinal;
	}

	class CVisualizerLevelThread
	{
	public:
		CVisualizerLevelThread()
		{
			m_aLevels.fill(0.18f);
			m_aPublished.fill(0.18f);
			m_LastStep = std::chrono::steady_clock::now();
			m_Thread = std::thread([this]() { ThreadMain(); });
		}

		~CVisualizerLevelThread()
		{
			Stop();
		}

		void Stop()
		{
			bool Notify = false;
			{
				std::lock_guard<std::mutex> Lock(m_Mutex);
				if(!m_Shutdown)
				{
					m_Shutdown = true;
					Notify = true;
				}
			}
			if(Notify)
				m_Cv.notify_one();
			if(m_Thread.joinable())
				m_Thread.join();
		}

		void Reset()
		{
			{
				std::lock_guard<std::mutex> Lock(m_Mutex);
				if(m_Shutdown)
					return;
				m_Reset = true;
			}
			{
				std::lock_guard<std::mutex> PublishedLock(m_PublishedMutex);
				m_aPublished.fill(0.18f);
			}
			m_Cv.notify_one();
		}

		void Submit(SVisualizerLevelInput Input)
		{
			{
				std::lock_guard<std::mutex> Lock(m_Mutex);
				if(m_Shutdown)
					return;
				m_Input = std::move(Input);
				m_HasInput = true;
			}
			m_Cv.notify_one();
		}

		std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> Levels() const
		{
			std::lock_guard<std::mutex> Lock(m_PublishedMutex);
			return m_aPublished;
		}

	private:
		void ThreadMain()
		{
			while(true)
			{
				SVisualizerLevelInput Input;
				bool HasInput = false;
				bool ResetLevels = false;
				{
					std::unique_lock<std::mutex> Lock(m_Mutex);
					m_Cv.wait(Lock, [&]() { return m_Shutdown || m_HasInput || m_Reset; });
					if(m_Shutdown)
						break;
					ResetLevels = m_Reset;
					m_Reset = false;
					HasInput = m_HasInput;
					if(HasInput)
						Input = std::move(m_Input);
					m_HasInput = false;
				}

				const auto Now = std::chrono::steady_clock::now();
				float Delta = std::chrono::duration<float>(Now - m_LastStep).count();
				m_LastStep = Now;
				Delta = std::clamp(Delta, 0.0f, 0.1f);

				if(ResetLevels)
					m_aLevels.fill(0.18f);
				if(HasInput)
					AdvanceVisualizerLevels(m_aLevels, Input, Delta);

				std::lock_guard<std::mutex> Lock(m_Mutex);
				if(!m_Reset)
				{
					std::lock_guard<std::mutex> PublishedLock(m_PublishedMutex);
					m_aPublished = m_aLevels;
				}
			}
		}

		std::thread m_Thread;
		mutable std::mutex m_Mutex;
		mutable std::mutex m_PublishedMutex;
		std::condition_variable m_Cv;
		bool m_Shutdown = false;
		bool m_HasInput = false;
		bool m_Reset = false;
		SVisualizerLevelInput m_Input;
		std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> m_aLevels{};
		std::array<float, MUSIC_PLAYER_MAX_VISUALIZER_BARS> m_aPublished{};
		std::chrono::steady_clock::time_point m_LastStep{};
	};

	class IMusicPlaybackProvider
	{
	public:
		virtual ~IMusicPlaybackProvider() = default;

		virtual void SetEnabled(bool Enabled) { (void)Enabled; }
		virtual bool Poll(SNowPlayingSnapshot &Out) = 0;
		virtual bool ConsumeAuthoritativeEmpty() { return false; }
		virtual void Previous() = 0;
		virtual void PlayPause() = 0;
		virtual void Next() = 0;
		virtual void Seek(int64_t PositionMs, uint64_t Generation, const AmfMusicPlayerControls::SSeekContext &Context) { (void)PositionMs; (void)Generation; (void)Context; }
		virtual void SetSourceVolume(float Volume, uint64_t Generation) { (void)Volume; (void)Generation; }
		virtual void ToggleSourceMute(uint64_t Generation) { (void)Generation; }
	};

	static bool IsUrlScheme(const std::string &Url, const char *pScheme)
	{
		const int SchemeLength = str_length(pScheme);
		return Url.size() >= static_cast<size_t>(SchemeLength) && str_comp_num(Url.c_str(), pScheme, SchemeLength) == 0;
	}

	static std::string UrlDecode(std::string_view Encoded)
	{
		std::string Decoded;
		Decoded.reserve(Encoded.size());
		for(size_t i = 0; i < Encoded.size(); ++i)
		{
			const char c = Encoded[i];
			if(c == '%' && i + 2 < Encoded.size())
			{
				auto HexToInt = [](char Hex) -> int {
					if(Hex >= '0' && Hex <= '9')
						return Hex - '0';
					if(Hex >= 'a' && Hex <= 'f')
						return 10 + (Hex - 'a');
					if(Hex >= 'A' && Hex <= 'F')
						return 10 + (Hex - 'A');
					return -1;
				};
				const int High = HexToInt(Encoded[i + 1]);
				const int Low = HexToInt(Encoded[i + 2]);
				if(High >= 0 && Low >= 0)
				{
					Decoded.push_back((char)((High << 4) | Low));
					i += 2;
					continue;
				}
			}
			else if(c == '+')
			{
				Decoded.push_back(' ');
				continue;
			}
			Decoded.push_back(c);
		}
		return Decoded;
	}

	static std::string FileUrlToPath(const std::string &Url)
	{
		if(!IsUrlScheme(Url, "file://"))
			return Url;

		size_t PathOffset = 7;
		if(Url.compare(PathOffset, 9, "localhost") == 0)
			PathOffset += 9;
		std::string Path = Url.substr(PathOffset);
		if(!Path.empty() && Path[0] != '/')
			Path.insert(Path.begin(), '/');
		return UrlDecode(Path);
	}

	static float EaseOutCubic(float t)
	{
		t = std::clamp(t, 0.0f, 1.0f);
		const float Inv = 1.0f - t;
		return 1.0f - Inv * Inv * Inv;
	}

	static std::string BuildSnapshotTrackKey(const SNowPlayingSnapshot &Snapshot)
	{
		return Snapshot.m_ServiceId + "|" + Snapshot.m_MprisTrackId + "|" + Snapshot.m_Title + "|" + Snapshot.m_Artist + "|" + std::to_string(Snapshot.m_DurationMs);
	}

#if BC_MUSICPLAYER_HAS_WINRT
	static std::string TrimCopy(std::string Value)
	{
		auto IsSpace = [](unsigned char c) {
			return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
		};

		while(!Value.empty() && IsSpace((unsigned char)Value.front()))
			Value.erase(Value.begin());
		while(!Value.empty() && IsSpace((unsigned char)Value.back()))
			Value.pop_back();
		return Value;
	}

	static std::string FirstNonEmpty(std::string_view Primary, std::string_view Secondary)
	{
		if(!Primary.empty())
			return std::string(Primary);
		if(!Secondary.empty())
			return std::string(Secondary);
		return {};
	}

	static void ApplyBrowserMediaFallbacks(std::string &Title, std::string &Artist, const std::string &Subtitle, const std::string &AlbumArtist)
	{
		Title = TrimCopy(Title);
		Artist = TrimCopy(Artist);
		const std::string TrimmedSubtitle = TrimCopy(Subtitle);
		const std::string TrimmedAlbumArtist = TrimCopy(AlbumArtist);

		if(Title.empty())
			Title = FirstNonEmpty(TrimmedSubtitle, TrimmedAlbumArtist);
		if(Artist.empty())
			Artist = FirstNonEmpty(TrimmedAlbumArtist, TrimmedSubtitle);

		if(Title == Artist)
			Artist.clear();
	}
#endif

#if defined(CONF_PLATFORM_LINUX) && BC_MUSICPLAYER_HAS_DBUS
	static int MusicServicePriorityScore(std::string_view ServiceId, bool IsCurrentService)
	{
		const int Priority = BestClientVisualizer::PlayerSourcePriority(ServiceId);
		if(Priority <= (int)BestClientVisualizer::EMediaSourcePriority::DISCORD)
			return -100000;

		int Score = Priority;
		if(IsCurrentService)
			Score += 1000;
		return Score;
	}
#endif

#if defined(CONF_PLATFORM_LINUX) && BC_MUSICPLAYER_HAS_DBUS
	class CLinuxNowPlayingProvider final : public IMusicPlaybackProvider
	{
		DBusConnection *m_pConnection = nullptr;
		std::string m_CurrentService;
		std::string m_TrackIdentity;
		uint64_t m_TrackGeneration = 0;
		bool m_CanControl = false;
		bool m_CanControlKnown = false;
		float m_LastNonMutedVolume = 0.0f;
		SNowPlayingSnapshot m_LastSnapshot;
		bool m_ShuffleForcedForCurrentService = false;

		bool EnsureConnection()
		{
			if(m_pConnection != nullptr && dbus_connection_get_is_connected(m_pConnection))
				return true;
			if(m_pConnection != nullptr)
			{
				dbus_connection_close(m_pConnection);
				dbus_connection_unref(m_pConnection);
				m_pConnection = nullptr;
			}

			DBusError Error;
			dbus_error_init(&Error);
			// Use a private connection so a disconnected shared singleton cannot be
			// returned again by dbus_bus_get during a bus restart.
			m_pConnection = dbus_bus_get_private(DBUS_BUS_SESSION, &Error);
			if(dbus_error_is_set(&Error))
			{
				dbus_error_free(&Error);
				if(m_pConnection != nullptr)
				{
					dbus_connection_close(m_pConnection);
					dbus_connection_unref(m_pConnection);
				}
				m_pConnection = nullptr;
			}
			if(m_pConnection != nullptr)
				dbus_connection_set_exit_on_disconnect(m_pConnection, false);
			return m_pConnection != nullptr;
		}

		static bool NextDictEntry(DBusMessageIter &ArrayIter, DBusMessageIter &EntryIter, const char *&pKey, DBusMessageIter &VariantIter)
		{
			if(dbus_message_iter_get_arg_type(&ArrayIter) != DBUS_TYPE_DICT_ENTRY)
				return false;
			dbus_message_iter_recurse(&ArrayIter, &EntryIter);
			if(dbus_message_iter_get_arg_type(&EntryIter) != DBUS_TYPE_STRING)
				return false;
			dbus_message_iter_get_basic(&EntryIter, &pKey);
			if(!dbus_message_iter_next(&EntryIter) || dbus_message_iter_get_arg_type(&EntryIter) != DBUS_TYPE_VARIANT)
				return false;
			VariantIter = EntryIter;
			return true;
		}

		static bool VariantToString(DBusMessageIter VariantIter, std::string &Out)
		{
			DBusMessageIter ValueIter;
			dbus_message_iter_recurse(&VariantIter, &ValueIter);
			const int Type = dbus_message_iter_get_arg_type(&ValueIter);
			if(Type != DBUS_TYPE_STRING && Type != DBUS_TYPE_OBJECT_PATH)
				return false;
			const char *pValue = nullptr;
			dbus_message_iter_get_basic(&ValueIter, &pValue);
			Out = pValue != nullptr ? pValue : "";
			return true;
		}

		static bool VariantToBool(DBusMessageIter VariantIter, bool &Out)
		{
			DBusMessageIter ValueIter;
			dbus_message_iter_recurse(&VariantIter, &ValueIter);
			if(dbus_message_iter_get_arg_type(&ValueIter) != DBUS_TYPE_BOOLEAN)
				return false;
			dbus_bool_t Value = false;
			dbus_message_iter_get_basic(&ValueIter, &Value);
			Out = Value != 0;
			return true;
		}

		static bool VariantToDouble(DBusMessageIter VariantIter, double &Out)
		{
			DBusMessageIter ValueIter;
			dbus_message_iter_recurse(&VariantIter, &ValueIter);
			if(dbus_message_iter_get_arg_type(&ValueIter) != DBUS_TYPE_DOUBLE)
				return false;
			dbus_message_iter_get_basic(&ValueIter, &Out);
			return std::isfinite(Out);
		}

		static bool VariantToInt64(DBusMessageIter VariantIter, int64_t &Out)
		{
			DBusMessageIter ValueIter;
			dbus_message_iter_recurse(&VariantIter, &ValueIter);
			const int Type = dbus_message_iter_get_arg_type(&ValueIter);
			if(Type == DBUS_TYPE_INT64)
			{
				dbus_int64_t Value = 0;
				dbus_message_iter_get_basic(&ValueIter, &Value);
				Out = Value;
				return true;
			}
			if(Type == DBUS_TYPE_UINT64)
			{
				dbus_uint64_t Value = 0;
				dbus_message_iter_get_basic(&ValueIter, &Value);
				Out = (int64_t)Value;
				return true;
			}
			if(Type == DBUS_TYPE_INT32)
			{
				dbus_int32_t Value = 0;
				dbus_message_iter_get_basic(&ValueIter, &Value);
				Out = Value;
				return true;
			}
			if(Type == DBUS_TYPE_UINT32)
			{
				dbus_uint32_t Value = 0;
				dbus_message_iter_get_basic(&ValueIter, &Value);
				Out = Value;
				return true;
			}
			return false;
		}

		static bool VariantToJoinedStringArray(DBusMessageIter VariantIter, std::string &Out)
		{
			DBusMessageIter ValueIter;
			dbus_message_iter_recurse(&VariantIter, &ValueIter);
			if(dbus_message_iter_get_arg_type(&ValueIter) != DBUS_TYPE_ARRAY)
				return false;

			DBusMessageIter ArrayIter;
			dbus_message_iter_recurse(&ValueIter, &ArrayIter);
			Out.clear();
			while(dbus_message_iter_get_arg_type(&ArrayIter) == DBUS_TYPE_STRING)
			{
				const char *pValue = nullptr;
				dbus_message_iter_get_basic(&ArrayIter, &pValue);
				if(pValue != nullptr && pValue[0] != '\0')
				{
					if(!Out.empty())
						Out += ", ";
					Out += pValue;
				}
				if(!dbus_message_iter_next(&ArrayIter))
					break;
			}
			return true;
		}

		bool ParseMetadata(DBusMessageIter VariantIter, SNowPlayingSnapshot &Out) const
		{
			DBusMessageIter MetadataVariant;
			dbus_message_iter_recurse(&VariantIter, &MetadataVariant);
			if(dbus_message_iter_get_arg_type(&MetadataVariant) != DBUS_TYPE_ARRAY)
				return false;

			DBusMessageIter MetadataArray;
			dbus_message_iter_recurse(&MetadataVariant, &MetadataArray);
			while(dbus_message_iter_get_arg_type(&MetadataArray) == DBUS_TYPE_DICT_ENTRY)
			{
				DBusMessageIter EntryIter;
				DBusMessageIter ValueVariantIter;
				const char *pKey = nullptr;
				if(NextDictEntry(MetadataArray, EntryIter, pKey, ValueVariantIter))
				{
					if(str_comp(pKey, "xesam:title") == 0)
					{
						VariantToString(ValueVariantIter, Out.m_Title);
					}
					else if(str_comp(pKey, "xesam:artist") == 0)
					{
						VariantToJoinedStringArray(ValueVariantIter, Out.m_Artist);
					}
					else if(str_comp(pKey, "xesam:album") == 0)
					{
						VariantToString(ValueVariantIter, Out.m_Album);
					}
					else if(str_comp(pKey, "mpris:trackid") == 0)
					{
						VariantToString(ValueVariantIter, Out.m_MprisTrackId);
					}
					else if(str_comp(pKey, "mpris:length") == 0)
					{
						int64_t DurationUs = 0;
						if(VariantToInt64(ValueVariantIter, DurationUs))
							Out.m_DurationMs = std::max<int64_t>(0, DurationUs / 1000);
					}
					else if(str_comp(pKey, "mpris:artUrl") == 0)
					{
						std::string ArtUrl;
						if(VariantToString(ValueVariantIter, ArtUrl) && !ArtUrl.empty())
						{
							Out.m_Art.m_Type = SMusicArt::EType::URL;
							Out.m_Art.m_Url = ArtUrl;
							Out.m_Art.m_Key = ArtUrl;
						}
					}
				}

				if(!dbus_message_iter_next(&MetadataArray))
					break;
			}
			return true;
		}

		DBusMessage *CallMethod(const char *pService, const char *pPath, const char *pInterface, const char *pMethod, const char *pSingleStringArg = nullptr) const
		{
			if(m_pConnection == nullptr)
				return nullptr;

			DBusMessage *pMsg = dbus_message_new_method_call(pService, pPath, pInterface, pMethod);
			if(pMsg == nullptr)
				return nullptr;

			if(pSingleStringArg != nullptr)
			{
				const char *pArg = pSingleStringArg;
				if(!dbus_message_append_args(pMsg, DBUS_TYPE_STRING, &pArg, DBUS_TYPE_INVALID))
				{
					dbus_message_unref(pMsg);
					return nullptr;
				}
			}

			DBusError Error;
			dbus_error_init(&Error);
			DBusMessage *pReply = dbus_connection_send_with_reply_and_block(m_pConnection, pMsg, 1000, &Error);
			dbus_message_unref(pMsg);
			if(dbus_error_is_set(&Error))
			{
				dbus_error_free(&Error);
				if(pReply != nullptr)
					dbus_message_unref(pReply);
				return nullptr;
			}
			if(pReply != nullptr && dbus_message_get_type(pReply) == DBUS_MESSAGE_TYPE_ERROR)
			{
				dbus_message_unref(pReply);
				return nullptr;
			}
			return pReply;
		}

		bool SendMethodMessage(DBusMessage *pMsg) const
		{
			if(pMsg == nullptr || m_pConnection == nullptr)
			{
				if(pMsg != nullptr)
					dbus_message_unref(pMsg);
				return false;
			}

			DBusError Error;
			dbus_error_init(&Error);
			DBusMessage *pReply = dbus_connection_send_with_reply_and_block(m_pConnection, pMsg, 1000, &Error);
			dbus_message_unref(pMsg);
			if(dbus_error_is_set(&Error))
			{
				dbus_error_free(&Error);
				if(pReply != nullptr)
					dbus_message_unref(pReply);
				return false;
			}
			const bool Success = pReply != nullptr && dbus_message_get_type(pReply) != DBUS_MESSAGE_TYPE_ERROR;
			if(pReply != nullptr)
				dbus_message_unref(pReply);
			return Success;
		}

		bool SetPlayerVolume(float Volume)
		{
			if(m_CurrentService.empty() || !EnsureConnection())
				return false;
			DBusMessage *pMsg = dbus_message_new_method_call(
				m_CurrentService.c_str(), "/org/mpris/MediaPlayer2",
				"org.freedesktop.DBus.Properties", "Set");
			if(pMsg == nullptr)
				return false;

			const char *pInterface = "org.mpris.MediaPlayer2.Player";
			const char *pProperty = "Volume";
			double Value = std::clamp(static_cast<double>(Volume), 0.0, 1.0);
			DBusMessageIter ArgsIter;
			DBusMessageIter VariantIter;
			dbus_message_iter_init_append(pMsg, &ArgsIter);
			if(!dbus_message_iter_append_basic(&ArgsIter, DBUS_TYPE_STRING, &pInterface) ||
				!dbus_message_iter_append_basic(&ArgsIter, DBUS_TYPE_STRING, &pProperty) ||
				!dbus_message_iter_open_container(&ArgsIter, DBUS_TYPE_VARIANT, DBUS_TYPE_DOUBLE_AS_STRING, &VariantIter) ||
				!dbus_message_iter_append_basic(&VariantIter, DBUS_TYPE_DOUBLE, &Value) ||
				!dbus_message_iter_close_container(&ArgsIter, &VariantIter))
			{
				dbus_message_unref(pMsg);
				return false;
			}
			return SendMethodMessage(pMsg);
		}

		bool SetPlayerPosition(int64_t PositionMs)
		{
			if(m_CurrentService.empty() || m_LastSnapshot.m_MprisTrackId.empty() || !EnsureConnection())
				return false;
			DBusMessage *pMsg = dbus_message_new_method_call(
				m_CurrentService.c_str(), "/org/mpris/MediaPlayer2",
				"org.mpris.MediaPlayer2.Player", "SetPosition");
			if(pMsg == nullptr)
				return false;

			const char *pTrackId = m_LastSnapshot.m_MprisTrackId.c_str();
			const dbus_int64_t PositionUs = static_cast<dbus_int64_t>(PositionMs * 1000);
			if(!dbus_message_append_args(pMsg,
				DBUS_TYPE_OBJECT_PATH, &pTrackId,
				DBUS_TYPE_INT64, &PositionUs,
				DBUS_TYPE_INVALID))
			{
				dbus_message_unref(pMsg);
				return false;
			}
			return SendMethodMessage(pMsg);
		}

		std::vector<std::string> ListServices(bool &ValidReply)
		{
			ValidReply = false;
			std::vector<std::string> vServices;
			DBusMessage *pReply = CallMethod("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ListNames");
			if(pReply == nullptr)
				return vServices;

			DBusMessageIter RootIter;
			if(!dbus_message_iter_init(pReply, &RootIter) || dbus_message_iter_get_arg_type(&RootIter) != DBUS_TYPE_ARRAY)
			{
				dbus_message_unref(pReply);
				return vServices;
			}
			ValidReply = true;
			DBusMessageIter ArrayIter;
			dbus_message_iter_recurse(&RootIter, &ArrayIter);
			while(dbus_message_iter_get_arg_type(&ArrayIter) == DBUS_TYPE_STRING)
			{
				const char *pName = nullptr;
				dbus_message_iter_get_basic(&ArrayIter, &pName);
				if(pName != nullptr && str_startswith(pName, "org.mpris.MediaPlayer2.") &&
					!BestClientVisualizer::LooksLikeDiscordPlayer(pName))
					vServices.emplace_back(pName);
				if(!dbus_message_iter_next(&ArrayIter))
					break;
			}
			dbus_message_unref(pReply);

			std::sort(vServices.begin(), vServices.end(), [&](const std::string &Left, const std::string &Right) {
				const int LeftScore = MusicServicePriorityScore(Left, Left == m_CurrentService);
				const int RightScore = MusicServicePriorityScore(Right, Right == m_CurrentService);
				if(LeftScore != RightScore)
					return LeftScore > RightScore;
				return Left < Right;
			});
			return vServices;
		}

		bool ReadServiceSnapshot(const std::string &Service, SNowPlayingSnapshot &Out)
		{
			DBusMessage *pReply = CallMethod(Service.c_str(), "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "GetAll", "org.mpris.MediaPlayer2.Player");
			if(pReply == nullptr)
				return false;

			Out = SNowPlayingSnapshot();
			Out.m_ServiceId = Service;

			DBusMessageIter RootIter;
			if(!dbus_message_iter_init(pReply, &RootIter) || dbus_message_iter_get_arg_type(&RootIter) != DBUS_TYPE_ARRAY)
			{
				dbus_message_unref(pReply);
				return false;
			}

			DBusMessageIter ArrayIter;
			dbus_message_iter_recurse(&RootIter, &ArrayIter);
			bool MprisCanSeek = false;
			bool MprisCanPlay = false;
			bool MprisCanPause = false;
			bool HasCanControl = false;
			bool HasPosition = false;
			while(dbus_message_iter_get_arg_type(&ArrayIter) == DBUS_TYPE_DICT_ENTRY)
			{
				DBusMessageIter EntryIter;
				DBusMessageIter ValueVariantIter;
				const char *pKey = nullptr;
				if(NextDictEntry(ArrayIter, EntryIter, pKey, ValueVariantIter))
				{
					if(str_comp(pKey, "PlaybackStatus") == 0)
					{
						std::string Status;
						if(VariantToString(ValueVariantIter, Status))
						{
							if(Status == "Playing")
								Out.m_PlaybackState = EMusicPlaybackState::PLAYING;
							else if(Status == "Paused")
								Out.m_PlaybackState = EMusicPlaybackState::PAUSED;
							else
								Out.m_PlaybackState = EMusicPlaybackState::STOPPED;
						}
					}
					else if(str_comp(pKey, "Position") == 0)
					{
						int64_t PositionUs = 0;
						if(VariantToInt64(ValueVariantIter, PositionUs))
						{
							HasPosition = true;
							Out.m_PositionMs = std::max<int64_t>(0, PositionUs / 1000);
						}
					}
					else if(str_comp(pKey, "CanGoPrevious") == 0)
						VariantToBool(ValueVariantIter, Out.m_CanPrev);
					else if(str_comp(pKey, "CanGoNext") == 0)
						VariantToBool(ValueVariantIter, Out.m_CanNext);
					else if(str_comp(pKey, "CanPlay") == 0)
						VariantToBool(ValueVariantIter, MprisCanPlay);
					else if(str_comp(pKey, "CanPause") == 0)
						VariantToBool(ValueVariantIter, MprisCanPause);
					else if(str_comp(pKey, "CanControl") == 0)
						HasCanControl = VariantToBool(ValueVariantIter, Out.m_CanControl);
					else if(str_comp(pKey, "CanSeek") == 0)
						VariantToBool(ValueVariantIter, MprisCanSeek);
					else if(str_comp(pKey, "Volume") == 0)
					{
						double Volume = 0.0;
						if(VariantToDouble(ValueVariantIter, Volume))
						{
							Out.m_SourceVolume = static_cast<float>(std::clamp(Volume, 0.0, 1.0));
							Out.m_SourceMuted = Out.m_SourceVolume <= 0.001f;
							Out.m_CanSetVolume = true;
						}
					}
					else if(str_comp(pKey, "Metadata") == 0)
						ParseMetadata(ValueVariantIter, Out);
				}

				if(!dbus_message_iter_next(&ArrayIter))
					break;
			}

			dbus_message_unref(pReply);
			Out.m_CanPlayPause = Out.m_PlaybackState == EMusicPlaybackState::PLAYING ? MprisCanPause : MprisCanPlay;
			Out.m_TimelineStartMs = 0;
			Out.m_TimelineEndMs = Out.m_DurationMs;
			Out.m_MinSeekMs = 0;
			Out.m_MaxSeekMs = Out.m_DurationMs;
			Out.m_PositionMs = std::clamp(Out.m_PositionMs, int64_t{0}, Out.m_DurationMs);
			Out.m_IsPlaybackPositionEnabled = HasPosition && Out.m_DurationMs > 0;
			Out.m_CanSeek = MprisCanSeek && !Out.m_MprisTrackId.empty() && Out.m_IsPlaybackPositionEnabled;
			Out.m_CanControlKnown = HasCanControl;
			Out.m_Valid = Out.m_PlaybackState != EMusicPlaybackState::STOPPED && (!Out.m_Title.empty() || !Out.m_Artist.empty() || !Out.m_Album.empty());
			if(Out.m_Art.m_Key.empty() && Out.m_Art.m_Type == SMusicArt::EType::NONE)
				Out.m_Art.m_Key = Out.m_ServiceId + "|" + Out.m_MprisTrackId + "|" + Out.m_Title + "|" + Out.m_Artist;
			return Out.m_Valid;
		}

		void SendPlayerMethod(const char *pMethod)
		{
			if(m_CurrentService.empty() || !m_CanControlKnown || !m_CanControl || !EnsureConnection())
				return;
			if(DBusMessage *pReply = CallMethod(m_CurrentService.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", pMethod))
				dbus_message_unref(pReply);
		}

		bool SetShuffle(bool Enabled)
		{
			if(m_CurrentService.empty() || !m_CanControlKnown || !m_CanControl || !EnsureConnection())
				return false;

			DBusMessage *pMsg = dbus_message_new_method_call(
				m_CurrentService.c_str(),
				"/org/mpris/MediaPlayer2",
				"org.freedesktop.DBus.Properties",
				"Set");
			if(pMsg == nullptr)
				return false;

			const char *pInterface = "org.mpris.MediaPlayer2.Player";
			const char *pProperty = "Shuffle";
			dbus_bool_t ShuffleValue = Enabled ? true : false;

			DBusMessageIter ArgsIter;
			DBusMessageIter VariantIter;
			dbus_message_iter_init_append(pMsg, &ArgsIter);
			if(!dbus_message_iter_append_basic(&ArgsIter, DBUS_TYPE_STRING, &pInterface) ||
				!dbus_message_iter_append_basic(&ArgsIter, DBUS_TYPE_STRING, &pProperty) ||
				!dbus_message_iter_open_container(&ArgsIter, DBUS_TYPE_VARIANT, DBUS_TYPE_BOOLEAN_AS_STRING, &VariantIter) ||
				!dbus_message_iter_append_basic(&VariantIter, DBUS_TYPE_BOOLEAN, &ShuffleValue) ||
				!dbus_message_iter_close_container(&ArgsIter, &VariantIter))
			{
				dbus_message_unref(pMsg);
				return false;
			}

			DBusError Error;
			dbus_error_init(&Error);
			DBusMessage *pReply = dbus_connection_send_with_reply_and_block(m_pConnection, pMsg, 1000, &Error);
			dbus_message_unref(pMsg);
			if(dbus_error_is_set(&Error))
			{
				dbus_error_free(&Error);
				if(pReply != nullptr)
					dbus_message_unref(pReply);
				return false;
			}

			const bool Success = pReply != nullptr && dbus_message_get_type(pReply) != DBUS_MESSAGE_TYPE_ERROR;
			if(pReply != nullptr)
				dbus_message_unref(pReply);
			return Success;
		}

		void DisableShuffleForOrderedNavigation()
		{
			if(!ShouldForceOrderedNavigation(m_LastSnapshot))
			{
				m_ShuffleForcedForCurrentService = false;
				return;
			}
			if(m_ShuffleForcedForCurrentService)
				return;

			if(SetShuffle(false))
				m_ShuffleForcedForCurrentService = true;
		}

	public:
		~CLinuxNowPlayingProvider() override
		{
			if(m_pConnection != nullptr)
			{
				dbus_connection_close(m_pConnection);
				dbus_connection_unref(m_pConnection);
			}
		}

		bool Poll(SNowPlayingSnapshot &Out) override
		{
			Out = SNowPlayingSnapshot();
			if(!EnsureConnection())
			{
				// A session bus restart can briefly make the connection unavailable.
				// Keep the most recent media state until a valid bus response confirms
				// that the player has actually disappeared.
				if(!m_LastSnapshot.m_ServiceId.empty())
				{
					Out = m_LastSnapshot;
					return true;
				}
				return false;
			}

			bool ServicesReplyValid = false;
			const std::vector<std::string> vServices = ListServices(ServicesReplyValid);
			if(!ServicesReplyValid)
			{
				// A short D-Bus outage/restart is not proof that the player stopped.
				// Keep the last snapshot until ListNames or the player confirms a change.
				if(!m_LastSnapshot.m_ServiceId.empty())
				{
					Out = m_LastSnapshot;
					return true;
				}
				return false;
			}

			int BestScore = -1;
			for(const std::string &Service : vServices)
			{
				SNowPlayingSnapshot Candidate;
				if(!ReadServiceSnapshot(Service, Candidate))
					continue;

				int Score = Candidate.m_PlaybackState == EMusicPlaybackState::PLAYING ? 20 : 10;
				Score += MusicServicePriorityScore(Service, Service == m_CurrentService);
				if(!Candidate.m_Title.empty())
					Score += 2;
				if(!Candidate.m_Artist.empty())
					Score += 1;

				if(Score > BestScore)
				{
					BestScore = Score;
					Out = std::move(Candidate);
				}
			}

			if(BestScore < 0)
			{
				if(!m_CurrentService.empty() && !m_LastSnapshot.m_ServiceId.empty() &&
					std::find(vServices.begin(), vServices.end(), m_CurrentService) != vServices.end())
				{
					// The service still exists but a single GetAll failed. Preserve the
					// current media clock rather than treating it as a disconnect.
					Out = m_LastSnapshot;
					return true;
				}
				m_CurrentService.clear();
				m_TrackIdentity.clear();
				m_CanControl = false;
				m_CanControlKnown = false;
				m_LastNonMutedVolume = 0.0f;
				m_LastSnapshot = SNowPlayingSnapshot();
				m_ShuffleForcedForCurrentService = false;
				return false;
			}

			if(m_CurrentService != Out.m_ServiceId)
				m_ShuffleForcedForCurrentService = false;
			if(m_CurrentService != Out.m_ServiceId)
				m_LastNonMutedVolume = 0.0f;
			m_CanControl = Out.m_CanControl;
			m_CanControlKnown = Out.m_CanControlKnown;
			Out.m_CanPrev = Out.m_CanPrev && m_CanControlKnown && m_CanControl;
			Out.m_CanPlayPause = Out.m_CanPlayPause && m_CanControlKnown && m_CanControl;
			Out.m_CanNext = Out.m_CanNext && m_CanControlKnown && m_CanControl;
			Out.m_CanSeek = Out.m_CanSeek && m_CanControlKnown && m_CanControl;
			Out.m_CanSetVolume = Out.m_CanSetVolume && m_CanControlKnown && m_CanControl;
			if(Out.m_CanSetVolume && !Out.m_SourceMuted)
				m_LastNonMutedVolume = Out.m_SourceVolume;

			const std::string TrackIdentity = Out.m_ServiceId + "\n" + Out.m_MprisTrackId + "\n" + Out.m_Title + "\n" + Out.m_Artist;
			if(TrackIdentity != m_TrackIdentity)
			{
				m_TrackIdentity = TrackIdentity;
				++m_TrackGeneration;
				if(m_TrackGeneration == 0)
					++m_TrackGeneration;
			}
			Out.m_Generation = m_TrackGeneration;
			m_CurrentService = Out.m_ServiceId;
			m_LastSnapshot = Out;
			return true;
		}

		void Previous() override
		{
			if(!m_LastSnapshot.m_CanPrev)
				return;
			DisableShuffleForOrderedNavigation();
			SendPlayerMethod("Previous");
		}
		void PlayPause() override
		{
			if(m_LastSnapshot.m_CanPlayPause)
				SendPlayerMethod("PlayPause");
		}
		void Next() override
		{
			if(!m_LastSnapshot.m_CanNext)
				return;
			DisableShuffleForOrderedNavigation();
			SendPlayerMethod("Next");
		}
		void Seek(int64_t PositionMs, uint64_t Generation, const AmfMusicPlayerControls::SSeekContext &Context) override
		{
			if(Generation == 0 || Generation != m_LastSnapshot.m_Generation || !m_LastSnapshot.m_CanSeek ||
				PositionMs < 0 || PositionMs > m_LastSnapshot.m_DurationMs ||
				PositionMs > std::numeric_limits<dbus_int64_t>::max() / 1000)
				return;
			if((!Context.m_Title.empty() || !Context.m_Artist.empty()) &&
				(Context.m_Title != m_LastSnapshot.m_Title || Context.m_Artist != m_LastSnapshot.m_Artist))
				return;
			SetPlayerPosition(PositionMs);
		}
		void SetSourceVolume(float Volume, uint64_t Generation) override
		{
			if(Generation == 0 || Generation != m_LastSnapshot.m_Generation || !m_LastSnapshot.m_CanSetVolume)
				return;
			Volume = std::clamp(Volume, 0.0f, 1.0f);
			if(Volume > 0.001f)
				m_LastNonMutedVolume = Volume;
			SetPlayerVolume(Volume);
		}
		void ToggleSourceMute(uint64_t Generation) override
		{
			if(Generation == 0 || Generation != m_LastSnapshot.m_Generation || !m_LastSnapshot.m_CanSetVolume)
				return;
			if(m_LastSnapshot.m_SourceMuted)
			{
				if(m_LastNonMutedVolume > 0.001f)
					SetPlayerVolume(m_LastNonMutedVolume);
				return;
			}
			m_LastNonMutedVolume = m_LastSnapshot.m_SourceVolume;
			SetPlayerVolume(0.0f);
		}
	};
#endif

#if defined(CONF_FAMILY_WINDOWS) && BC_MUSICPLAYER_HAS_WINRT
	namespace WmControl = winrt::Windows::Media::Control;
	namespace WStreams = winrt::Windows::Storage::Streams;

	class CWindowsAudioVolumeController
	{
		struct SVolumeState
		{
			std::mutex m_Mutex;
			std::condition_variable m_Cv;
			bool m_Shutdown = false;
			bool m_SourceChanged = false;
			bool m_RescanRequested = false;
			bool m_StateRefreshRequested = false;
			bool m_SetVolumeRequested = false;
			bool m_ToggleMuteRequested = false;
			std::string m_SourceAppUserModelId;
			uint64_t m_Generation = 0;
			float m_RequestedVolume = 1.0f;
			uint64_t m_CommandGeneration = 0;
			struct
			{
				bool m_Enabled = false;
				float m_Volume = 1.0f;
				bool m_Muted = false;
				uint64_t m_Generation = 0;
			} m_Snapshot;
		};

		static void NotifyRescan(const std::weak_ptr<SVolumeState> &WeakState)
		{
			if(const auto pState = WeakState.lock())
			{
				{
					std::lock_guard<std::mutex> Lock(pState->m_Mutex);
					if(pState->m_Shutdown)
						return;
					pState->m_RescanRequested = true;
				}
				pState->m_Cv.notify_one();
			}
		}

		static void NotifyVolumeChanged(const std::weak_ptr<SVolumeState> &WeakState)
		{
			if(const auto pState = WeakState.lock())
			{
				{
					std::lock_guard<std::mutex> Lock(pState->m_Mutex);
					if(pState->m_Shutdown)
						return;
					pState->m_StateRefreshRequested = true;
				}
				pState->m_Cv.notify_one();
			}
		}

		class CAudioSessionCreatedSink final : public IAudioSessionNotification
		{
			std::atomic<ULONG> m_References{1};
			std::weak_ptr<SVolumeState> m_WeakState;

		public:
			explicit CAudioSessionCreatedSink(std::weak_ptr<SVolumeState> WeakState) : m_WeakState(std::move(WeakState)) {}
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Iid, void **ppvObject) override
			{
				if(!ppvObject)
					return E_POINTER;
				*ppvObject = nullptr;
				if(Iid == __uuidof(IUnknown) || Iid == __uuidof(IAudioSessionNotification))
					*ppvObject = static_cast<IAudioSessionNotification *>(this);
				else
					return E_NOINTERFACE;
				AddRef();
				return S_OK;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return ++m_References; }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const ULONG References = --m_References;
				if(References == 0)
					delete this;
				return References;
			}
			HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl *) override
			{
				NotifyRescan(m_WeakState);
				return S_OK;
			}
		};

		class CAudioSessionEventsSink final : public IAudioSessionEvents
		{
			std::atomic<ULONG> m_References{1};
			std::weak_ptr<SVolumeState> m_WeakState;

		public:
			explicit CAudioSessionEventsSink(std::weak_ptr<SVolumeState> WeakState) : m_WeakState(std::move(WeakState)) {}
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Iid, void **ppvObject) override
			{
				if(!ppvObject)
					return E_POINTER;
				*ppvObject = nullptr;
				if(Iid == __uuidof(IUnknown) || Iid == __uuidof(IAudioSessionEvents))
					*ppvObject = static_cast<IAudioSessionEvents *>(this);
				else
					return E_NOINTERFACE;
				AddRef();
				return S_OK;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return ++m_References; }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const ULONG References = --m_References;
				if(References == 0)
					delete this;
				return References;
			}
			HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
			HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
			HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID) override
			{
				NotifyVolumeChanged(m_WeakState);
				return S_OK;
			}
			HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float *, DWORD, LPCGUID) override
			{
				NotifyVolumeChanged(m_WeakState);
				return S_OK;
			}
			HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
			HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState State) override
			{
				if(State == AudioSessionStateExpired)
					NotifyRescan(m_WeakState);
				else
					NotifyVolumeChanged(m_WeakState);
				return S_OK;
			}
			HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason) override
			{
				NotifyRescan(m_WeakState);
				return S_OK;
			}
		};

		class CEndpointNotificationSink final : public IMMNotificationClient
		{
			std::atomic<ULONG> m_References{1};
			std::weak_ptr<SVolumeState> m_WeakState;

		public:
			explicit CEndpointNotificationSink(std::weak_ptr<SVolumeState> WeakState) : m_WeakState(std::move(WeakState)) {}
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Iid, void **ppvObject) override
			{
				if(!ppvObject)
					return E_POINTER;
				*ppvObject = nullptr;
				if(Iid == __uuidof(IUnknown) || Iid == __uuidof(IMMNotificationClient))
					*ppvObject = static_cast<IMMNotificationClient *>(this);
				else
					return E_NOINTERFACE;
				AddRef();
				return S_OK;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return ++m_References; }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const ULONG References = --m_References;
				if(References == 0)
					delete this;
				return References;
			}
			HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { NotifyRescan(m_WeakState); return S_OK; }
			HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { NotifyRescan(m_WeakState); return S_OK; }
			HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { NotifyRescan(m_WeakState); return S_OK; }
			HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override { NotifyRescan(m_WeakState); return S_OK; }
			HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
		};

		struct SObservedAudioSession
		{
			std::wstring m_InstanceId;
			winrt::com_ptr<IAudioSessionControl> m_Control;
			winrt::com_ptr<IAudioSessionControl2> m_Control2;
			winrt::com_ptr<ISimpleAudioVolume> m_Volume;
			winrt::com_ptr<IAudioSessionEvents> m_Events;
		};

		struct SObservedAudioEndpoint
		{
			std::wstring m_Id;
			winrt::com_ptr<IMMDevice> m_Device;
			winrt::com_ptr<IAudioSessionManager2> m_Manager;
			winrt::com_ptr<IAudioSessionNotification> m_SessionNotification;
			std::vector<SObservedAudioSession> m_vSessions;
		};

		std::shared_ptr<SVolumeState> m_pState = std::make_shared<SVolumeState>();
		std::thread m_Worker;

		static std::wstring ReadProcessPath(DWORD ProcessId)
		{
			HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
			if(!Process)
				return {};
			std::vector<wchar_t> vPath(32768);
			DWORD Length = (DWORD)vPath.size();
			const bool Success = QueryFullProcessImageNameW(Process, 0, vPath.data(), &Length) != FALSE;
			CloseHandle(Process);
			return Success ? std::wstring(vPath.data(), Length) : std::wstring();
		}

		static std::string ReadProcessStringIdentity(DWORD ProcessId, bool PackageFamily)
		{
			HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
			if(!Process)
				return {};
			UINT32 Length = 0;
			LONG Status = PackageFamily ? GetPackageFamilyName(Process, &Length, nullptr) : GetApplicationUserModelId(Process, &Length, nullptr);
			if(Status != ERROR_INSUFFICIENT_BUFFER || Length == 0 || Length > 512)
			{
				CloseHandle(Process);
				return {};
			}
			std::vector<wchar_t> vValue(Length);
			Status = PackageFamily ? GetPackageFamilyName(Process, &Length, vValue.data()) : GetApplicationUserModelId(Process, &Length, vValue.data());
			CloseHandle(Process);
			if(Status != ERROR_SUCCESS)
				return {};
			return winrt::to_string(winrt::hstring(vValue.data()));
		}

		static std::wstring ResolveExecutableFromAppId(const std::string &AppUserModelId)
		{
			for(const unsigned char Character : AppUserModelId)
			{
				if(!(std::isalnum(Character) || Character == '.' || Character == '_' || Character == '-' || Character == '!'))
					return {};
			}
			try
			{
				std::wstring ParsingName = L"shell:AppsFolder\\";
				ParsingName += winrt::to_hstring(AppUserModelId).c_str();
				winrt::com_ptr<IPropertyStore> PropertyStore;
				if(FAILED(SHGetPropertyStoreFromParsingName(ParsingName.c_str(), nullptr, GPS_DEFAULT, __uuidof(IPropertyStore), PropertyStore.put_void())))
					return {};
				PROPVARIANT RelaunchCommand;
				PropVariantInit(&RelaunchCommand);
				if(FAILED(PropertyStore->GetValue(PKEY_AppUserModel_RelaunchCommand, &RelaunchCommand)) || RelaunchCommand.vt != VT_LPWSTR || !RelaunchCommand.pwszVal)
				{
					PropVariantClear(&RelaunchCommand);
					return {};
				}
				const std::wstring Command = RelaunchCommand.pwszVal;
				PropVariantClear(&RelaunchCommand);
				if(Command.empty())
					return {};
				std::wstring Executable;
				if(Command.front() == L'"')
				{
					const size_t EndQuote = Command.find(L'"', 1);
					if(EndQuote == std::wstring::npos)
						return {};
					Executable = Command.substr(1, EndQuote - 1);
				}
				else
				{
					const size_t EndSpace = Command.find_first_of(L" \t");
					Executable = Command.substr(0, EndSpace);
				}
				if(Executable.size() < 5 || _wcsicmp(Executable.c_str() + Executable.size() - 4, L".exe") != 0)
					return {};
				return Executable;
			}
			catch(...)
			{
				return {};
			}
		}

		static AmfMusicPlayerControls::SAudioSessionIdentity ReadSessionIdentity(IAudioSessionControl2 *pControl)
		{
			AmfMusicPlayerControls::SAudioSessionIdentity Identity;
			DWORD ProcessId = 0;
			if(!pControl || FAILED(pControl->GetProcessId(&ProcessId)) || ProcessId == 0)
				return Identity;
			Identity.m_AppUserModelId = ReadProcessStringIdentity(ProcessId, false);
			Identity.m_PackageFamilyName = ReadProcessStringIdentity(ProcessId, true);
			Identity.m_ExecutablePath = winrt::to_string(winrt::hstring(ReadProcessPath(ProcessId)));
			return Identity;
		}

		static std::wstring SessionInstanceId(IAudioSessionControl2 *pControl)
		{
			LPWSTR pId = nullptr;
			if(!pControl || FAILED(pControl->GetSessionInstanceIdentifier(&pId)) || !pId)
				return {};
			std::wstring Result = pId;
			CoTaskMemFree(pId);
			return Result;
		}

		static void UnregisterAudioSession(SObservedAudioSession &Session)
		{
			if(Session.m_Control && Session.m_Events)
				Session.m_Control->UnregisterAudioSessionNotification(Session.m_Events.get());
			Session.m_Events = nullptr;
		}

		static void UnregisterEndpoint(SObservedAudioEndpoint &Endpoint)
		{
			for(auto &Session : Endpoint.m_vSessions)
				UnregisterAudioSession(Session);
			Endpoint.m_vSessions.clear();
			if(Endpoint.m_Manager && Endpoint.m_SessionNotification)
				Endpoint.m_Manager->UnregisterSessionNotification(Endpoint.m_SessionNotification.get());
			Endpoint.m_SessionNotification = nullptr;
			Endpoint.m_Manager = nullptr;
			Endpoint.m_Device = nullptr;
		}

		bool RefreshEndpointSessions(SObservedAudioEndpoint &Endpoint)
		{
			if(!Endpoint.m_Manager)
				return false;
			winrt::com_ptr<IAudioSessionEnumerator> Enumerator;
			if(FAILED(Endpoint.m_Manager->GetSessionEnumerator(Enumerator.put())) || !Enumerator)
				return false;
			int Count = 0;
			if(FAILED(Enumerator->GetCount(&Count)) || Count < 0 || Count > 4096)
				return false;

			struct SEnumeratedSession
			{
				std::wstring m_Id;
				winrt::com_ptr<IAudioSessionControl> m_Control;
				winrt::com_ptr<IAudioSessionControl2> m_Control2;
			};
			std::vector<SEnumeratedSession> vEnumerated;
			vEnumerated.reserve((size_t)Count);
			for(int i = 0; i < Count; ++i)
			{
				SEnumeratedSession Session;
				if(FAILED(Enumerator->GetSession(i, Session.m_Control.put())) || !Session.m_Control ||
					FAILED(Session.m_Control->QueryInterface(__uuidof(IAudioSessionControl2), Session.m_Control2.put_void())) || !Session.m_Control2)
					return false;
				AudioSessionState State = AudioSessionStateInactive;
				if(FAILED(Session.m_Control->GetState(&State)))
					return false;
				if(State == AudioSessionStateExpired)
					continue;
				Session.m_Id = SessionInstanceId(Session.m_Control2.get());
				if(Session.m_Id.empty())
					return false;
				vEnumerated.push_back(std::move(Session));
			}

			std::vector<bool> vReused(Endpoint.m_vSessions.size(), false);
			std::vector<SObservedAudioSession> vNext;
			vNext.reserve(vEnumerated.size());
			for(auto &Found : vEnumerated)
			{
				const auto Existing = std::find_if(Endpoint.m_vSessions.begin(), Endpoint.m_vSessions.end(), [&](const auto &Candidate) { return Candidate.m_InstanceId == Found.m_Id; });
				if(Existing != Endpoint.m_vSessions.end())
				{
					const size_t Index = (size_t)(Existing - Endpoint.m_vSessions.begin());
					vReused[Index] = true;
					vNext.push_back(std::move(*Existing));
					continue;
				}

				SObservedAudioSession NewSession;
				NewSession.m_InstanceId = std::move(Found.m_Id);
				NewSession.m_Control = std::move(Found.m_Control);
				NewSession.m_Control2 = std::move(Found.m_Control2);
				NewSession.m_Control->QueryInterface(__uuidof(ISimpleAudioVolume), NewSession.m_Volume.put_void());
				NewSession.m_Events.attach(new CAudioSessionEventsSink(m_pState));
				if(FAILED(NewSession.m_Control->RegisterAudioSessionNotification(NewSession.m_Events.get())))
					NewSession.m_Events = nullptr;
				vNext.push_back(std::move(NewSession));
			}

			for(size_t i = 0; i < Endpoint.m_vSessions.size(); ++i)
			{
				if(!vReused[i])
					UnregisterAudioSession(Endpoint.m_vSessions[i]);
			}
			Endpoint.m_vSessions = std::move(vNext);
			return true;
		}

		bool RefreshEndpoints(winrt::com_ptr<IMMDeviceEnumerator> &Enumerator, std::vector<SObservedAudioEndpoint> &Endpoints)
		{
			if(!Enumerator)
				return false;
			winrt::com_ptr<IMMDeviceCollection> Collection;
			if(FAILED(Enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, Collection.put())) || !Collection)
				return false;
			UINT Count = 0;
			if(FAILED(Collection->GetCount(&Count)) || Count > 128)
				return false;
			std::vector<SObservedAudioEndpoint> vNext;
			vNext.reserve(Count);
			for(UINT i = 0; i < Count; ++i)
			{
				winrt::com_ptr<IMMDevice> Device;
				if(FAILED(Collection->Item(i, Device.put())) || !Device)
					return false;
				LPWSTR pId = nullptr;
				if(FAILED(Device->GetId(&pId)) || !pId)
					return false;
				const std::wstring Id = pId;
				CoTaskMemFree(pId);
				auto Existing = std::find_if(Endpoints.begin(), Endpoints.end(), [&](const auto &Candidate) { return Candidate.m_Id == Id; });
				if(Existing != Endpoints.end())
				{
					vNext.push_back(std::move(*Existing));
					continue;
				}

				SObservedAudioEndpoint Endpoint;
				Endpoint.m_Id = Id;
				Endpoint.m_Device = std::move(Device);
				if(FAILED(Endpoint.m_Device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, Endpoint.m_Manager.put_void())) || !Endpoint.m_Manager)
					continue;
				Endpoint.m_SessionNotification.attach(new CAudioSessionCreatedSink(m_pState));
				if(FAILED(Endpoint.m_Manager->RegisterSessionNotification(Endpoint.m_SessionNotification.get())))
					Endpoint.m_SessionNotification = nullptr;
				vNext.push_back(std::move(Endpoint));
			}

			for(auto &OldEndpoint : Endpoints)
			{
				if(std::find_if(vNext.begin(), vNext.end(), [&](const auto &Candidate) { return Candidate.m_Id == OldEndpoint.m_Id; }) == vNext.end())
					UnregisterEndpoint(OldEndpoint);
			}
			Endpoints = std::move(vNext);
			bool Success = true;
			for(auto &Endpoint : Endpoints)
				Success = RefreshEndpointSessions(Endpoint) && Success;
			return Success;
		}

		void ResolveMatchingSession(const std::string &SourceAppId, const std::wstring &ResolvedPath, const std::vector<SObservedAudioEndpoint> &Endpoints, std::wstring &OutEndpointId, std::wstring &OutSessionId)
		{
			OutEndpointId.clear();
			OutSessionId.clear();
			std::vector<AmfMusicPlayerControls::SAudioSessionIdentity> vIdentities;
			std::vector<std::pair<size_t, size_t>> vLocations;
			for(size_t EndpointIndex = 0; EndpointIndex < Endpoints.size(); ++EndpointIndex)
			{
				for(size_t SessionIndex = 0; SessionIndex < Endpoints[EndpointIndex].m_vSessions.size(); ++SessionIndex)
				{
					const auto &Session = Endpoints[EndpointIndex].m_vSessions[SessionIndex];
					if(!Session.m_Volume || !Session.m_Control2)
						continue;
					vIdentities.push_back(ReadSessionIdentity(Session.m_Control2.get()));
					vLocations.emplace_back(EndpointIndex, SessionIndex);
				}
			}
			const auto Match = AmfMusicPlayerControls::FindUniqueAudioSession(SourceAppId, winrt::to_string(winrt::hstring(ResolvedPath)), vIdentities);
			if(!Match)
				return;
			const auto [EndpointIndex, SessionIndex] = vLocations[*Match];
			OutEndpointId = Endpoints[EndpointIndex].m_Id;
			OutSessionId = Endpoints[EndpointIndex].m_vSessions[SessionIndex].m_InstanceId;
		}

		static SObservedAudioSession *FindSession(std::vector<SObservedAudioEndpoint> &Endpoints, const std::wstring &EndpointId, const std::wstring &SessionId)
		{
			const auto Endpoint = std::find_if(Endpoints.begin(), Endpoints.end(), [&](const auto &Candidate) { return Candidate.m_Id == EndpointId; });
			if(Endpoint == Endpoints.end())
				return nullptr;
			const auto Session = std::find_if(Endpoint->m_vSessions.begin(), Endpoint->m_vSessions.end(), [&](const auto &Candidate) { return Candidate.m_InstanceId == SessionId; });
			return Session == Endpoint->m_vSessions.end() ? nullptr : &*Session;
		}

		void PublishVolume(std::vector<SObservedAudioEndpoint> &Endpoints, const std::string &SourceAppId, const std::wstring &EndpointId, const std::wstring &SessionId, uint64_t Generation)
		{
			bool Enabled = false;
			float Volume = 1.0f;
			bool Muted = false;
			if(!SourceAppId.empty())
			{
				if(SObservedAudioSession *pSession = FindSession(Endpoints, EndpointId, SessionId))
				{
					BOOL NativeMuted = FALSE;
					float NativeVolume = 0.0f;
					if(pSession->m_Volume && SUCCEEDED(pSession->m_Volume->GetMasterVolume(&NativeVolume)) && SUCCEEDED(pSession->m_Volume->GetMute(&NativeMuted)))
					{
						Enabled = true;
						Volume = std::clamp(NativeVolume, 0.0f, 1.0f);
						Muted = NativeMuted != FALSE;
					}
				}
			}
			std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
			if(m_pState->m_Shutdown || m_pState->m_SourceAppUserModelId != SourceAppId || m_pState->m_Generation != Generation)
				return;
			m_pState->m_Snapshot.m_Enabled = Enabled;
			m_pState->m_Snapshot.m_Volume = Volume;
			m_pState->m_Snapshot.m_Muted = Muted;
			m_pState->m_Snapshot.m_Generation = Generation;
		}

		void WorkerMain()
		{
			try
			{
				winrt::init_apartment(winrt::apartment_type::multi_threaded);
			}
			catch(...)
			{
				return;
			}

			winrt::com_ptr<IMMDeviceEnumerator> Enumerator;
			winrt::com_ptr<IMMNotificationClient> DeviceNotification;
			std::vector<SObservedAudioEndpoint> Endpoints;
			std::string SourceAppId;
			std::wstring ResolvedPath;
			std::wstring MatchedEndpointId;
			std::wstring MatchedSessionId;
			uint64_t Generation = 0;
			while(true)
			{
				bool SourceChanged = false;
				bool Rescan = false;
				bool StateRefresh = false;
				bool SetVolumeRequested = false;
				bool ToggleMuteRequested = false;
				float RequestedVolume = 1.0f;
				uint64_t CommandGeneration = 0;
				{
					std::unique_lock<std::mutex> Lock(m_pState->m_Mutex);
					m_pState->m_Cv.wait(Lock, [&]() {
						return m_pState->m_Shutdown || m_pState->m_SourceChanged || m_pState->m_RescanRequested ||
							m_pState->m_StateRefreshRequested || m_pState->m_SetVolumeRequested || m_pState->m_ToggleMuteRequested;
					});
					if(m_pState->m_Shutdown)
						break;
					SourceChanged = m_pState->m_SourceChanged;
					m_pState->m_SourceChanged = false;
					SourceAppId = m_pState->m_SourceAppUserModelId;
					Generation = m_pState->m_Generation;
					Rescan = m_pState->m_RescanRequested;
					m_pState->m_RescanRequested = false;
					StateRefresh = m_pState->m_StateRefreshRequested;
					m_pState->m_StateRefreshRequested = false;
					SetVolumeRequested = m_pState->m_SetVolumeRequested;
					m_pState->m_SetVolumeRequested = false;
					ToggleMuteRequested = m_pState->m_ToggleMuteRequested;
					m_pState->m_ToggleMuteRequested = false;
					RequestedVolume = m_pState->m_RequestedVolume;
					CommandGeneration = m_pState->m_CommandGeneration;
				}

				if(SourceChanged)
				{
					MatchedEndpointId.clear();
					MatchedSessionId.clear();
					if(SourceAppId.empty())
					{
						for(auto &Endpoint : Endpoints)
							UnregisterEndpoint(Endpoint);
						Endpoints.clear();
						if(Enumerator && DeviceNotification)
							Enumerator->UnregisterEndpointNotificationCallback(DeviceNotification.get());
						DeviceNotification = nullptr;
						Enumerator = nullptr;
						ResolvedPath.clear();
					}
					else
				{
					ResolvedPath = ResolveExecutableFromAppId(SourceAppId);
					if(!Enumerator && SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(Enumerator.put()))))
					{
						DeviceNotification.attach(new CEndpointNotificationSink(m_pState));
						if(FAILED(Enumerator->RegisterEndpointNotificationCallback(DeviceNotification.get())))
							DeviceNotification = nullptr;
					}
					Rescan = true;
				}
			}

				if(Rescan && !SourceAppId.empty() && Enumerator)
			{
				RefreshEndpoints(Enumerator, Endpoints);
				ResolveMatchingSession(SourceAppId, ResolvedPath, Endpoints, MatchedEndpointId, MatchedSessionId);
				StateRefresh = true;
			}

				if(CommandGeneration == Generation && !SourceAppId.empty() && !MatchedEndpointId.empty())
				{
					if(SObservedAudioSession *pSession = FindSession(Endpoints, MatchedEndpointId, MatchedSessionId))
					{
						if(SetVolumeRequested && pSession->m_Volume)
						{
							const HRESULT Result = pSession->m_Volume->SetMasterVolume(std::clamp(RequestedVolume, 0.0f, 1.0f), nullptr);
							if(FAILED(Result))
								dbg_msg("music", "Windows audio session rejected volume update (HRESULT 0x%08lx)", (unsigned long)Result);
						}
						if(ToggleMuteRequested && pSession->m_Volume)
						{
							BOOL Muted = FALSE;
						if(SUCCEEDED(pSession->m_Volume->GetMute(&Muted)))
							pSession->m_Volume->SetMute(!Muted, nullptr);
						}
						StateRefresh = true;
					}
				}

				if(SourceChanged || Rescan || StateRefresh || SetVolumeRequested || ToggleMuteRequested)
					PublishVolume(Endpoints, SourceAppId, MatchedEndpointId, MatchedSessionId, Generation);
			}

			for(auto &Endpoint : Endpoints)
				UnregisterEndpoint(Endpoint);
			Endpoints.clear();
			if(Enumerator && DeviceNotification)
				Enumerator->UnregisterEndpointNotificationCallback(DeviceNotification.get());
			DeviceNotification = nullptr;
			Enumerator = nullptr;
			winrt::uninit_apartment();
		}

	public:
		CWindowsAudioVolumeController() : m_Worker([this]() { WorkerMain(); }) {}
		~CWindowsAudioVolumeController()
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				m_pState->m_Shutdown = true;
			}
			m_pState->m_Cv.notify_one();
			if(m_Worker.joinable())
				m_Worker.join();
		}

		void SetSource(const std::string &AppUserModelId, uint64_t Generation)
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(m_pState->m_SourceAppUserModelId == AppUserModelId && m_pState->m_Generation == Generation)
					return;
				m_pState->m_SourceAppUserModelId = AppUserModelId;
				m_pState->m_Generation = Generation;
				m_pState->m_Snapshot = {};
				m_pState->m_Snapshot.m_Generation = Generation;
				m_pState->m_SourceChanged = true;
			}
			m_pState->m_Cv.notify_one();
		}

		void SetVolume(float Volume, uint64_t Generation)
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				// Keep accepting updates for the active source generation during a
				// transient readback failure. The worker still applies the command
				// only to the previously matched session identity.
				if(m_pState->m_SourceAppUserModelId.empty() || m_pState->m_Generation != Generation)
					return;
				m_pState->m_RequestedVolume = std::clamp(Volume, 0.0f, 1.0f);
				m_pState->m_CommandGeneration = Generation;
				m_pState->m_SetVolumeRequested = true;
			}
			m_pState->m_Cv.notify_one();
		}

		void ToggleMute(uint64_t Generation)
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(!m_pState->m_Snapshot.m_Enabled || m_pState->m_Generation != Generation)
					return;
				m_pState->m_CommandGeneration = Generation;
				m_pState->m_ToggleMuteRequested = true;
			}
			m_pState->m_Cv.notify_one();
		}

		bool GetSnapshot(uint64_t Generation, float &Volume, bool &Muted) const
		{
			std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
			if(!m_pState->m_Snapshot.m_Enabled || m_pState->m_Snapshot.m_Generation != Generation)
				return false;
			Volume = m_pState->m_Snapshot.m_Volume;
			Muted = m_pState->m_Snapshot.m_Muted;
			return true;
		}
	};

	class CWindowsNowPlayingProvider final : public IMusicPlaybackProvider
	{
		using TSession = WmControl::GlobalSystemMediaTransportControlsSession;
		using TManager = WmControl::GlobalSystemMediaTransportControlsSessionManager;
		using TMediaProperties = WmControl::GlobalSystemMediaTransportControlsSessionMediaProperties;
		enum class ENativeChangeKind
		{
			OTHER,
			MEDIA_PROPERTIES,
			PLAYBACK_INFO,
			TIMELINE_PROPERTIES,
		};

		struct SWorkerState
		{
			std::mutex m_Mutex;
			std::condition_variable m_Cv;
			AmfMusicPlayerMediaSession::CSessionLifecycle m_Lifecycle;
			bool m_Shutdown = false;
			bool m_DisableRequested = false;
			bool m_RequestPrev = false;
			bool m_RequestPlayPause = false;
			bool m_RequestNext = false;
			bool m_RequestSeek = false;
			int64_t m_SeekPositionMs = 0;
			uint64_t m_SeekGeneration = 0;
			AmfMusicPlayerControls::SSeekContext m_SeekContext;
			bool m_ForceArtworkRefresh = false;
			bool m_HasSnapshot = false;
			SNowPlayingSnapshot m_LatestSnapshot;
			uintptr_t m_SelectedSessionIdentity = 0;
			std::string m_SelectedTrackIdentity;
			std::string m_SelectedSourceAppUserModelId;
			uint64_t m_SoundCloudUiaSyncEpoch = 1;
			AmfMusicPlayerMediaSession::CSoundCloudUiaResyncCoalescer m_SoundCloudUiaResyncCoalescer;
			AmfMusicPlayerMediaSession::CSoundCloudUiaFailureRetry m_SoundCloudUiaFailureRetry;
		};

		struct SObservedSession
		{
			TSession m_Session{nullptr};
			TMediaProperties m_MediaProperties{nullptr};
			std::shared_ptr<std::atomic_bool> m_pMediaPropertiesDirty = std::make_shared<std::atomic_bool>(true);
			bool m_MediaPropertiesAttempted = false;
			uintptr_t m_Identity = 0;
			winrt::event_token m_MediaPropertiesToken{};
			winrt::event_token m_PlaybackInfoToken{};
			winrt::event_token m_TimelinePropertiesToken{};
			bool m_HasMediaPropertiesToken = false;
			bool m_HasPlaybackInfoToken = false;
			bool m_HasTimelinePropertiesToken = false;
		};

		std::shared_ptr<SWorkerState> m_pState = std::make_shared<SWorkerState>();
		CWindowsAudioVolumeController m_AudioVolume;
		AmfMusicPlayerUia::CWorker m_SoundCloudUiaWorker;
		std::thread m_WorkerThread;

		static void NotifyNativeChange(const std::weak_ptr<SWorkerState> &WeakState, bool ForceArtworkRefresh = false,
			uintptr_t SoundCloudResyncSessionIdentity = 0, ENativeChangeKind ChangeKind = ENativeChangeKind::OTHER)
		{
			if(const auto pState = WeakState.lock())
			{
				{
					std::lock_guard<std::mutex> Lock(pState->m_Mutex);
					if(pState->m_Shutdown)
						return;
					if((SoundCloudResyncSessionIdentity == 0 || SoundCloudResyncSessionIdentity == pState->m_SelectedSessionIdentity) &&
						AmfMusicPlayerUia::IsSoundCloudSource(pState->m_SelectedSourceAppUserModelId))
					{
						// TimelinePropertiesChanged also reports normal playback progress.
						// Refresh GSMTC state, but never turn those clock ticks into UIA reads.
						const auto Trigger = ChangeKind == ENativeChangeKind::TIMELINE_PROPERTIES ?
							AmfMusicPlayerMediaSession::ESoundCloudUiaSyncTrigger::TIMELINE_TICK :
							AmfMusicPlayerMediaSession::ESoundCloudUiaSyncTrigger::DISCRETE_CHANGE;
						if(AmfMusicPlayerMediaSession::ShouldRequestSoundCloudUiaSync(Trigger) &&
							++pState->m_SoundCloudUiaSyncEpoch == 0)
							++pState->m_SoundCloudUiaSyncEpoch;
						if(AmfMusicPlayerMediaSession::ShouldResetSoundCloudFailureRetries(Trigger))
							pState->m_SoundCloudUiaFailureRetry.Reset();
					}
					pState->m_Lifecycle.NotifyNativeChange();
					pState->m_ForceArtworkRefresh = pState->m_ForceArtworkRefresh || ForceArtworkRefresh;
				}
				pState->m_Cv.notify_one();
			}
		}

		static int64_t ToMilliseconds(winrt::Windows::Foundation::TimeSpan TimeSpan)
		{
			return std::max<int64_t>(0, TimeSpan.count() / 10000);
		}

		static EMusicPlaybackState TranslatePlaybackState(WmControl::GlobalSystemMediaTransportControlsSessionPlaybackStatus Status)
		{
			if(Status == WmControl::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
				return EMusicPlaybackState::PLAYING;
			if(Status == WmControl::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused ||
				Status == WmControl::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Opened ||
				Status == WmControl::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Changing)
				return EMusicPlaybackState::PAUSED;
			return EMusicPlaybackState::STOPPED;
		}

		static std::vector<unsigned char> ReadThumbnailBytes(const WStreams::IRandomAccessStreamReference &Thumbnail, SMusicArt::EThumbnailReadState &ReadState, std::string &MimeType)
		{
			std::vector<unsigned char> vBytes;
			MimeType.clear();
			if(!Thumbnail)
			{
				ReadState = SMusicArt::EThumbnailReadState::NO_REFERENCE;
				return vBytes;
			}
			try
			{
				auto Stream = Thumbnail.OpenReadAsync().get();
				MimeType = winrt::to_string(Stream.ContentType());
				const uint64_t Size = Stream.Size();
				if(Size == 0)
				{
					ReadState = SMusicArt::EThumbnailReadState::EMPTY;
					return vBytes;
				}
				if(Size > 8ull * 1024ull * 1024ull)
				{
					ReadState = SMusicArt::EThumbnailReadState::TOO_LARGE;
					return vBytes;
				}

				WStreams::DataReader Reader(Stream);
				if(Reader.LoadAsync((uint32_t)Size).get() != Size)
				{
					ReadState = SMusicArt::EThumbnailReadState::FAILED;
					return vBytes;
				}
				vBytes.resize((size_t)Size);
				Reader.ReadBytes(winrt::array_view<uint8_t>(vBytes));
				ReadState = SMusicArt::EThumbnailReadState::READY;
			}
			catch(...)
			{
				vBytes.clear();
				ReadState = SMusicArt::EThumbnailReadState::FAILED;
			}
			return vBytes;
		}

		static const char *ThumbnailReadStateName(SMusicArt::EThumbnailReadState State)
		{
			switch(State)
			{
			case SMusicArt::EThumbnailReadState::NOT_QUERIED: return "not-queried";
			case SMusicArt::EThumbnailReadState::NO_REFERENCE: return "no-reference";
			case SMusicArt::EThumbnailReadState::EMPTY: return "empty";
			case SMusicArt::EThumbnailReadState::TOO_LARGE: return "too-large";
			case SMusicArt::EThumbnailReadState::FAILED: return "read-failed";
			case SMusicArt::EThumbnailReadState::READY: return "ready";
			}
			return "unknown";
		}

		static std::string SessionId(const WmControl::GlobalSystemMediaTransportControlsSession &Session)
		{
			return Session ? winrt::to_string(Session.SourceAppUserModelId()) : std::string();
		}

		static uintptr_t SessionIdentity(const TSession &Session)
		{
			if(!Session)
				return 0;
			// Use COM identity rather than SourceAppUserModelId: a browser can
			// expose multiple independent media sessions under the same app ID.
			IUnknown *pUnknown = winrt::get_unknown(Session);
			return reinterpret_cast<uintptr_t>(pUnknown);
		}

		static WmControl::GlobalSystemMediaTransportControlsSessionManager RequestManager()
		{
			try
			{
				return WmControl::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
			}
			catch(...)
			{
				return nullptr;
			}
		}

		template<typename TSession>
		static void DisableShuffleForOrderedNavigation(TSession &&Session, const SNowPlayingSnapshot &Snapshot)
		{
			if(!ShouldForceOrderedNavigation(Snapshot))
				return;
			if constexpr(requires { Session.TryChangeShuffleActiveAsync(false); })
			{
				try
				{
					Session.TryChangeShuffleActiveAsync(false).get();
				}
				catch(...)
				{
				}
			}
		}

		bool QuerySession(const WmControl::GlobalSystemMediaTransportControlsSession &Session, SObservedSession *pObserved, SNowPlayingSnapshot &Out, TMediaProperties &OutMediaProperties)
		{
			Out = SNowPlayingSnapshot();
			if(!Session)
				return false;

			try
			{
				Out.m_ServiceId = SessionId(Session);

				auto PlaybackInfo = Session.GetPlaybackInfo();
				auto Controls = PlaybackInfo.Controls();
				Out.m_PlaybackState = TranslatePlaybackState(PlaybackInfo.PlaybackStatus());

				auto Timeline = Session.GetTimelineProperties();
				Out.m_TimelineStartMs = ToMilliseconds(Timeline.StartTime());
				Out.m_TimelineEndMs = ToMilliseconds(Timeline.EndTime());
				Out.m_MinSeekMs = ToMilliseconds(Timeline.MinSeekTime());
				Out.m_MaxSeekMs = ToMilliseconds(Timeline.MaxSeekTime());
				Out.m_DurationMs = std::max<int64_t>(0, Out.m_TimelineEndMs - Out.m_TimelineStartMs);
				Out.m_PositionMs = std::max<int64_t>(0, ToMilliseconds(Timeline.Position()) - Out.m_TimelineStartMs);
				const auto TimelineUpdated = Timeline.LastUpdatedTime();
				Out.m_TimelineUpdatedTicks = TimelineUpdated.time_since_epoch().count();
				Out.m_TimelineAgeMs = -1;
				if(Out.m_TimelineUpdatedTicks > 0)
				{
					const int64_t ElapsedSinceTimelineUpdateMs = (winrt::clock::now() - TimelineUpdated).count() / 10000;
					Out.m_TimelineAgeMs = ElapsedSinceTimelineUpdateMs;
					// A DateTime from a bad provider must not turn into an arbitrary
					// multi-day correction. Normal Windows media updates are recent.
					if(Out.m_PlaybackState == EMusicPlaybackState::PLAYING && ElapsedSinceTimelineUpdateMs >= 0 && ElapsedSinceTimelineUpdateMs <= 10000)
						Out.m_PositionMs += ElapsedSinceTimelineUpdateMs;
				}
				if(Out.m_DurationMs > 0)
					Out.m_PositionMs = std::min(Out.m_PositionMs, Out.m_DurationMs);

				Out.m_CanPrev = Controls.IsPreviousEnabled();
				Out.m_CanNext = Controls.IsNextEnabled();
				Out.m_CanPlayPause = Controls.IsPauseEnabled() || Controls.IsPlayEnabled() || Controls.IsPlayPauseToggleEnabled();
				Out.m_IsPlaybackPositionEnabled = Controls.IsPlaybackPositionEnabled();
				Out.m_CanSeek = AmfMusicPlayerControls::IsSeekable({Out.m_TimelineStartMs, Out.m_TimelineEndMs, Out.m_MinSeekMs, Out.m_MaxSeekMs, Out.m_IsPlaybackPositionEnabled});
				Out.m_SourceAppUserModelId = winrt::to_string(Session.SourceAppUserModelId());
			}
			catch(...)
			{
				return false;
			}

			const bool MediaPropertiesChanged = pObserved && pObserved->m_pMediaPropertiesDirty->exchange(false, std::memory_order_acq_rel);
			const bool QueryMediaProperties = !pObserved || AmfMusicPlayerMediaSession::ShouldQueryMediaProperties(
				pObserved->m_MediaPropertiesAttempted, MediaPropertiesChanged, pObserved->m_HasMediaPropertiesToken);
			if(QueryMediaProperties)
			{
				if(pObserved)
					pObserved->m_MediaPropertiesAttempted = true;
				bool ReadSucceeded = false;
				try
				{
					auto MediaPropertiesOperation = Session.TryGetMediaPropertiesAsync();
					if(MediaPropertiesOperation)
					{
						auto MediaProps = MediaPropertiesOperation.get();
						if(MediaProps)
						{
							OutMediaProperties = MediaProps;
							if(pObserved)
								pObserved->m_MediaProperties = MediaProps;
							ReadSucceeded = true;
						}
					}
				}
				catch(...)
				{
				}
				if(pObserved && !ReadSucceeded)
					pObserved->m_pMediaPropertiesDirty->store(true, std::memory_order_release);
			}
			if(pObserved && !OutMediaProperties)
				OutMediaProperties = pObserved->m_MediaProperties;
			if(OutMediaProperties)
			{
				try
				{
					Out.m_Title = winrt::to_string(OutMediaProperties.Title());
					Out.m_Artist = winrt::to_string(OutMediaProperties.Artist());
					Out.m_Album = winrt::to_string(OutMediaProperties.AlbumTitle());
					ApplyBrowserMediaFallbacks(Out.m_Title, Out.m_Artist,
						winrt::to_string(OutMediaProperties.Subtitle()),
						winrt::to_string(OutMediaProperties.AlbumArtist()));
				}
				catch(...)
				{
				}
			}

			if(Out.m_Art.m_Key.empty())
				Out.m_Art.m_Key = AmfMusicPlayerArtwork::CacheKey(Out.m_ServiceId, Out.m_Title, Out.m_Artist, nullptr, 0);

			Out.m_Valid =
				Out.m_PlaybackState != EMusicPlaybackState::STOPPED &&
				(!Out.m_Title.empty() || !Out.m_Artist.empty() || !Out.m_Album.empty() || Out.m_CanPlayPause || Out.m_CanPrev || Out.m_CanNext);
			return Out.m_Valid;
		}

		static std::string ArtworkTrackKey(const SNowPlayingSnapshot &Snapshot)
		{
			std::string Key;
			Key.reserve(Snapshot.m_ServiceId.size() + Snapshot.m_Title.size() + Snapshot.m_Artist.size() + Snapshot.m_Album.size() + 4);
			Key.append(Snapshot.m_ServiceId).push_back('|');
			Key.append(Snapshot.m_Title).push_back('|');
			Key.append(Snapshot.m_Artist).push_back('|');
			Key.append(Snapshot.m_Album);
			return Key;
		}

		static void ReadSelectedArtwork(const TMediaProperties &MediaProperties, SNowPlayingSnapshot &Out, const SNowPlayingSnapshot &PreviousSnapshot, std::string &CachedTrackKey, int64_t &LastArtworkReadMs, bool ForceRefresh)
		{
			const int64_t NowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
			const std::string TrackKey = ArtworkTrackKey(Out);
			if(AmfMusicPlayerArtwork::ShouldReuseCachedThumbnail(
				TrackKey, ArtworkTrackKey(PreviousSnapshot), CachedTrackKey, NowMs, LastArtworkReadMs, ForceRefresh))
			{
				Out.m_Art = PreviousSnapshot.m_Art;
				return;
			}

			auto MarkArtworkUnavailable = [&]() {
				Out.m_Art.m_Type = SMusicArt::EType::NONE;
				Out.m_Art.m_pBytes.reset();
				Out.m_Art.m_Key = AmfMusicPlayerArtwork::CacheKey(Out.m_ServiceId, Out.m_Title, Out.m_Artist, nullptr, 0);
				CachedTrackKey = TrackKey;
				LastArtworkReadMs = NowMs;
			};

			WStreams::IRandomAccessStreamReference Thumbnail{nullptr};
			try
			{
				if(!AmfMusicPlayerArtwork::WithAvailableMediaProperties(MediaProperties, [&](const auto &AvailableProperties) {
						Thumbnail = AvailableProperties.Thumbnail();
					}))
				{
					Out.m_Art.m_ThumbnailReadState = SMusicArt::EThumbnailReadState::NO_REFERENCE;
					MarkArtworkUnavailable();
					return;
				}
			}
			catch(...)
			{
				Out.m_Art.m_ThumbnailReadState = SMusicArt::EThumbnailReadState::FAILED;
				MarkArtworkUnavailable();
				return;
			}

			std::vector<unsigned char> vArtBytes = ReadThumbnailBytes(Thumbnail, Out.m_Art.m_ThumbnailReadState, Out.m_Art.m_MimeType);
			if(!vArtBytes.empty())
			{
				Out.m_Art.m_Type = SMusicArt::EType::BYTES;
				Out.m_Art.m_Key = AmfMusicPlayerArtwork::CacheKey(Out.m_ServiceId, Out.m_Title, Out.m_Artist, vArtBytes.data(), vArtBytes.size());
				Out.m_Art.m_pBytes = std::make_shared<const std::vector<unsigned char>>(std::move(vArtBytes));
			}
			else
			{
				Out.m_Art.m_Key = AmfMusicPlayerArtwork::CacheKey(Out.m_ServiceId, Out.m_Title, Out.m_Artist, nullptr, 0);
			}
			CachedTrackKey = TrackKey;
			LastArtworkReadMs = NowMs;
		}

		static std::optional<TSession> FindTrackedSession(TManager &Manager, uintptr_t CurrentSessionIdentity)
		{
			if(!Manager || CurrentSessionIdentity == 0)
				return std::nullopt;

			try
			{
				auto Sessions = Manager.GetSessions();
				const uint32_t Count = Sessions.Size();
				for(uint32_t i = 0; i < Count; ++i)
				{
					auto Session = Sessions.GetAt(i);
					if(SessionIdentity(Session) == CurrentSessionIdentity)
						return Session;
				}
			}
			catch(...)
			{
			}
			return std::nullopt;
		}

		static int SessionScore(const SNowPlayingSnapshot &Snapshot, uintptr_t Identity, uintptr_t CurrentSessionIdentity, uintptr_t SystemCurrentSessionIdentity)
		{
			int Score = 0;
			if(Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING)
				Score += 20;
			else if(Snapshot.m_PlaybackState == EMusicPlaybackState::PAUSED)
				Score += 10;

			if(Identity == CurrentSessionIdentity)
				Score += 5;
			if(Identity == SystemCurrentSessionIdentity)
				Score += 3;
			if(!Snapshot.m_Title.empty())
				Score += 3;
			if(!Snapshot.m_Artist.empty())
				Score += 2;
			if(!Snapshot.m_Album.empty())
				Score += 1;
			if(Snapshot.m_CanPlayPause)
				Score += 1;
			return Score;
		}

		template<typename TAction>
		static void WithSession(TManager &Manager, uintptr_t CurrentSessionIdentity, TAction &&Action)
		{
			if(!Manager)
				return;
			try
			{
				auto Session = FindTrackedSession(Manager, CurrentSessionIdentity).value_or(Manager.GetCurrentSession());
				if(Session)
					Action(Session);
			}
			catch(...)
			{
			}
		}

		static void UnsubscribeSessionEvents(SObservedSession &Observed)
		{
			try
			{
				if(Observed.m_HasMediaPropertiesToken)
					Observed.m_Session.MediaPropertiesChanged(Observed.m_MediaPropertiesToken);
				if(Observed.m_HasPlaybackInfoToken)
					Observed.m_Session.PlaybackInfoChanged(Observed.m_PlaybackInfoToken);
				if(Observed.m_HasTimelinePropertiesToken)
					Observed.m_Session.TimelinePropertiesChanged(Observed.m_TimelinePropertiesToken);
			}
			catch(...)
			{
			}
			Observed.m_HasMediaPropertiesToken = false;
			Observed.m_HasPlaybackInfoToken = false;
			Observed.m_HasTimelinePropertiesToken = false;
		}

		static void UpdateSessionSubscriptions(const std::vector<TSession> &Sessions, std::vector<SObservedSession> &ObservedSessions, const std::weak_ptr<SWorkerState> &WeakState)
		{
			std::vector<uintptr_t> PresentIdentities;
			PresentIdentities.reserve(Sessions.size());
			for(const auto &Session : Sessions)
				PresentIdentities.push_back(SessionIdentity(Session));

			for(auto It = ObservedSessions.begin(); It != ObservedSessions.end();)
			{
				if(std::find(PresentIdentities.begin(), PresentIdentities.end(), It->m_Identity) == PresentIdentities.end())
				{
					UnsubscribeSessionEvents(*It);
					It = ObservedSessions.erase(It);
				}
				else
					++It;
			}

			for(const auto &Session : Sessions)
			{
				const uintptr_t Identity = SessionIdentity(Session);
				if(Identity == 0 || std::find_if(ObservedSessions.begin(), ObservedSessions.end(), [Identity](const auto &Observed) { return Observed.m_Identity == Identity; }) != ObservedSessions.end())
					continue;

				SObservedSession Observed;
				Observed.m_Session = Session;
				Observed.m_Identity = Identity;
				const uintptr_t ResyncSessionIdentity = Identity;
				const auto pMediaPropertiesDirty = Observed.m_pMediaPropertiesDirty;
				try
				{
					Observed.m_MediaPropertiesToken = Session.MediaPropertiesChanged([WeakState, ResyncSessionIdentity, pMediaPropertiesDirty](const auto &, const auto &) {
						pMediaPropertiesDirty->store(true, std::memory_order_release);
						NotifyNativeChange(WeakState, true, ResyncSessionIdentity, ENativeChangeKind::MEDIA_PROPERTIES);
					});
					Observed.m_HasMediaPropertiesToken = true;
				}
				catch(...)
				{
				}
				try
				{
					Observed.m_PlaybackInfoToken = Session.PlaybackInfoChanged([WeakState, ResyncSessionIdentity](const auto &, const auto &) {
						NotifyNativeChange(WeakState, false, ResyncSessionIdentity, ENativeChangeKind::PLAYBACK_INFO);
					});
					Observed.m_HasPlaybackInfoToken = true;
				}
				catch(...)
				{
				}
				try
				{
					const std::string SourceAppId = winrt::to_string(Session.SourceAppUserModelId());
					Observed.m_TimelinePropertiesToken = Session.TimelinePropertiesChanged([WeakState, SourceAppId, ResyncSessionIdentity](const auto &, const auto &) {
						MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 2, "provider_event",
							"TimelinePropertiesChanged received: source_app_id='%s'", SourceAppId.c_str());
						NotifyNativeChange(WeakState, false, ResyncSessionIdentity, ENativeChangeKind::TIMELINE_PROPERTIES);
					});
					Observed.m_HasTimelinePropertiesToken = true;
					MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 2, "provider_event",
						"TimelinePropertiesChanged subscribed: source_app_id='%s'", SourceAppId.c_str());
				}
				catch(...)
				{
					MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 2, "provider_event",
						"TimelinePropertiesChanged subscription failed");
				}
				ObservedSessions.push_back(std::move(Observed));
			}
		}

		static void UnsubscribeManagerEvents(TManager &Manager, winrt::event_token SessionsToken, bool HasSessionsToken, winrt::event_token CurrentToken, bool HasCurrentToken)
		{
			try
			{
				if(Manager && HasSessionsToken)
					Manager.SessionsChanged(SessionsToken);
			}
			catch(...)
			{
			}
			try
			{
				if(Manager && HasCurrentToken)
					Manager.CurrentSessionChanged(CurrentToken);
			}
			catch(...)
			{
			}
		}

		bool RefreshSessions(TManager &Manager, uintptr_t &CurrentSessionIdentity, uint64_t &CurrentSelectionGeneration, SNowPlayingSnapshot &Out, const SNowPlayingSnapshot &PreviousSnapshot, std::string &CachedTrackKey, int64_t &LastArtworkReadMs, uint64_t EventRevision, bool ForceArtworkRefresh, std::vector<SObservedSession> &ObservedSessions)
		{
			Out = SNowPlayingSnapshot();
			if(!Manager)
				return false;

			std::vector<TSession> Sessions;
			try
			{
				auto SessionCollection = Manager.GetSessions();
				const uint32_t Count = SessionCollection.Size();
				Sessions.reserve(Count);
				for(uint32_t i = 0; i < Count; ++i)
					Sessions.push_back(SessionCollection.GetAt(i));
			}
			catch(...)
			{
				return false; // A failed enumeration is transient, not proof of removal.
			}

			UpdateSessionSubscriptions(Sessions, ObservedSessions, m_pState);

			bool SelectionChanged = false;
			const bool CurrentStillExists = CurrentSessionIdentity != 0 && std::find_if(Sessions.begin(), Sessions.end(), [CurrentSessionIdentity](const auto &Session) { return SessionIdentity(Session) == CurrentSessionIdentity; }) != Sessions.end();
			if(!CurrentStillExists)
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				SelectionChanged = CurrentSessionIdentity != 0;
				m_pState->m_Lifecycle.ReconcileSelection(0);
				CurrentSessionIdentity = 0;
			}

			uintptr_t SystemCurrentSessionIdentity = 0;
			try
			{
				auto SystemCurrentSession = Manager.GetCurrentSession();
				SystemCurrentSessionIdentity = SessionIdentity(SystemCurrentSession);
			}
			catch(...)
			{
			}

			int BestScore = -1;
			uintptr_t BestIdentity = 0;
			WmControl::GlobalSystemMediaTransportControlsSessionMediaProperties BestMediaProperties{nullptr};
			for(const auto &Session : Sessions)
			{
				SNowPlayingSnapshot Candidate;
				TMediaProperties MediaProperties{nullptr};
				const uintptr_t Identity = SessionIdentity(Session);
				auto ObservedIt = std::find_if(ObservedSessions.begin(), ObservedSessions.end(), [Identity](const auto &Observed) { return Observed.m_Identity == Identity; });
				SObservedSession *pObserved = ObservedIt != ObservedSessions.end() ? &*ObservedIt : nullptr;
				if(!QuerySession(Session, pObserved, Candidate, MediaProperties))
					continue;

				const int Score = SessionScore(Candidate, Identity, CurrentSessionIdentity, SystemCurrentSessionIdentity);
				if(Score > BestScore)
				{
					BestScore = Score;
					BestIdentity = Identity;
					Out = std::move(Candidate);
					BestMediaProperties = std::move(MediaProperties);
				}
			}

			if(BestScore < 0)
			{
				{
					std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
					if(!m_pState->m_Lifecycle.IsRevisionCurrent(EventRevision))
					{
						m_pState->m_Lifecycle.RequestRefresh();
						return false;
					}
					m_pState->m_Lifecycle.ConfirmEmpty(m_pState->m_HasSnapshot);
					CurrentSelectionGeneration = m_pState->m_Lifecycle.Generation();
					m_pState->m_HasSnapshot = false;
					m_pState->m_LatestSnapshot = SNowPlayingSnapshot();
					m_pState->m_SelectedSessionIdentity = 0;
					m_pState->m_SelectedTrackIdentity.clear();
					m_pState->m_SelectedSourceAppUserModelId.clear();
					CurrentSessionIdentity = 0;
					CachedTrackKey.clear();
					LastArtworkReadMs = 0;
				}
				m_AudioVolume.SetSource({}, CurrentSelectionGeneration);
				m_SoundCloudUiaWorker.Stop();
				return false;
			}
			auto SelectedObservedIt = std::find_if(ObservedSessions.begin(), ObservedSessions.end(), [BestIdentity](const auto &Observed) { return Observed.m_Identity == BestIdentity; });
			SObservedSession *pSelectedObserved = SelectedObservedIt != ObservedSessions.end() ? &*SelectedObservedIt : nullptr;

			uint64_t Generation = 0;
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(!m_pState->m_Lifecycle.IsRevisionCurrent(EventRevision))
				{
					m_pState->m_Lifecycle.RequestRefresh();
					return false;
				}
				SelectionChanged = SelectionChanged || CurrentSessionIdentity != BestIdentity;
				Generation = m_pState->m_Lifecycle.ReconcileSelection(BestIdentity);
				CurrentSelectionGeneration = Generation;
				Out.m_Generation = Generation;
				const std::string TrackIdentity = ArtworkTrackKey(Out);
				if(m_pState->m_SelectedSessionIdentity != BestIdentity || m_pState->m_SelectedTrackIdentity != TrackIdentity)
				{
					m_pState->m_SelectedSessionIdentity = BestIdentity;
					m_pState->m_SoundCloudUiaResyncCoalescer.Reset();
					m_pState->m_SoundCloudUiaFailureRetry.Reset();
				}
				m_pState->m_SelectedTrackIdentity = TrackIdentity;
				m_pState->m_SelectedSourceAppUserModelId = Out.m_SourceAppUserModelId;
			}
			m_AudioVolume.SetSource(Out.m_SourceAppUserModelId, Generation);

			const bool NativeTimelineAvailable = Out.m_TimelineEndMs > Out.m_TimelineStartMs && Out.m_DurationMs > 0;
			if(AmfMusicPlayerUia::IsSoundCloudSource(Out.m_SourceAppUserModelId) && !NativeTimelineAvailable)
			{
				AmfMusicPlayerUia::SRequest UiaRequest;
				UiaRequest.m_SessionGeneration = Generation;
				UiaRequest.m_SessionIdentity = BestIdentity;
				UiaRequest.m_TrackIdentity = ArtworkTrackKey(Out);
				UiaRequest.m_SourceAppId = Out.m_SourceAppUserModelId;
				UiaRequest.m_Title = Out.m_Title;
				UiaRequest.m_Artist = Out.m_Artist;
				{
					std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
					UiaRequest.m_SyncEpoch = m_pState->m_SoundCloudUiaSyncEpoch;
				}
				const std::weak_ptr<SWorkerState> WeakState = m_pState;
				const std::string ExpectedTrackIdentity = UiaRequest.m_TrackIdentity;
				const std::string ExpectedTitle = UiaRequest.m_Title;
				const std::string ExpectedArtist = UiaRequest.m_Artist;
				const uint64_t ExpectedSyncEpoch = UiaRequest.m_SyncEpoch;
				const auto pMediaPropertiesDirty = pSelectedObserved ? pSelectedObserved->m_pMediaPropertiesDirty : std::shared_ptr<std::atomic_bool>();
				const uint64_t RequestId = m_SoundCloudUiaWorker.Request(UiaRequest, [WeakState, Generation, BestIdentity, ExpectedTrackIdentity, ExpectedTitle, ExpectedArtist, ExpectedSyncEpoch, pMediaPropertiesDirty](const auto &Result) {
					const auto pState = WeakState.lock();
					if(!pState)
						return;
					bool Notify = false;
					bool DroppedStale = false;
					bool InvalidatedMediaProperties = false;
					uint64_t CurrentGeneration = 0;
					uint64_t CurrentSyncEpoch = 0;
					uintptr_t CurrentSessionIdentity = 0;
					std::string CurrentTrackIdentity;
					int FailureRetryNumber = 0;
					int64_t FailureRetryDueMs = 0;
					const int64_t CallbackNowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
						std::chrono::steady_clock::now().time_since_epoch()).count();
					{
						std::lock_guard<std::mutex> Lock(pState->m_Mutex);
						if(!pState->m_Shutdown && pState->m_Lifecycle.IsEnabled() &&
							pState->m_Lifecycle.Generation() == Generation &&
							pState->m_SelectedSessionIdentity == BestIdentity &&
							pState->m_SelectedTrackIdentity == ExpectedTrackIdentity &&
							pState->m_SoundCloudUiaSyncEpoch == ExpectedSyncEpoch)
						{
							if(Result.m_StructureChanged)
							{
							// A tree change can be a track transition. Refresh GSMTC's
							// cached properties on the next coalesced read so UIA is not
							// repeatedly queried against the previous title.
							if(pMediaPropertiesDirty)
								pMediaPropertiesDirty->store(true, std::memory_order_release);
							pState->m_SoundCloudUiaFailureRetry.Reset();
								const int64_t NowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
									std::chrono::steady_clock::now().time_since_epoch()).count();
								if(!pState->m_SoundCloudUiaResyncCoalescer.OnEvent(NowMs, BestIdentity))
								{
									pState->m_Cv.notify_one();
									return;
								}
							}
							if((Result.m_PositionDiscontinuity || Result.m_StructureChanged) && ++pState->m_SoundCloudUiaSyncEpoch == 0)
								++pState->m_SoundCloudUiaSyncEpoch;
							if(Result.m_Valid || Result.m_PositionDiscontinuity)
								pState->m_SoundCloudUiaFailureRetry.Reset();
							else if(!Result.m_PositionDiscontinuity && !Result.m_StructureChanged &&
								Result.m_Error != "worker-stopping" && Result.m_Error != "request-superseded")
							{
								if(pMediaPropertiesDirty && AmfMusicPlayerMediaSession::ShouldInvalidateMediaPropertiesAfterSoundCloudUiaFailure(Result.m_Error))
								{
									pMediaPropertiesDirty->store(true, std::memory_order_release);
									InvalidatedMediaProperties = true;
								}
								FailureRetryNumber = pState->m_SoundCloudUiaFailureRetry.Schedule(
									CallbackNowMs, BestIdentity, Generation, ExpectedTrackIdentity);
								FailureRetryDueMs = pState->m_SoundCloudUiaFailureRetry.DueMs();
							}
							pState->m_Lifecycle.NotifyNativeChange();
							Notify = true;
						}
						else
						{
							DroppedStale = true;
							CurrentGeneration = pState->m_Lifecycle.Generation();
							CurrentSyncEpoch = pState->m_SoundCloudUiaSyncEpoch;
							CurrentSessionIdentity = pState->m_SelectedSessionIdentity;
							CurrentTrackIdentity = pState->m_SelectedTrackIdentity;
						}
					}
					if(InvalidatedMediaProperties)
						MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 2, "uia_sync",
							"UIA metadata failure invalidated cached GSMTC media properties for bounded retry");
					if(!Notify)
					{
						if(DroppedStale)
							MusicPlayerDebugLog(2, "uia_sync", "SoundCloud UIA result dropped as stale: request=%llu expected_generation=%llu current_generation=%llu expected_session=%llu current_session=%llu expected_epoch=%llu current_epoch=%llu expected_track='%s' current_track='%s' error='%s'",
								(unsigned long long)Result.m_Id, (unsigned long long)Generation, (unsigned long long)CurrentGeneration,
								(unsigned long long)BestIdentity, (unsigned long long)CurrentSessionIdentity,
								(unsigned long long)ExpectedSyncEpoch, (unsigned long long)CurrentSyncEpoch,
								ExpectedTrackIdentity.c_str(), CurrentTrackIdentity.c_str(), Result.m_Error.c_str());
						return;
					}
					if(Result.m_PositionDiscontinuity)
						MusicPlayerDebugLog(2, "uia_sync", "SoundCloud position discontinuity");
					else if(Result.m_StructureChanged)
						MusicPlayerDebugLog(2, "uia_sync", "SoundCloud UIA structure changed");
					else if(Result.m_Valid)
						MusicPlayerDebugLog(1, "uia_sync", "SoundCloud metadata accepted: request=%llu generation=%llu session=%llu epoch=%llu requested_title='%s' requested_artist='%s' actual_title='%s' actual_artist='%s' position_ms=%lld duration_ms=%lld",
							(unsigned long long)Result.m_Id, (unsigned long long)Generation, (unsigned long long)BestIdentity,
							(unsigned long long)ExpectedSyncEpoch, ExpectedTitle.c_str(), ExpectedArtist.c_str(), Result.m_Title.c_str(),
							Result.m_Artist.c_str(), (long long)Result.m_PositionMs, (long long)Result.m_DurationMs);
					else
						MusicPlayerDebugLog(2, "uia_sync", "SoundCloud metadata rejected: request=%llu generation=%llu session=%llu epoch=%llu requested_title='%s' requested_artist='%s' actual_title='%s' actual_artist='%s' position_ms=%lld duration_ms=%lld error='%s' retry=%d retry_due_ms=%lld",
							(unsigned long long)Result.m_Id, (unsigned long long)Generation, (unsigned long long)BestIdentity,
							(unsigned long long)ExpectedSyncEpoch, ExpectedTitle.c_str(), ExpectedArtist.c_str(), Result.m_Title.c_str(),
							Result.m_Artist.c_str(), (long long)Result.m_PositionMs, (long long)Result.m_DurationMs,
							Result.m_Error.c_str(), FailureRetryNumber, (long long)FailureRetryDueMs);
					pState->m_Cv.notify_one();
				});
				if(RequestId != 0)
				{
					UiaRequest.m_Id = RequestId;
					if(const auto Result = m_SoundCloudUiaWorker.TryGetResult(RequestId); Result && AmfMusicPlayerUia::IsValidResult(*Result, UiaRequest))
					{
						Out.m_HasSoundCloudUiaMetadata = true;
						Out.m_SoundCloudUiaPositionMs = Result->m_PositionMs;
						Out.m_SoundCloudUiaDurationMs = Result->m_DurationMs;
						Out.m_SoundCloudUiaRequestId = Result->m_Id;
						Out.m_SoundCloudUiaSyncEpoch = UiaRequest.m_SyncEpoch;
						Out.m_SoundCloudUiaSampleAtTick = Result->m_Id != PreviousSnapshot.m_SoundCloudUiaRequestId ?
							time_get() : PreviousSnapshot.m_SoundCloudUiaSampleAtTick;
						Out.m_SoundCloudUiaSessionIdentity = Result->m_SessionIdentity;
						Out.m_SoundCloudUiaTrackIdentity = Result->m_TrackIdentity;
					}
					else if(PreviousSnapshot.m_SoundCloudFallbackTimeline &&
						PreviousSnapshot.m_Generation == Generation &&
						PreviousSnapshot.m_SoundCloudUiaSessionIdentity == BestIdentity &&
						PreviousSnapshot.m_SoundCloudUiaTrackIdentity == UiaRequest.m_TrackIdentity &&
						PreviousSnapshot.m_SourceAppUserModelId == UiaRequest.m_SourceAppId)
					{
						// Keep the last verified track bounds while an event-triggered
						// resynchronization is in flight. The HUD clock remains local.
						Out.m_HasSoundCloudUiaMetadata = true;
						Out.m_SoundCloudUiaPositionMs = PreviousSnapshot.m_SoundCloudUiaPositionMs;
						Out.m_SoundCloudUiaDurationMs = PreviousSnapshot.m_SoundCloudUiaDurationMs;
						Out.m_SoundCloudUiaRequestId = PreviousSnapshot.m_SoundCloudUiaRequestId;
						Out.m_SoundCloudUiaSyncEpoch = PreviousSnapshot.m_SoundCloudUiaSyncEpoch;
						Out.m_SoundCloudUiaSampleAtTick = PreviousSnapshot.m_SoundCloudUiaSampleAtTick;
						Out.m_SoundCloudUiaSessionIdentity = PreviousSnapshot.m_SoundCloudUiaSessionIdentity;
						Out.m_SoundCloudUiaTrackIdentity = PreviousSnapshot.m_SoundCloudUiaTrackIdentity;
					}
					const auto FallbackRange = Out.m_HasSoundCloudUiaMetadata ?
						AmfMusicPlayerControls::BuildSoundCloudFallbackRange(Out.m_SourceAppUserModelId,
							Out.m_SoundCloudUiaPositionMs, Out.m_SoundCloudUiaDurationMs, Out.m_IsPlaybackPositionEnabled) : std::nullopt;
					if(FallbackRange)
					{
						Out.m_SoundCloudFallbackTimeline = true;
						Out.m_TimelineStartMs = FallbackRange->m_StartMs;
						Out.m_TimelineEndMs = FallbackRange->m_EndMs;
						Out.m_MinSeekMs = FallbackRange->m_MinSeekMs;
						Out.m_MaxSeekMs = FallbackRange->m_MaxSeekMs;
						Out.m_DurationMs = Out.m_SoundCloudUiaDurationMs;
						Out.m_PositionMs = Out.m_SoundCloudUiaPositionMs;
						Out.m_CanSeek = AmfMusicPlayerControls::IsSeekable(*FallbackRange);
						Out.m_TimelineAgeMs = -1;
						Out.m_TimelineUpdatedTicks = 0;
					}
				}
			}
			else
				m_SoundCloudUiaWorker.Stop();

			ReadSelectedArtwork(BestMediaProperties, Out, PreviousSnapshot, CachedTrackKey, LastArtworkReadMs, ForceArtworkRefresh || SelectionChanged);
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(!m_pState->m_Lifecycle.CanPublish(Generation, BestIdentity, EventRevision))
				{
					m_pState->m_Lifecycle.RequestRefresh();
					return false;
				}
				m_pState->m_HasSnapshot = true;
				m_pState->m_LatestSnapshot = Out;
			}
			CurrentSessionIdentity = BestIdentity;
			return true;
		}

		void WorkerMain()
		{
			try
			{
				winrt::init_apartment(winrt::apartment_type::multi_threaded);
			}
			catch(...)
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				m_pState->m_HasSnapshot = false;
				m_pState->m_LatestSnapshot = SNowPlayingSnapshot();
				return;
			}

			TManager Manager = nullptr;
			winrt::event_token ManagerSessionsChangedToken{};
			winrt::event_token ManagerCurrentSessionChangedToken{};
			bool HasManagerSessionsChangedToken = false;
			bool HasManagerCurrentSessionChangedToken = false;
			std::vector<SObservedSession> ObservedSessions;
			uintptr_t CurrentSessionIdentity = 0;
			uint64_t CurrentSelectionGeneration = 0;
			SNowPlayingSnapshot LastSnapshot;
			uintptr_t OrderedShuffleSessionIdentity = 0;
			std::string CachedArtworkTrackKey;
			int64_t LastArtworkReadMs = 0;

			while(true)
			{
				bool RefreshRequested = false;
				bool RequestPrev = false;
				bool RequestPlayPause = false;
				bool RequestNext = false;
				bool RequestSeek = false;
				int64_t SeekPositionMs = 0;
				uint64_t SeekGeneration = 0;
				AmfMusicPlayerControls::SSeekContext SeekContext;
				bool DisableRequested = false;
				bool ForceArtworkRefresh = false;
				bool SoundCloudFailureRetryTriggered = false;
				int SoundCloudFailureRetryNumber = 0;
				uint64_t EventRevision = 0;
				{
					std::unique_lock<std::mutex> Lock(m_pState->m_Mutex);
					while(!m_pState->m_Shutdown && !m_pState->m_DisableRequested &&
						!(m_pState->m_Lifecycle.IsEnabled() && (m_pState->m_Lifecycle.HasRefreshRequest() || m_pState->m_RequestPrev || m_pState->m_RequestPlayPause || m_pState->m_RequestNext || m_pState->m_RequestSeek)))
					{
						const int64_t ResyncDueMs = m_pState->m_SoundCloudUiaResyncCoalescer.DueMs();
						const int64_t FailureRetryDueMs = m_pState->m_SoundCloudUiaFailureRetry.DueMs();
						if((ResyncDueMs == 0 && FailureRetryDueMs == 0) || !m_pState->m_Lifecycle.IsEnabled())
						{
							m_pState->m_Cv.wait(Lock);
							continue;
						}
						const int64_t NowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
						const int64_t NextDueMs = ResyncDueMs == 0 ? FailureRetryDueMs :
							FailureRetryDueMs == 0 ? ResyncDueMs : std::min(ResyncDueMs, FailureRetryDueMs);
						if(NowMs < NextDueMs)
						{
							m_pState->m_Cv.wait_for(Lock, std::chrono::milliseconds(NextDueMs - NowMs));
							continue;
						}
						const bool SameSession = ResyncDueMs != 0 &&
							m_pState->m_SoundCloudUiaResyncCoalescer.TakeDue(NowMs, m_pState->m_SelectedSessionIdentity) &&
							AmfMusicPlayerUia::IsSoundCloudSource(m_pState->m_SelectedSourceAppUserModelId);
						const bool SameTrackFailureRetry = FailureRetryDueMs != 0 &&
							m_pState->m_SoundCloudUiaFailureRetry.TakeDue(NowMs, m_pState->m_SelectedSessionIdentity,
								m_pState->m_Lifecycle.Generation(), m_pState->m_SelectedTrackIdentity) &&
							AmfMusicPlayerUia::IsSoundCloudSource(m_pState->m_SelectedSourceAppUserModelId);
						if(SameSession || SameTrackFailureRetry)
						{
							if(++m_pState->m_SoundCloudUiaSyncEpoch == 0) ++m_pState->m_SoundCloudUiaSyncEpoch;
							m_pState->m_Lifecycle.NotifyNativeChange();
							SoundCloudFailureRetryTriggered = SameTrackFailureRetry;
							SoundCloudFailureRetryNumber = m_pState->m_SoundCloudUiaFailureRetry.RetryCount();
						}
					}
					if(m_pState->m_Shutdown)
						break;
					DisableRequested = m_pState->m_DisableRequested;
					m_pState->m_DisableRequested = false;
					if(DisableRequested)
					{
						m_pState->m_RequestPrev = false;
						m_pState->m_RequestPlayPause = false;
						m_pState->m_RequestNext = false;
						m_pState->m_RequestSeek = false;
					}
					if(!m_pState->m_Lifecycle.IsEnabled() && !DisableRequested)
						continue;

					RefreshRequested = m_pState->m_Lifecycle.TakeRefreshRequest();
					RequestPrev = m_pState->m_RequestPrev;
					RequestPlayPause = m_pState->m_RequestPlayPause;
					RequestNext = m_pState->m_RequestNext;
					RequestSeek = m_pState->m_RequestSeek;
					SeekPositionMs = m_pState->m_SeekPositionMs;
					SeekGeneration = m_pState->m_SeekGeneration;
					SeekContext = m_pState->m_SeekContext;
					ForceArtworkRefresh = m_pState->m_ForceArtworkRefresh;
					m_pState->m_ForceArtworkRefresh = false;
					m_pState->m_RequestPrev = false;
					m_pState->m_RequestPlayPause = false;
					m_pState->m_RequestNext = false;
					m_pState->m_RequestSeek = false;
					EventRevision = m_pState->m_Lifecycle.EventRevision();
				}
				if(SoundCloudFailureRetryTriggered)
					MusicPlayerDebugLog(1, "uia_sync", "running bounded SoundCloud metadata retry #%d for the unchanged active track",
						SoundCloudFailureRetryNumber);

				if(DisableRequested)
				{
					{
						std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
						m_pState->m_SoundCloudUiaFailureRetry.Reset();
					}
					m_SoundCloudUiaWorker.Stop();
					UnsubscribeManagerEvents(Manager, ManagerSessionsChangedToken, HasManagerSessionsChangedToken, ManagerCurrentSessionChangedToken, HasManagerCurrentSessionChangedToken);
					HasManagerSessionsChangedToken = false;
					HasManagerCurrentSessionChangedToken = false;
					for(auto &Observed : ObservedSessions)
						UnsubscribeSessionEvents(Observed);
					ObservedSessions.clear();
					Manager = nullptr;
					CurrentSessionIdentity = 0;
					CurrentSelectionGeneration = 0;
					LastSnapshot = SNowPlayingSnapshot();
					OrderedShuffleSessionIdentity = 0;
					CachedArtworkTrackKey.clear();
					LastArtworkReadMs = 0;
					{
						std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
						m_pState->m_SelectedSessionIdentity = 0;
						m_pState->m_SelectedTrackIdentity.clear();
						m_pState->m_SelectedSourceAppUserModelId.clear();
						m_pState->m_SoundCloudUiaResyncCoalescer.Reset();
					}
					m_AudioVolume.SetSource({}, CurrentSelectionGeneration);
					continue;
				}

				if(!Manager && (RefreshRequested || RequestPrev || RequestPlayPause || RequestNext || RequestSeek))
				{
					Manager = RequestManager();
					if(Manager)
					{
						const std::weak_ptr<SWorkerState> WeakState = m_pState;
						try
						{
							ManagerSessionsChangedToken = Manager.SessionsChanged([WeakState](const auto &, const auto &) { NotifyNativeChange(WeakState); });
							HasManagerSessionsChangedToken = true;
							ManagerCurrentSessionChangedToken = Manager.CurrentSessionChanged([WeakState](const auto &, const auto &) { NotifyNativeChange(WeakState); });
							HasManagerCurrentSessionChangedToken = true;
						}
						catch(...)
						{
						}
					}
					else
					{
						if(RequestSeek)
							MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
								"request not sent: GlobalSystemMediaTransportControlsSessionManager unavailable");
						continue; // Retry only on a later native event, action, or enable transition.
					}
				}

				if(Manager && RequestPrev)
					WithSession(Manager, CurrentSessionIdentity, [&](auto &&Session) {
						const uintptr_t Identity = SessionIdentity(Session);
						if(ShouldForceOrderedNavigation(LastSnapshot) && OrderedShuffleSessionIdentity != Identity)
						{
							DisableShuffleForOrderedNavigation(Session, LastSnapshot);
							OrderedShuffleSessionIdentity = Identity;
						}
						Session.TrySkipPreviousAsync().get();
					});
				if(Manager && RequestPlayPause)
					WithSession(Manager, CurrentSessionIdentity, [](auto &&Session) { Session.TryTogglePlayPauseAsync().get(); });
				if(Manager && RequestNext)
					WithSession(Manager, CurrentSessionIdentity, [&](auto &&Session) {
						const uintptr_t Identity = SessionIdentity(Session);
						if(ShouldForceOrderedNavigation(LastSnapshot) && OrderedShuffleSessionIdentity != Identity)
						{
							DisableShuffleForOrderedNavigation(Session, LastSnapshot);
							OrderedShuffleSessionIdentity = Identity;
						}
						Session.TrySkipNextAsync().get();
					});
				if(RequestSeek && (SeekGeneration != CurrentSelectionGeneration || CurrentSessionIdentity == 0))
					MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
						"request discarded: queued_generation=%llu selected_generation=%llu session_identity_available=%d",
						(unsigned long long)SeekGeneration, (unsigned long long)CurrentSelectionGeneration, CurrentSessionIdentity != 0 ? 1 : 0);

				if(Manager && RequestSeek && SeekGeneration == CurrentSelectionGeneration && CurrentSessionIdentity != 0)
				{
					try
					{
						auto Session = FindTrackedSession(Manager, CurrentSessionIdentity);
						if(Session)
						{
							auto Controls = Session->GetPlaybackInfo().Controls();
							auto Timeline = Session->GetTimelineProperties();
							const int64_t StartMs = ToMilliseconds(Timeline.StartTime());
							const int64_t EndMs = ToMilliseconds(Timeline.EndTime());
							const int64_t MinSeekMs = ToMilliseconds(Timeline.MinSeekTime());
							const int64_t MaxSeekMs = ToMilliseconds(Timeline.MaxSeekTime());
							const int64_t PositionMs = ToMilliseconds(Timeline.Position());
							const bool PlaybackPositionEnabled = Controls.IsPlaybackPositionEnabled();
							const AmfMusicPlayerControls::SSeekRange Range{StartMs, EndMs, MinSeekMs, MaxSeekMs, PlaybackPositionEnabled};
							const std::string SourceAppId = winrt::to_string(Session->SourceAppUserModelId());
							MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
								"request: source_app_id='%s' start_ms=%lld end_ms=%lld position_ms=%lld min_seek_ms=%lld max_seek_ms=%lld playback_position_enabled=%d requested_track_ms=%lld seekable=%d",
								SourceAppId.c_str(), (long long)StartMs, (long long)EndMs, (long long)PositionMs,
								(long long)MinSeekMs, (long long)MaxSeekMs, PlaybackPositionEnabled ? 1 : 0,
								(long long)SeekPositionMs, AmfMusicPlayerControls::IsSeekable(Range) ? 1 : 0);
							bool FallbackValid = false;
							if(!AmfMusicPlayerControls::IsSeekable(Range) && PlaybackPositionEnabled && SeekContext.m_FallbackDurationMs > 0)
							{
								auto Props = Session->TryGetMediaPropertiesAsync().get();
								if(Props && AmfMusicPlayerUia::IsSoundCloudSource(SourceAppId))
								{
									SNowPlayingSnapshot CurrentTrackSnapshot;
									CurrentTrackSnapshot.m_ServiceId = SourceAppId;
									CurrentTrackSnapshot.m_Title = winrt::to_string(Props.Title());
									CurrentTrackSnapshot.m_Artist = winrt::to_string(Props.Artist());
									CurrentTrackSnapshot.m_Album = winrt::to_string(Props.AlbumTitle());
									ApplyBrowserMediaFallbacks(CurrentTrackSnapshot.m_Title, CurrentTrackSnapshot.m_Artist,
										winrt::to_string(Props.Subtitle()), winrt::to_string(Props.AlbumArtist()));
									const std::string CurrentTrackIdentity = ArtworkTrackKey(CurrentTrackSnapshot);
									const uintptr_t ActualSessionIdentity = SessionIdentity(*Session);
									std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
									const SNowPlayingSnapshot &Latest = m_pState->m_LatestSnapshot;
									FallbackValid = m_pState->m_Lifecycle.IsEnabled() &&
										m_pState->m_Lifecycle.Generation() == SeekGeneration &&
										m_pState->m_Lifecycle.IsRevisionCurrent(EventRevision) &&
										m_pState->m_SelectedSessionIdentity == CurrentSessionIdentity &&
										m_pState->m_SelectedTrackIdentity == SeekContext.m_FallbackTrackIdentity &&
										Latest.m_Valid && Latest.m_CanSeek && Latest.m_SoundCloudFallbackTimeline &&
										Latest.m_Generation == SeekGeneration && Latest.m_SourceAppUserModelId == SourceAppId &&
										AmfMusicPlayerControls::SoundCloudFallbackSeekContextMatchesCurrent(SeekContext, SourceAppId,
											CurrentTrackSnapshot.m_Title, CurrentTrackSnapshot.m_Artist, SeekPositionMs, CurrentTrackIdentity,
											ActualSessionIdentity, Latest.m_SoundCloudUiaRequestId, Latest.m_DurationMs);
									FallbackValid = FallbackValid &&
										m_pState->m_SelectedTrackIdentity == SeekContext.m_FallbackTrackIdentity &&
										Latest.m_SoundCloudUiaTrackIdentity == SeekContext.m_FallbackTrackIdentity;
								}
							}
							if(AmfMusicPlayerControls::IsSeekable(Range) || FallbackValid)
							{
								const int64_t AbsolutePositionMs = FallbackValid ? SeekPositionMs : AmfMusicPlayerControls::ToAbsoluteSeekPosition(Range, SeekPositionMs);
								const bool Accepted = Session->TryChangePlaybackPositionAsync(AbsolutePositionMs * 10000).get();
								MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
									"TryChangePlaybackPositionAsync result=%s source_app_id='%s' requested_absolute_ms=%lld",
									Accepted ? "accepted" : "rejected", SourceAppId.c_str(), (long long)AbsolutePositionMs);
								if(FallbackValid && Accepted)
								{
									{
										std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
										if(!m_pState->m_Shutdown && m_pState->m_Lifecycle.IsEnabled() &&
											m_pState->m_Lifecycle.Generation() == SeekGeneration &&
											m_pState->m_SelectedSessionIdentity == CurrentSessionIdentity &&
											m_pState->m_SelectedTrackIdentity == SeekContext.m_FallbackTrackIdentity)
										{
											if(++m_pState->m_SoundCloudUiaSyncEpoch == 0)
												++m_pState->m_SoundCloudUiaSyncEpoch;
											m_pState->m_Lifecycle.NotifyNativeChange();
										}
									}
									m_pState->m_Cv.notify_one();
								}
							}
							else
								MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
									"request blocked by current timeline metadata: source_app_id='%s' start_ms=%lld end_ms=%lld min_seek_ms=%lld max_seek_ms=%lld playback_position_enabled=%d",
									SourceAppId.c_str(), (long long)StartMs, (long long)EndMs,
									(long long)MinSeekMs, (long long)MaxSeekMs, PlaybackPositionEnabled ? 1 : 0);
						}
						else
							MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
								"request not sent: selected media session identity no longer exists");
					}
					catch(...)
					{
						MusicPlayerDebugLogAtLevel(s_MusicPlayerDebugLevel.load(std::memory_order_relaxed), 1, "seek",
							"TryChangePlaybackPositionAsync raised an exception");
					}
				}

				if(Manager && (RefreshRequested || RequestPrev || RequestPlayPause || RequestNext || RequestSeek))
				{
					SNowPlayingSnapshot Snapshot;
					const bool HasSnapshot = RefreshSessions(Manager, CurrentSessionIdentity, CurrentSelectionGeneration, Snapshot, LastSnapshot, CachedArtworkTrackKey, LastArtworkReadMs, EventRevision, ForceArtworkRefresh, ObservedSessions);
					LastSnapshot = HasSnapshot ? Snapshot : SNowPlayingSnapshot();
					if(!HasSnapshot || !ShouldForceOrderedNavigation(LastSnapshot))
						OrderedShuffleSessionIdentity = 0;
				}
			}

			UnsubscribeManagerEvents(Manager, ManagerSessionsChangedToken, HasManagerSessionsChangedToken, ManagerCurrentSessionChangedToken, HasManagerCurrentSessionChangedToken);
			for(auto &Observed : ObservedSessions)
				UnsubscribeSessionEvents(Observed);
			m_SoundCloudUiaWorker.Stop();

			winrt::uninit_apartment();
		}

		void QueueAction(int Action)
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(!m_pState->m_Lifecycle.IsEnabled())
					return;
				if(Action == 0)
					m_pState->m_RequestPrev = true;
				else if(Action == 1)
					m_pState->m_RequestPlayPause = true;
				else
					m_pState->m_RequestNext = true;
				m_pState->m_Lifecycle.RequestRefresh();
			}
			m_pState->m_Cv.notify_one();
		}

	public:
		CWindowsNowPlayingProvider()
		{
			m_WorkerThread = std::thread([this]() { WorkerMain(); });
		}

		~CWindowsNowPlayingProvider() override
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				m_pState->m_Shutdown = true;
			}
			m_pState->m_Cv.notify_one();
			if(m_WorkerThread.joinable())
				m_WorkerThread.join();
		}

		bool Poll(SNowPlayingSnapshot &Out) override
		{
			try
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				Out = m_pState->m_HasSnapshot ? m_pState->m_LatestSnapshot : SNowPlayingSnapshot();
				if(Out.m_Valid)
				{
					Out.m_CanSetVolume = m_AudioVolume.GetSnapshot(Out.m_Generation, Out.m_SourceVolume, Out.m_SourceMuted);
				}
				return Out.m_Valid;
			}
			catch(...)
			{
				Out = SNowPlayingSnapshot();
				return false;
			}
		}

		bool ConsumeAuthoritativeEmpty() override
		{
			std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
			return m_pState->m_Lifecycle.ConsumeAuthoritativeEmpty();
		}

		void Previous() override
		{
			QueueAction(0);
		}

		void PlayPause() override
		{
			QueueAction(1);
		}

		void Next() override
		{
			QueueAction(2);
		}

		void Seek(int64_t PositionMs, uint64_t Generation, const AmfMusicPlayerControls::SSeekContext &Context) override
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(!m_pState->m_Lifecycle.IsEnabled() || Generation != m_pState->m_Lifecycle.Generation())
					return;
				m_pState->m_RequestSeek = true;
				m_pState->m_SeekPositionMs = std::max<int64_t>(0, PositionMs);
				m_pState->m_SeekGeneration = Generation;
				m_pState->m_SeekContext = Context;
				m_pState->m_Lifecycle.RequestRefresh();
			}
			m_pState->m_Cv.notify_one();
		}

		void SetSourceVolume(float Volume, uint64_t Generation) override
		{
			m_AudioVolume.SetVolume(Volume, Generation);
		}

		void ToggleSourceMute(uint64_t Generation) override
		{
			m_AudioVolume.ToggleMute(Generation);
		}

		void SetEnabled(bool Enabled) override
		{
			{
				std::lock_guard<std::mutex> Lock(m_pState->m_Mutex);
				if(m_pState->m_Lifecycle.IsEnabled() == Enabled)
					return;
				m_pState->m_Lifecycle.SetEnabled(Enabled);
				if(!Enabled)
				{
					m_pState->m_DisableRequested = true;
					m_pState->m_SoundCloudUiaFailureRetry.Reset();
					m_pState->m_RequestPrev = false;
					m_pState->m_RequestPlayPause = false;
					m_pState->m_RequestNext = false;
					m_pState->m_RequestSeek = false;
					m_pState->m_HasSnapshot = false;
					m_pState->m_LatestSnapshot = SNowPlayingSnapshot();
				}
			}
			m_pState->m_Cv.notify_one();
		}
	};
#endif

#if defined(CONF_PLATFORM_ANDROID)
	class CAndroidLocalMusicProvider final : public IMusicPlaybackProvider
	{
		uint64_t m_CachedGeneration = 0;
		bool m_CachedMetadataReady = false;
		SMusicArt m_CachedArt;
		std::string m_CachedSyncedLyrics;

		static void Command(int CommandId, jlong Value = 0)
		{
			JNIEnv *pEnv = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
			if(!pEnv)
				return;
			jobject Activity = static_cast<jobject>(SDL_AndroidGetActivity());
			if(!Activity)
				return;
			jclass Class = pEnv->GetObjectClass(Activity);
			jmethodID Method = Class ? pEnv->GetMethodID(Class, "amfMusicCommand", "(IJ)V") : nullptr;
			if(Method)
				pEnv->CallVoidMethod(Activity, Method, CommandId, Value);
			if(pEnv->ExceptionCheck())
				pEnv->ExceptionClear();
			if(Class)
				pEnv->DeleteLocalRef(Class);
			pEnv->DeleteLocalRef(Activity);
		}

	public:
		void SetEnabled(bool Enabled) override { Command(Enabled ? 0 : 1); }
		bool Poll(SNowPlayingSnapshot &Out) override
		{
			Out = SNowPlayingSnapshot();
			JNIEnv *pEnv = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
			if(!pEnv)
				return false;
			jobject Activity = static_cast<jobject>(SDL_AndroidGetActivity());
			if(!Activity)
				return false;
			jclass Class = pEnv->GetObjectClass(Activity);
			jmethodID Method = Class ? pEnv->GetMethodID(Class, "amfMusicSnapshot", "()[Ljava/lang/String;") : nullptr;
			auto *Array = Method ? static_cast<jobjectArray>(pEnv->CallObjectMethod(Activity, Method)) : nullptr;
			bool Valid = !pEnv->ExceptionCheck() && Array && pEnv->GetArrayLength(Array) == 8;
			std::array<std::string, 8> aFields;
			if(Valid)
			{
				for(int i = 0; i < 8; i++)
				{
					auto *String = static_cast<jstring>(pEnv->GetObjectArrayElement(Array, i));
					const char *pText = String ? pEnv->GetStringUTFChars(String, nullptr) : nullptr;
					if(pText)
					{
						aFields[i] = pText;
						pEnv->ReleaseStringUTFChars(String, pText);
					}
					else
						Valid = false;
					if(String)
						pEnv->DeleteLocalRef(String);
					if(!Valid)
						break;
				}
			}
			if(pEnv->ExceptionCheck())
			{
				pEnv->ExceptionClear();
				Valid = false;
			}
			if(Array)
				pEnv->DeleteLocalRef(Array);
			if(!Valid)
			{
				if(Class)
					pEnv->DeleteLocalRef(Class);
				pEnv->DeleteLocalRef(Activity);
				return false;
			}
			Out.m_Valid = true;
			Out.m_ServiceId = "android-local";
			Out.m_Title = aFields[0];
			Out.m_Artist = aFields[1];
			Out.m_Album = aFields[2];
			Out.m_PositionMs = std::max(0LL, std::atoll(aFields[3].c_str()));
			Out.m_DurationMs = std::max(0LL, std::atoll(aFields[4].c_str()));
			Out.m_PlaybackState = aFields[5] == "1" ? EMusicPlaybackState::PLAYING : EMusicPlaybackState::PAUSED;
			Out.m_Generation = std::strtoull(aFields[6].c_str(), nullptr, 10);
			const bool MetadataReady = aFields[7] == "1";
			if(Out.m_Generation != m_CachedGeneration)
			{
				m_CachedGeneration = Out.m_Generation;
				m_CachedMetadataReady = false;
				m_CachedArt = SMusicArt();
				m_CachedArt.m_Key = "android-local|" + std::to_string(m_CachedGeneration);
				m_CachedArt.m_ThumbnailReadState = SMusicArt::EThumbnailReadState::NO_REFERENCE;
				m_CachedSyncedLyrics.clear();
			}
			if(MetadataReady && !m_CachedMetadataReady && Class)
			{
				m_CachedMetadataReady = true;
				jmethodID ArtworkMethod = pEnv->GetMethodID(Class, "amfMusicArtwork", "()[B");
				if(!ArtworkMethod && pEnv->ExceptionCheck())
					pEnv->ExceptionClear();
				auto *ArtworkArray = ArtworkMethod ? static_cast<jbyteArray>(pEnv->CallObjectMethod(Activity, ArtworkMethod)) : nullptr;
				if(pEnv->ExceptionCheck())
				{
					pEnv->ExceptionClear();
					ArtworkArray = nullptr;
				}
				if(ArtworkArray)
				{
					const jsize ArtworkLength = pEnv->GetArrayLength(ArtworkArray);
					if(ArtworkLength > 0 && ArtworkLength <= 8 * 1024 * 1024)
					{
						std::vector<unsigned char> vArtwork((size_t)ArtworkLength);
						pEnv->GetByteArrayRegion(ArtworkArray, 0, ArtworkLength, reinterpret_cast<jbyte *>(vArtwork.data()));
						if(!pEnv->ExceptionCheck())
						{
							m_CachedArt.m_Type = SMusicArt::EType::BYTES;
							m_CachedArt.m_ThumbnailReadState = SMusicArt::EThumbnailReadState::READY;
							m_CachedArt.m_pBytes = std::make_shared<const std::vector<unsigned char>>(std::move(vArtwork));
							if(m_CachedArt.ByteSize() >= 8 && m_CachedArt.ByteData()[0] == 0x89 && m_CachedArt.ByteData()[1] == 'P')
								m_CachedArt.m_MimeType = "image/png";
							else if(m_CachedArt.ByteSize() >= 2 && m_CachedArt.ByteData()[0] == 0xff && m_CachedArt.ByteData()[1] == 0xd8)
								m_CachedArt.m_MimeType = "image/jpeg";
							else
								m_CachedArt.m_MimeType = "application/octet-stream";
						}
						else
							pEnv->ExceptionClear();
					}
					pEnv->DeleteLocalRef(ArtworkArray);
				}

				jmethodID LyricsMethod = pEnv->GetMethodID(Class, "amfMusicSyncedLyrics", "()Ljava/lang/String;");
				if(!LyricsMethod && pEnv->ExceptionCheck())
					pEnv->ExceptionClear();
				auto *LyricsString = LyricsMethod ? static_cast<jstring>(pEnv->CallObjectMethod(Activity, LyricsMethod)) : nullptr;
				if(pEnv->ExceptionCheck())
				{
					pEnv->ExceptionClear();
					LyricsString = nullptr;
				}
				if(LyricsString)
				{
					const char *pLyrics = pEnv->GetStringUTFChars(LyricsString, nullptr);
					if(pLyrics)
					{
						m_CachedSyncedLyrics = pLyrics;
						pEnv->ReleaseStringUTFChars(LyricsString, pLyrics);
					}
					if(pEnv->ExceptionCheck())
						pEnv->ExceptionClear();
					pEnv->DeleteLocalRef(LyricsString);
				}
			}
			if(Class)
				pEnv->DeleteLocalRef(Class);
			pEnv->DeleteLocalRef(Activity);
			Out.m_Art = m_CachedArt;
			Out.m_LocalSyncedLyrics = m_CachedSyncedLyrics;
			Out.m_CanPrev = Out.m_CanNext = Out.m_CanPlayPause = Out.m_CanControl = Out.m_CanControlKnown = true;
			Out.m_CanSeek = Out.m_IsPlaybackPositionEnabled = Out.m_DurationMs > 0;
			Out.m_TimelineEndMs = Out.m_MaxSeekMs = Out.m_DurationMs;
			return true;
		}
		void Previous() override { Command(2); }
		void PlayPause() override { Command(3); }
		void Next() override { Command(4); }
		void Seek(int64_t PositionMs, uint64_t Generation, const AmfMusicPlayerControls::SSeekContext &Context) override
		{
			(void)Generation;
			(void)Context;
			Command(5, PositionMs);
		}
	};
#endif

	class CNullNowPlayingProvider final : public IMusicPlaybackProvider
	{
	public:
		bool Poll(SNowPlayingSnapshot &Out) override
		{
			Out = SNowPlayingSnapshot();
			return false;
		}

		void Previous() override {}
		void PlayPause() override {}
		void Next() override {}
	};
} // namespace

namespace
{
	struct SMusicPlayerPalette
	{
		ColorRGBA m_Light = ColorRGBA(0.29f, 0.30f, 0.33f, 1.0f);
		ColorRGBA m_Mid = ColorRGBA(0.15f, 0.16f, 0.18f, 1.0f);
		ColorRGBA m_Dark = ColorRGBA(0.07f, 0.08f, 0.09f, 1.0f);
		ColorRGBA m_Glow = ColorRGBA(0.22f, 0.23f, 0.25f, 1.0f);
	};

	struct SArtworkColorAnalysis
	{
		ColorRGBA m_Base = ColorRGBA(0.22f, 0.24f, 0.28f, 1.0f);
		float m_Luminance = 0.22f;
		float m_Saturation = 0.0f;
		bool m_Valid = false;
		bool m_Neutral = true;
	};

	struct SCoverTintResult
	{
		ColorRGBA m_CoverTint = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		std::array<ColorRGBA, COVER_BAR_TINT_CELLS> m_aBarTint{};
		int m_BarCount = 0;
		bool m_HasCoverTint = false;
		bool m_HasBarTint = false;
	};

	struct SMusicPlayerMetrics
	{
		float m_Scale = 1.0f;
		float m_WidthScale = 1.0f;
		float m_CompactW = 0.0f;
		float m_CompactH = 0.0f;
		float m_ExpandedW = 0.0f;
		float m_ExpandedH = 0.0f;
		float m_Rounding = 0.0f;
		CUIRect m_CompactRect{};
		CUIRect m_ExpandedRect{};
		CUIRect m_ViewRect{};
	};

	static bool MusicPlayerMiniMode()
	{
		// Normal size mode removed — player is always mini.
		return true;
	}

	static bool MusicPlayerCoverEnabled()
	{
		return g_Config.m_AmfMusicPlayerShowCover != 0;
	}

	static float MusicPlayerTextScale()
	{
		return std::clamp(g_Config.m_AmfMusicPlayerTextScale / 100.0f, 0.7f, 1.5f);
	}

	static float MusicPlayerHudAlphaScale()
	{
		return std::clamp(g_Config.m_AmfMusicPlayerHudColorAlpha / 100.0f, 0.0f, 1.0f);
	}

	static float MusicPlayerVisualizerColumnWidthScale()
	{
		return 1.0f;
	}

	static float MusicPlayerVisualizerGapScale()
	{
		return 1.0f;
	}

	static int MusicPlayerVisualizerColumns()
	{
		return std::clamp(g_Config.m_AmfMusicPlayerVisualizerColumns, 5, 10);
	}

	static float MusicPlayerVisualizerInnerPadX(bool MiniMode, float Scale, float WidthScale)
	{
		return (MiniMode ? 0.82f : 0.15f) * Scale * WidthScale;
	}

	static float MusicPlayerVisualizerGap(bool MiniMode, float Scale, float WidthScale)
	{
		// Same gap for Soft and Cube (Cube = Soft without rounding).
		return (MiniMode ? 0.48f : 0.70f) * Scale * WidthScale * MusicPlayerVisualizerGapScale() + 0.40f * Scale * WidthScale;
	}

	static float MusicPlayerVisualizerBarWidth(bool MiniMode, float Scale, float WidthScale)
	{
		return (MiniMode ? 1.65f : 1.55f) * Scale * WidthScale * MusicPlayerVisualizerColumnWidthScale();
	}

	static float MusicPlayerVisualizerWidth(bool MiniMode, float Scale, float WidthScale, float ExpandT)
	{
		const int NumBars = MusicPlayerVisualizerColumns();
		const float InnerPadX = MusicPlayerVisualizerInnerPadX(MiniMode, Scale, WidthScale);
		const float Gap = MusicPlayerVisualizerGap(MiniMode, Scale, WidthScale);
		const float BarW = MusicPlayerVisualizerBarWidth(MiniMode, Scale, WidthScale);
		const float ExpandExtraW = MiniMode ? 0.0f : 1.6f * Scale * WidthScale * MusicPlayerVisualizerColumnWidthScale() * ExpandT;
		return InnerPadX * 2.0f + NumBars * BarW + std::max(0, NumBars - 1) * Gap + ExpandExtraW;
	}

	static std::string MusicPlayerPrimaryText(const SNowPlayingSnapshot &Snapshot)
	{
		return Snapshot.m_Title.empty() ? TCLocalize("No media", "AMF Client") : Snapshot.m_Title;
	}

	static std::string MusicPlayerTimelineText(const SNowPlayingSnapshot &Snapshot, int64_t PositionMs)
	{
		const std::string Position = AmfMusicPlayerControls::FormatTime(PositionMs);
		return Snapshot.m_DurationMs > 0 ? Position + " / " + AmfMusicPlayerControls::FormatTime(Snapshot.m_DurationMs) : Position;
	}

	static std::string MusicPlayerMiniText(const SNowPlayingSnapshot &Snapshot)
	{
		return MusicPlayerPrimaryText(Snapshot);
	}

	static std::string MusicPlayerReferenceDigits(std::string Text)
	{
		for(char &Char : Text)
		{
			if(Char >= '0' && Char <= '9')
				Char = '8';
		}
		return Text;
	}

	class CMusicPlayerTextWidthCacheEntry
	{
	public:
		ITextRender *m_pTextRender = nullptr;
		std::string m_Text;
		std::string m_FontFace;
		std::string m_Language;
		float m_FontSize = -1.0f;
		float m_Width = 0.0f;
	};
	static constexpr size_t MUSIC_PLAYER_TEXT_CACHE_SIZE = 64;
	static CMusicPlayerTextWidthCacheEntry s_aMusicPlayerTextWidthCache[MUSIC_PLAYER_TEXT_CACHE_SIZE];

	static void InvalidateMusicPlayerTextWidthCache()
	{
		for(auto &Entry : s_aMusicPlayerTextWidthCache)
		{
			Entry.m_pTextRender = nullptr;
			Entry.m_Text.clear();
			Entry.m_FontFace.clear();
			Entry.m_Language.clear();
			Entry.m_FontSize = -1.0f;
			Entry.m_Width = 0.0f;
		}
	}

	static float ComputeMusicPlayerTextWidth(ITextRender *pTextRender, const std::string &Text, float FontSize);

	static float ComputeCompactTextSlotWidth(ITextRender *pTextRender, const std::string &TimelineText, float TitleFont, float Scale, float WidthScale)
	{
		if(pTextRender == nullptr)
			return 28.8f * Scale * WidthScale;

		std::string Reference = "88:88";
		if(!TimelineText.empty())
			Reference = MusicPlayerReferenceDigits(TimelineText);

		const bool WideTimer = Reference.size() > 5;
		const float TextWidth = ComputeMusicPlayerTextWidth(pTextRender, Reference, TitleFont);
		const float Padding = (WideTimer ? 4.2f : 5.4f) * Scale * WidthScale;
		return TextWidth + Padding;
	}

	static float ComputeMusicPlayerTextWidth(ITextRender *pTextRender, const std::string &Text, float FontSize)
	{
		if(pTextRender == nullptr)
			return FontSize * 5.0f;
		if(Text.empty())
			return 0.0f;

		const std::string FontFace = AmfFontPolicy::EffectiveFace(g_Config.m_AmfImprovedUi != 0,
			g_Config.m_AmfImprovedUiFont != 0, g_Config.m_TcCustomFont);
		const std::string Language = g_Config.m_ClLanguagefile;
		size_t Hash = std::hash<std::string>{}(Text);
		Hash ^= std::hash<float>{}(FontSize) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		Hash ^= std::hash<std::string>{}(FontFace) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		Hash ^= std::hash<std::string>{}(Language) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);
		Hash ^= std::hash<ITextRender *>{}(pTextRender) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2);

		CMusicPlayerTextWidthCacheEntry &Entry = s_aMusicPlayerTextWidthCache[Hash % MUSIC_PLAYER_TEXT_CACHE_SIZE];
		if(Entry.m_pTextRender == pTextRender && Entry.m_FontSize == FontSize && Entry.m_Text == Text &&
			Entry.m_FontFace == FontFace && Entry.m_Language == Language)
			return Entry.m_Width;

		Entry.m_pTextRender = pTextRender;
		Entry.m_Text = Text;
		Entry.m_FontFace = FontFace;
		Entry.m_Language = Language;
		Entry.m_FontSize = FontSize;
		Entry.m_Width = pTextRender->TextWidth(FontSize, Text.c_str(), -1, -1.0f);
		return Entry.m_Width;
	}

	static float LyricsBelowTimerFont(float Scale, float TextScale)
	{
		return 5.5f * Scale * TextScale;
	}

	static float LyricsBelowTimerPadY(float Scale)
	{
		return 1.15f * Scale;
	}

	static float LyricsBelowTimerPadX(float Scale, float WidthScale)
	{
		return 2.8f * Scale * WidthScale;
	}

	static float LyricsBelowTimerBlockHeight(float Scale, float TextScale)
	{
		return LyricsBelowTimerFont(Scale, TextScale) + LyricsBelowTimerPadY(Scale) * 2.0f;
	}

	static std::string MusicPlayerCurrentTimeText(int64_t PositionMs, const SNowPlayingSnapshot &Snapshot)
	{
		(void)Snapshot;
		return AmfMusicPlayerControls::FormatTime(PositionMs);
	}

	static std::string MusicPlayerServerTimeText(const CGameClient *pGameClient)
	{
		int Seconds;
		if(pGameClient == nullptr || !pGameClient->m_Hud.GetGameTimerSeconds(Seconds))
			return {};

		char aBuf[32];
		str_time((int64_t)Seconds * 100, ETimeFormat::DAYS, aBuf, sizeof(aBuf));
		return aBuf;
	}

	static CUIRect MakeLyricsTimerTabRect(
		const CUIRect &View,
		float TabWidth,
		float TabHeight,
		const CUIRect &TextArea,
		float FollowTextColumn)
	{
		const float TabX = AmfMusicPlayerLayoutPolicy::LyricsTimerTabX(View.x, View.w, TabWidth, TextArea.x, TextArea.w, FollowTextColumn);
		return {TabX, View.y + View.h, TabWidth, TabHeight};
	}

	static float ComputeMiniTextSlotWidth(ITextRender *pTextRender, const SNowPlayingSnapshot &Snapshot, const std::string &TimelineText, float TitleFont, float Scale, float WidthScale)
	{
		if(!TimelineText.empty())
		{
			const std::string Reference = MusicPlayerReferenceDigits(TimelineText);
			const float TextWidth = ComputeMusicPlayerTextWidth(pTextRender, Reference, TitleFont);
			const float Padding = (Reference.size() > 5 ? 3.6f : 4.4f) * Scale * WidthScale;
			return TextWidth + Padding;
		}

		const float TextWidth = ComputeMusicPlayerTextWidth(pTextRender, MusicPlayerMiniText(Snapshot), TitleFont);
		return TextWidth + 3.4f * Scale * WidthScale;
	}

	static float EaseInOutCubic(float t)
	{
		t = std::clamp(t, 0.0f, 1.0f);
		return t < 0.5f ? 4.0f * t * t * t : 1.0f - powf(-2.0f * t + 2.0f, 3.0f) * 0.5f;
	}

	static float ApproachAnim(float Current, float Target, float Delta, float Speed)
	{
		const float Step = 1.0f - expf(-std::max(0.0f, Speed) * std::max(0.0f, Delta));
		return mix(Current, Target, std::clamp(Step, 0.0f, 1.0f));
	}

	// SmoothApproachDuration deliberately snaps after a long frame. That is right
	// for menus after Alt+Tab, but makes a hover animation look instantaneous on
	// a low-FPS HUD. Keep this local animation time-based and cap one visual step
	// so compact/expanded always has visible intermediate frames.
	static float ApproachMusicPlayerHover(float Current, float Target, float Delta, int DurationMs)
	{
		const float Duration = std::max(DurationMs, 1) / 1000.0f;
		const float Step = std::min(std::max(Delta, 0.0f), 0.035f) / Duration;
		return Current + std::clamp(Target - Current, -Step, Step);
	}

	static float ApproachMusicPlayerExpansion(float Current, float Target, float Delta, int DurationMs)
	{
		const float Duration = std::max(DurationMs, 40) / 1000.0f;
		const float FrameDelta = std::min(std::max(Delta, 0.0f), 0.035f);
		// Advance the normalized transition across the full configured duration.
		// A linear state avoids the large first-frame jump of exponential decay;
		// the render curve below eases both ends while preserving continuous reversal.
		const float Step = FrameDelta / Duration;
		return Current + std::clamp(Target - Current, -Step, Step);
	}

	static float MusicPlayerExpansionProgress(float Progress)
	{
		Progress = std::clamp(Progress, 0.0f, 1.0f);
		return Progress * Progress * (3.0f - 2.0f * Progress);
	}

	static ColorRGBA MixColor(const ColorRGBA &A, const ColorRGBA &B, float t)
	{
		t = std::clamp(t, 0.0f, 1.0f);
		return ColorRGBA(
			mix(A.r, B.r, t),
			mix(A.g, B.g, t),
			mix(A.b, B.b, t),
			mix(A.a, B.a, t));
	}

	static ColorRGBA WithAlpha(ColorRGBA Color, float Alpha)
	{
		Color.a = Alpha;
		return Color;
	}

	static void GetCenteredSquareCrop(int CoverW, int CoverH, int &OutCropX, int &OutCropY, int &OutCropSize)
	{
		OutCropSize = std::min(CoverW, CoverH);
		OutCropX = std::max(0, (CoverW - OutCropSize) / 2);
		OutCropY = std::max(0, (CoverH - OutCropSize) / 2);
	}

	static bool IsSoftVisualizerRounding()
	{
		return g_Config.m_AmfMusicPlayerVisualizerRounding >= 100;
	}

	static bool IsCoverVisualizerColorMode()
	{
		return g_Config.m_AmfMusicPlayerColorMode == 1;
	}

	static bool IsStaticVisualizerColorMode()
	{
		return g_Config.m_AmfMusicPlayerColorMode == 0;
	}

	static SCoverTintResult ExtractCoverTints(const CImageInfo &Image, int BarCount)
	{
		SCoverTintResult Result;
		BarCount = std::clamp(BarCount, 1, MUSIC_PLAYER_MAX_VISUALIZER_BARS);
		Result.m_BarCount = BarCount;
		Result.m_aBarTint.fill(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));

		if(Image.m_pData == nullptr || Image.m_Width <= 0 || Image.m_Height <= 0)
			return Result;

		const int CoverW = (int)Image.m_Width;
		const int CoverH = (int)Image.m_Height;
		int CropX = 0;
		int CropY = 0;
		int CropSize = 0;
		GetCenteredSquareCrop(CoverW, CoverH, CropX, CropY, CropSize);
		if(CropSize <= 0)
			return Result;

		const size_t PixelCount = (size_t)CropSize * (size_t)CropSize;
		const size_t Step = std::max<size_t>(1u, PixelCount / COVER_TINT_TARGET_SAMPLES);

		double SumR = 0.0;
		double SumG = 0.0;
		double SumB = 0.0;
		double SumW = 0.0;

		for(size_t Pixel = 0; Pixel < PixelCount; Pixel += Step)
		{
			const int X = CropX + (int)(Pixel % (size_t)CropSize);
			const int Y = CropY + (int)(Pixel / (size_t)CropSize);
			const ColorRGBA PixelColor = Image.PixelColor((size_t)X, (size_t)Y);
			if(PixelColor.a < 0.2f)
				continue;
			const float R = PixelColor.r;
			const float G = PixelColor.g;
			const float B = PixelColor.b;
			const float MaxC = std::max(R, std::max(G, B));
			const float MinC = std::min(R, std::min(G, B));
			const float Chroma = MaxC - MinC;
			const float Luma = R * 0.2126f + G * 0.7152f + B * 0.0722f;
			const float Weight = PixelColor.a * (0.35f + Chroma * 1.6f) * (0.45f + Luma * 0.55f);
			SumR += R * Weight;
			SumG += G * Weight;
			SumB += B * Weight;
			SumW += Weight;
		}

		if(SumW > 1e-7)
		{
			float TintR = (float)(SumR / SumW);
			float TintG = (float)(SumG / SumW);
			float TintB = (float)(SumB / SumW);
			const float MaxTint = std::max(TintR, std::max(TintG, TintB));
			if(MaxTint > 0.001f)
			{
				const float Boost = std::max(1.0f, 0.72f / MaxTint);
				TintR = std::min(1.0f, TintR * Boost);
				TintG = std::min(1.0f, TintG * Boost);
				TintB = std::min(1.0f, TintB * Boost);
			}
			Result.m_CoverTint = ColorRGBA(TintR, TintG, TintB, 1.0f);
			Result.m_HasCoverTint = true;
		}

		int ValidBarTints = 0;
		for(int Bar = 0; Bar < BarCount; ++Bar)
		{
			const int X0 = CropX + (CropSize * Bar) / BarCount;
			const int X1 = CropX + std::max((CropSize * Bar) / BarCount + 1, (CropSize * (Bar + 1)) / BarCount);
			const int StepX = std::max(1, (X1 - X0) / COVER_BAR_TINT_X_SAMPLES);

			for(int Seg = 0; Seg < COVER_BAR_SEGMENTS; ++Seg)
			{
				const int Y0 = CropY + (CropSize * Seg) / COVER_BAR_SEGMENTS;
				const int Y1 = CropY + std::max((CropSize * Seg) / COVER_BAR_SEGMENTS + 1, (CropSize * (Seg + 1)) / COVER_BAR_SEGMENTS);
				const int StepY = std::max(1, (Y1 - Y0) / COVER_BAR_TINT_Y_SAMPLES);

				double BarSumR = 0.0;
				double BarSumG = 0.0;
				double BarSumB = 0.0;
				double BarSumW = 0.0;

				for(int y = Y0; y < Y1; y += StepY)
				{
					for(int x = X0; x < X1; x += StepX)
					{
						const ColorRGBA PixelColor = Image.PixelColor((size_t)x, (size_t)y);
						if(PixelColor.a < 0.15f)
							continue;

						const float R = PixelColor.r;
						const float G = PixelColor.g;
						const float B = PixelColor.b;
						const float MaxC = std::max(R, std::max(G, B));
						const float MinC = std::min(R, std::min(G, B));
						const float Chroma = MaxC - MinC;
						const float Luma = R * 0.2126f + G * 0.7152f + B * 0.0722f;
						const float Weight = PixelColor.a * (0.30f + Chroma * 1.55f) * (0.40f + Luma * 0.60f);
						BarSumR += R * Weight;
						BarSumG += G * Weight;
						BarSumB += B * Weight;
						BarSumW += Weight;
					}
				}

				const int Cell = Bar * COVER_BAR_SEGMENTS + Seg;
				if(BarSumW > 1e-7)
				{
					float BarR = (float)(BarSumR / BarSumW);
					float BarG = (float)(BarSumG / BarSumW);
					float BarB = (float)(BarSumB / BarSumW);
					const float Gray = (BarR + BarG + BarB) / 3.0f;
					const float SatBoost = 1.22f;
					BarR = std::clamp(Gray + (BarR - Gray) * SatBoost, 0.0f, 1.0f);
					BarG = std::clamp(Gray + (BarG - Gray) * SatBoost, 0.0f, 1.0f);
					BarB = std::clamp(Gray + (BarB - Gray) * SatBoost, 0.0f, 1.0f);
					Result.m_aBarTint[Cell] = ColorRGBA(BarR, BarG, BarB, 1.0f);
					ValidBarTints++;
				}
				else
				{
					Result.m_aBarTint[Cell] = Result.m_CoverTint;
				}
			}
		}

		Result.m_HasBarTint = ValidBarTints >= 3;
		return Result;
	}

	static void BuildVisualizerBarColors(
		bool UseCoverColor,
		bool HasCoverBarTint,
		bool HasCoverTint,
		int BarCount,
		int SourceBarCount,
		const std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &aCoverBarTint,
		const ColorRGBA &CoverTint,
		std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &aOutColors)
	{
		BarCount = std::clamp(BarCount, 1, MUSIC_PLAYER_MAX_VISUALIZER_BARS);
		SourceBarCount = std::clamp(SourceBarCount, 1, MUSIC_PLAYER_MAX_VISUALIZER_BARS);
		aOutColors.fill(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));

		if(!UseCoverColor || (!HasCoverBarTint && !HasCoverTint))
			return;

		std::array<ColorRGBA, COVER_BAR_TINT_CELLS> aMapped{};
		aMapped.fill(CoverTint);
		for(int Bar = 0; Bar < BarCount; ++Bar)
		{
			const int SrcBar = SourceBarCount <= 1 ? 0 : (Bar * (SourceBarCount - 1) + (BarCount - 1) / 2) / std::max(1, BarCount - 1);
			for(int Seg = 0; Seg < COVER_BAR_SEGMENTS; ++Seg)
			{
				const int SrcCell = SrcBar * COVER_BAR_SEGMENTS + Seg;
				const int DstCell = Bar * COVER_BAR_SEGMENTS + Seg;
				ColorRGBA BaseColor = HasCoverBarTint ? aCoverBarTint[SrcCell] : CoverTint;
				BaseColor.r = BaseColor.r * 0.60f + CoverTint.r * 0.40f;
				BaseColor.g = BaseColor.g * 0.60f + CoverTint.g * 0.40f;
				BaseColor.b = BaseColor.b * 0.60f + CoverTint.b * 0.40f;
				aMapped[DstCell] = BaseColor;
			}
		}

		for(int Bar = 0; Bar < BarCount; ++Bar)
		{
			const int Prev = Bar > 0 ? Bar - 1 : Bar;
			const int Next = Bar + 1 < BarCount ? Bar + 1 : Bar;
			for(int Seg = 0; Seg < COVER_BAR_SEGMENTS; ++Seg)
			{
				const ColorRGBA &P = aMapped[Prev * COVER_BAR_SEGMENTS + Seg];
				const ColorRGBA &C = aMapped[Bar * COVER_BAR_SEGMENTS + Seg];
				const ColorRGBA &N = aMapped[Next * COVER_BAR_SEGMENTS + Seg];
				aOutColors[Bar * COVER_BAR_SEGMENTS + Seg] = ColorRGBA(
					P.r * 0.22f + C.r * 0.56f + N.r * 0.22f,
					P.g * 0.22f + C.g * 0.56f + N.g * 0.22f,
					P.b * 0.22f + C.b * 0.56f + N.b * 0.22f,
					1.0f);
			}
		}
	}

	static ColorRGBA BuildVisualizerBarDrawColor(
		bool UseCoverColor,
		bool HasCoverBarTint,
		bool HasCoverTint,
		const std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &aVisualizerBarColors,
		int CellIndex,
		float ContentAlpha)
	{
		ColorRGBA BarColor(1.0f, 1.0f, 1.0f, 1.0f);
		if(!UseCoverColor || (!HasCoverBarTint && !HasCoverTint))
		{
			BarColor.a = 0.8f * ContentAlpha;
			return BarColor;
		}

		BarColor = aVisualizerBarColors[CellIndex];
		const float Luma = BarColor.r * 0.2126f + BarColor.g * 0.7152f + BarColor.b * 0.0722f;
		if(Luma < 0.50f)
		{
			const float Lift = 0.50f / std::max(0.001f, Luma);
			BarColor.r = std::min(1.0f, BarColor.r * Lift);
			BarColor.g = std::min(1.0f, BarColor.g * Lift);
			BarColor.b = std::min(1.0f, BarColor.b * Lift);
		}
		const float BrightBoost = 1.10f;
		BarColor.r = std::min(1.0f, BarColor.r * BrightBoost);
		BarColor.g = std::min(1.0f, BarColor.g * BrightBoost);
		BarColor.b = std::min(1.0f, BarColor.b * BrightBoost);
		BarColor.a = 0.97f * ContentAlpha;
		return BarColor;
	}

	static ColorRGBA AverageVisualizerBarColor(
		bool UseCoverColor,
		bool HasCoverBarTint,
		bool HasCoverTint,
		const std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &aVisualizerBarColors,
		int BarIndex,
		float ContentAlpha)
	{
		ColorRGBA BarColor(0.0f, 0.0f, 0.0f, 0.0f);
		for(int Seg = 0; Seg < COVER_BAR_SEGMENTS; ++Seg)
		{
			const ColorRGBA Cell = BuildVisualizerBarDrawColor(
				UseCoverColor,
				HasCoverBarTint,
				HasCoverTint,
				aVisualizerBarColors,
				BarIndex * COVER_BAR_SEGMENTS + Seg,
				ContentAlpha);
			BarColor.r += Cell.r;
			BarColor.g += Cell.g;
			BarColor.b += Cell.b;
			BarColor.a += Cell.a;
		}
		BarColor.r /= COVER_BAR_SEGMENTS;
		BarColor.g /= COVER_BAR_SEGMENTS;
		BarColor.b /= COVER_BAR_SEGMENTS;
		BarColor.a /= COVER_BAR_SEGMENTS;
		return BarColor;
	}

	static ColorRGBA ResolveVisualizerBarColor(
		bool UseCoverColor,
		bool UseStaticColor,
		bool HasCoverBarTint,
		bool HasCoverTint,
		const std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &aVisualizerBarColors,
		int BarIndex,
		float ContentAlpha)
	{
		if(UseCoverColor)
		{
			return AverageVisualizerBarColor(
				true,
				HasCoverBarTint,
				HasCoverTint,
				aVisualizerBarColors,
				BarIndex,
				ContentAlpha);
		}

		if(UseStaticColor)
		{
			ColorRGBA BarColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_AmfMusicPlayerStaticColor));
			const float Luma = BarColor.r * 0.2126f + BarColor.g * 0.7152f + BarColor.b * 0.0722f;
			if(Luma < 0.50f)
			{
				const float Lift = 0.50f / std::max(0.001f, Luma);
				BarColor.r = std::min(1.0f, BarColor.r * Lift);
				BarColor.g = std::min(1.0f, BarColor.g * Lift);
				BarColor.b = std::min(1.0f, BarColor.b * Lift);
			}
			BarColor.r = std::min(1.0f, BarColor.r * 1.10f);
			BarColor.g = std::min(1.0f, BarColor.g * 1.10f);
			BarColor.b = std::min(1.0f, BarColor.b * 1.10f);
			BarColor.a = 0.97f * ContentAlpha;
			return BarColor;
		}

		return ColorRGBA(1.0f, 1.0f, 1.0f, 0.80f * ContentAlpha);
	}

	static float RelativeLuminance(const ColorRGBA &Color)
	{
		return Color.r * 0.2126f + Color.g * 0.7152f + Color.b * 0.0722f;
	}

	static float ColorSaturation(const ColorRGBA &Color)
	{
		const float MaxC = std::max(Color.r, std::max(Color.g, Color.b));
		const float MinC = std::min(Color.r, std::min(Color.g, Color.b));
		return MaxC > 0.0f ? (MaxC - MinC) / MaxC : 0.0f;
	}

	static SMusicPlayerPalette BuildPaletteFromAccent(ColorRGBA Accent);
	static ColorRGBA DefaultPreviewAccentForColorMode(int ColorMode);

	static ColorRGBA ClampColor(const ColorRGBA &Color)
	{
		return ColorRGBA(
			std::clamp(Color.r, 0.0f, 1.0f),
			std::clamp(Color.g, 0.0f, 1.0f),
			std::clamp(Color.b, 0.0f, 1.0f),
			std::clamp(Color.a, 0.0f, 1.0f));
	}

	static SMusicPlayerPalette DefaultMusicPlayerPalette()
	{
		if(g_Config.m_AmfMusicPlayerColorMode == 0)
			return BuildPaletteFromAccent(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_AmfMusicPlayerStaticColor)));
		return SMusicPlayerPalette();
	}

	static ColorRGBA DefaultMusicPlayerAccent()
	{
		if(g_Config.m_AmfMusicPlayerColorMode == 0)
			return color_cast<ColorRGBA>(ColorHSLA(g_Config.m_AmfMusicPlayerStaticColor));
		return DefaultPreviewAccentForColorMode(g_Config.m_AmfMusicPlayerColorMode);
	}

	static SMusicPlayerPalette DefaultMusicPlayerThemePalette()
	{
		return BuildPaletteFromAccent(DefaultMusicPlayerAccent());
	}

	static ColorRGBA MusicPlayerPanelColor(unsigned BackgroundColor, bool BackgroundEnabled, const SMusicPlayerPalette &Palette, float HoverT)
	{
		(void)BackgroundColor;
		(void)BackgroundEnabled;
		(void)Palette;
		(void)HoverT;
		// Panel opacity is independent of the visualizer color mode.
		return ColorRGBA(0.0f, 0.0f, 0.0f, 0.4f);
	}

	static ColorRGBA DesaturateColor(const ColorRGBA &Color, float Amount)
	{
		const float Gray = RelativeLuminance(Color);
		return ClampColor(MixColor(Color, ColorRGBA(Gray, Gray, Gray, 1.0f), std::clamp(Amount, 0.0f, 1.0f)));
	}

	static ColorRGBA SetColorLuminance(ColorRGBA Color, float TargetLuma)
	{
		Color.a = 1.0f;
		TargetLuma = std::clamp(TargetLuma, 0.0f, 1.0f);
		const float CurrentLuma = RelativeLuminance(Color);
		if(absolute(CurrentLuma - TargetLuma) < 0.001f)
			return ClampColor(Color);

		if(TargetLuma > CurrentLuma)
		{
			const float Blend = std::clamp((TargetLuma - CurrentLuma) / std::max(1.0f - CurrentLuma, 0.001f), 0.0f, 1.0f);
			return ClampColor(MixColor(Color, ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), Blend));
		}

		const float Blend = std::clamp((CurrentLuma - TargetLuma) / std::max(CurrentLuma, 0.001f), 0.0f, 1.0f);
		return ClampColor(MixColor(Color, ColorRGBA(0.0f, 0.0f, 0.0f, 1.0f), Blend));
	}

	static SMusicPlayerPalette BuildPaletteFromAnalysis(const SArtworkColorAnalysis &Analysis)
	{
		if(!Analysis.m_Valid)
			return DefaultMusicPlayerPalette();

		SMusicPlayerPalette Palette;
		if(Analysis.m_Neutral)
		{
			const float Tone = std::clamp(mix(Analysis.m_Luminance, 0.16f, 0.52f), 0.11f, 0.27f);
			const ColorRGBA Base(Tone, Tone, Tone, 1.0f);
			Palette.m_Light = SetColorLuminance(Base, std::clamp(Tone + 0.10f, 0.18f, 0.34f));
			Palette.m_Mid = SetColorLuminance(Base, std::clamp(Tone * 0.82f, 0.10f, 0.20f));
			Palette.m_Dark = SetColorLuminance(Base, std::clamp(Tone * 0.46f, 0.05f, 0.10f));
			Palette.m_Glow = SetColorLuminance(Base, std::clamp(Tone + 0.03f, 0.16f, 0.28f));
			return Palette;
		}

		const float BaseDesaturation = 0.10f + (1.0f - Analysis.m_Saturation) * 0.18f;
		ColorRGBA Base = DesaturateColor(ClampColor(Analysis.m_Base), BaseDesaturation);
		const float LightLuma = std::clamp(0.26f + Analysis.m_Saturation * 0.12f, 0.20f, 0.38f);
		const float MidLuma = std::clamp(LightLuma * 0.56f, 0.10f, 0.21f);
		const float DarkLuma = std::clamp(MidLuma * 0.44f, 0.04f, 0.10f);
		Palette.m_Light = SetColorLuminance(Base, LightLuma);
		Palette.m_Mid = SetColorLuminance(Base, MidLuma);
		Palette.m_Dark = SetColorLuminance(Base, DarkLuma);
		Palette.m_Glow = SetColorLuminance(DesaturateColor(Base, 0.18f), std::clamp(LightLuma + 0.03f, 0.22f, 0.38f));
		return Palette;
	}

	static SMusicPlayerPalette BuildPaletteFromAccent(ColorRGBA Accent)
	{
		SArtworkColorAnalysis Analysis;
		Analysis.m_Base = ClampColor(Accent);
		Analysis.m_Luminance = RelativeLuminance(Analysis.m_Base);
		Analysis.m_Saturation = ColorSaturation(Analysis.m_Base);
		Analysis.m_Valid = true;
		Analysis.m_Neutral = Analysis.m_Saturation < 0.11f;
		return BuildPaletteFromAnalysis(Analysis);
	}

	static ColorRGBA DefaultPreviewAccentForColorMode(int ColorMode)
	{
		if(ColorMode == 1)
			return ColorRGBA(0.18f, 0.68f, 0.52f, 1.0f);
		return ColorRGBA(0.34f, 0.53f, 0.79f, 1.0f);
	}

	static ColorRGBA SelectMusicPlayerAccent(const SArtworkColorAnalysis &Analysis)
	{
		if(IsStaticVisualizerColorMode())
			return color_cast<ColorRGBA>(ColorHSLA(g_Config.m_AmfMusicPlayerStaticColor));
		if(!Analysis.m_Valid)
			return DefaultPreviewAccentForColorMode(g_Config.m_AmfMusicPlayerColorMode);
		return Analysis.m_Base;
	}

	static SArtworkColorAnalysis AnalyzeArtworkBaseColor(const CImageInfo &Image)
	{
		struct SBin
		{
			float m_Weight = 0.0f;
			float m_R = 0.0f;
			float m_G = 0.0f;
			float m_B = 0.0f;
			float m_Luma = 0.0f;
			float m_Saturation = 0.0f;
		};

		if(Image.m_pData == nullptr || Image.m_Width == 0 || Image.m_Height == 0)
			return SArtworkColorAnalysis();

		constexpr int QUANT = 6;
		std::array<SBin, QUANT * QUANT * QUANT> aBins{};
		float TotalWeight = 0.0f;
		float AvgR = 0.0f;
		float AvgG = 0.0f;
		float AvgB = 0.0f;
		float AvgLuma = 0.0f;
		float AvgSaturation = 0.0f;

		const size_t SampleBudget = 4096;
		const size_t PixelCount = Image.m_Width * Image.m_Height;
		const size_t Step = std::max<size_t>(1, (size_t)std::sqrt((double)std::max<size_t>(1, PixelCount / SampleBudget)));

		for(size_t y = 0; y < Image.m_Height; y += Step)
		{
			for(size_t x = 0; x < Image.m_Width; x += Step)
			{
				ColorRGBA Pixel = Image.PixelColor(x, y);
				if(Pixel.a < 0.08f)
					continue;

				const float Value = std::max(Pixel.r, std::max(Pixel.g, Pixel.b));
				const float Saturation = ColorSaturation(Pixel);
				const float Luma = RelativeLuminance(Pixel);
				float Weight = Pixel.a;
				Weight *= 0.55f + 0.45f * std::clamp(Value, 0.0f, 0.95f);
				Weight *= 0.82f + 0.38f * Saturation;
				if(Value > 0.96f && Saturation < 0.08f)
					Weight *= 0.08f;
				if(Value < 0.05f && Saturation > 0.25f)
					Weight *= 0.45f;
				if(Saturation < 0.06f && Luma > 0.78f)
					Weight *= 0.14f;
				if(Weight <= 0.0f)
					continue;

				const int R = std::clamp(round_to_int(Pixel.r * (QUANT - 1)), 0, QUANT - 1);
				const int G = std::clamp(round_to_int(Pixel.g * (QUANT - 1)), 0, QUANT - 1);
				const int B = std::clamp(round_to_int(Pixel.b * (QUANT - 1)), 0, QUANT - 1);
				SBin &Bin = aBins[(R * QUANT + G) * QUANT + B];
				Bin.m_Weight += Weight;
				Bin.m_R += Pixel.r * Weight;
				Bin.m_G += Pixel.g * Weight;
				Bin.m_B += Pixel.b * Weight;
				Bin.m_Luma += Luma * Weight;
				Bin.m_Saturation += Saturation * Weight;

				TotalWeight += Weight;
				AvgR += Pixel.r * Weight;
				AvgG += Pixel.g * Weight;
				AvgB += Pixel.b * Weight;
				AvgLuma += Luma * Weight;
				AvgSaturation += Saturation * Weight;
			}
		}

		if(TotalWeight <= 0.0f)
			return SArtworkColorAnalysis();

		const SBin *pBestBin = nullptr;
		float BestScore = -1.0f;
		const SBin *pBestVividBin = nullptr;
		float BestVividScore = -1.0f;
		for(const SBin &Bin : aBins)
		{
			if(Bin.m_Weight <= 0.0f)
				continue;
			const float BinLuma = Bin.m_Luma / Bin.m_Weight;
			const float BinSaturation = Bin.m_Saturation / Bin.m_Weight;
			const float BinR = Bin.m_R / Bin.m_Weight;
			const float BinG = Bin.m_G / Bin.m_Weight;
			const float BinB = Bin.m_B / Bin.m_Weight;
			const float BinValue = std::max(BinR, std::max(BinG, BinB));
			float Score = Bin.m_Weight * (0.60f + BinSaturation * 1.05f + BinValue * 0.22f + (1.0f - absolute(BinLuma - 0.30f)) * 0.20f);
			if(BinValue < 0.10f)
				Score *= 0.22f;
			else if(BinValue < 0.16f)
				Score *= 0.55f;
			if(pBestBin == nullptr || Score > BestScore)
			{
				pBestBin = &Bin;
				BestScore = Score;
			}

			if(BinSaturation >= 0.16f && BinValue >= 0.14f)
			{
				float VividScore = Bin.m_Weight * (0.26f + BinSaturation * 1.85f + BinValue * 0.72f + (1.0f - absolute(BinLuma - 0.34f)) * 0.22f);
				if(BinValue < 0.18f)
					VividScore *= std::clamp((BinValue - 0.10f) / 0.08f, 0.35f, 1.0f);
				if(pBestVividBin == nullptr || VividScore > BestVividScore)
				{
					pBestVividBin = &Bin;
					BestVividScore = VividScore;
				}
			}
		}

		SArtworkColorAnalysis Analysis;
		Analysis.m_Base = ColorRGBA(
			AvgR / TotalWeight,
			AvgG / TotalWeight,
			AvgB / TotalWeight,
			1.0f);
		Analysis.m_Luminance = AvgLuma / TotalWeight;
		Analysis.m_Saturation = AvgSaturation / TotalWeight;
		Analysis.m_Valid = true;
		float SelectedScore = BestScore;
		if(pBestVividBin != nullptr && (BestVividScore > TotalWeight * 0.018f || BestVividScore > BestScore * 0.18f))
		{
			pBestBin = pBestVividBin;
			SelectedScore = BestVividScore;
		}

		if(pBestBin != nullptr && SelectedScore > TotalWeight * 0.08f)
		{
			Analysis.m_Base = ColorRGBA(
				pBestBin->m_R / pBestBin->m_Weight,
				pBestBin->m_G / pBestBin->m_Weight,
				pBestBin->m_B / pBestBin->m_Weight,
				1.0f);
			Analysis.m_Luminance = pBestBin->m_Luma / pBestBin->m_Weight;
			Analysis.m_Saturation = pBestBin->m_Saturation / pBestBin->m_Weight;
		}

		Analysis.m_Base = ClampColor(Analysis.m_Base);
		Analysis.m_Neutral = Analysis.m_Saturation < 0.11f;
		if(Analysis.m_Neutral)
		{
			const float Tone = std::clamp(Analysis.m_Luminance, 0.06f, 0.26f);
			Analysis.m_Base = ColorRGBA(Tone, Tone, Tone, 1.0f);
		}
		return Analysis;
	}

	static CUIRect MakeMusicPlayerRect(const HudLayout::SModuleLayout &Layout, float Width, float Height, float W, float H, float FooterHeight)
	{
		// Older layouts store the top-left corner. They retain that position until
		// the first rendered frame converts it to the center of the complete player.
		const auto Rect = Layout.m_Mode == HudLayout::POSITION_MODE_CENTER ?
			AmfMusicPlayerLayoutPolicy::CenteredRect(Layout.m_X, Layout.m_Y, W, H, FooterHeight) :
			AmfMusicPlayerLayoutPolicy::AnchoredRect(Layout.m_X, Layout.m_Y, Width, Height, W, H);
		return {Rect.m_X, Rect.m_Y, Rect.m_W, Rect.m_H};
	}

	static void PositionMusicPlayerMetrics(SMusicPlayerMetrics &Metrics, const HudLayout::SModuleLayout &Layout,
		float Width, float Height, float SizeT, float FooterHeight, float SettleT = 0.0f,
		float CurtainTopY = 0.0f, bool UseCurtainTop = false)
	{
		Metrics.m_CompactRect = MakeMusicPlayerRect(Layout, Width, Height, Metrics.m_CompactW, Metrics.m_CompactH, FooterHeight);
		AmfMusicPlayerLayoutPolicy::SRect CompactRect{
			Metrics.m_CompactRect.x, Metrics.m_CompactRect.y, Metrics.m_CompactRect.w, Metrics.m_CompactRect.h};
		if(UseCurtainTop)
			CompactRect.m_Y = CurtainTopY;
		// The expanded panel opens from the compact top, then smoothly settles to
		// the saved center anchor. Collapse reverses that order to avoid a jump.
		const float ExpandedCenteredTopY = Layout.m_Mode == HudLayout::POSITION_MODE_CENTER ?
			Layout.m_Y - (Metrics.m_ExpandedH + FooterHeight) * 0.5f : Layout.m_Y;
		const auto Expanded = AmfMusicPlayerLayoutPolicy::CurtainRect(
			CompactRect, Metrics.m_ExpandedW, Metrics.m_ExpandedH, ExpandedCenteredTopY, SettleT);
		Metrics.m_ExpandedRect = {Expanded.m_X, Expanded.m_Y, Expanded.m_W, Expanded.m_H};
		const float ViewHeight = mix(Metrics.m_CompactH, Metrics.m_ExpandedH, SizeT);
		const float ViewCenteredTopY = Layout.m_Mode == HudLayout::POSITION_MODE_CENTER ?
			Layout.m_Y - (ViewHeight + FooterHeight) * 0.5f : Layout.m_Y;
		const auto View = AmfMusicPlayerLayoutPolicy::CurtainRect(CompactRect,
			mix(Metrics.m_CompactW, Metrics.m_ExpandedW, SizeT), ViewHeight, ViewCenteredTopY, SettleT);
		Metrics.m_ViewRect = {View.m_X, View.m_Y, View.m_W, View.m_H};
	}

	static float NewMusicPlayerLyricsSlotWidth(ITextRender *pTextRender, const CMusicPlayerLyrics::SFixedPair &Lines,
		float Scale, float TextScale, float WidthScale, bool MiniMode)
	{
		const float Padding = 4.0f * Scale * WidthScale;
		float Width = CMusicPlayerLyrics::LyricsTextSlotWidth(Scale, WidthScale) + 12.0f * Scale * WidthScale;
		const float FontSize = AmfMusicPlayerLayoutPolicy::AdvancedLyricsFont(Scale, TextScale, MiniMode);
		if(Lines.m_pFirst)
			Width = std::max(Width, ComputeMusicPlayerTextWidth(pTextRender, Lines.m_pFirst->m_Text, FontSize) + Padding);
		if(Lines.m_pSecond)
			Width = std::max(Width, ComputeMusicPlayerTextWidth(pTextRender, Lines.m_pSecond->m_Text, FontSize) + Padding);
		return Width;
	}

	static SMusicPlayerMetrics ComputeMusicPlayerMetricsForStyle(const HudLayout::SModuleLayout &Layout, float Width, float Height, float SizeT, float CompactTextSlotWidth, float DisplayedTextSlotWidth, bool MiniMode, bool ShowCover, float TextScale, bool NewStyle, float NewLyricsRows)
	{
		SMusicPlayerMetrics Metrics;
		Metrics.m_Scale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
		Metrics.m_WidthScale = Width / std::max(HudLayout::CANVAS_WIDTH, 0.001f);
		if(MiniMode)
		{
			const float TitleFont = 6.0f * Metrics.m_Scale * TextScale;
			const float PadX = 2.35f * Metrics.m_Scale * Metrics.m_WidthScale;
			const float PadY = 1.5f * Metrics.m_Scale;
			const float CoverGap = ShowCover ? 1.35f * Metrics.m_Scale * Metrics.m_WidthScale : 0.0f;
			const float VisualGap = 1.25f * Metrics.m_Scale * Metrics.m_WidthScale;
			const float VisualW = MusicPlayerVisualizerWidth(true, Metrics.m_Scale, Metrics.m_WidthScale, 0.0f);
			Metrics.m_CompactH = std::max(9.0f * Metrics.m_Scale, TitleFont + PadY * 2.0f);
			const float ArtSize = ShowCover ? std::max(0.0f, NewStyle ? std::min(9.0f * Metrics.m_Scale, Metrics.m_CompactH - 2.0f * Metrics.m_Scale) : Metrics.m_CompactH - 1.7f * Metrics.m_Scale) : 0.0f;
			const float DesiredWidth = PadX * 2.0f + DisplayedTextSlotWidth + VisualGap + VisualW + ArtSize + CoverGap;
			Metrics.m_CompactW = std::min(Width, std::max(18.0f * Metrics.m_Scale * Metrics.m_WidthScale, DesiredWidth));
		}
		else
		{
			Metrics.m_CompactH = 15.5f * Metrics.m_Scale;
			const float CompactArtSize = ShowCover ? std::min(Metrics.m_CompactH - 1.6f * Metrics.m_Scale, 13.0f * Metrics.m_Scale) : 0.0f;
			const float CompactVisualW = MusicPlayerVisualizerWidth(false, Metrics.m_Scale, Metrics.m_WidthScale, 0.0f);
			const float CompactOuterPad = 2.5f * Metrics.m_Scale * Metrics.m_WidthScale;
			const float CompactInnerGap = 1.15f * Metrics.m_Scale * Metrics.m_WidthScale;
			const float CompactLeftSection = ShowCover ? CompactArtSize + CompactInnerGap : 0.0f;
			Metrics.m_CompactW = CompactOuterPad * 2.0f + CompactLeftSection + DisplayedTextSlotWidth + CompactVisualW + CompactInnerGap;
		}
		if(NewStyle)
		{
			Metrics.m_CompactH = std::max(Metrics.m_CompactH,
				AmfMusicPlayerLayoutPolicy::AdvancedStackHeight(Metrics.m_Scale, TextScale, std::clamp(NewLyricsRows, 0.0f, 2.0f), MiniMode));
			Metrics.m_CompactW = std::min(Width, Metrics.m_CompactW + 4.0f * Metrics.m_Scale * Metrics.m_WidthScale);
		}

		// Mini Player's expanded geometry remains at its established height. The
		// standard Full Size layout uses the added lower space for the seek row.
		Metrics.m_ExpandedH = AmfMusicPlayerLayoutPolicy::FullSizeExpandedHeight(Metrics.m_Scale) +
			(NewStyle ? AmfMusicPlayerLayoutPolicy::AdvancedControlsOffset(Metrics.m_Scale, TextScale, std::clamp(NewLyricsRows, 0.0f, 2.0f), MiniMode) : 0.0f);
		const float ExpandedBaseW = 104.0f * Metrics.m_Scale * Metrics.m_WidthScale;
		const float ExpandedArtSize = ShowCover ? std::min(Metrics.m_ExpandedH - 1.6f * Metrics.m_Scale, 13.2f * Metrics.m_Scale + 2.2f * Metrics.m_Scale) : 0.0f;
		const float ExpandedTextLeftInset = 1.7f * Metrics.m_Scale * Metrics.m_WidthScale + ExpandedArtSize + (ShowCover ? (0.1f + 1.15f) * Metrics.m_Scale * Metrics.m_WidthScale : 0.0f);
		const float ExpandedVisualW = MusicPlayerVisualizerWidth(false, Metrics.m_Scale, Metrics.m_WidthScale, 1.0f);
		const float ExpandedTextRightInset = (1.95f + 1.15f) * Metrics.m_Scale * Metrics.m_WidthScale + ExpandedVisualW;
		Metrics.m_ExpandedW = AmfMusicPlayerLayoutPolicy::ExpandedPanelWidth(ExpandedBaseW, DisplayedTextSlotWidth,
			ExpandedTextLeftInset, ExpandedTextRightInset, NewStyle ? 4.0f * Metrics.m_Scale * Metrics.m_WidthScale : 0.0f);
		if(MiniMode)
			Metrics.m_ExpandedW = std::min(Width, std::max(Metrics.m_CompactW, Metrics.m_ExpandedW));
		PositionMusicPlayerMetrics(Metrics, Layout, Width, Height, SizeT, 0.0f);
		Metrics.m_Rounding = NewStyle ? std::min(3.5f * Metrics.m_Scale, Metrics.m_ViewRect.h * 0.18f) : std::min(5.0f * Metrics.m_Scale, Metrics.m_ViewRect.h * 0.24f);
		return Metrics;
	}

	static SMusicPlayerMetrics ComputeMusicPlayerMetrics(const HudLayout::SModuleLayout &Layout, float Width, float Height, float SizeT,
		float CompactTextSlotWidth, float DisplayedTextSlotWidth, bool MiniMode, bool ShowCover, float TextScale,
		bool NewStyle = false, float NewLyricsRows = 0.0f, float StyleT = -1.0f, float FooterHeight = 0.0f, float SettleT = 0.0f,
		float CurtainTopY = 0.0f, bool UseCurtainTop = false)
	{
		StyleT = StyleT < 0.0f ? (NewStyle ? 1.0f : 0.0f) : std::clamp(StyleT, 0.0f, 1.0f);
		SMusicPlayerMetrics Metrics = ComputeMusicPlayerMetricsForStyle(Layout, Width, Height, SizeT, CompactTextSlotWidth,
			DisplayedTextSlotWidth, MiniMode, ShowCover, TextScale, StyleT >= 0.5f, NewLyricsRows);
		if(StyleT > 0.0f && StyleT < 1.0f)
		{
			const SMusicPlayerMetrics Classic = ComputeMusicPlayerMetricsForStyle(Layout, Width, Height, SizeT, CompactTextSlotWidth,
				DisplayedTextSlotWidth, MiniMode, ShowCover, TextScale, false, NewLyricsRows);
			const SMusicPlayerMetrics Advanced = ComputeMusicPlayerMetricsForStyle(Layout, Width, Height, SizeT, CompactTextSlotWidth,
				DisplayedTextSlotWidth, MiniMode, ShowCover, TextScale, true, NewLyricsRows);
			Metrics.m_CompactW = mix(Classic.m_CompactW, Advanced.m_CompactW, StyleT);
			Metrics.m_CompactH = mix(Classic.m_CompactH, Advanced.m_CompactH, StyleT);
			Metrics.m_ExpandedW = mix(Classic.m_ExpandedW, Advanced.m_ExpandedW, StyleT);
			Metrics.m_ExpandedH = mix(Classic.m_ExpandedH, Advanced.m_ExpandedH, StyleT);
			Metrics.m_Rounding = mix(Classic.m_Rounding, Advanced.m_Rounding, StyleT);
		}
		PositionMusicPlayerMetrics(Metrics, Layout, Width, Height, SizeT, FooterHeight, SettleT, CurtainTopY, UseCurtainTop);
		return Metrics;
	}

	static bool IsPointInsideRect(const CUIRect &Rect, vec2 Pos, float Margin = 0.0f)
	{
		return Pos.x >= Rect.x - Margin && Pos.x <= Rect.x + Rect.w + Margin &&
		       Pos.y >= Rect.y - Margin && Pos.y <= Rect.y + Rect.h + Margin;
	}

	static bool RectsOverlap(const CUIRect &A, const CUIRect &B, float Padding = 0.0f)
	{
		return A.x - Padding < B.x + B.w &&
		       A.x + A.w + Padding > B.x &&
		       A.y - Padding < B.y + B.h &&
		       A.y + A.h + Padding > B.y;
	}

	static float RoundedArtInset(float LocalX, float W, float Radius)
	{
		if(Radius <= 0.0f || W <= 0.0f)
			return 0.0f;

		if(LocalX < Radius)
		{
			const float DeltaX = Radius - LocalX;
			return Radius - sqrtf(std::max(0.0f, Radius * Radius - DeltaX * DeltaX));
		}
		if(LocalX > W - Radius)
		{
			const float DeltaX = LocalX - (W - Radius);
			return Radius - sqrtf(std::max(0.0f, Radius * Radius - DeltaX * DeltaX));
		}
		return 0.0f;
	}

	struct SArtCropProfile
	{
		float m_Left = 0.06f;
		float m_Right = 0.06f;
		float m_Top = 0.06f;
		float m_Bottom = 0.06f;
	};

	static SArtCropProfile MusicArtCropProfile(std::string_view ServiceId)
	{
		SArtCropProfile Profile;
		if(BestClientVisualizer::MediaSourceContainsI(ServiceId, "spotify"))
		{
			// Spotify overlays a branded strip/logo near the bottom edge on some covers.
			// Bias the crop downward so the artwork fills the frame and the branding stays outside.
			Profile.m_Left = 0.10f;
			Profile.m_Right = 0.10f;
			Profile.m_Top = 0.08f;
			Profile.m_Bottom = 0.20f;
		}
		return Profile;
	}

	static void DrawRoundedTexture(IGraphics *pGraphics, IGraphics::CTextureHandle Texture, const CUIRect &Rect, float Rounding, int TextureWidth, int TextureHeight, const SArtCropProfile &CropProfile, float Opacity)
	{
		if(pGraphics == nullptr || !Texture.IsValid() || Rect.w <= 0.0f || Rect.h <= 0.0f)
			return;

		const float Radius = std::min(std::min(Rounding, std::min(Rect.w, Rect.h) * 0.5f), 64.0f);
		constexpr int NumSlices = 32;
		float U0 = 0.0f;
		float U1 = 1.0f;
		float V0 = 0.0f;
		float V1 = 1.0f;
		if(TextureWidth > 0 && TextureHeight > 0)
		{
			const float TextureAspect = TextureWidth / (float)TextureHeight;
			const float RectAspect = Rect.w / std::max(Rect.h, 0.001f);
			if(TextureAspect > RectAspect)
			{
				const float Visible = RectAspect / TextureAspect;
				const float Crop = (1.0f - Visible) * 0.5f;
				U0 = Crop;
				U1 = 1.0f - Crop;
			}
			else if(TextureAspect < RectAspect)
			{
				const float Visible = TextureAspect / RectAspect;
				const float Crop = (1.0f - Visible) * 0.5f;
				V0 = Crop;
				V1 = 1.0f - Crop;
			}
		}
		const float OriginalU0 = U0;
		const float OriginalU1 = U1;
		const float OriginalV0 = V0;
		const float OriginalV1 = V1;
		U0 = mix(OriginalU0, OriginalU1, std::clamp(CropProfile.m_Left, 0.0f, 0.45f));
		U1 = mix(OriginalU1, OriginalU0, std::clamp(CropProfile.m_Right, 0.0f, 0.45f));
		V0 = mix(OriginalV0, OriginalV1, std::clamp(CropProfile.m_Top, 0.0f, 0.45f));
		V1 = mix(OriginalV1, OriginalV0, std::clamp(CropProfile.m_Bottom, 0.0f, 0.45f));

		pGraphics->TextureSet(Texture);
		pGraphics->QuadsBegin();
		pGraphics->SetColor(1.0f, 1.0f, 1.0f, Opacity);
		for(int i = 0; i < NumSlices; ++i)
		{
			const float SliceT0 = i / (float)NumSlices;
			const float SliceT1 = (i + 1) / (float)NumSlices;
			const float SliceU0 = mix(U0, U1, SliceT0);
			const float SliceU1 = mix(U0, U1, SliceT1);
			const float LocalX0 = Rect.w * SliceT0;
			const float LocalX1 = Rect.w * SliceT1;
			const float Inset0 = RoundedArtInset(LocalX0, Rect.w, Radius);
			const float Inset1 = RoundedArtInset(LocalX1, Rect.w, Radius);
			const float RenderX0 = Rect.x + LocalX0;
			const float RenderX1 = Rect.x + LocalX1;

			const vec2 TopLeft(RenderX0, Rect.y + Inset0);
			const vec2 TopRight(RenderX1, Rect.y + Inset1);
			const vec2 BottomLeft(RenderX0, Rect.y + Rect.h - Inset0);
			const vec2 BottomRight(RenderX1, Rect.y + Rect.h - Inset1);

			const float RenderV0Top = std::clamp((TopLeft.y - Rect.y) / std::max(Rect.h, 0.001f), 0.0f, 1.0f);
			const float RenderV1Top = std::clamp((TopRight.y - Rect.y) / std::max(Rect.h, 0.001f), 0.0f, 1.0f);
			const float RenderV0Bottom = std::clamp((BottomLeft.y - Rect.y) / std::max(Rect.h, 0.001f), 0.0f, 1.0f);
			const float RenderV1Bottom = std::clamp((BottomRight.y - Rect.y) / std::max(Rect.h, 0.001f), 0.0f, 1.0f);
			const float SliceV0Top = mix(V0, V1, RenderV0Top);
			const float SliceV1Top = mix(V0, V1, RenderV1Top);
			const float SliceV0Bottom = mix(V0, V1, RenderV0Bottom);
			const float SliceV1Bottom = mix(V0, V1, RenderV1Bottom);

			pGraphics->QuadsSetSubsetFree(SliceU0, SliceV0Top, SliceU1, SliceV1Top, SliceU0, SliceV0Bottom, SliceU1, SliceV1Bottom);
			const IGraphics::CFreeformItem Item(TopLeft, TopRight, BottomLeft, BottomRight);
			pGraphics->QuadsDrawFreeform(&Item, 1);
		}
		pGraphics->QuadsEnd();
		pGraphics->TextureClear();
	}

	// Reuse the exact Font Awesome music glyph and color used by the Audio asset
	// organizer. It is a renderer glyph, so the no-media fallback requires no
	// texture allocation, upload, or filesystem access.
	static void DrawNoMediaNote(CUi *pUi, ITextRender *pTextRender, const CUIRect &Rect, float Opacity)
	{
		if(pUi == nullptr || pTextRender == nullptr || Rect.w <= 0.0f || Rect.h <= 0.0f)
			return;

		const float FontSize = std::min(Rect.w, Rect.h) * 0.80f;
		CUIRect NoteRect = Rect;
		// Match the Audio preview's optical correction for Font Awesome's MUSIC
		// glyph, whose visual center is slightly offset from its advance box.
		NoteRect.x += FontSize * (-12.943f / 160.0f);
		NoteRect.y += FontSize * (0.642f / 160.0f);

		pTextRender->SetFontPreset(EFontPreset::ICON_FONT);
		pTextRender->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH | ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING);
		pTextRender->TextColor(ColorRGBA(0.54f, 0.76f, 0.92f, 0.90f * Opacity));
		pUi->DoLabel(&NoteRect, FontIcon::MUSIC, FontSize, TEXTALIGN_MC);
		pTextRender->TextColor(pTextRender->DefaultTextColor());
		pTextRender->SetRenderFlags(0);
		pTextRender->SetFontPreset(EFontPreset::DEFAULT_FONT);
	}
} // namespace

class CMusicPlayerArtDecodeJob : public IJob
{
	IGraphics *m_pGraphics;
	std::vector<unsigned char> m_vData;
	char m_aContextName[512];
	SMediaDecodedFrames m_DecodedFrames;
	bool m_Success = false;

protected:
	void Run() override
	{
		if(State() == IJob::STATE_ABORTED || m_vData.empty())
			return;

		m_Success = MediaDecoder::DecodeStaticImageCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, MUSIC_ART_MAX_DIMENSION);
		if(!m_Success)
		{
			SMediaDecodeLimits Limits;
			Limits.m_MaxDimension = MUSIC_ART_MAX_DIMENSION;
			Limits.m_MaxFrames = MUSIC_ART_MAX_FRAMES;
			Limits.m_MaxTotalBytes = 12ull * 1024ull * 1024ull;
			Limits.m_MaxAnimationDurationMs = 10000;
			Limits.m_DecodeAllFrames = true;
			m_Success = MediaDecoder::DecodeImageWithFfmpegCpu(m_pGraphics, m_vData.data(), m_vData.size(), m_aContextName, m_DecodedFrames, Limits);
		}

		if(State() == IJob::STATE_ABORTED)
		{
			m_Success = false;
			m_DecodedFrames.Free();
		}
	}

public:
	CMusicPlayerArtDecodeJob(IGraphics *pGraphics, const unsigned char *pData, size_t DataSize, const char *pContextName) :
		m_pGraphics(pGraphics)
	{
		Abortable(true);
		if(pData != nullptr && DataSize > 0)
			m_vData.assign(pData, pData + DataSize);
		str_copy(m_aContextName, pContextName ? pContextName : "", sizeof(m_aContextName));
	}

	~CMusicPlayerArtDecodeJob() override = default;

	bool Success() const { return m_Success; }
	SMediaDecodedFrames &DecodedFrames() { return m_DecodedFrames; }
};

namespace
{
class CThreadedMusicPlaybackProvider final : public IMusicPlaybackProvider
{
	enum class ECommandType
	{
		SET_ENABLED,
		PREVIOUS,
		PLAY_PAUSE,
		NEXT,
		SEEK,
		SET_VOLUME,
		TOGGLE_MUTE,
	};

	struct SCommand
	{
		ECommandType m_Type = ECommandType::PREVIOUS;
		bool m_Enabled = false;
		int64_t m_PositionMs = 0;
		uint64_t m_Generation = 0;
		AmfMusicPlayerControls::SSeekContext m_SeekContext;
		float m_Volume = 0.0f;
	};

	std::thread m_Thread;
	std::mutex m_Mutex;
	std::condition_variable m_Cv;
	bool m_Shutdown = false;
	std::vector<SCommand> m_vCommands;

	mutable std::mutex m_SnapshotMutex;
	SNowPlayingSnapshot m_LatestSnapshot;
	bool m_LastPollValid = false;
	bool m_AuthoritativeEmpty = false;

	static std::unique_ptr<IMusicPlaybackProvider> CreatePlatformProvider()
	{
#if defined(CONF_PLATFORM_LINUX)
#if BC_MUSICPLAYER_HAS_DBUS
		return std::make_unique<CLinuxNowPlayingProvider>();
#else
		return std::make_unique<CNullNowPlayingProvider>();
#endif
#elif defined(CONF_FAMILY_WINDOWS) && BC_MUSICPLAYER_HAS_WINRT
		return std::make_unique<CWindowsNowPlayingProvider>();
#elif defined(CONF_PLATFORM_ANDROID)
		return std::make_unique<CAndroidLocalMusicProvider>();
#else
		return std::make_unique<CNullNowPlayingProvider>();
#endif
	}

	void SendCommand(SCommand Command)
	{
		{
			std::lock_guard<std::mutex> Lock(m_Mutex);
			if(m_Shutdown)
				return;
			m_vCommands.push_back(std::move(Command));
		}
		m_Cv.notify_one();
	}

	void ThreadMain()
	{
		std::unique_ptr<IMusicPlaybackProvider> pProvider;
		bool Enabled = false;
		auto NextProviderCreate = std::chrono::steady_clock::now();
		while(true)
		{
			std::vector<SCommand> vCommands;
			{
				std::unique_lock<std::mutex> Lock(m_Mutex);
				m_Cv.wait_for(Lock, std::chrono::milliseconds(125), [&]() { return m_Shutdown || !m_vCommands.empty(); });
				if(m_Shutdown)
					break;
				vCommands.swap(m_vCommands);
			}

			for(const SCommand &Command : vCommands)
			{
				try
				{
					if(Command.m_Type == ECommandType::SET_ENABLED)
					{
						Enabled = Command.m_Enabled;
						if(!Enabled)
						{
							if(pProvider)
							{
								try
								{
									pProvider->SetEnabled(false);
								}
								catch(...)
								{
								}
							}
							pProvider.reset();
							std::lock_guard<std::mutex> SnapshotLock(m_SnapshotMutex);
							m_LatestSnapshot = SNowPlayingSnapshot();
							m_LastPollValid = false;
							m_AuthoritativeEmpty = false;
							continue;
						}
						if(!pProvider)
						{
							try
							{
								pProvider = CreatePlatformProvider();
							}
							catch(...)
							{
								pProvider.reset();
							}
						}
						if(pProvider)
						{
							try
							{
								pProvider->SetEnabled(true);
							}
							catch(...)
							{
								pProvider.reset();
							}
						}
						NextProviderCreate = std::chrono::steady_clock::now() + std::chrono::seconds(2);
						continue;
					}
					if(!pProvider)
						continue;

					switch(Command.m_Type)
					{
					case ECommandType::SET_ENABLED: break;
					case ECommandType::PREVIOUS: pProvider->Previous(); break;
					case ECommandType::PLAY_PAUSE: pProvider->PlayPause(); break;
					case ECommandType::NEXT: pProvider->Next(); break;
					case ECommandType::SEEK: pProvider->Seek(Command.m_PositionMs, Command.m_Generation, Command.m_SeekContext); break;
					case ECommandType::SET_VOLUME: pProvider->SetSourceVolume(Command.m_Volume, Command.m_Generation); break;
					case ECommandType::TOGGLE_MUTE: pProvider->ToggleSourceMute(Command.m_Generation); break;
					}
				}
				catch(...)
				{
					// Provider failures must not terminate the client or its polling thread.
				}
			}

			if(!Enabled)
				continue;
			if(!pProvider && std::chrono::steady_clock::now() >= NextProviderCreate)
			{
				try
				{
					pProvider = CreatePlatformProvider();
					if(pProvider)
						pProvider->SetEnabled(true);
				}
				catch(...)
				{
					pProvider.reset();
				}
				NextProviderCreate = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			}
			if(!pProvider)
				continue;

			SNowPlayingSnapshot Snapshot;
			bool Valid = false;
			bool AuthoritativeEmpty = false;
			try
			{
				Valid = pProvider->Poll(Snapshot);
				if(!Valid)
					AuthoritativeEmpty = pProvider->ConsumeAuthoritativeEmpty();
			}
			catch(...)
			{
				Snapshot = SNowPlayingSnapshot();
				pProvider.reset();
				NextProviderCreate = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			}

			std::lock_guard<std::mutex> SnapshotLock(m_SnapshotMutex);
			m_LastPollValid = Valid;
			if(Valid)
			{
				m_LatestSnapshot = std::move(Snapshot);
				m_AuthoritativeEmpty = false;
			}
			else if(AuthoritativeEmpty)
				m_AuthoritativeEmpty = true;
		}
		pProvider.reset();
	}

public:
	CThreadedMusicPlaybackProvider() :
		m_Thread([this]() { ThreadMain(); })
	{
	}

	~CThreadedMusicPlaybackProvider() override
	{
		{
			std::lock_guard<std::mutex> Lock(m_Mutex);
			m_Shutdown = true;
		}
		m_Cv.notify_all();
		if(m_Thread.joinable())
			m_Thread.join();
	}

	void SetEnabled(bool Enabled) override
	{
		SCommand Command;
		Command.m_Type = ECommandType::SET_ENABLED;
		Command.m_Enabled = Enabled;
		SendCommand(std::move(Command));
	}

	bool Poll(SNowPlayingSnapshot &Out) override
	{
		std::lock_guard<std::mutex> Lock(m_SnapshotMutex);
		Out = m_LatestSnapshot;
		return m_LastPollValid;
	}

	bool ConsumeAuthoritativeEmpty() override
	{
		std::lock_guard<std::mutex> Lock(m_SnapshotMutex);
		const bool Result = m_AuthoritativeEmpty;
		m_AuthoritativeEmpty = false;
		return Result;
	}

	void Previous() override { SendCommand({ECommandType::PREVIOUS}); }
	void PlayPause() override { SendCommand({ECommandType::PLAY_PAUSE}); }
	void Next() override { SendCommand({ECommandType::NEXT}); }

	void Seek(int64_t PositionMs, uint64_t Generation, const AmfMusicPlayerControls::SSeekContext &Context) override
	{
		SCommand Command;
		Command.m_Type = ECommandType::SEEK;
		Command.m_PositionMs = PositionMs;
		Command.m_Generation = Generation;
		Command.m_SeekContext = Context;
		SendCommand(std::move(Command));
	}

	void SetSourceVolume(float Volume, uint64_t Generation) override
	{
		SCommand Command;
		Command.m_Type = ECommandType::SET_VOLUME;
		Command.m_Volume = Volume;
		Command.m_Generation = Generation;
		SendCommand(std::move(Command));
	}

	void ToggleSourceMute(uint64_t Generation) override
	{
		SCommand Command;
		Command.m_Type = ECommandType::TOGGLE_MUTE;
		Command.m_Generation = Generation;
		SendCommand(std::move(Command));
	}
};
} // namespace

class CMusicPlayer::CImpl
{
public:
	static constexpr int VISUALIZER_BARS = MUSIC_PLAYER_MAX_VISUALIZER_BARS;

	std::unique_ptr<IMusicPlaybackProvider> m_pProvider;
	std::unique_ptr<BestClientVisualizer::CRealtimeMusicVisualizer> m_pVisualizer;
	SNowPlayingSnapshot m_Snapshot;
	BestClientVisualizer::SVisualizerFrame m_VisualizerData;
	int64_t m_LastSnapshotTick = 0;
	int64_t m_LastPollTick = 0;
	int64_t m_LastVisualizerPollTick = 0;
	bool m_ProviderEnabled = false;
	int64_t m_NextProviderCreateTick = 0;
	float m_ExpandAnim = 0.0f;
	float m_ExpandSettledAnim = 0.0f;
	float m_CurtainTopY = 0.0f;
	bool m_CurtainTopInitialized = false;
	bool m_ExpandTargetOpen = false;
	float m_HoverAnim = 0.0f;
	float m_HudVisibility = 0.0f;
	bool m_HudVisibleTarget = false;
	float m_VisualPositionMs = 0.0f;
	bool m_SeekDragging = false;
	int64_t m_SeekDragPositionMs = 0;
	uint64_t m_SeekGeneration = 0;
	std::string m_SeekTrackKey;
	bool m_SoundCloudSeekPending = false;
	int64_t m_SoundCloudSeekPendingSinceTick = 0;
	int64_t m_SoundCloudSeekPendingPreviousPositionMs = 0;
	uint64_t m_SoundCloudSeekPendingGeneration = 0;
	uint64_t m_SoundCloudSeekPendingSyncEpoch = 0;
	bool m_SoundCloudSeekPendingWasPlaying = false;
	std::string m_SoundCloudSeekPendingTrackKey;
	bool m_SourceVolumeDragging = false;
	float m_SourceVolumeDragValue = 1.0f;
	int64_t m_SourceVolumePendingUntil = 0;
	int m_SourceVolumeLastDispatchedPercent = -1;
	uint64_t m_SourceVolumeGeneration = 0;
	std::string m_SourceVolumeServiceId;
	std::string m_VisualTrackKey;
	std::string m_PlaybackTrackKey;
	int64_t m_PlaybackAnchorPositionMs = 0;
	int64_t m_PlaybackAnchorTick = 0;
	int64_t m_LastProviderPositionMs = 0;
	bool m_PlaybackPositionConfirmed = false;
	bool m_SoundCloudPositionUnknown = false;
	int64_t m_LastRawSnapshotPositionMs = -1;
	int64_t m_LastTimelineUpdatedTicks = 0;
	uint64_t m_LastSoundCloudUiaRequestId = 0;
	EMusicPlaybackState m_PlaybackAnchorState = EMusicPlaybackState::STOPPED;
	AmfMusicPlayerControls::SPlaybackPausePrediction m_PausePrediction;
		std::string m_LastArtKey;
		int64_t m_ArtRetryAtTicks = 0;
		unsigned m_ArtRetryCount = 0;
		std::string m_LoadedArtTrackKey;
	std::shared_ptr<CHttpRequest> m_pArtRequest;
	std::shared_ptr<CMusicPlayerArtDecodeJob> m_pArtDecodeJob;
	std::optional<SMediaDecodedFrames> m_OptArtDecodedFrames;
	int m_ArtUploadIndex = 0;
	std::vector<SMediaFrame> m_vArtFrames;
	bool m_ArtAnimated = false;
	int m_ArtWidth = 0;
	int m_ArtHeight = 0;
	int64_t m_ArtAnimationStart = 0;
	std::unique_ptr<CVisualizerLevelThread> m_pLevelThread;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_MiniTextSlotWidthAnim;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_CompactTextSlotWidthAnim;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_LyricsRowsAnim;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_StyleAnim;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_LyricsTimerWidthAnim;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_LyricsTimerHeightAnim;
	AmfMusicPlayerLayoutPolicy::SAnimatedScalar m_LyricsTimerFollowTextAnim;
	CMusicPlayerLyrics m_Lyrics;
	CMusicPlayer::SHudReservation m_HudReservation;
	CUIRect m_HudViewRect;
	CUIRect m_RenderedViewRect;
	bool m_HasRenderedViewRect = false;
	CUIRect m_RenderedLyricsTimerTabRect;
	bool m_HasRenderedLyricsTimerTabRect = false;
#if defined(CONF_PLATFORM_ANDROID)
	enum class ETouchGesture
	{
		NONE,
		OPEN_PLAYER,
		PLAYER_CONTROLS,
	};
	std::vector<IInput::CTouchFinger> m_vObservedTouchFingers;
	std::optional<IInput::CTouchFinger> m_TouchGestureFinger;
	AmfMusicPlayerControls::STouchHoldState m_TouchHoldState;
	ETouchGesture m_TouchGesture = ETouchGesture::NONE;
	CUIRect m_TouchGestureStartRect;
	vec2 m_TouchCursorHudPos{};
	bool m_TouchExpanded = false;
	bool m_TouchCursorAvailable = false;
	bool m_TouchMousePressed = false;
	bool m_TouchMouseDown = false;

	void ResetTouchState()
	{
		m_vObservedTouchFingers.clear();
		m_TouchGestureFinger.reset();
		m_TouchHoldState = AmfMusicPlayerControls::STouchHoldState{};
		m_TouchGesture = ETouchGesture::NONE;
		m_TouchGestureStartRect = CUIRect();
		m_TouchCursorHudPos = vec2(0.0f, 0.0f);
		m_TouchExpanded = false;
		m_TouchCursorAvailable = false;
		m_TouchMousePressed = false;
		m_TouchMouseDown = false;
	}
#endif
	SMusicPlayerPalette m_Palette = DefaultMusicPlayerPalette();
	ColorRGBA m_Accent = DefaultMusicPlayerAccent();
	SArtworkColorAnalysis m_LastArtAnalysis;
	ColorRGBA m_CoverTint = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
	std::array<ColorRGBA, COVER_BAR_TINT_CELLS> m_aCoverBarTint{};
	std::array<ColorRGBA, COVER_BAR_TINT_CELLS> m_aVisualizerBarColors{};
	int m_CoverTintBarCount = 0;
	bool m_HasCoverTint = false;
	bool m_HasCoverBarTint = false;
	bool m_VisualizerBarColorsInitialized = false;
	int m_LastAppliedColorMode = -1;
	unsigned m_LastAppliedStaticColor = 0;
	bool m_DebugLastProviderValid = false;
	std::string m_DebugLastProviderTrackKey;
	EMusicPlaybackState m_DebugLastProviderPlaybackState = EMusicPlaybackState::STOPPED;
	int64_t m_DebugLastTimelineStartMs = 0;
	int64_t m_DebugLastTimelineEndMs = 0;
	int64_t m_DebugLastMinSeekMs = 0;
	int64_t m_DebugLastMaxSeekMs = 0;
	int64_t m_DebugLastDurationMs = 0;
	bool m_DebugLastPlaybackPositionEnabled = false;
	bool m_DebugLastCanSeek = false;
	int64_t m_DebugNextTimelineSampleTick = 0;
	int64_t m_DebugNextProviderFailureTick = 0;
	BestClientVisualizer::EVisualizerBackendStatus m_DebugLastVisualizerBackendStatus = BestClientVisualizer::EVisualizerBackendStatus::FALLBACK;
	bool m_DebugLastVisualizerSignal = false;
	int64_t m_DebugNextVisualizerVerboseTick = 0;
	std::string m_DebugLastRenderPath;
	int64_t m_DebugNextRenderVerboseTick = 0;

	CImpl()
	{
		m_aCoverBarTint.fill(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
		m_aVisualizerBarColors.fill(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
		m_VisualizerData.m_IsPassiveFallback = true;
		m_VisualizerData.m_BackendStatus = BestClientVisualizer::EVisualizerBackendStatus::FALLBACK;
	}

	void SetVisualizerPipelineEnabled(bool Enabled)
	{
		if(Enabled)
		{
			if(!m_pVisualizer)
				m_pVisualizer = std::make_unique<BestClientVisualizer::CRealtimeMusicVisualizer>();
			if(!m_pVisualizer->IsEnabled())
				m_pVisualizer->SetEnabled(true);
			if(m_pVisualizer->IsEnabled() && !m_pLevelThread)
				m_pLevelThread = std::make_unique<CVisualizerLevelThread>();
			return;
		}

		const bool WasEnabled = m_pLevelThread != nullptr || (m_pVisualizer && m_pVisualizer->IsEnabled());
		if(!WasEnabled)
			return;

		// Stop capture first. The level worker only receives owned value snapshots,
		// so it can be joined after the source without retaining source memory.
		if(m_pVisualizer)
			m_pVisualizer->SetEnabled(false);
		if(m_pLevelThread)
		{
			m_pLevelThread->Stop();
			m_pLevelThread.reset();
		}
		m_VisualizerData = BestClientVisualizer::SVisualizerFrame();
		m_VisualizerData.m_IsPassiveFallback = true;
		m_VisualizerData.m_BackendStatus = BestClientVisualizer::EVisualizerBackendStatus::FALLBACK;
		if(m_Snapshot.m_Valid)
		{
			m_Snapshot.m_HasVisualizer = false;
			m_Snapshot.m_Visualizer = BestClientVisualizer::SVisualizerFrame();
		}
		m_LastVisualizerPollTick = 0;
	}

	void ResetHudState()
	{
		m_ExpandAnim = 0.0f;
		m_ExpandSettledAnim = 0.0f;
		m_CurtainTopY = 0.0f;
		m_CurtainTopInitialized = false;
		m_ExpandTargetOpen = false;
		m_HoverAnim = 0.0f;
		m_HasRenderedViewRect = false;
		m_HasRenderedLyricsTimerTabRect = false;
#if defined(CONF_PLATFORM_ANDROID)
		ResetTouchState();
#endif
		m_VisualPositionMs = 0.0f;
		m_VisualTrackKey.clear();
		if(m_pLevelThread)
			m_pLevelThread->Reset();
		m_MiniTextSlotWidthAnim = {};
		m_CompactTextSlotWidthAnim = {};
		m_LyricsRowsAnim = {};
		m_StyleAnim = {};
		m_LyricsTimerWidthAnim = {};
		m_LyricsTimerHeightAnim = {};
		m_LyricsTimerFollowTextAnim = {};
		m_Lyrics.ClearActiveTrack();
		m_HudReservation = CMusicPlayer::SHudReservation();
		m_HudViewRect = CUIRect();
		m_DebugLastRenderPath.clear();
		m_DebugNextRenderVerboseTick = 0;
	}

	void UpdateHudVisibility(CMusicPlayer *pOwner, bool Visible)
	{
		m_HudVisibleTarget = Visible;
		if(g_Config.m_AmfSmoothHud)
		{
			// Match the established Smooth HUD curve without allowing one long
			// frame to skip the Music Player's visibility transition.
			const float Duration = std::max(g_Config.m_AmfAnimDuration, 60) / 1000.0f;
			m_HudVisibility = SmoothApproach(
				m_HudVisibility,
				Visible ? 1.0f : 0.0f,
				std::min(pOwner->Client()->RenderFrameTime(), 0.035f),
				4.6f / Duration);
		}
		else
			m_HudVisibility = Visible ? 1.0f : 0.0f;
		if(m_HudVisibility < 0.002f)
			m_HudVisibility = 0.0f;
		else if(m_HudVisibility > 0.998f)
			m_HudVisibility = 1.0f;
	}

	void ResetPlaybackAnchor()
	{
		m_PlaybackTrackKey.clear();
		m_PlaybackAnchorPositionMs = 0;
		m_PlaybackAnchorTick = 0;
		m_LastProviderPositionMs = 0;
		m_PlaybackPositionConfirmed = false;
		m_SoundCloudPositionUnknown = false;
		m_LastRawSnapshotPositionMs = -1;
		m_LastTimelineUpdatedTicks = 0;
		m_LastSoundCloudUiaRequestId = 0;
		m_SoundCloudSeekPending = false;
		m_SoundCloudSeekPendingSinceTick = 0;
		m_SoundCloudSeekPendingPreviousPositionMs = 0;
		m_SoundCloudSeekPendingGeneration = 0;
		m_SoundCloudSeekPendingSyncEpoch = 0;
		m_SoundCloudSeekPendingWasPlaying = false;
		m_SoundCloudSeekPendingTrackKey.clear();
		m_PlaybackAnchorState = EMusicPlaybackState::STOPPED;
		m_PausePrediction = {};
		m_VisualTrackKey.clear();
		m_VisualPositionMs = 0.0f;
	}

	void DebugLogProviderSnapshot(const SNowPlayingSnapshot &Snapshot)
	{
		if(!MusicPlayerDebugEnabled(1))
			return;

		const std::string TrackKey = Snapshot.m_Valid ?
			BuildSnapshotTrackKey(Snapshot) + "|source-app-id=" + Snapshot.m_SourceAppUserModelId + "|" + Snapshot.m_Art.m_Key + "|art-type=" + std::to_string((int)Snapshot.m_Art.m_Type) + "|thumbnail-state=" + std::to_string((int)Snapshot.m_Art.m_ThumbnailReadState) + "|art-mime=" + Snapshot.m_Art.m_MimeType + "|art-bytes=" + std::to_string(Snapshot.m_Art.ByteSize()) :
			std::string();
		const bool TimelineChanged = Snapshot.m_TimelineStartMs != m_DebugLastTimelineStartMs ||
			Snapshot.m_TimelineEndMs != m_DebugLastTimelineEndMs ||
			Snapshot.m_MinSeekMs != m_DebugLastMinSeekMs || Snapshot.m_MaxSeekMs != m_DebugLastMaxSeekMs ||
			Snapshot.m_DurationMs != m_DebugLastDurationMs ||
			Snapshot.m_IsPlaybackPositionEnabled != m_DebugLastPlaybackPositionEnabled ||
			Snapshot.m_CanSeek != m_DebugLastCanSeek;
		const int64_t Now = time_get();
		const bool PeriodicTimelineSample = Snapshot.m_Valid && MusicPlayerDebugEnabled(2) &&
			(m_DebugNextTimelineSampleTick == 0 || Now >= m_DebugNextTimelineSampleTick);
		const bool Changed =
			Snapshot.m_Valid != m_DebugLastProviderValid ||
			(Snapshot.m_Valid && (TrackKey != m_DebugLastProviderTrackKey || Snapshot.m_PlaybackState != m_DebugLastProviderPlaybackState || TimelineChanged));
		if(Changed || PeriodicTimelineSample)
		{
			if(Snapshot.m_Valid)
			{
				MusicPlayerDebugLog(1, "provider", "selected session: service='%s' source_app_id='%s' title='%s' artist='%s' state=%s visualizer=%d art_type=%d art_bytes=%zu thumbnail_state=%d art_mime='%s'",
					Snapshot.m_ServiceId.c_str(), Snapshot.m_SourceAppUserModelId.c_str(), Snapshot.m_Title.c_str(), Snapshot.m_Artist.c_str(),
					MusicPlaybackStateName(Snapshot.m_PlaybackState), Snapshot.m_HasVisualizer ? 1 : 0,
					(int)Snapshot.m_Art.m_Type, Snapshot.m_Art.ByteSize(), (int)Snapshot.m_Art.m_ThumbnailReadState, Snapshot.m_Art.m_MimeType.c_str());
				MusicPlayerDebugLog(1, "provider", "timeline: start_ms=%lld end_ms=%lld duration_ms=%lld position_ms=%lld min_seek_ms=%lld max_seek_ms=%lld playback_position_enabled=%d can_seek=%d timeline_age_ms=%lld updated_ticks=%lld",
					(long long)Snapshot.m_TimelineStartMs, (long long)Snapshot.m_TimelineEndMs,
					(long long)Snapshot.m_DurationMs, (long long)Snapshot.m_PositionMs,
					(long long)Snapshot.m_MinSeekMs, (long long)Snapshot.m_MaxSeekMs,
					Snapshot.m_IsPlaybackPositionEnabled ? 1 : 0, Snapshot.m_CanSeek ? 1 : 0,
					(long long)Snapshot.m_TimelineAgeMs, (long long)Snapshot.m_TimelineUpdatedTicks);
			}
			else
			{
				MusicPlayerDebugLog(1, "provider", "snapshot invalid");
			}
		}
		m_DebugLastProviderValid = Snapshot.m_Valid;
		m_DebugLastProviderTrackKey = TrackKey;
		m_DebugLastProviderPlaybackState = Snapshot.m_PlaybackState;
		m_DebugLastTimelineStartMs = Snapshot.m_TimelineStartMs;
		m_DebugLastTimelineEndMs = Snapshot.m_TimelineEndMs;
		m_DebugLastMinSeekMs = Snapshot.m_MinSeekMs;
		m_DebugLastMaxSeekMs = Snapshot.m_MaxSeekMs;
		m_DebugLastDurationMs = Snapshot.m_DurationMs;
		m_DebugLastPlaybackPositionEnabled = Snapshot.m_IsPlaybackPositionEnabled;
		m_DebugLastCanSeek = Snapshot.m_CanSeek;
		if(PeriodicTimelineSample)
			m_DebugNextTimelineSampleTick = Now + time_freq();
	}

	void DebugLogProviderPollFailure(bool UsedGrace)
	{
		if(!MusicPlayerDebugEnabled(1))
			return;
		const int64_t Now = time_get();
		if(Now < m_DebugNextProviderFailureTick)
			return;
		m_DebugNextProviderFailureTick = Now + time_freq();
		MusicPlayerDebugLog(1, "provider", "poll failed: stale_snapshot_grace=%d snapshot_valid=%d",
			UsedGrace ? 1 : 0, m_Snapshot.m_Valid ? 1 : 0);
	}

	void DebugLogVisualizerState(const char *pSource)
	{
		if(!MusicPlayerDebugEnabled(1))
			return;

		const bool StateChanged =
			m_VisualizerData.m_BackendStatus != m_DebugLastVisualizerBackendStatus ||
			m_VisualizerData.m_HasRealtimeSignal != m_DebugLastVisualizerSignal;
		if(StateChanged)
		{
			MusicPlayerDebugLog(1, "visualizer", "%s: backend=%s signal=%d passive=%d peak=%.4f rms=%.4f bins=%s",
				pSource,
				BestClientVisualizer::VisualizerBackendStatusName(m_VisualizerData.m_BackendStatus),
				m_VisualizerData.m_HasRealtimeSignal ? 1 : 0,
				m_VisualizerData.m_IsPassiveFallback ? 1 : 0,
				m_VisualizerData.m_Peak,
				m_VisualizerData.m_Rms,
				MusicVisualizerBinsSummary(m_VisualizerData).c_str());
		}
		if(MusicPlayerDebugEnabled(2) && time_get() >= m_DebugNextVisualizerVerboseTick)
		{
			m_DebugNextVisualizerVerboseTick = time_get() + time_freq();
			MusicPlayerDebugLog(2, "visualizer", "%s periodic: backend=%s signal=%d peak=%.4f rms=%.4f bins=%s",
				pSource,
				BestClientVisualizer::VisualizerBackendStatusName(m_VisualizerData.m_BackendStatus),
				m_VisualizerData.m_HasRealtimeSignal ? 1 : 0,
				m_VisualizerData.m_Peak,
				m_VisualizerData.m_Rms,
				MusicVisualizerBinsSummary(m_VisualizerData).c_str());
		}

		m_DebugLastVisualizerBackendStatus = m_VisualizerData.m_BackendStatus;
		m_DebugLastVisualizerSignal = m_VisualizerData.m_HasRealtimeSignal;
	}

	void DebugLogRenderDecision(const char *pPath, const SNowPlayingSnapshot &Snapshot)
	{
		if(!MusicPlayerDebugEnabled(1))
			return;

		const bool Changed = m_DebugLastRenderPath != pPath;
		if(Changed)
		{
			MusicPlayerDebugLog(1, "render", "path=%s playback=%s has_music=%d backend=%s signal=%d",
				pPath,
				MusicPlaybackStateName(Snapshot.m_PlaybackState),
				Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING ? 1 : 0,
				BestClientVisualizer::VisualizerBackendStatusName(Snapshot.m_Visualizer.m_BackendStatus),
				Snapshot.m_Visualizer.m_HasRealtimeSignal ? 1 : 0);
			m_DebugLastRenderPath = pPath;
		}
		if(MusicPlayerDebugEnabled(2) && time_get() >= m_DebugNextRenderVerboseTick)
		{
			m_DebugNextRenderVerboseTick = time_get() + time_freq();
			MusicPlayerDebugLog(2, "render", "path=%s playback=%s peak=%.4f rms=%.4f",
				pPath,
				MusicPlaybackStateName(Snapshot.m_PlaybackState),
				Snapshot.m_Visualizer.m_Peak,
				Snapshot.m_Visualizer.m_Rms);
		}
	}

	void ClearCoverVisualizerTints()
	{
		m_CoverTint = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		m_aCoverBarTint.fill(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
		m_aVisualizerBarColors.fill(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
		m_CoverTintBarCount = 0;
		m_HasCoverTint = false;
		m_HasCoverBarTint = false;
		m_VisualizerBarColorsInitialized = false;
	}

	void ApplyCoverVisualizerTints(const CImageInfo &Image)
	{
		const SCoverTintResult Result = ExtractCoverTints(Image, MUSIC_PLAYER_MAX_VISUALIZER_BARS);
		m_CoverTint = Result.m_CoverTint;
		m_aCoverBarTint = Result.m_aBarTint;
		m_CoverTintBarCount = Result.m_BarCount;
		m_HasCoverTint = Result.m_HasCoverTint;
		m_HasCoverBarTint = Result.m_HasBarTint;
		m_VisualizerBarColorsInitialized = false;
	}

	const std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &UpdateVisualizerBarColors(int BarCount, float FrameTime, bool UseCoverColor)
	{
		BarCount = std::clamp(BarCount, 1, VISUALIZER_BARS);
		std::array<ColorRGBA, COVER_BAR_TINT_CELLS> aTargetColors{};
		BuildVisualizerBarColors(
			UseCoverColor,
			m_HasCoverBarTint,
			m_HasCoverTint,
			BarCount,
			std::max(1, m_CoverTintBarCount),
			m_aCoverBarTint,
			m_CoverTint,
			aTargetColors);

		if(!m_VisualizerBarColorsInitialized)
		{
			m_aVisualizerBarColors = aTargetColors;
			m_VisualizerBarColorsInitialized = true;
			return m_aVisualizerBarColors;
		}

		const float Blend = 1.0f - std::exp(-FrameTime * 4.0f);
		for(size_t i = 0; i < m_aVisualizerBarColors.size(); ++i)
			m_aVisualizerBarColors[i] = MixColor(m_aVisualizerBarColors[i], aTargetColors[i], Blend);
		return m_aVisualizerBarColors;
	}

	void ResetArtwork(IGraphics *pGraphics)
	{
		if(m_pArtRequest)
		{
			m_pArtRequest->Abort();
			m_pArtRequest.reset();
		}
		if(m_pArtDecodeJob)
		{
			m_pArtDecodeJob->Abort();
			m_pArtDecodeJob = nullptr;
		}
		m_OptArtDecodedFrames.reset();
		m_ArtUploadIndex = 0;
		m_LastArtKey.clear();
		m_ArtRetryAtTicks = 0;
		m_ArtRetryCount = 0;
		m_LoadedArtTrackKey.clear();
		MediaDecoder::UnloadFrames(pGraphics, m_vArtFrames);
		m_ArtAnimated = false;
		m_ArtWidth = 0;
		m_ArtHeight = 0;
		m_ArtAnimationStart = 0;
		m_LastArtAnalysis = SArtworkColorAnalysis();
		ClearCoverVisualizerTints();
		m_Palette = DefaultMusicPlayerPalette();
		m_Accent = DefaultMusicPlayerAccent();
	}

	// Re-applies the current color mode / static color config to the cached
	// artwork analysis, so tweaking those settings updates the HUD immediately
	// instead of waiting for the next track/art change to recompute the palette.
	void RefreshPaletteForConfig()
	{
		if(m_LastArtAnalysis.m_Valid)
		{
			m_Accent = SelectMusicPlayerAccent(m_LastArtAnalysis);
			m_Palette = BuildPaletteFromAccent(m_Accent);
		}
		else
		{
			m_Accent = DefaultMusicPlayerAccent();
			m_Palette = DefaultMusicPlayerPalette();
		}
	}

	void Reset(IGraphics *pGraphics)
	{
		m_Snapshot = SNowPlayingSnapshot();
		m_SeekDragging = false;
		m_SourceVolumeDragging = false;
		m_SourceVolumeLastDispatchedPercent = -1;
		m_VisualizerData = BestClientVisualizer::SVisualizerFrame();
		m_LastSnapshotTick = 0;
		m_LastPollTick = 0;
		m_LastVisualizerPollTick = 0;
		ResetHudState();
		ResetPlaybackAnchor();
		m_LastTimelineUpdatedTicks = 0;
		ResetArtwork(pGraphics);
		m_Lyrics.Reset();
	}

	void Shutdown(IGraphics *pGraphics)
	{
		SetVisualizerPipelineEnabled(false);
		Reset(pGraphics);
		m_pProvider.reset();
		m_pVisualizer.reset();
	}

	void ScheduleArtRetry()
	{
		const int DelayMs = AmfMusicPlayerArtwork::RetryDelayMs(m_ArtRetryCount + 1);
		if(DelayMs == 0)
		{
			m_ArtRetryAtTicks = 0;
			return;
		}
		++m_ArtRetryCount;
		m_ArtRetryAtTicks = time_get() + (time_freq() * DelayMs) / 1000;
	}

	void StartArtDecode(CMusicPlayer *pOwner, const unsigned char *pData, size_t DataSize, const char *pContextName)
	{
		if(pOwner == nullptr || pData == nullptr || DataSize == 0)
			return;

		if(m_pArtDecodeJob)
		{
			m_pArtDecodeJob->Abort();
			m_pArtDecodeJob = nullptr;
		}
		m_OptArtDecodedFrames.reset();
		m_ArtUploadIndex = 0;

		m_pArtDecodeJob = std::make_shared<CMusicPlayerArtDecodeJob>(pOwner->Graphics(), pData, DataSize, pContextName);
		pOwner->Engine()->AddJob(m_pArtDecodeJob);
	}

	void UpdateArtDecodeAndUpload(CMusicPlayer *pOwner)
	{
		if(pOwner == nullptr)
			return;

		if(m_pArtDecodeJob && m_pArtDecodeJob->Done())
		{
			if(m_pArtDecodeJob->State() == IJob::STATE_DONE && m_pArtDecodeJob->Success() && !m_pArtDecodeJob->DecodedFrames().Empty())
			{
				const int Width = m_pArtDecodeJob->DecodedFrames().m_Width;
				const int Height = m_pArtDecodeJob->DecodedFrames().m_Height;
				MusicPlayerDebugLog(1, "artwork", "decode succeeded: service='%s' title='%s' mime='%s' bytes=%zu width=%d height=%d frames=%zu",
					m_Snapshot.m_ServiceId.c_str(), m_Snapshot.m_Title.c_str(), m_Snapshot.m_Art.m_MimeType.c_str(),
					m_Snapshot.m_Art.ByteSize(), Width, Height, m_pArtDecodeJob->DecodedFrames().m_vFrames.size());
				m_OptArtDecodedFrames.emplace(std::move(m_pArtDecodeJob->DecodedFrames()));
				m_ArtUploadIndex = 0;
				m_ArtWidth = Width;
				m_ArtHeight = Height;
				m_ArtAnimated = false;
				m_ArtAnimationStart = 0;

				if(!m_OptArtDecodedFrames->m_vFrames.empty())
				{
					const CImageInfo &ArtImage = m_OptArtDecodedFrames->m_vFrames.front().m_Image;
					const SArtworkColorAnalysis Analysis = AnalyzeArtworkBaseColor(ArtImage);
					m_LastArtAnalysis = Analysis;
					m_Accent = SelectMusicPlayerAccent(Analysis);
					m_Palette = BuildPaletteFromAccent(m_Accent);
					ApplyCoverVisualizerTints(ArtImage);
				}
				else
				{
					m_LastArtAnalysis = SArtworkColorAnalysis();
					ClearCoverVisualizerTints();
					m_Palette = DefaultMusicPlayerPalette();
					m_Accent = DefaultMusicPlayerAccent();
				}
			}
			else
			{
				MusicPlayerDebugLog(1, "artwork", "decode failed: service='%s' title='%s' mime='%s' bytes=%zu",
					m_Snapshot.m_ServiceId.c_str(), m_Snapshot.m_Title.c_str(), m_Snapshot.m_Art.m_MimeType.c_str(), m_Snapshot.m_Art.ByteSize());
				m_OptArtDecodedFrames.reset();
				m_ArtUploadIndex = 0;
				m_ArtWidth = 0;
				m_ArtHeight = 0;
				m_ArtAnimated = false;
				m_ArtAnimationStart = 0;
				m_LastArtAnalysis = SArtworkColorAnalysis();
				ClearCoverVisualizerTints();
				m_Palette = DefaultMusicPlayerPalette();
				m_Accent = DefaultMusicPlayerAccent();
				m_LoadedArtTrackKey.clear();
				MediaDecoder::UnloadFrames(pOwner->Graphics(), m_vArtFrames);
				ScheduleArtRetry();
			}
			m_pArtDecodeJob = nullptr;
		}

		if(!m_OptArtDecodedFrames.has_value())
			return;

		SMediaDecodedFrames &DecodedFrames = *m_OptArtDecodedFrames;
		if(DecodedFrames.m_vFrames.empty())
		{
			m_OptArtDecodedFrames.reset();
			m_ArtUploadIndex = 0;
			ScheduleArtRetry();
			return;
		}

		const int64_t UploadStart = time_get();
		int UploadedThisFrame = 0;
		while(m_ArtUploadIndex < (int)DecodedFrames.m_vFrames.size())
		{
			if(UploadedThisFrame >= MUSIC_ART_MAX_TEXTURE_UPLOADS_PER_FRAME)
				break;

			const int64_t ElapsedUs = ((time_get() - UploadStart) * 1000000) / time_freq();
			if(ElapsedUs >= MUSIC_ART_TEXTURE_UPLOAD_BUDGET_US)
				break;

			SMediaRawFrame &RawFrame = DecodedFrames.m_vFrames[m_ArtUploadIndex];
			SMediaFrame Frame;
			Frame.m_DurationMs = RawFrame.m_DurationMs;
			Frame.m_Texture = pOwner->Graphics()->LoadTextureRawMove(RawFrame.m_Image, 0, "music_player_art");
			if(!Frame.m_Texture.IsValid())
			{
				MusicPlayerDebugLog(1, "artwork", "texture upload failed: service='%s' title='%s' mime='%s' width=%d height=%d",
					m_Snapshot.m_ServiceId.c_str(), m_Snapshot.m_Title.c_str(), m_Snapshot.m_Art.m_MimeType.c_str(), DecodedFrames.m_Width, DecodedFrames.m_Height);
				m_OptArtDecodedFrames.reset();
				m_ArtUploadIndex = 0;
				m_LoadedArtTrackKey.clear();
				MediaDecoder::UnloadFrames(pOwner->Graphics(), m_vArtFrames);
				m_ArtAnimated = false;
				m_ArtAnimationStart = 0;
				m_ArtWidth = 0;
				m_ArtHeight = 0;
				m_LastArtAnalysis = SArtworkColorAnalysis();
				ClearCoverVisualizerTints();
				m_Palette = DefaultMusicPlayerPalette();
				m_Accent = DefaultMusicPlayerAccent();
				ScheduleArtRetry();
				return;
			}
			m_vArtFrames.push_back(Frame);
			m_ArtUploadIndex++;
			UploadedThisFrame++;
		}

		const bool Finished = m_ArtUploadIndex >= (int)DecodedFrames.m_vFrames.size();
		if(!Finished)
			return;

		m_OptArtDecodedFrames.reset();
		m_ArtUploadIndex = 0;
		m_ArtAnimated = m_vArtFrames.size() > 1;
		m_ArtAnimationStart = m_ArtAnimated ? time_get() : 0;
		m_LoadedArtTrackKey = BuildSnapshotTrackKey(m_Snapshot);
		m_ArtRetryAtTicks = 0;
		m_ArtRetryCount = 0;
		MusicPlayerDebugLog(1, "artwork", "texture upload complete: service='%s' title='%s' mime='%s' width=%d height=%d frames=%zu",
			m_Snapshot.m_ServiceId.c_str(), m_Snapshot.m_Title.c_str(), m_Snapshot.m_Art.m_MimeType.c_str(),
			m_ArtWidth, m_ArtHeight, m_vArtFrames.size());
	}

	void BeginArtLoad(CMusicPlayer *pOwner)
	{
		const int64_t Now = time_get();
		if(!AmfMusicPlayerArtwork::ShouldProcessKey(m_Snapshot.m_Art.m_Key, m_LastArtKey, Now, m_ArtRetryAtTicks))
			return;
		const bool NewArtKey = m_Snapshot.m_Art.m_Key != m_LastArtKey;
		if(NewArtKey)
		{
			m_ArtRetryCount = 0;
			m_ArtRetryAtTicks = 0;
		}
		const bool ArtIsLoadable = AmfMusicPlayerArtwork::IsLoadable(
			m_Snapshot.m_Art.m_Type == SMusicArt::EType::BYTES && m_Snapshot.m_Art.ByteSize() > 0,
			m_Snapshot.m_Art.m_Type == SMusicArt::EType::URL && !m_Snapshot.m_Art.m_Url.empty());
		if(!ArtIsLoadable && !m_vArtFrames.empty() && m_LoadedArtTrackKey == BuildSnapshotTrackKey(m_Snapshot))
		{
			// SMTC can temporarily omit a thumbnail for the same track. Keep its
			// already-loaded cover instead of clearing the HUD artwork on that poll.
			m_LastArtKey = m_Snapshot.m_Art.m_Key;
			m_ArtRetryAtTicks = 0;
			return;
		}

		m_pArtRequest.reset();
		if(m_pArtDecodeJob)
		{
			m_pArtDecodeJob->Abort();
			m_pArtDecodeJob = nullptr;
		}
		m_OptArtDecodedFrames.reset();
		m_ArtUploadIndex = 0;
		m_LoadedArtTrackKey.clear();
		MediaDecoder::UnloadFrames(pOwner->Graphics(), m_vArtFrames);
		m_ArtAnimated = false;
		m_ArtWidth = 0;
		m_ArtHeight = 0;
		m_ArtAnimationStart = 0;
		m_LastArtAnalysis = SArtworkColorAnalysis();
		ClearCoverVisualizerTints();
		m_Palette = DefaultMusicPlayerPalette();
		m_Accent = DefaultMusicPlayerAccent();
		m_LastArtKey = m_Snapshot.m_Art.m_Key;
		m_ArtRetryAtTicks = 0;
		if(!ArtIsLoadable)
		{
			MusicPlayerDebugLog(1, "artwork", "music-note fallback: service='%s' title='%s' artist='%s' thumbnail_state=%d mime='%s' bytes=%zu",
				m_Snapshot.m_ServiceId.c_str(), m_Snapshot.m_Title.c_str(), m_Snapshot.m_Artist.c_str(),
				(int)m_Snapshot.m_Art.m_ThumbnailReadState, m_Snapshot.m_Art.m_MimeType.c_str(), m_Snapshot.m_Art.ByteSize());
		}

		if(m_Snapshot.m_Art.m_Type == SMusicArt::EType::BYTES)
		{
			if(m_Snapshot.m_Art.ByteSize() == 0)
				return;
			StartArtDecode(pOwner, m_Snapshot.m_Art.ByteData(), m_Snapshot.m_Art.ByteSize(), "music_player_art_bytes");
			return;
		}

		if(m_Snapshot.m_Art.m_Type != SMusicArt::EType::URL || m_Snapshot.m_Art.m_Url.empty())
			return;

		if(IsUrlScheme(m_Snapshot.m_Art.m_Url, "file://"))
		{
			void *pFileData = nullptr;
			unsigned FileSize = 0;
			const std::string Path = FileUrlToPath(m_Snapshot.m_Art.m_Url);
			if(pOwner->Storage()->ReadFile(Path.c_str(), IStorage::TYPE_ABSOLUTE, &pFileData, &FileSize))
			{
				StartArtDecode(pOwner, static_cast<unsigned char *>(pFileData), FileSize, Path.c_str());
				free(pFileData);
			}
			return;
		}

		if(!IsUrlScheme(m_Snapshot.m_Art.m_Url, "https://") && !IsUrlScheme(m_Snapshot.m_Art.m_Url, "http://"))
			return;

		m_pArtRequest = HttpGet(m_Snapshot.m_Art.m_Url.c_str());
		m_pArtRequest->Timeout(CTimeout{2000, 8000, 500, 5});
		m_pArtRequest->MaxResponseSize(8 * 1024 * 1024);
		pOwner->Http()->Run(m_pArtRequest);
	}

	void UpdateArtwork(CMusicPlayer *pOwner)
	{
		BeginArtLoad(pOwner);
		if(m_pArtRequest && m_pArtRequest->State() == EHttpState::DONE)
		{
			std::shared_ptr<CHttpRequest> pFinished = m_pArtRequest;
			m_pArtRequest.reset();
			if(pFinished->StatusCode() < 200 || pFinished->StatusCode() >= 400)
			{
				ScheduleArtRetry();
				UpdateArtDecodeAndUpload(pOwner);
				return;
			}

			unsigned char *pData = nullptr;
			size_t DataSize = 0;
			pFinished->Result(&pData, &DataSize);
			if(pData != nullptr && DataSize > 0)
				StartArtDecode(pOwner, pData, DataSize, "music_player_http_art");
			else
				ScheduleArtRetry();
		}

		UpdateArtDecodeAndUpload(pOwner);
	}

	int64_t DisplayPositionMs() const
	{
		if(const auto PredictedPausePosition = AmfMusicPlayerControls::PlaybackPausePredictionPositionMs(
			m_PausePrediction, time_get(), time_freq(), m_Snapshot.m_Generation, m_PlaybackTrackKey))
			return *PredictedPausePosition;
		if(m_SoundCloudPositionUnknown)
			return 0;
		const int64_t ElapsedMs = m_PlaybackAnchorTick > 0 ? ((time_get() - m_PlaybackAnchorTick) * 1000) / time_freq() : 0;
		return AmfMusicPlayerControls::InterpolatedPositionMs(
			m_PlaybackAnchorPositionMs,
			ElapsedMs,
			m_PlaybackAnchorState == EMusicPlaybackState::PLAYING && m_PlaybackPositionConfirmed,
			m_Snapshot.m_DurationMs);
	}

	bool IsPausePredictionActive(int64_t Now) const
	{
		return AmfMusicPlayerControls::IsPlaybackPausePredictionActive(
			m_PausePrediction, Now, time_freq(), m_Snapshot.m_Generation, m_PlaybackTrackKey);
	}

	EMusicPlaybackState PlaybackStateForDisplay() const
	{
		return IsPausePredictionActive(time_get()) ? EMusicPlaybackState::PAUSED : m_Snapshot.m_PlaybackState;
	}

	void PredictPauseForUserToggle(const SNowPlayingSnapshot &Snapshot, int64_t Now)
	{
		if(IsPausePredictionActive(Now))
		{
			// A second toggle cancels the optimistic pause while the provider's first
			// state update is still pending.
			m_PausePrediction = {};
			return;
		}
		if(Snapshot.m_PlaybackState != EMusicPlaybackState::PLAYING)
		{
			m_PausePrediction = {};
			return;
		}
		const std::string TrackKey = BuildSnapshotTrackKey(Snapshot);
		AmfMusicPlayerControls::BeginPlaybackPausePrediction(m_PausePrediction,
			DisplayPositionMs(), Now, Snapshot.m_Generation, TrackKey);
	}

	void AttachVisualizerData(SNowPlayingSnapshot &Snapshot) const
	{
		Snapshot.m_HasVisualizer = false;
		Snapshot.m_Visualizer = BestClientVisualizer::SVisualizerFrame();
		if(!m_pVisualizer || !m_pVisualizer->IsEnabled())
			return;

		Snapshot.m_HasVisualizer = true;
		Snapshot.m_Visualizer = m_VisualizerData;
		if(Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::LIVE)
			Snapshot.m_Visualizer.m_IsPassiveFallback = false;
	}

	void RefreshVisualizerData()
	{
		m_VisualizerData = BestClientVisualizer::SVisualizerFrame();
		if(!m_pVisualizer || !m_pVisualizer->IsEnabled())
		{
			m_VisualizerData.m_IsPassiveFallback = true;
			m_VisualizerData.m_BackendStatus = BestClientVisualizer::EVisualizerBackendStatus::FALLBACK;
			DebugLogVisualizerState("refresh_disabled");
			return;
		}

		BestClientVisualizer::SVisualizerPlaybackHint Hint;
		Hint.m_ServiceId = m_Snapshot.m_ServiceId;
		Hint.m_Title = m_Snapshot.m_Title;
		Hint.m_Artist = m_Snapshot.m_Artist;
		Hint.m_Playing = m_Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING;
		m_pVisualizer->SetPlaybackHint(Hint);
		m_pVisualizer->PollFrame(m_VisualizerData);
		if(m_VisualizerData.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::LIVE)
			m_VisualizerData.m_IsPassiveFallback = false;
		else if(m_VisualizerData.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::FALLBACK || m_VisualizerData.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::UNAVAILABLE)
			m_VisualizerData.m_IsPassiveFallback = true;
		DebugLogVisualizerState("refresh");
	}

	void RefreshCurrentSnapshotVisualizer()
	{
		if(!m_Snapshot.m_Valid)
			return;
		AttachVisualizerData(m_Snapshot);
	}

	void ApplySnapshot(SNowPlayingSnapshot Snapshot, int64_t Now)
	{
		if(!Snapshot.m_Valid)
		{
			m_SourceVolumePendingUntil = 0;
			m_SeekDragging = false;
			m_SourceVolumeDragging = false;
			m_SourceVolumeLastDispatchedPercent = -1;
			m_Snapshot = SNowPlayingSnapshot();
			m_LastSnapshotTick = 0;
			ResetPlaybackAnchor();
			m_VisualizerData = BestClientVisualizer::SVisualizerFrame();
			m_VisualizerData.m_IsPassiveFallback = true;
			m_VisualizerData.m_BackendStatus = BestClientVisualizer::EVisualizerBackendStatus::FALLBACK;
			if(m_pVisualizer && m_pVisualizer->IsEnabled())
				m_pVisualizer->SetPlaybackHint(BestClientVisualizer::SVisualizerPlaybackHint());
			return;
		}

		const bool SameSoundCloudTrack = AmfMusicPlayerMediaSession::HasSameVerifiedSoundCloudTrack(
			m_Snapshot.m_Valid, m_Snapshot.m_SoundCloudFallbackTimeline,
			m_Snapshot.m_Generation, Snapshot.m_Generation,
			m_Snapshot.m_SourceAppUserModelId, Snapshot.m_SourceAppUserModelId,
			m_Snapshot.m_Title, Snapshot.m_Title, m_Snapshot.m_Artist, Snapshot.m_Artist);
		const bool MissingSoundCloudTimeline = AmfMusicPlayerUia::IsSoundCloudSource(Snapshot.m_SourceAppUserModelId) &&
			!Snapshot.m_SoundCloudFallbackTimeline && Snapshot.m_TimelineEndMs <= Snapshot.m_TimelineStartMs;
		if(MissingSoundCloudTimeline && SameSoundCloudTrack)
		{
			Snapshot.m_SoundCloudFallbackTimeline = true;
			Snapshot.m_HasSoundCloudUiaMetadata = m_Snapshot.m_HasSoundCloudUiaMetadata;
			Snapshot.m_SoundCloudUiaPositionMs = m_Snapshot.m_SoundCloudUiaPositionMs;
			Snapshot.m_SoundCloudUiaDurationMs = m_Snapshot.m_SoundCloudUiaDurationMs;
			Snapshot.m_SoundCloudUiaRequestId = m_Snapshot.m_SoundCloudUiaRequestId;
			Snapshot.m_SoundCloudUiaSyncEpoch = m_Snapshot.m_SoundCloudUiaSyncEpoch;
			Snapshot.m_SoundCloudUiaSampleAtTick = m_Snapshot.m_SoundCloudUiaSampleAtTick;
			Snapshot.m_SoundCloudUiaSessionIdentity = m_Snapshot.m_SoundCloudUiaSessionIdentity;
			Snapshot.m_SoundCloudUiaTrackIdentity = m_Snapshot.m_SoundCloudUiaTrackIdentity;
			Snapshot.m_DurationMs = m_Snapshot.m_DurationMs;
			Snapshot.m_PositionMs = m_Snapshot.m_PositionMs;
			Snapshot.m_TimelineStartMs = m_Snapshot.m_TimelineStartMs;
			Snapshot.m_TimelineEndMs = m_Snapshot.m_TimelineEndMs;
			Snapshot.m_MinSeekMs = m_Snapshot.m_MinSeekMs;
			Snapshot.m_MaxSeekMs = m_Snapshot.m_MaxSeekMs;
			Snapshot.m_CanSeek = m_Snapshot.m_CanSeek && Snapshot.m_IsPlaybackPositionEnabled;
		}
		const bool PreviouslyUnknown = m_SoundCloudPositionUnknown;
		m_SoundCloudPositionUnknown = MissingSoundCloudTimeline && !SameSoundCloudTrack;
		const std::string TrackKey = BuildSnapshotTrackKey(Snapshot);
		if(m_PausePrediction.m_Pending && !AmfMusicPlayerControls::PlaybackPausePredictionMatchesTrack(
			m_PausePrediction, Snapshot.m_Generation, TrackKey))
			m_PausePrediction = {};
		else if(m_PausePrediction.m_Pending && Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING &&
			!AmfMusicPlayerControls::IsPlaybackPausePredictionActive(
				m_PausePrediction, Now, time_freq(), Snapshot.m_Generation, TrackKey))
			m_PausePrediction = {};
		if(m_SeekDragging && (Snapshot.m_Generation != m_SeekGeneration || TrackKey != m_SeekTrackKey || !Snapshot.m_CanSeek))
			m_SeekDragging = false;
		auto ClearSoundCloudSeekPending = [this]() {
			m_SoundCloudSeekPending = false;
			m_SoundCloudSeekPendingSinceTick = 0;
			m_SoundCloudSeekPendingPreviousPositionMs = 0;
			m_SoundCloudSeekPendingGeneration = 0;
			m_SoundCloudSeekPendingSyncEpoch = 0;
			m_SoundCloudSeekPendingWasPlaying = false;
			m_SoundCloudSeekPendingTrackKey.clear();
		};
		if(m_SoundCloudSeekPending && (!Snapshot.m_SoundCloudFallbackTimeline ||
			Snapshot.m_Generation != m_SoundCloudSeekPendingGeneration || TrackKey != m_SoundCloudSeekPendingTrackKey))
			ClearSoundCloudSeekPending();
		if(m_SoundCloudSeekPending && (Now < m_SoundCloudSeekPendingSinceTick ||
			Now - m_SoundCloudSeekPendingSinceTick > time_freq() * 5))
			ClearSoundCloudSeekPending();
		if(AmfMusicPlayerControls::ShouldResetVolumeDrag(m_SourceVolumeDragging,
			Snapshot.m_Generation == m_SourceVolumeGeneration, Snapshot.m_ServiceId == m_SourceVolumeServiceId))
		{
			m_SourceVolumeDragging = false;
			m_SourceVolumeLastDispatchedPercent = -1;
		}
		if(Snapshot.m_Generation != m_SourceVolumeGeneration || Snapshot.m_ServiceId != m_SourceVolumeServiceId ||
			(Snapshot.m_CanSetVolume && std::abs(Snapshot.m_SourceVolume - m_SourceVolumeDragValue) < 0.005f))
			m_SourceVolumePendingUntil = 0;
		const bool SoundCloudFallback = Snapshot.m_SoundCloudFallbackTimeline;
		const int64_t RawSnapshotPosition = std::clamp<int64_t>(Snapshot.m_PositionMs, 0, std::max<int64_t>(Snapshot.m_DurationMs, Snapshot.m_PositionMs));
		int64_t SnapshotPosition = RawSnapshotPosition;
		if(SoundCloudFallback && Snapshot.m_SoundCloudUiaSampleAtTick > 0 && Now >= Snapshot.m_SoundCloudUiaSampleAtTick)
		{
			const int64_t SampleAgeTicks = Now - Snapshot.m_SoundCloudUiaSampleAtTick;
			const int64_t SampleAgeMs = std::min<int64_t>(60000, (SampleAgeTicks / time_freq()) * 1000 +
				((SampleAgeTicks % time_freq()) * 1000) / time_freq());
			SnapshotPosition = AmfMusicPlayerControls::InterpolatedPositionMs(RawSnapshotPosition, SampleAgeMs,
				Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING, Snapshot.m_DurationMs);
		}
		const bool NewTrack = TrackKey != m_PlaybackTrackKey;
		// A duration-only media-session update is not a new track. Treating it as
		// one can rewind the lyrics to a stale provider position.
		const bool TrackIdentityChanged = NewTrack &&
			(Snapshot.m_ServiceId != m_Snapshot.m_ServiceId ||
				Snapshot.m_Title != m_Snapshot.m_Title ||
				Snapshot.m_Artist != m_Snapshot.m_Artist ||
				(!Snapshot.m_MprisTrackId.empty() && Snapshot.m_MprisTrackId != m_Snapshot.m_MprisTrackId));
		const bool StateChanged = Snapshot.m_PlaybackState != m_PlaybackAnchorState;
		const bool NewOrResumedPlaying = Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING &&
			(TrackIdentityChanged || m_PlaybackAnchorTick == 0 || StateChanged);
		const bool IsMprisSnapshot = !SoundCloudFallback && !Snapshot.m_MprisTrackId.empty();
		m_PlaybackPositionConfirmed = AmfMusicPlayerControls::ShouldConfirmMprisPlaybackPosition(
			IsMprisSnapshot, NewOrResumedPlaying, m_PlaybackPositionConfirmed, SnapshotPosition,
			m_LastProviderPositionMs, Snapshot.m_HasVisualizer && Snapshot.m_Visualizer.m_HasRealtimeSignal);
		if(Snapshot.m_PlaybackState != EMusicPlaybackState::PLAYING)
			m_PlaybackPositionConfirmed = false;
		const int64_t PredictedPosition = DisplayPositionMs();
		const bool PauseTransition = AmfMusicPlayerControls::ShouldPreserveLocalPositionOnPause(
			m_PlaybackAnchorState == EMusicPlaybackState::PLAYING,
			Snapshot.m_PlaybackState == EMusicPlaybackState::PAUSED,
			!TrackIdentityChanged,
			m_PlaybackAnchorTick > 0, !PreviouslyUnknown && !m_SoundCloudPositionUnknown);
		const int64_t Drift = SnapshotPosition - PredictedPosition;
		const bool SnapshotSeekedBackwards =
			m_LastRawSnapshotPositionMs >= 0 &&
			RawSnapshotPosition + 500 < m_LastRawSnapshotPositionMs;
		const bool StaleResumePosition = AmfMusicPlayerControls::IsStaleResumePosition(
			m_PlaybackAnchorState == EMusicPlaybackState::PAUSED,
			Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING,
			!TrackIdentityChanged && !PreviouslyUnknown && !m_SoundCloudPositionUnknown,
			m_PlaybackAnchorTick > 0, SnapshotPosition, PredictedPosition, SnapshotSeekedBackwards);
		// Browser/MPRIS providers can freeze their reported position while the
		// local clock advances. Only a real raw backward movement is a seek.
		const bool StaleRewind = Drift < -1500 && !SnapshotSeekedBackwards;
		const bool FreshTimelineSample = AmfMusicPlayerControls::IsFreshTimelineSample(
			SoundCloudFallback,
			Snapshot.m_SoundCloudUiaRequestId,
			m_LastSoundCloudUiaRequestId,
			Snapshot.m_TimelineUpdatedTicks,
			m_LastTimelineUpdatedTicks);
		bool SoundCloudExternalSeek = false;
		if(SoundCloudFallback && FreshTimelineSample && !TrackIdentityChanged && !StateChanged &&
			m_Snapshot.m_SoundCloudUiaSampleAtTick > 0 && Snapshot.m_SoundCloudUiaSampleAtTick > m_Snapshot.m_SoundCloudUiaSampleAtTick)
		{
			const int64_t SampleIntervalTicks = Snapshot.m_SoundCloudUiaSampleAtTick - m_Snapshot.m_SoundCloudUiaSampleAtTick;
			const int64_t SampleIntervalMs = std::min<int64_t>(60000, (SampleIntervalTicks / time_freq()) * 1000 +
				((SampleIntervalTicks % time_freq()) * 1000) / time_freq());
			SoundCloudExternalSeek = AmfMusicPlayerControls::IsSoundCloudTimelineDiscontinuity(
				m_LastRawSnapshotPositionMs, RawSnapshotPosition, SampleIntervalMs,
				m_PlaybackAnchorState == EMusicPlaybackState::PLAYING, Snapshot.m_DurationMs);
		}
		const bool PendingSeekForSnapshot = m_SoundCloudSeekPending && SoundCloudFallback &&
			Snapshot.m_Generation == m_SoundCloudSeekPendingGeneration && TrackKey == m_SoundCloudSeekPendingTrackKey;
		const bool PostSeekSample = AmfMusicPlayerControls::SoundCloudSampleIsAfterSeek(PendingSeekForSnapshot,
			FreshTimelineSample, Snapshot.m_SoundCloudUiaSyncEpoch, m_SoundCloudSeekPendingSyncEpoch);
		const bool PendingSeekConfirmed = PendingSeekForSnapshot && PostSeekSample &&
			AmfMusicPlayerControls::SoundCloudSeekSampleConfirmsTarget(SnapshotPosition, PredictedPosition, 1800);
		const int64_t PendingSeekElapsedTicks = PendingSeekForSnapshot && Now >= m_SoundCloudSeekPendingSinceTick ?
			Now - m_SoundCloudSeekPendingSinceTick : 0;
		const int64_t PendingSeekElapsedMs = std::min<int64_t>(60000, (PendingSeekElapsedTicks / time_freq()) * 1000 +
			((PendingSeekElapsedTicks % time_freq()) * 1000) / time_freq());
		const bool PendingSeekSampleIsOldTrajectory = PendingSeekForSnapshot && PostSeekSample && !PendingSeekConfirmed &&
			AmfMusicPlayerControls::SoundCloudSampleMatchesPreSeekClock(SnapshotPosition,
				m_SoundCloudSeekPendingPreviousPositionMs, PendingSeekElapsedMs,
				m_SoundCloudSeekPendingWasPlaying, Snapshot.m_DurationMs, 1800);
		const bool PendingSeekOverridden = PendingSeekForSnapshot && PostSeekSample && SoundCloudExternalSeek &&
			!PendingSeekConfirmed && !PendingSeekSampleIsOldTrajectory;
		const bool IgnoreStaleSoundCloudSample = AmfMusicPlayerControls::ShouldIgnoreSoundCloudSampleDuringSeek(
			PendingSeekForSnapshot && !PendingSeekConfirmed, PostSeekSample, PendingSeekOverridden,
			SnapshotPosition, PredictedPosition, 1800);
		if(PendingSeekConfirmed || PendingSeekOverridden)
			ClearSoundCloudSeekPending();

		bool NeedsHardResync = TrackIdentityChanged || m_PlaybackAnchorTick == 0 ||
			(PreviouslyUnknown && !m_SoundCloudPositionUnknown);
		if(SoundCloudFallback)
		{
			NeedsHardResync = NeedsHardResync || (!PauseTransition && !StaleResumePosition && !IgnoreStaleSoundCloudSample && !PendingSeekConfirmed &&
				((StateChanged && FreshTimelineSample) || (SoundCloudExternalSeek && !PendingSeekConfirmed)));
		}
		else
		{
			NeedsHardResync = NeedsHardResync ||
				(!PauseTransition && !StaleResumePosition && !StaleRewind && ((StateChanged && FreshTimelineSample) || (FreshTimelineSample && std::llabs(Drift) > 1500)));
		}

		if(SoundCloudFallback && m_SeekDragging)
		{
			// The in-progress drag owns the displayed position. Consume incoming
			// snapshots for identity/freshness bookkeeping without moving its clock.
			m_PlaybackAnchorState = Snapshot.m_PlaybackState;
		}
		else if(IgnoreStaleSoundCloudSample)
		{
			m_PlaybackAnchorPositionMs = PredictedPosition;
			m_PlaybackAnchorTick = Now;
		}
		else if(PauseTransition)
		{
			// The first paused snapshot can carry the last pre-pause timeline sample.
			// Freeze the position already shown locally instead of rewinding to it.
			m_PlaybackAnchorPositionMs = AmfMusicPlayerControls::PlaybackPositionOnPause(
				SnapshotPosition, PredictedPosition, true);
			m_PlaybackAnchorTick = Now;
		}
		else if(StaleResumePosition)
		{
			// Some providers first report the cached position from before pause.
			// Resume the same local clock until a current sample arrives.
			m_PlaybackAnchorPositionMs = PredictedPosition;
			m_PlaybackAnchorTick = Now;
		}
		else if(NeedsHardResync)
		{
			m_PlaybackAnchorPositionMs = SnapshotPosition;
			m_PlaybackAnchorTick = Now;
		}
		else if(!FreshTimelineSample && Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING)
		{
			// The provider can hand out the identical Windows timeline sample more
			// than once. Preserve the monotonic HUD interpolation until a genuinely
			// newer media sample arrives instead of periodically jumping backwards.
			m_PlaybackAnchorPositionMs = PredictedPosition;
			m_PlaybackAnchorTick = Now;
		}
		else if(Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING)
		{
			const int64_t GentleCorrection = SoundCloudFallback && FreshTimelineSample ?
				AmfMusicPlayerControls::SoundCloudTimelineCorrectionMs(Drift) : std::clamp<int64_t>(Drift, 0, 120);
			m_PlaybackAnchorPositionMs = std::max<int64_t>(0, PredictedPosition + GentleCorrection);
			m_PlaybackAnchorTick = Now;
		}
		else
		{
			m_PlaybackAnchorPositionMs = std::max<int64_t>(0, PredictedPosition);
			m_PlaybackAnchorTick = Now;
		}

		m_PlaybackTrackKey = TrackKey;
		m_LastProviderPositionMs = SnapshotPosition;
		m_PlaybackAnchorState = Snapshot.m_PlaybackState;
		if(Snapshot.m_PlaybackState != EMusicPlaybackState::PLAYING)
			m_PausePrediction = {};
		if(!SoundCloudFallback || FreshTimelineSample)
			m_LastRawSnapshotPositionMs = RawSnapshotPosition;
		m_LastTimelineUpdatedTicks = Snapshot.m_TimelineUpdatedTicks;
		if(Snapshot.m_SoundCloudFallbackTimeline)
			m_LastSoundCloudUiaRequestId = std::max(m_LastSoundCloudUiaRequestId, Snapshot.m_SoundCloudUiaRequestId);
		else
			m_LastSoundCloudUiaRequestId = 0;
		const bool SoundCloudClockStateChanged = AmfMusicPlayerUia::IsSoundCloudSource(Snapshot.m_SourceAppUserModelId) &&
			(TrackIdentityChanged || PreviouslyUnknown != m_SoundCloudPositionUnknown ||
				(SoundCloudFallback && FreshTimelineSample && (NeedsHardResync || SoundCloudExternalSeek)));
		m_Snapshot = std::move(Snapshot);
		m_LastSnapshotTick = Now;
		if(SoundCloudClockStateChanged)
			MusicPlayerDebugLog(1, "clock", "SoundCloud clock applied: title='%s' playback=%s fallback=%d unknown=%d fresh=%d hard_resync=%d external_seek=%d raw_position_ms=%lld local_anchor_ms=%lld displayed_position_ms=%lld duration_ms=%lld request=%llu",
				m_Snapshot.m_Title.c_str(), MusicPlaybackStateName(m_Snapshot.m_PlaybackState), m_Snapshot.m_SoundCloudFallbackTimeline ? 1 : 0,
				m_SoundCloudPositionUnknown ? 1 : 0, FreshTimelineSample ? 1 : 0, NeedsHardResync ? 1 : 0,
				SoundCloudExternalSeek ? 1 : 0, (long long)RawSnapshotPosition, (long long)m_PlaybackAnchorPositionMs,
				(long long)DisplayPositionMs(), (long long)m_Snapshot.m_DurationMs,
				(unsigned long long)m_Snapshot.m_SoundCloudUiaRequestId);
	}

	float VisualPositionMs(float Delta)
	{
		const float Target = (float)DisplayPositionMs();
		const bool PausePredictionActive = IsPausePredictionActive(time_get());
		if(m_PlaybackTrackKey != m_VisualTrackKey)
		{
			m_VisualTrackKey = m_PlaybackTrackKey;
			m_VisualPositionMs = Target;
		}
		else if(PausePredictionActive)
			m_VisualPositionMs = Target;
		else if(m_Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING)
		{
			m_VisualPositionMs = mix(m_VisualPositionMs + std::max(0.0f, Delta) * 1000.0f, Target, std::clamp(Delta * 6.0f, 0.0f, 1.0f));
		}
		else
		{
			m_VisualPositionMs = mix(m_VisualPositionMs, Target, std::clamp(Delta * 10.0f, 0.0f, 1.0f));
		}

		if(m_Snapshot.m_DurationMs > 0)
			m_VisualPositionMs = std::clamp(m_VisualPositionMs, 0.0f, (float)m_Snapshot.m_DurationMs);
		else
			m_VisualPositionMs = std::max(0.0f, m_VisualPositionMs);
		return m_VisualPositionMs;
	}

	void SubmitVisualizerLevels(const SNowPlayingSnapshot &Snapshot, int64_t PositionMs, int RequestedBars)
	{
		RequestedBars = std::clamp(RequestedBars, 2, VISUALIZER_BARS);
		const bool UseRealtimeVisualizer =
			Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING &&
			Snapshot.m_HasVisualizer &&
			Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::LIVE;
		const bool BackendConnecting = Snapshot.m_HasVisualizer && Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::CONNECTING;
		const bool BackendSilent = Snapshot.m_HasVisualizer && Snapshot.m_Visualizer.m_BackendStatus == BestClientVisualizer::EVisualizerBackendStatus::SILENT;
		if(UseRealtimeVisualizer)
			DebugLogRenderDecision("live", Snapshot);
		else if(BackendConnecting || BackendSilent)
			DebugLogRenderDecision(BackendSilent ? "silent" : "connecting", Snapshot);
		else if(Snapshot.m_PlaybackState != EMusicPlaybackState::PLAYING)
			DebugLogRenderDecision("passive_idle", Snapshot);
		else
			DebugLogRenderDecision("fallback_motion", Snapshot);

		SVisualizerLevelInput Input;
		Input.m_Valid = Snapshot.m_Valid;
		Input.m_PlaybackState = Snapshot.m_PlaybackState;
		Input.m_HasVisualizer = Snapshot.m_HasVisualizer;
		Input.m_Visualizer = Snapshot.m_Visualizer;
		Input.m_DurationMs = Snapshot.m_DurationMs;
		Input.m_PositionMs = PositionMs;
		Input.m_ServiceId = Snapshot.m_ServiceId;
		Input.m_Title = Snapshot.m_Title;
		Input.m_Artist = Snapshot.m_Artist;
		Input.m_RequestedBars = RequestedBars;
		Input.m_TimeSeconds = (float)(time_get() / (double)time_freq());
		Input.m_Smoothing = std::clamp(g_Config.m_AmfMusicPlayerVisualizerSmoothing / 100.0f, 0.0f, 1.0f);
		if(m_pLevelThread)
			m_pLevelThread->Submit(std::move(Input));
	}

	std::array<float, VISUALIZER_BARS> VisualizerLevels() const
	{
		if(m_pLevelThread)
			return m_pLevelThread->Levels();
		std::array<float, VISUALIZER_BARS> aIdleLevels;
		aIdleLevels.fill(0.18f);
		return aIdleLevels;
	}

	void UpdateHudReservation(CMusicPlayer *pOwner)
	{
		const float Height = HudLayout::CANVAS_HEIGHT;
		const float Width = MusicPlayerHudWidth(pOwner->GameClient(), pOwner->Graphics(), pOwner->Client());
		auto Layout = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, Width, Height);
		const std::string TimelineText = MusicPlayerTimelineText(m_Snapshot, DisplayPositionMs());
		const bool MiniMode = MusicPlayerMiniMode();
		const bool ShowCover = MusicPlayerCoverEnabled();
		const float TextScale = MusicPlayerTextScale();
		const float CompactScale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
		const float CompactWidthScale = Width / std::max(HudLayout::CANVAS_WIDTH, 0.001f);
		const float CompactTitleFont = 6.6f * CompactScale * TextScale;
		const float MiniTitleFont = 6.0f * CompactScale * TextScale;
		const bool LyricsEnabled = g_Config.m_AmfMusicPlayerShowLyrics != 0;
		const bool NewStyle = g_Config.m_AmfMusicPlayerStyle == 1;
		const auto NewLyrics = NewStyle && LyricsEnabled ? m_Lyrics.CurrentFixedPair() : CMusicPlayerLyrics::SFixedPair{};
		const int NewLyricsRows = NewStyle && LyricsEnabled && m_Lyrics.HasSyncedLines() ?
			1 + (NewLyrics.m_pFirst != nullptr && NewLyrics.m_pSecond != nullptr ? 1 : 0) : 0;
		const bool ShowMusicTime = g_Config.m_AmfMusicPlayerShowCurrentTime != 0;
		const std::string ServerTimeText = MusicPlayerServerTimeText(pOwner->GameClient());
		const bool ShowServerTime = g_Config.m_AmfMusicPlayerShowServerTime != 0 && !ServerTimeText.empty();
		const float CompactTextSlotWidthBase = ComputeCompactTextSlotWidth(pOwner->TextRender(), TimelineText, CompactTitleFont, CompactScale, CompactWidthScale);
		const float MiniTextSlotWidthBase = ComputeMiniTextSlotWidth(pOwner->TextRender(), m_Snapshot, TimelineText, MiniTitleFont, CompactScale, CompactWidthScale);
		float CompactTextSlotWidth = CompactTextSlotWidthBase;
		float MiniTextSlotWidth = MiniTextSlotWidthBase;
		const CUIRect UiScreen = *pOwner->Ui()->Screen();
		if(UiScreen.w <= 0.0f || UiScreen.h <= 0.0f)
		{
			ResetHudState();
			return;
		}

		const bool HudEditorActive = pOwner->GameClient()->m_AmfHudEditor.IsActive();
		SMusicPlayerCursor Cursor = HudEditorActive ? SMusicPlayerCursor{} : GetMusicPlayerCursor(pOwner->GameClient(), pOwner->Graphics(), pOwner->Input(), pOwner->Ui(), Width, Height);
#if defined(CONF_PLATFORM_ANDROID)
		if(m_TouchCursorAvailable && !HudEditorActive)
			Cursor = {true, m_TouchCursorHudPos};
#endif
		const bool SliderDragging = m_SeekDragging || m_SourceVolumeDragging;
		const bool FreezeNonChatLayout = !Cursor.m_Available && !SliderDragging && !HudEditorActive &&
						 (pOwner->GameClient()->m_GameConsole.IsActive() || pOwner->GameClient()->m_Menus.IsActive());

		const float PositionTextSlotWidth = LyricsEnabled ? (MiniMode ? MiniTextSlotWidthBase : CompactTextSlotWidthBase) : (MiniMode ? MiniTextSlotWidth : CompactTextSlotWidth);
		const float ProbeT = MusicPlayerExpansionProgress(m_ExpandAnim);
		const float AnimatedMiniTextSlotWidth = m_MiniTextSlotWidthAnim.m_Initialized ? m_MiniTextSlotWidthAnim.m_Value : MiniTextSlotWidth;
		const float AnimatedCompactTextSlotWidth = m_CompactTextSlotWidthAnim.m_Initialized ? m_CompactTextSlotWidthAnim.m_Value : CompactTextSlotWidth;
		const float AnimatedLyricsRows = m_LyricsRowsAnim.m_Initialized ? m_LyricsRowsAnim.m_Value : (float)NewLyricsRows;
		const float ProbeTextSlotWidth = MiniMode ? mix(AnimatedMiniTextSlotWidth, AnimatedCompactTextSlotWidth, ProbeT) : AnimatedCompactTextSlotWidth;
		const float ProbeStyleT = m_StyleAnim.m_Initialized ? m_StyleAnim.m_Value : (NewStyle ? 1.0f : 0.0f);
		const float ProbeSettleT = MusicPlayerExpansionProgress(m_ExpandSettledAnim);
		const SMusicPlayerMetrics ProbeMetrics = ComputeMusicPlayerMetrics(Layout, Width, Height, ProbeT, PositionTextSlotWidth, ProbeTextSlotWidth, MiniMode, ShowCover, TextScale, NewStyle, AnimatedLyricsRows, ProbeStyleT, m_LyricsTimerHeightAnim.m_Value, ProbeSettleT, m_CurtainTopY, m_CurtainTopInitialized);
		// This is the exact pixel-snapped rect shown in the previous render pass.
		// It is intentionally reused for both compact entry and the progressively
		// growing expanded hit area, so render bounds and hover bounds cannot drift.
		const CUIRect &HoverRect = m_HasRenderedViewRect ? m_RenderedViewRect : ProbeMetrics.m_ViewRect;
		// Keep the expanded view and slider coordinates stable until release, even
		// when the pointer is dragged beyond the panel or the cursor source closes.
		const bool ExactMiniHover = MiniMode && ProbeT < 0.001f;
		const AmfMusicPlayerLayoutPolicy::SRect HoverBody{HoverRect.x, HoverRect.y, HoverRect.w, HoverRect.h};
		const AmfMusicPlayerLayoutPolicy::SRect ExpandedHoverBody{
			ProbeMetrics.m_ExpandedRect.x, ProbeMetrics.m_ExpandedRect.y,
			ProbeMetrics.m_ExpandedRect.w, ProbeMetrics.m_ExpandedRect.h};
		const AmfMusicPlayerLayoutPolicy::SRect HoverFooter{
			m_RenderedLyricsTimerTabRect.x, m_RenderedLyricsTimerTabRect.y,
			m_RenderedLyricsTimerTabRect.w, m_RenderedLyricsTimerTabRect.h};
		const bool InsideHoverArea = ExactMiniHover ?
			AmfMusicPlayerLayoutPolicy::PointInsideBodyOrFooter(HoverBody, HoverFooter, m_HasRenderedLyricsTimerTabRect, Cursor.m_HudPos.x, Cursor.m_HudPos.y) :
			(MiniMode && ProbeT > 0.001f ?
				AmfMusicPlayerLayoutPolicy::PointInsideBodyOrFooter(ExpandedHoverBody, HoverFooter, m_HasRenderedLyricsTimerTabRect, Cursor.m_HudPos.x, Cursor.m_HudPos.y) :
				IsPointInsideRect(HoverRect, Cursor.m_HudPos, 1.5f * ProbeMetrics.m_Scale));
		const bool HoverCandidate = SliderDragging ||
			(Cursor.m_Available && InsideHoverArea);

		const float Delta = std::clamp(pOwner->Client()->RenderFrameTime(), 0.0f, 0.1f);
		if(LyricsEnabled)
		{
			m_Lyrics.TickDisplay(Delta);
			const float LyricsSlotWidth = CMusicPlayerLyrics::LyricsTextSlotWidth(CompactScale, CompactWidthScale) +
				(NewStyle ? 12.0f * CompactScale * CompactWidthScale : 0.0f);
			CompactTextSlotWidth = m_Lyrics.PreferredTextSlotWidth(pOwner->TextRender(), 5.25f * CompactScale * TextScale, LyricsSlotWidth, CompactScale, CompactWidthScale);
			MiniTextSlotWidth = m_Lyrics.PreferredTextSlotWidth(pOwner->TextRender(), MiniTitleFont, LyricsSlotWidth, CompactScale, CompactWidthScale);
			if(NewStyle)
			{
				const float NewLyricsWidth = NewMusicPlayerLyricsSlotWidth(pOwner->TextRender(), NewLyrics,
					CompactScale, TextScale, CompactWidthScale, MiniMode);
				CompactTextSlotWidth = std::max(CompactTextSlotWidth, NewLyricsWidth);
				MiniTextSlotWidth = std::max(MiniTextSlotWidth, NewLyricsWidth);
			}
		}
		const int DurationMs = std::max(40, std::max(g_Config.m_AmfAnimDuration, g_Config.m_AmfMusicPlayerAnimationMs));
		const float StyleT = AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_StyleAnim, NewStyle ? 1.0f : 0.0f, Delta, DurationMs);
		if(!FreezeNonChatLayout && !HudEditorActive)
		{
			const bool TouchTapPending =
#if defined(CONF_PLATFORM_ANDROID)
				m_TouchMousePressed && !m_TouchExpanded;
#else
				false;
#endif
			const bool TouchExpanded =
#if defined(CONF_PLATFORM_ANDROID)
				m_TouchExpanded;
#else
				false;
#endif
			const float TargetExpand = TouchExpanded || (HoverCandidate && !TouchTapPending) ? 1.0f : 0.0f;
			const float TargetGlow = HoverCandidate ? 1.0f : 0.0f;
			AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_MiniTextSlotWidthAnim, MiniTextSlotWidth, Delta, DurationMs);
			AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_CompactTextSlotWidthAnim, CompactTextSlotWidth, Delta, DurationMs);
			AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_LyricsRowsAnim, (float)NewLyricsRows, Delta, DurationMs);
			m_HoverAnim = ApproachMusicPlayerHover(m_HoverAnim, TargetGlow, Delta, DurationMs);
			if(TargetExpand > 0.5f)
			{
				if(!m_ExpandTargetOpen)
				{
					m_CurtainTopY = m_HasRenderedViewRect ? m_RenderedViewRect.y : ProbeMetrics.m_ViewRect.y;
					m_CurtainTopInitialized = true;
					m_ExpandTargetOpen = true;
					m_ExpandSettledAnim = 0.0f;
				}
				if(m_ExpandAnim < 1.0f)
				{
					m_ExpandAnim = ApproachMusicPlayerExpansion(m_ExpandAnim, 1.0f, Delta, DurationMs);
					m_ExpandSettledAnim = 0.0f;
				}
				else
					m_ExpandSettledAnim = ApproachMusicPlayerExpansion(m_ExpandSettledAnim, 1.0f, Delta, DurationMs);
			}
			else
			{
				m_ExpandTargetOpen = false;
				if(m_ExpandSettledAnim > 0.0f)
					m_ExpandSettledAnim = ApproachMusicPlayerExpansion(m_ExpandSettledAnim, 0.0f, Delta, DurationMs);
				else if(m_ExpandAnim > 0.0f)
					m_ExpandAnim = ApproachMusicPlayerExpansion(m_ExpandAnim, 0.0f, Delta, DurationMs);
				else if(m_CurtainTopInitialized)
				{
					m_ExpandSettledAnim = ApproachMusicPlayerExpansion(m_ExpandSettledAnim, 1.0f, Delta, DurationMs);
					if(m_ExpandSettledAnim >= 1.0f)
					{
						m_CurtainTopInitialized = false;
						m_ExpandSettledAnim = 0.0f;
					}
				}
			}
		}
		else if(FreezeNonChatLayout)
		{
			m_ExpandAnim = 0.0f;
			m_ExpandSettledAnim = 0.0f;
			m_CurtainTopInitialized = false;
			m_ExpandTargetOpen = false;
			m_HoverAnim = 0.0f;
		}
		else if(HudEditorActive && m_CurtainTopInitialized)
			m_CurtainTopY = ProbeMetrics.m_CompactRect.y;

		const float SizeT = MusicPlayerExpansionProgress(m_ExpandAnim);
		const float SettleT = MusicPlayerExpansionProgress(m_ExpandSettledAnim);
		const float DisplayedTextSlotWidth = MiniMode ? mix(m_MiniTextSlotWidthAnim.m_Value, m_CompactTextSlotWidthAnim.m_Value, SizeT) : m_CompactTextSlotWidthAnim.m_Value;
		SMusicPlayerMetrics Metrics = ComputeMusicPlayerMetrics(Layout, Width, Height, SizeT, PositionTextSlotWidth, DisplayedTextSlotWidth, MiniMode, ShowCover, TextScale, NewStyle, m_LyricsRowsAnim.m_Initialized ? m_LyricsRowsAnim.m_Value : (float)NewLyricsRows, StyleT);
		const bool MusicTimeInFooter = LyricsEnabled && ShowMusicTime;
		const int TimeRowCount = (MusicTimeInFooter ? 1 : 0) + (ShowServerTime ? 1 : 0);
		const float TimeRowHeight = LyricsBelowTimerBlockHeight(Metrics.m_Scale, TextScale);
		const float TimerHeightTarget = TimeRowCount * TimeRowHeight;
		const std::string MusicTimeText = MusicPlayerCurrentTimeText(DisplayPositionMs(), m_Snapshot);
		const float TimerFont = LyricsBelowTimerFont(Metrics.m_Scale, TextScale);
		const float TimerWidthTarget = TimeRowCount > 0 ? std::min(Metrics.m_ViewRect.w * 0.92f, std::max(
			ComputeMusicPlayerTextWidth(pOwner->TextRender(), MusicTimeInFooter ? MusicTimeText : std::string(), TimerFont),
			ShowServerTime ? ComputeMusicPlayerTextWidth(pOwner->TextRender(), ServerTimeText, TimerFont) : 0.0f) + LyricsBelowTimerPadX(Metrics.m_Scale, CompactWidthScale) * 2.0f) : 0.0f;
		const int AnimationDurationMs = NewStyle ?
			std::max(40, std::max(g_Config.m_AmfAnimDuration, g_Config.m_AmfMusicPlayerAnimationMs)) :
			std::max(360, std::max(g_Config.m_AmfAnimDuration, g_Config.m_AmfMusicPlayerAnimationMs));
		AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_LyricsTimerHeightAnim, TimerHeightTarget, Delta, AnimationDurationMs);
		AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_LyricsTimerWidthAnim, TimerWidthTarget, Delta, AnimationDurationMs);
		const float TimerFollowTextTarget = TimeRowCount > 0 ? (MusicTimeInFooter ? 1.0f : 0.0f) : m_LyricsTimerFollowTextAnim.m_Target;
		AmfMusicPlayerLayoutPolicy::AdvanceAnimatedScalar(m_LyricsTimerFollowTextAnim, TimerFollowTextTarget, Delta, AnimationDurationMs);

		if(Layout.m_Mode != HudLayout::POSITION_MODE_CENTER)
		{
			// Convert a legacy top-left position once, using the actual current
			// player size. Subsequent frames and saves use the stable center.
			const float CenterX = Metrics.m_CompactRect.x + Metrics.m_CompactRect.w * 0.5f;
			const float CenterY = Metrics.m_CompactRect.y + (Metrics.m_CompactRect.h + m_LyricsTimerHeightAnim.m_Value) * 0.5f;
			HudLayout::SetPosition(HudLayout::MODULE_MUSIC_PLAYER, CenterX * HudLayout::CANVAS_WIDTH / std::max(Width, 1.0f), CenterY, HudLayout::POSITION_MODE_CENTER);
			Layout = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, Width, Height);
		}
		PositionMusicPlayerMetrics(Metrics, Layout, Width, Height, SizeT, m_LyricsTimerHeightAnim.m_Value, SettleT,
			m_CurtainTopY, m_CurtainTopInitialized);

		m_HudViewRect = Metrics.m_ViewRect;
		m_HudReservation.m_Rect = m_HudViewRect;
		if(m_LyricsTimerHeightAnim.m_Value > 0.01f && m_LyricsTimerWidthAnim.m_Value > 0.01f)
			m_HudReservation.m_Rect.h += m_LyricsTimerHeightAnim.m_Value;
		m_HudReservation.m_Visible = m_HudVisibility > 0.001f;
		// A fading-out player may still render, but it must no longer reserve or
		// expose an interactive HUD area once the setting is off.
		m_HudReservation.m_Active = m_HudVisibleTarget && m_HudVisibility > 0.001f;
		m_HudReservation.m_PushAmount = m_HudVisibility;
	}
};

CMusicPlayer::CMusicPlayer() :
	m_pImpl(std::make_unique<CImpl>())
{
}

CMusicPlayer::~CMusicPlayer() = default;

void CMusicPlayer::EnsureImpl()
{
	if(!m_pImpl)
		m_pImpl = std::make_unique<CImpl>();
}

void CMusicPlayer::OnReset()
{
	InvalidateMusicPlayerTextWidthCache();
	EnsureImpl();
#if defined(CONF_PLATFORM_ANDROID)
	m_pImpl->ResetTouchState();
#endif
	// Game/snapshot lifecycle resets must not reset the independent Windows
	// Media Session timeline. The provider owns the authoritative track and
	// position; OnShutdown() remains the full teardown path.
}

bool CMusicPlayer::OnTouchState(std::vector<IInput::CTouchFingerState> &vTouchFingerStates)
{
#if !defined(CONF_PLATFORM_ANDROID)
	(void)vTouchFingerStates;
	return false;
#else
	if(!g_Config.m_ClTouchControls || !g_Config.m_AmfMusicPlayer ||
		(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK) ||
		GameClient()->m_Menus.IsActive() || GameClient()->m_Chat.IsActive() || GameClient()->m_GameConsole.IsActive() ||
		GameClient()->m_Emoticon.IsActive() || GameClient()->m_Spectator.IsActive() || GameClient()->m_AmfHudEditor.IsActive() ||
		!m_pImpl || !m_pImpl->m_HudVisibleTarget || !m_pImpl->m_HasRenderedViewRect)
	{
		if(m_pImpl)
			m_pImpl->ResetTouchState();
		return false;
	}

	const float HudWidth = MusicPlayerHudWidth(GameClient(), Graphics(), Client());
	auto ToHudPosition = [HudWidth](const vec2 &Position) {
		return Position * vec2(HudWidth, HudLayout::CANVAS_HEIGHT);
	};
	auto FindTouch = [&](const IInput::CTouchFinger &Finger) {
		return std::find_if(vTouchFingerStates.begin(), vTouchFingerStates.end(), [&](const IInput::CTouchFingerState &State) {
			return State.m_Finger == Finger;
		});
	};

	std::vector<IInput::CTouchFinger> CurrentFingers;
	CurrentFingers.reserve(vTouchFingerStates.size());
	for(const IInput::CTouchFingerState &State : vTouchFingerStates)
		CurrentFingers.push_back(State.m_Finger);

	const int64_t NowNanos = time_get_nanoseconds().count();
	if(m_pImpl->m_TouchGesture != CImpl::ETouchGesture::NONE && m_pImpl->m_TouchGestureFinger.has_value())
	{
		const auto ActiveTouch = FindTouch(*m_pImpl->m_TouchGestureFinger);
		if(ActiveTouch == vTouchFingerStates.end())
		{
			if(m_pImpl->m_TouchGesture == CImpl::ETouchGesture::OPEN_PLAYER)
			{
				const bool Inside = IsPointInsideRect(m_pImpl->m_TouchGestureStartRect,
					m_pImpl->m_TouchCursorHudPos);
				const auto Result = AmfMusicPlayerControls::UpdateTouchHold(
					m_pImpl->m_TouchHoldState, false, Inside, NowNanos);
				if(Result == AmfMusicPlayerControls::ETouchHoldResult::OPEN)
				{
					m_pImpl->m_TouchExpanded = true;
					AmfMusicPlayerControls::UpdateTouchHold(m_pImpl->m_TouchHoldState, false, Inside, NowNanos);
				}
				else if(Result == AmfMusicPlayerControls::ETouchHoldResult::SHORT_TAP)
				{
					m_pImpl->m_TouchCursorAvailable = true;
					m_pImpl->m_TouchMousePressed = true;
					m_pImpl->m_TouchMouseDown = false;
				}
			}
			else if(m_pImpl->m_TouchGesture == CImpl::ETouchGesture::PLAYER_CONTROLS)
			{
				// Keep the release position for one render pass so the existing seek and
				// volume drag state machines can finish normally.
				m_pImpl->m_TouchCursorAvailable = true;
				m_pImpl->m_TouchMouseDown = false;
			}
			m_pImpl->m_TouchGesture = CImpl::ETouchGesture::NONE;
			m_pImpl->m_TouchGestureFinger.reset();
			m_pImpl->m_TouchHoldState = AmfMusicPlayerControls::STouchHoldState{};
		}
		else
		{
			m_pImpl->m_TouchCursorHudPos = ToHudPosition(ActiveTouch->m_Position);
			if(m_pImpl->m_TouchGesture == CImpl::ETouchGesture::OPEN_PLAYER)
			{
				const bool Inside = IsPointInsideRect(m_pImpl->m_TouchGestureStartRect,
					m_pImpl->m_TouchCursorHudPos);
				const auto Result = AmfMusicPlayerControls::UpdateTouchHold(
					m_pImpl->m_TouchHoldState, true, Inside, NowNanos);
				if(Result == AmfMusicPlayerControls::ETouchHoldResult::OPEN)
					m_pImpl->m_TouchExpanded = true;
				m_pImpl->m_TouchCursorAvailable = false;
				m_pImpl->m_TouchMousePressed = false;
				m_pImpl->m_TouchMouseDown = false;
			}
			else
			{
				m_pImpl->m_TouchCursorAvailable = true;
				m_pImpl->m_TouchMouseDown = true;
			}
			vTouchFingerStates.erase(std::remove_if(vTouchFingerStates.begin(), vTouchFingerStates.end(), [&](const IInput::CTouchFingerState &State) {
				return State.m_Finger == *m_pImpl->m_TouchGestureFinger;
			}), vTouchFingerStates.end());
		}
	}

	if(m_pImpl->m_TouchGesture == CImpl::ETouchGesture::NONE)
	{
		for(const IInput::CTouchFingerState &State : vTouchFingerStates)
		{
			if(std::find(m_pImpl->m_vObservedTouchFingers.begin(), m_pImpl->m_vObservedTouchFingers.end(), State.m_Finger) !=
				m_pImpl->m_vObservedTouchFingers.end())
				continue;

			const vec2 HudPosition = ToHudPosition(State.m_Position);
			const bool Inside = IsPointInsideRect(m_pImpl->m_RenderedViewRect, HudPosition);
			if(m_pImpl->m_TouchExpanded && !Inside)
			{
				// A new touch outside the expanded panel closes it and remains available
				// to the normal game touch controls.
				m_pImpl->m_TouchExpanded = false;
				continue;
			}
			if(!Inside)
				continue;

			m_pImpl->m_TouchGestureFinger = State.m_Finger;
			m_pImpl->m_TouchCursorHudPos = HudPosition;
			m_pImpl->m_TouchGestureStartRect = m_pImpl->m_RenderedViewRect;
			if(m_pImpl->m_TouchExpanded)
			{
				m_pImpl->m_TouchGesture = CImpl::ETouchGesture::PLAYER_CONTROLS;
				m_pImpl->m_TouchCursorAvailable = true;
				m_pImpl->m_TouchMousePressed = true;
				m_pImpl->m_TouchMouseDown = true;
			}
			else
			{
				m_pImpl->m_TouchGesture = CImpl::ETouchGesture::OPEN_PLAYER;
				m_pImpl->m_TouchHoldState = {true, false, true, State.m_PressTime.count()};
				m_pImpl->m_TouchCursorAvailable = false;
				m_pImpl->m_TouchMousePressed = false;
				m_pImpl->m_TouchMouseDown = false;
			}
			vTouchFingerStates.erase(std::remove_if(vTouchFingerStates.begin(), vTouchFingerStates.end(), [&](const IInput::CTouchFingerState &TouchState) {
				return TouchState.m_Finger == State.m_Finger;
			}), vTouchFingerStates.end());
			break;
		}
	}

	m_pImpl->m_vObservedTouchFingers = std::move(CurrentFingers);
	return false;
#endif
}

void CMusicPlayer::OnShutdown()
{
	InvalidateMusicPlayerTextWidthCache();
	if(m_pImpl)
	{
		m_pImpl->Shutdown(Graphics());
		m_pImpl.reset();
	}
}

void CMusicPlayer::OnWindowResize()
{
	InvalidateMusicPlayerTextWidthCache();
	if(!m_pImpl)
		return;
#if defined(CONF_PLATFORM_ANDROID)
	m_pImpl->ResetTouchState();
#endif
	m_pImpl->ResetArtwork(Graphics());
}

CMusicPlayer::SHudReservation CMusicPlayer::HudReservation() const
{
	if(!m_pImpl)
		return SHudReservation();
	return m_pImpl->m_HudReservation;
}

float CMusicPlayer::GetHudPushOffsetForRect(const CUIRect &Rect, float CanvasWidth, float Padding) const
{
	const SHudReservation Reservation = HudReservation();
	if(!Reservation.m_Visible || !Reservation.m_Active || Reservation.m_PushAmount <= 0.0f || Rect.w <= 0.0f || Rect.h <= 0.0f)
		return 0.0f;

	const float Gap = std::max(Padding, 2.0f);
	if(!RectsOverlap(Reservation.m_Rect, Rect, Gap))
		return 0.0f;

	const float LeftX = std::clamp(Reservation.m_Rect.x - Gap - Rect.w, 0.0f, std::max(0.0f, CanvasWidth - Rect.w));
	const float RightX = std::clamp(Reservation.m_Rect.x + Reservation.m_Rect.w + Gap, 0.0f, std::max(0.0f, CanvasWidth - Rect.w));
	const float LeftOffset = LeftX - Rect.x;
	const float RightOffset = RightX - Rect.x;
	const float ChosenOffset = absolute(LeftOffset) <= absolute(RightOffset) ? LeftOffset : RightOffset;
	return ChosenOffset * Reservation.m_PushAmount;
}

float CMusicPlayer::GetHudPushDownOffsetForRect(const CUIRect &Rect, float CanvasHeight, float Padding) const
{
	const SHudReservation Reservation = HudReservation();
	if(!Reservation.m_Visible || !Reservation.m_Active || Reservation.m_PushAmount <= 0.0f || Rect.w <= 0.0f || Rect.h <= 0.0f)
		return 0.0f;

	const float Gap = std::max(Padding, 2.0f);
	if(!RectsOverlap(Reservation.m_Rect, Rect, Gap))
		return 0.0f;

	const float TargetY = std::clamp(Reservation.m_Rect.y + Reservation.m_Rect.h + Gap, 0.0f, std::max(0.0f, CanvasHeight - Rect.h));
	return std::max(0.0f, (TargetY - Rect.y) * Reservation.m_PushAmount);
}

bool CMusicPlayer::GetNowPlayingInfo(SNowPlayingInfo &Out) const
{
	Out = SNowPlayingInfo();
	if(!m_pImpl)
		return false;

	const SNowPlayingSnapshot &Snapshot = m_pImpl->m_Snapshot;
	if(!Snapshot.m_Valid)
		return false;

	Out.m_Valid = true;
	Out.m_Playing = Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING;
	Out.m_DurationMs = std::max<int64_t>(0, Snapshot.m_DurationMs);
	Out.m_PositionMs = std::max<int64_t>(0, m_pImpl->DisplayPositionMs());
	Out.m_Seed = TrackAnimationSeed(Snapshot);
	return true;
}

bool CMusicPlayer::GetHudThemeColor(ColorRGBA &Out, bool ForcePreview) const
{
	Out = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
	if(g_Config.m_AmfMusicPlayerUseColorForHud == 0)
		return false;

	const float Height = HudLayout::CANVAS_HEIGHT;
	const float Width = MusicPlayerHudWidth(GameClient(), Graphics(), Client());
	auto Layout = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, Width, Height);
	const bool BackgroundEnabled = Layout.m_BackgroundEnabled;
	const SMusicPlayerPalette Palette = (!ForcePreview && m_pImpl) ? m_pImpl->m_Palette : DefaultMusicPlayerThemePalette();
	const float HoverT = (!ForcePreview && m_pImpl) ? EaseOutCubic(m_pImpl->m_HoverAnim) : 0.0f;
	Out = MusicPlayerPanelColor(Layout.m_BackgroundColor, BackgroundEnabled, Palette, HoverT);
	Out.a *= MusicPlayerHudAlphaScale();
	return true;
}

CUIRect CMusicPlayer::GetHudEditorRect(bool ForcePreview) const
{
	if(!m_pImpl)
		return CUIRect{};
	if(!ForcePreview)
	{
		const SHudReservation Reservation = HudReservation();
		if(Reservation.m_Visible)
			return Reservation.m_Rect;
		// The editor must consume the rect produced by the real renderer. Do not
		// fall back to the old sample-track geometry when no real frame exists.
		return CUIRect{};
	}

	const float Height = HudLayout::CANVAS_HEIGHT;
	const float Width = MusicPlayerHudWidth(GameClient(), Graphics(), Client());
	auto Layout = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, Width, Height);
	const bool MiniMode = MusicPlayerMiniMode();
	const bool ShowCover = MusicPlayerCoverEnabled();
	const bool NewStyle = g_Config.m_AmfMusicPlayerStyle == 1;
	const float TextScale = MusicPlayerTextScale();
	const float LayoutScale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
	const float LayoutWidthScale = Width / std::max(HudLayout::CANVAS_WIDTH, 0.001f);
	const float CompactTitleFont = 6.6f * LayoutScale * TextScale;
	const float MiniTitleFont = 6.0f * LayoutScale * TextScale;
	SNowPlayingSnapshot PreviewSnapshot;
	PreviewSnapshot.m_Valid = true;
	PreviewSnapshot.m_Title = "Blinding Lights";
	PreviewSnapshot.m_Artist = "The Weeknd";
	PreviewSnapshot.m_DurationMs = 200000;
	PreviewSnapshot.m_PositionMs = 101000;
	const std::string TimelineText = MusicPlayerTimelineText(PreviewSnapshot, PreviewSnapshot.m_PositionMs);
	float CompactTextSlotWidth = ComputeCompactTextSlotWidth(TextRender(), TimelineText, CompactTitleFont, LayoutScale, LayoutWidthScale);
	float MiniTextSlotWidth = ComputeMiniTextSlotWidth(TextRender(), PreviewSnapshot, TimelineText, MiniTitleFont, LayoutScale, LayoutWidthScale);
	if(NewStyle && g_Config.m_AmfMusicPlayerShowLyrics != 0)
	{
		const float NewLyricsWidth = NewMusicPlayerLyricsSlotWidth(TextRender(), {}, LayoutScale, TextScale, LayoutWidthScale, MiniMode);
		CompactTextSlotWidth = std::max(CompactTextSlotWidth, NewLyricsWidth);
		MiniTextSlotWidth = std::max(MiniTextSlotWidth, NewLyricsWidth);
	}
	const SMusicPlayerMetrics Metrics = ComputeMusicPlayerMetrics(Layout, Width, Height, 0.0f, CompactTextSlotWidth, MiniTextSlotWidth, MiniMode, ShowCover, TextScale, NewStyle);
	return Metrics.m_ViewRect;
}

CUIRect CMusicPlayer::GetHudDefaultRect() const
{
	if(!m_pImpl)
		return CUIRect{};

	const float Height = HudLayout::CANVAS_HEIGHT;
	const float Width = MusicPlayerHudWidth(GameClient(), Graphics(), Client());
	auto Layout = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, Width, Height);
	const bool MiniMode = MusicPlayerMiniMode();
	const bool ShowCover = MusicPlayerCoverEnabled();
	const bool NewStyle = g_Config.m_AmfMusicPlayerStyle == 1;
	const float TextScale = MusicPlayerTextScale();
	const float LayoutScale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
	const float LayoutWidthScale = Width / std::max(HudLayout::CANVAS_WIDTH, 0.001f);
	const float CompactTitleFont = 6.6f * LayoutScale * TextScale;
	const float MiniTitleFont = 6.0f * LayoutScale * TextScale;
	const std::string TimelineText = MusicPlayerTimelineText(m_pImpl->m_Snapshot, m_pImpl->DisplayPositionMs());
	const auto NewLyrics = NewStyle && g_Config.m_AmfMusicPlayerShowLyrics != 0 ? m_pImpl->m_Lyrics.CurrentFixedPair() : CMusicPlayerLyrics::SFixedPair{};
	const int NewLyricsRows = NewStyle && g_Config.m_AmfMusicPlayerShowLyrics != 0 && m_pImpl->m_Lyrics.HasSyncedLines() ?
		1 + (NewLyrics.m_pFirst != nullptr && NewLyrics.m_pSecond != nullptr ? 1 : 0) : 0;
	float CompactTextSlotWidth = ComputeCompactTextSlotWidth(TextRender(), TimelineText, CompactTitleFont, LayoutScale, LayoutWidthScale);
	float MiniTextSlotWidth = ComputeMiniTextSlotWidth(TextRender(), m_pImpl->m_Snapshot, TimelineText, MiniTitleFont, LayoutScale, LayoutWidthScale);
	if(NewStyle && g_Config.m_AmfMusicPlayerShowLyrics != 0)
	{
		const float NewLyricsWidth = NewMusicPlayerLyricsSlotWidth(TextRender(), NewLyrics, LayoutScale, TextScale, LayoutWidthScale, MiniMode);
		CompactTextSlotWidth = std::max(CompactTextSlotWidth, NewLyricsWidth);
		MiniTextSlotWidth = std::max(MiniTextSlotWidth, NewLyricsWidth);
	}
	const bool ShowMusicTime = g_Config.m_AmfMusicPlayerShowLyrics != 0 && g_Config.m_AmfMusicPlayerShowCurrentTime != 0;
	const bool ShowServerTime = g_Config.m_AmfMusicPlayerShowServerTime != 0 && !MusicPlayerServerTimeText(GameClient()).empty();
	const float FooterHeight = ((ShowMusicTime ? 1 : 0) + (ShowServerTime ? 1 : 0)) * LyricsBelowTimerBlockHeight(LayoutScale, TextScale);
	CUIRect Rect = ComputeMusicPlayerMetrics(Layout, Width, Height, 0.0f, CompactTextSlotWidth, MiniTextSlotWidth, MiniMode, ShowCover, TextScale, NewStyle, NewLyricsRows, -1.0f, FooterHeight).m_ViewRect;
	Rect.h += FooterHeight;
	return Rect;
}

void CMusicPlayer::RenderHudEditor(bool ForcePreview)
{
	RenderMusicPlayer(ForcePreview);
}

void CMusicPlayer::OnUpdate()
{
	EnsureImpl();
	// The newer server-time option wins if an old config contains both
	// mutually exclusive time options.
	if(g_Config.m_AmfMusicPlayerShowCurrentTime && g_Config.m_AmfMusicPlayerShowServerTime)
		g_Config.m_AmfMusicPlayerShowCurrentTime = 0;
	// 2.3 removed the legacy translucent color mode. Keep existing user
	// configurations valid by migrating its value to the cover-color mode.
	g_Config.m_AmfMusicPlayerColorMode = std::clamp(g_Config.m_AmfMusicPlayerColorMode, 0, 1);
	if(m_pImpl->m_LastAppliedColorMode != g_Config.m_AmfMusicPlayerColorMode ||
		m_pImpl->m_LastAppliedStaticColor != g_Config.m_AmfMusicPlayerStaticColor)
	{
		m_pImpl->m_LastAppliedColorMode = g_Config.m_AmfMusicPlayerColorMode;
		m_pImpl->m_LastAppliedStaticColor = g_Config.m_AmfMusicPlayerStaticColor;
		m_pImpl->RefreshPaletteForConfig();
	}
	const int64_t Now = time_get();
	const bool MusicPlayerEnabled = g_Config.m_AmfMusicPlayer != 0;
	if(MusicPlayerEnabled && !m_pImpl->m_pProvider &&
		(m_pImpl->m_NextProviderCreateTick == 0 || Now >= m_pImpl->m_NextProviderCreateTick))
	{
		try
		{
			m_pImpl->m_pProvider = std::make_unique<CThreadedMusicPlaybackProvider>();
		}
		catch(...)
		{
			m_pImpl->m_pProvider.reset();
		}
		m_pImpl->m_NextProviderCreateTick = Now + 2 * time_freq();
	}
	m_pImpl->SetVisualizerPipelineEnabled(
		MusicPlayerEnabled &&
		g_Config.m_AmfMusicPlayerVisualizer != 0);
	if(!MusicPlayerEnabled && m_pImpl->m_pVisualizer)
		m_pImpl->m_pVisualizer.reset();
	if(m_pImpl->m_pVisualizer && m_pImpl->m_pVisualizer->IsEnabled() &&
		(m_pImpl->m_LastVisualizerPollTick == 0 || Now - m_pImpl->m_LastVisualizerPollTick >= time_freq() / 60))
	{
		m_pImpl->RefreshVisualizerData();
		m_pImpl->RefreshCurrentSnapshotVisualizer();
		m_pImpl->m_LastVisualizerPollTick = Now;
	}
	if(m_pImpl->m_pProvider && m_pImpl->m_ProviderEnabled != MusicPlayerEnabled)
	{
		if(MusicPlayerEnabled)
		{
			try
			{
				m_pImpl->m_pProvider->SetEnabled(true);
				m_pImpl->m_ProviderEnabled = true;
			}
			catch(...)
			{
				m_pImpl->m_pProvider.reset();
				m_pImpl->m_NextProviderCreateTick = Now + 2 * time_freq();
			}
		}
		else
		{
			try
			{
				m_pImpl->m_pProvider->SetEnabled(false);
			}
			catch(...)
			{
			}
			m_pImpl->m_ProviderEnabled = false;
		}
	}
	if(!MusicPlayerEnabled && m_pImpl->m_Snapshot.m_Valid)
	{
		m_pImpl->ResetArtwork(Graphics());
		m_pImpl->ApplySnapshot(SNowPlayingSnapshot(), Now);
	}
	if(MusicPlayerEnabled && (m_pImpl->m_LastPollTick == 0 || Now - m_pImpl->m_LastPollTick >= time_freq() / 8))
	{
		SNowPlayingSnapshot Snapshot;
		if(m_pImpl->m_pProvider && m_pImpl->m_pProvider->Poll(Snapshot))
		{
			m_pImpl->AttachVisualizerData(Snapshot);
			m_pImpl->DebugLogProviderSnapshot(Snapshot);
			m_pImpl->ApplySnapshot(std::move(Snapshot), Now);
		}
		else if(m_pImpl->m_pProvider && m_pImpl->m_pProvider->ConsumeAuthoritativeEmpty())
		{
			// An explicit native session-list/property event confirmed that the
			// selected media source no longer exists. Unlike an invalid/transient
			// provider read, this is safe evidence to clear the song and cover.
			m_pImpl->DebugLogProviderPollFailure(true);
			m_pImpl->ResetArtwork(Graphics());
			m_pImpl->ApplySnapshot(SNowPlayingSnapshot(), Now);
		}
		else
		{
			// Media Session can disappear briefly while the game reconnects or
			// changes maps. Keep the last valid snapshot and its interpolated
			// anchor until a new authoritative sample arrives; an invalid poll is
			// not evidence of a new track at 0:00.
			m_pImpl->DebugLogProviderPollFailure(true);
			m_pImpl->RefreshCurrentSnapshotVisualizer();
		}
		m_pImpl->m_LastPollTick = Now;
	}
	else if(!MusicPlayerEnabled)
		m_pImpl->m_LastPollTick = 0;

	// Keep polling now playing info even if the HUD is disabled. The visual
	// lifetime, however, follows the shared Smooth HUD semantics instead of
	// disappearing in the same frame as the config toggle.
	const bool ShowPaused = !m_pImpl->m_Snapshot.m_Valid ||
		m_pImpl->m_Snapshot.m_PlaybackState != EMusicPlaybackState::PAUSED ||
		g_Config.m_AmfMusicPlayerShowWhenPaused != 0;
	const bool ShouldRenderHud = HudLayout::IsEnabled(HudLayout::MODULE_MUSIC_PLAYER) && ShowPaused &&
		!(g_Config.m_AmfFocusMode && g_Config.m_AmfFocusModeHideMusicPlayer);
	m_pImpl->UpdateHudVisibility(this, ShouldRenderHud);
	if(g_Config.m_AmfMusicPlayerShowLyrics != 0 && m_pImpl->m_Snapshot.m_Valid)
	{
		m_pImpl->m_Lyrics.Update(
			Http(),
			m_pImpl->m_Snapshot.m_Title.c_str(),
			m_pImpl->m_Snapshot.m_Artist.c_str(),
			m_pImpl->m_Snapshot.m_Album.c_str(),
			m_pImpl->m_Snapshot.m_DurationMs,
			m_pImpl->DisplayPositionMs(),
			m_pImpl->PlaybackStateForDisplay() == EMusicPlaybackState::PLAYING,
			m_pImpl->m_Snapshot.m_LocalSyncedLyrics.c_str(), m_pImpl->m_Snapshot.m_Generation);
	}
	else
	{
		m_pImpl->m_Lyrics.Disable();
	}
	if(!ShouldRenderHud && m_pImpl->m_HudVisibility <= 0.0f)
	{
		m_pImpl->ResetHudState();
		return;
	}

	if(ShouldRenderHud)
		m_pImpl->UpdateArtwork(this);
	m_pImpl->UpdateHudReservation(this);
}

void CMusicPlayer::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;
	if(!m_pImpl)
		return;
	if(GameClient()->m_Menus.IsActive())
		return;
	if(g_Config.m_AmfFocusMode && g_Config.m_AmfFocusModeHideMusicPlayer)
		return;

	RenderMusicPlayer(false);
}

void CMusicPlayer::RenderMusicPlayer(bool ForcePreview)
{
	if(!m_pImpl)
		return;
	if(!ForcePreview && m_pImpl->m_HudVisibility <= 0.0f)
		return;

	SNowPlayingSnapshot Snapshot = m_pImpl->m_Snapshot;
	if(ForcePreview)
	{
		Snapshot = SNowPlayingSnapshot();
		Snapshot.m_Valid = true;
		Snapshot.m_Title = "Blinding Lights";
		Snapshot.m_Artist = "The Weeknd";
		Snapshot.m_Album = "After Hours";
		Snapshot.m_DurationMs = 200000;
		Snapshot.m_PositionMs = 101000;
		Snapshot.m_PlaybackState = EMusicPlaybackState::PLAYING;
		Snapshot.m_CanPrev = true;
		Snapshot.m_CanPlayPause = true;
		Snapshot.m_CanNext = true;
	}

	const float Height = HudLayout::CANVAS_HEIGHT;
	const float Width = MusicPlayerHudWidth(GameClient(), Graphics(), Client());
	auto Layout = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, Width, Height);
	const bool MiniMode = MusicPlayerMiniMode();
	const bool ShowCover = MusicPlayerCoverEnabled();
	const float TextScale = MusicPlayerTextScale();
	const float LayoutScale = std::clamp(Layout.m_Scale / 100.0f, 0.25f, 3.0f);
	const float LayoutWidthScale = Width / std::max(HudLayout::CANVAS_WIDTH, 0.001f);
	const float CompactTitleFont = 6.6f * LayoutScale * TextScale;
	const float MiniTitleFont = 6.0f * LayoutScale * TextScale;
	const float Delta = std::clamp(Client()->RenderFrameTime(), 0.0f, 0.1f);
	const bool NewStyle = g_Config.m_AmfMusicPlayerStyle == 1;
	const bool LyricsEnabled = !ForcePreview && g_Config.m_AmfMusicPlayerShowLyrics != 0;
	const bool NewLyricsVisible = NewStyle && LyricsEnabled && m_pImpl->m_Lyrics.HasSyncedLines();
	const CMusicPlayerLyrics::SFixedPair NewLyrics = NewLyricsVisible ?
		m_pImpl->m_Lyrics.CurrentFixedPair() : CMusicPlayerLyrics::SFixedPair{};
	const int NewLyricsRows = NewLyricsVisible ?
		1 + (NewLyrics.m_pFirst != nullptr && NewLyrics.m_pSecond != nullptr ? 1 : 0) : 0;
	const bool ShowMusicTime = g_Config.m_AmfMusicPlayerShowCurrentTime != 0;
	const std::string ServerTimeText = MusicPlayerServerTimeText(GameClient());
	const bool ShowServerTime = g_Config.m_AmfMusicPlayerShowServerTime != 0 && !ServerTimeText.empty();
	const int64_t DisplayPositionMs = ForcePreview ? Snapshot.m_PositionMs : m_pImpl->DisplayPositionMs();
	const std::string TimelineText = MusicPlayerTimelineText(Snapshot, DisplayPositionMs);
	const float CompactTextSlotWidthBase = ComputeCompactTextSlotWidth(TextRender(), TimelineText, CompactTitleFont, LayoutScale, LayoutWidthScale);
	const float MiniTextSlotWidthBase = ComputeMiniTextSlotWidth(TextRender(), Snapshot, TimelineText, MiniTitleFont, LayoutScale, LayoutWidthScale);
	float CompactTextSlotWidth = CompactTextSlotWidthBase;
	float MiniTextSlotWidth = MiniTextSlotWidthBase;
	if(LyricsEnabled)
	{
		const float LyricsSlotWidth = CMusicPlayerLyrics::LyricsTextSlotWidth(LayoutScale, LayoutWidthScale) +
			(NewStyle ? 12.0f * LayoutScale * LayoutWidthScale : 0.0f);
		CompactTextSlotWidth = m_pImpl->m_Lyrics.PreferredTextSlotWidth(TextRender(), 5.25f * LayoutScale * TextScale, LyricsSlotWidth, LayoutScale, LayoutWidthScale);
		MiniTextSlotWidth = m_pImpl->m_Lyrics.PreferredTextSlotWidth(TextRender(), MiniTitleFont, LyricsSlotWidth, LayoutScale, LayoutWidthScale);
		if(NewStyle)
		{
			const float NewLyricsWidth = NewMusicPlayerLyricsSlotWidth(TextRender(), NewLyrics,
				LayoutScale, TextScale, LayoutWidthScale, MiniMode);
			CompactTextSlotWidth = std::max(CompactTextSlotWidth, NewLyricsWidth);
			MiniTextSlotWidth = std::max(MiniTextSlotWidth, NewLyricsWidth);
		}
	}
	const int NumBars = MusicPlayerVisualizerColumns();
	Graphics()->MapScreen(0.0f, 0.0f, Width, Height);

	const bool BackgroundEnabled = Layout.m_BackgroundEnabled;
	const unsigned BackgroundColor = Layout.m_BackgroundColor;
	const CUIRect UiScreen = *Ui()->Screen();
	const vec2 WindowSize(std::max(1.0f, (float)Graphics()->WindowWidth()), std::max(1.0f, (float)Graphics()->WindowHeight()));
	const float PixelWidth = Width / WindowSize.x;
	const bool HudEditorActive = GameClient()->m_AmfHudEditor.IsActive();
	SMusicPlayerCursor Cursor = (ForcePreview || HudEditorActive) ? SMusicPlayerCursor{} : GetMusicPlayerCursor(GameClient(), Graphics(), Input(), Ui(), Width, Height);
#if defined(CONF_PLATFORM_ANDROID)
	if(!ForcePreview && !HudEditorActive && m_pImpl->m_TouchCursorAvailable)
		Cursor = {true, m_pImpl->m_TouchCursorHudPos};
#endif
	const float Visibility = ForcePreview ? 1.0f : m_pImpl->m_HudVisibility;

	const float ExpandT = ForcePreview ? 0.0f : MusicPlayerExpansionProgress(m_pImpl->m_ExpandAnim);
	const float HoverT = ForcePreview ? 1.0f : EaseOutCubic(m_pImpl->m_HoverAnim);
	const float AnimatedMiniTextSlotWidth = m_pImpl->m_MiniTextSlotWidthAnim.m_Initialized ? m_pImpl->m_MiniTextSlotWidthAnim.m_Value : MiniTextSlotWidth;
	const float AnimatedCompactTextSlotWidth = m_pImpl->m_CompactTextSlotWidthAnim.m_Initialized ? m_pImpl->m_CompactTextSlotWidthAnim.m_Value : CompactTextSlotWidth;
	const float AnimatedTextSlotWidth = ForcePreview ?
						(MiniMode ? MiniTextSlotWidth : CompactTextSlotWidth) :
						(MiniMode ? mix(AnimatedMiniTextSlotWidth, AnimatedCompactTextSlotWidth, ExpandT) : AnimatedCompactTextSlotWidth);
	const float PositionTextSlotWidth = LyricsEnabled ? (MiniMode ? MiniTextSlotWidthBase : CompactTextSlotWidthBase) : (MiniMode ? MiniTextSlotWidth : CompactTextSlotWidth);
	const float AnimatedLyricsRows = ForcePreview ? (float)NewLyricsRows :
		(m_pImpl->m_LyricsRowsAnim.m_Initialized ? m_pImpl->m_LyricsRowsAnim.m_Value : (float)NewLyricsRows);
	const float StyleT = ForcePreview || !m_pImpl->m_StyleAnim.m_Initialized ? (NewStyle ? 1.0f : 0.0f) : m_pImpl->m_StyleAnim.m_Value;
	const float FooterHeight = ForcePreview ? 0.0f : m_pImpl->m_LyricsTimerHeightAnim.m_Value;
	const float SettleT = ForcePreview ? 0.0f : MusicPlayerExpansionProgress(m_pImpl->m_ExpandSettledAnim);
	const SMusicPlayerMetrics Metrics = ComputeMusicPlayerMetrics(Layout, Width, Height, ExpandT, PositionTextSlotWidth, AnimatedTextSlotWidth, MiniMode, ShowCover, TextScale, NewStyle, AnimatedLyricsRows, StyleT, FooterHeight, SettleT,
		m_pImpl->m_CurtainTopY, m_pImpl->m_CurtainTopInitialized && !ForcePreview);
	const bool CompactMiniLayout = MiniMode && ExpandT < 0.001f &&
					       absolute(Metrics.m_ViewRect.w - Metrics.m_CompactRect.w) < 0.001f &&
					       absolute(Metrics.m_ViewRect.h - Metrics.m_CompactRect.h) < 0.001f;
	const float TextT = CompactMiniLayout ? 1.0f : ExpandT;
	const float ControlsT = CompactMiniLayout ? 0.0f : ExpandT;
	const float Scale = Metrics.m_Scale;
	const float WidthScale = Metrics.m_WidthScale;
	CUIRect View = ForcePreview || m_pImpl->m_HudViewRect.w <= 0.0f ? Metrics.m_ViewRect : m_pImpl->m_HudViewRect;
	const float ViewCenterX = View.x + View.w * 0.5f;
	AmfMusicPlayerLayoutPolicy::SnapCenteredRectXToPixelGrid(PixelWidth, ViewCenterX, View.x, View.w);
	if(!ForcePreview)
	{
		// UpdateHudReservation performs the next frame's hit test against this
		// exact, pixel-snapped visual rect.
		m_pImpl->m_RenderedViewRect = View;
		m_pImpl->m_HasRenderedViewRect = true;
	}
	const float UiFontScale = UiScreen.h / std::max(Height, 1.0f);

	const SMusicPlayerPalette Palette = ForcePreview ?
						    BuildPaletteFromAccent(g_Config.m_AmfMusicPlayerColorMode == 0 ? color_cast<ColorRGBA>(ColorHSLA(g_Config.m_AmfMusicPlayerStaticColor)) : DefaultPreviewAccentForColorMode(g_Config.m_AmfMusicPlayerColorMode)) :
						    m_pImpl->m_Palette;
	const bool CoverColorMode = IsCoverVisualizerColorMode();
	const bool StaticVisualizerColorMode = IsStaticVisualizerColorMode();
	ColorRGBA PanelColor = MusicPlayerPanelColor(BackgroundColor, BackgroundEnabled, Palette, HoverT);
	ColorRGBA GlowColor = ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
	PanelColor.a *= MusicPlayerHudAlphaScale() * Visibility;
	GlowColor.a *= MusicPlayerHudAlphaScale() * Visibility;
	const float OuterPad = 0.42f * Scale + HoverT * 0.48f * Scale;
	const bool MusicTimeInFooter = LyricsEnabled && ShowMusicTime;
	const int TimeRowCount = (MusicTimeInFooter ? 1 : 0) + (ShowServerTime ? 1 : 0);
	const float LyricsTimerFooterH = m_pImpl->m_LyricsTimerHeightAnim.m_Value;
	const float LyricsTimerTabW = m_pImpl->m_LyricsTimerWidthAnim.m_Value;
	const bool DrawLyricsTimerTab = LyricsTimerFooterH > 0.05f && LyricsTimerTabW > 0.05f;

	if(GlowColor.a > 0.001f)
	{
		const int Corners = HudLayout::BackgroundCorners(IGraphics::CORNER_ALL, View.x - OuterPad, View.y - OuterPad, View.w + OuterPad * 2.0f, View.h + OuterPad * 2.0f, Width, Height);
		Graphics()->DrawRect(View.x - OuterPad, View.y - OuterPad, View.w + OuterPad * 2.0f, View.h + OuterPad * 2.0f, GlowColor, Corners, Metrics.m_Rounding + OuterPad);
	}
	if(BackgroundEnabled)
	{
		const int Corners = HudLayout::BackgroundCorners(IGraphics::CORNER_ALL, View.x, View.y, View.w, View.h, Width, Height);
		Graphics()->DrawRect(View.x, View.y, View.w, View.h, PanelColor, Corners, Metrics.m_Rounding);
	}
	else
	{
		const int Corners = HudLayout::BackgroundCorners(IGraphics::CORNER_ALL, View.x, View.y, View.w, View.h, Width, Height);
		Graphics()->DrawRect(View.x, View.y, View.w, View.h, PanelColor, Corners, Metrics.m_Rounding);
	}

	CUIRect Content = View;
	Content.Margin(1.70f * Scale, &Content);

	const bool RenderMiniLayout = CompactMiniLayout;
	const bool MiniFullTransition = MiniMode && !RenderMiniLayout;
	const bool RenderCover = ShowCover;
	const bool RenderVisualizer = g_Config.m_AmfMusicPlayerVisualizer != 0;
	auto MixHudRect = [](const CUIRect &From, const CUIRect &To, float T) {
		return CUIRect{mix(From.x, To.x, T), mix(From.y, To.y, T), mix(From.w, To.w, T), mix(From.h, To.h, T)};
	};
	const float VisualW = MusicPlayerVisualizerWidth(RenderMiniLayout, Scale, WidthScale, ExpandT);
	const bool HasMusic = Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING;
	const float VisualH = RenderMiniLayout ?
		mix(std::max(0.0f, View.h - 1.8f * Scale), std::min(7.0f * Scale, std::max(0.0f, View.h - 2.0f * Scale)), StyleT) :
		(HasMusic ? (8.2f * Scale + ExpandT * 2.1f * Scale) : (3.6f * Scale + ExpandT * 0.6f * Scale));
	CUIRect ArtRect{};
	CUIRect VisualRect{};
	CUIRect TextArea = Content;
	CUIRect MiniFullTransitionVisualRect{};
	CUIRect MiniFullTransitionLayoutTextArea{};
	CUIRect FullCenteredTransitionTextArea{};
	const float FullSizeTopBandHeight = 25.0f * Scale;
	if(RenderMiniLayout)
	{
		const float MiniVisualPad = 1.05f * Scale * WidthScale;
		const float MiniCoverPad = 0.95f * Scale * WidthScale;
		const float MiniArtSize = RenderCover ? std::max(0.0f, mix(View.h - 1.7f * Scale, std::min(8.5f * Scale, View.h - 2.0f * Scale), StyleT)) : 0.0f;
		ArtRect = {Content.x + (RenderCover ? 0.1f * Scale * WidthScale : 0.0f), View.y + (View.h - MiniArtSize) * 0.5f, MiniArtSize, MiniArtSize};
		VisualRect = RenderVisualizer ?
			CUIRect{View.x + View.w - 1.70f * Scale * WidthScale - VisualW, View.y + (View.h - VisualH) * 0.5f, VisualW, VisualH} :
			CUIRect{View.x + View.w, View.y, 0.0f, 0.0f};
		TextArea = Content;
		if(RenderCover)
			TextArea.x = ArtRect.x + ArtRect.w + MiniCoverPad;
		TextArea.w = RenderVisualizer ? std::max(0.0f, VisualRect.x - MiniVisualPad - TextArea.x) : std::max(0.0f, Content.x + Content.w - TextArea.x);
	}
	else
	{
		const float VisualPad = 1.15f * Scale * WidthScale;
		// Keep the pre-layout-editor Full Size top band fixed while the added
		// controls extend the panel downward.
		const float ArtSize = RenderCover ? std::min(FullSizeTopBandHeight - 1.6f * Scale, 13.2f * Scale + ExpandT * 2.2f * Scale) : 0.0f;
		ArtRect = {Content.x + (RenderCover ? 0.1f * Scale * WidthScale : 0.0f), View.y + (FullSizeTopBandHeight - ArtSize) * 0.5f, ArtSize, ArtSize};
		VisualRect = RenderVisualizer ?
			CUIRect{View.x + View.w - 1.95f * Scale * WidthScale - VisualW, View.y + (FullSizeTopBandHeight - VisualH) * 0.5f, VisualW, VisualH} :
			CUIRect{View.x + View.w, View.y, 0.0f, 0.0f};
		if(RenderCover)
			TextArea.x = ArtRect.x + ArtRect.w + 1.15f * Scale * WidthScale;
		TextArea.w = RenderVisualizer ? std::max(0.0f, VisualRect.x - VisualPad - TextArea.x) : std::max(0.0f, Content.x + Content.w - TextArea.x);
		if(MiniFullTransition)
		{
			const CUIRect FullArtRect = ArtRect;
			const CUIRect FullVisualRect = VisualRect;
			const CUIRect FullTextArea = TextArea;
			const float MiniVisualW = MusicPlayerVisualizerWidth(true, Scale, WidthScale, 0.0f);
			const CUIRect &CompactView = Metrics.m_CompactRect;
			CUIRect CompactContent = CompactView;
			CompactContent.Margin(1.70f * Scale, &CompactContent);
			const float MiniVisualH = mix(std::max(0.0f, Metrics.m_CompactH - 1.8f * Scale),
				std::min(7.0f * Scale, std::max(0.0f, Metrics.m_CompactH - 2.0f * Scale)), StyleT);
			const float MiniArtSize = RenderCover ?
				std::max(0.0f, mix(Metrics.m_CompactH - 1.7f * Scale, std::min(8.5f * Scale, Metrics.m_CompactH - 2.0f * Scale), StyleT)) : 0.0f;
			const CUIRect MiniArtRect{CompactContent.x + (RenderCover ? 0.1f * Scale * WidthScale : 0.0f),
				CompactView.y + (Metrics.m_CompactH - MiniArtSize) * 0.5f, MiniArtSize, MiniArtSize};
			const CUIRect MiniVisualRect = RenderVisualizer ? CUIRect{
				CompactView.x + CompactView.w - 1.70f * Scale * WidthScale - MiniVisualW,
				CompactView.y + (Metrics.m_CompactH - MiniVisualH) * 0.5f, MiniVisualW, MiniVisualH} :
				CUIRect{CompactView.x + CompactView.w, CompactView.y, 0.0f, 0.0f};
			CUIRect MiniTextArea = CompactContent;
			if(RenderCover)
				MiniTextArea.x = MiniArtRect.x + MiniArtRect.w + 0.95f * Scale * WidthScale;
			MiniTextArea.w = RenderVisualizer ?
				std::max(0.0f, MiniVisualRect.x - 1.05f * Scale * WidthScale - MiniTextArea.x) :
				std::max(0.0f, CompactContent.x + CompactContent.w - MiniTextArea.x);

			MiniFullTransitionVisualRect = MiniVisualRect;
			MiniFullTransitionLayoutTextArea = MiniTextArea;
			if(NewStyle)
			{
				const float MiniTextInset = 0.35f * Scale * WidthScale;
				const float MiniTextRightInset = 0.25f * Scale * WidthScale;
				MiniFullTransitionLayoutTextArea.x += MiniTextInset;
				MiniFullTransitionLayoutTextArea.w = std::max(0.0f, MiniFullTransitionLayoutTextArea.w - MiniTextInset - MiniTextRightInset);
				const float MiniSlotWidth = std::max(0.0f, AnimatedTextSlotWidth + 0.20f * Scale * WidthScale);
				MiniFullTransitionLayoutTextArea.w = std::min(MiniFullTransitionLayoutTextArea.w, MiniSlotWidth);
			}

			const float TextCenterX = View.x + View.w * 0.5f;
			const float FullTextRight = RenderVisualizer ? FullVisualRect.x : Content.x + Content.w;
			const float FullTextHalfW = std::max(0.0f, std::min(TextCenterX - FullTextArea.x, FullTextRight - TextCenterX));
			FullCenteredTransitionTextArea = FullTextHalfW > 0.0f ?
				CUIRect{TextCenterX - FullTextHalfW, FullTextArea.y, FullTextHalfW * 2.0f, FullTextArea.h} : FullTextArea;

			ArtRect = MixHudRect(MiniArtRect, FullArtRect, ExpandT);
			VisualRect = MixHudRect(MiniVisualRect, FullVisualRect, ExpandT);
			TextArea = MixHudRect(MiniTextArea, FullTextArea, ExpandT);
		}
	}
	const float TextRight = RenderVisualizer ? VisualRect.x : (Content.x + Content.w);
	const float TextCenterX = View.x + View.w * 0.5f;
	const float TextHalfW = std::max(0.0f, std::min(TextCenterX - TextArea.x, TextRight - TextCenterX));
	CUIRect CenteredTextArea = TextHalfW > 0.0f ? CUIRect{TextCenterX - TextHalfW, TextArea.y, TextHalfW * 2.0f, TextArea.h} : TextArea;
	CUIRect LayoutTextArea = RenderMiniLayout ? TextArea : CenteredTextArea;
	if(RenderMiniLayout)
	{
		const float MiniTextInset = 0.35f * Scale * WidthScale;
		const float MiniTextRightInset = 0.25f * Scale * WidthScale;
		LayoutTextArea.x += MiniTextInset;
		LayoutTextArea.w = std::max(0.0f, LayoutTextArea.w - MiniTextInset - MiniTextRightInset);
		const float MiniSlotWidth = std::max(0.0f, AnimatedTextSlotWidth + 0.20f * Scale * WidthScale);
		LayoutTextArea.w = std::min(LayoutTextArea.w, MiniSlotWidth);
	}
	else if(MiniFullTransition)
		LayoutTextArea = MixHudRect(MiniFullTransitionLayoutTextArea, FullCenteredTransitionTextArea, ExpandT);
	const CUIRect LyricsTimerTab = DrawLyricsTimerTab ? MakeLyricsTimerTabRect(View, LyricsTimerTabW, LyricsTimerFooterH, TextArea, m_pImpl->m_LyricsTimerFollowTextAnim.m_Value) : CUIRect();
	if(!ForcePreview)
	{
		m_pImpl->m_HasRenderedLyricsTimerTabRect = DrawLyricsTimerTab;
		if(DrawLyricsTimerTab)
			m_pImpl->m_RenderedLyricsTimerTabRect = LyricsTimerTab;
	}
	if(DrawLyricsTimerTab)
	{
		Graphics()->DrawRect(LyricsTimerTab.x, LyricsTimerTab.y, LyricsTimerTab.w, LyricsTimerTab.h, PanelColor, IGraphics::CORNER_B, std::min(Metrics.m_Rounding, LyricsTimerTab.h * 0.42f));
	}

	const float ArtRounding = NewStyle ? std::min(2.6f * Scale, ArtRect.w * 0.18f) : std::min(2.4f * Scale, ArtRect.w * 0.22f);
	IGraphics::CTextureHandle ArtTexture;
	if(RenderCover && ArtRect.w > 0.0f &&
		!m_pImpl->m_vArtFrames.empty() &&
		MediaDecoder::GetCurrentFrameTexture(m_pImpl->m_vArtFrames, m_pImpl->m_ArtAnimated, m_pImpl->m_ArtAnimationStart, ArtTexture) &&
		ArtTexture.IsValid())
	{
		Graphics()->DrawRect(ArtRect.x, ArtRect.y, ArtRect.w, ArtRect.h, WithAlpha(MixColor(Palette.m_Mid, Palette.m_Dark, 0.42f), (0.38f + 0.08f * HoverT) * Visibility), IGraphics::CORNER_ALL, ArtRounding);
		DrawRoundedTexture(Graphics(), ArtTexture, ArtRect, ArtRounding, m_pImpl->m_ArtWidth, m_pImpl->m_ArtHeight, MusicArtCropProfile(Snapshot.m_ServiceId), Visibility);
	}
	else if(RenderCover && ArtRect.w > 0.0f)
	{
		DrawNoMediaNote(Ui(), TextRender(), ArtRect, Visibility);
	}
	const bool ExactMiniHover = RenderMiniLayout && ExpandT < 0.001f;
	const AmfMusicPlayerLayoutPolicy::SRect PlayerHoverBody{View.x, View.y, View.w, View.h};
	const AmfMusicPlayerLayoutPolicy::SRect PlayerHoverFooter{LyricsTimerTab.x, LyricsTimerTab.y, LyricsTimerTab.w, LyricsTimerTab.h};
	const bool PlayerHovered = !ForcePreview && Cursor.m_Available && (ExactMiniHover ?
		AmfMusicPlayerLayoutPolicy::PointInsideBodyOrFooter(PlayerHoverBody, PlayerHoverFooter, DrawLyricsTimerTab, Cursor.m_HudPos.x, Cursor.m_HudPos.y) :
		IsPointInsideRect(View, Cursor.m_HudPos, 1.5f * Scale));
	const std::string TrackTitle = MusicPlayerPrimaryText(Snapshot);
	const bool ShowTimeline = !NewStyle && ShowMusicTime && !LyricsEnabled && Snapshot.m_Valid && Snapshot.m_DurationMs > 0 && (RenderMiniLayout || !PlayerHovered);
	const std::string Title = ShowTimeline ? TimelineText : TrackTitle;
	const std::string Artist = Snapshot.m_Artist.empty() ? Localize("Unknown artist") : Snapshot.m_Artist;
	const float CollapsedTitleFont = (NewStyle ? 5.25f : (LyricsEnabled ? (MiniMode ? 6.0f : 5.25f) : 6.0f)) * Scale * TextScale;
	const float ExpandedTitleFont = (NewStyle ? 5.25f : (LyricsEnabled ? (MiniMode ? 6.0f : 5.25f) : (ShowTimeline ? 6.6f : 5.25f))) * Scale * TextScale;
	const float TitleFont = MiniFullTransition ? mix(CollapsedTitleFont, ExpandedTitleFont, ExpandT) :
		(NewStyle ? 5.25f : (LyricsEnabled ? (MiniMode ? 6.0f : 5.25f) : (RenderMiniLayout ? 6.0f : (ShowTimeline ? 6.6f : 5.25f)))) * Scale * TextScale;
	const float ArtistFont = 3.45f * Scale * TextScale;
	const bool ShowArtist = NewStyle ? Snapshot.m_Valid :
		(MiniFullTransition ? ExpandT > 0.001f : (!RenderMiniLayout && TextT > 0.38f && ExpandT > 0.42f));
	const bool MiniControlsVisible = RenderMiniLayout && Cursor.m_Available && PlayerHovered;
	CUIRect TitleRect = LayoutTextArea;
	TitleRect.h = TitleFont + (RenderMiniLayout ? 1.2f : 1.8f) * Scale;
	const float TextBandHeight = RenderMiniLayout ? View.h : FullSizeTopBandHeight;
	TitleRect.y = ShowArtist ? View.y + (ShowTimeline ? 3.4f : 4.0f) * Scale : View.y + (TextBandHeight - TitleRect.h) * 0.5f - (RenderMiniLayout ? 0.0f : 0.1f * Scale);
	CUIRect ArtistRect = LayoutTextArea;
	ArtistRect.h = ArtistFont + 1.6f * Scale;
	ArtistRect.y = TitleRect.y + TitleRect.h - 0.9f * Scale;
	if(!RenderMiniLayout)
		ArtistRect.y += std::min(3.0f * Height / WindowSize.y, 0.75f * Scale) * (MiniFullTransition ? ExpandT : 1.0f);
	if(!LyricsEnabled && ShowTimeline)
	{
		const float PixelHeight = Height / WindowSize.y;
		TitleRect.x += 2.0f * PixelWidth;
		TitleRect.y -= 1.0f * PixelHeight;
	}
	CUIRect NewCurrentLyricsRect{};
	CUIRect NewNextLyricsRect{};
	const float NewCurrentLyricsFont = AmfMusicPlayerLayoutPolicy::AdvancedLyricsFont(Scale, TextScale, MiniMode);
	const float NewNextLyricsFont = NewCurrentLyricsFont;
	float NewTextContentBottom = ShowArtist ? ArtistRect.y + ArtistRect.h : TitleRect.y + TitleRect.h;
	if(NewStyle)
	{
		TitleRect.h = TitleFont + 0.3f * Scale;
		TitleRect.y = View.y + (RenderMiniLayout ? 0.7f : 0.8f) * Scale;
		ArtistRect.h = ArtistFont + 0.25f * Scale;
		ArtistRect.y = TitleRect.y + TitleRect.h + 0.25f * Scale;
		NewTextContentBottom = ArtistRect.y + ArtistRect.h;
		if(NewLyricsRows > 0)
		{
			NewCurrentLyricsRect = LayoutTextArea;
			NewCurrentLyricsRect.y = NewTextContentBottom + 0.45f * Scale;
			NewCurrentLyricsRect.h = NewCurrentLyricsFont + 0.2f * Scale;
			NewTextContentBottom = NewCurrentLyricsRect.y + NewCurrentLyricsRect.h;
			if(NewLyricsRows > 1)
			{
				NewNextLyricsRect = LayoutTextArea;
				NewNextLyricsRect.y = NewTextContentBottom + 0.35f * Scale;
				NewNextLyricsRect.h = NewNextLyricsFont + 0.16f * Scale;
				NewTextContentBottom = NewNextLyricsRect.y + NewNextLyricsRect.h;
			}
		}
	}
	if(MiniFullTransition)
	{
		const CUIRect &CompactView = Metrics.m_CompactRect;
		const CUIRect &ExpandedView = Metrics.m_ExpandedRect;
		const float MiniTitleHeight = CollapsedTitleFont + (NewStyle ? 0.3f : 1.2f) * Scale;
		const float FullTitleHeight = ExpandedTitleFont + (NewStyle ? 0.3f : 1.8f) * Scale;
		const float MiniTitleY = NewStyle ? CompactView.y + 0.7f * Scale : CompactView.y + (CompactView.h - MiniTitleHeight) * 0.5f;
		const float FullTitleY = NewStyle ? ExpandedView.y + 0.8f * Scale :
			(ShowArtist ? ExpandedView.y + (ShowTimeline ? 3.4f : 4.0f) * Scale :
				ExpandedView.y + (FullSizeTopBandHeight - FullTitleHeight) * 0.5f - 0.1f * Scale);
		const float TimelineNudge = !LyricsEnabled && ShowTimeline ? Height / WindowSize.y : 0.0f;
		TitleRect.h = mix(MiniTitleHeight, FullTitleHeight, ExpandT);
		TitleRect.y = mix(MiniTitleY, FullTitleY, ExpandT) - TimelineNudge;
	}

	if(RenderVisualizer && (!RenderMiniLayout || !MiniControlsVisible))
	{
		const float PositionMs = ForcePreview ? (float)Snapshot.m_PositionMs : m_pImpl->VisualPositionMs(Delta);
		m_pImpl->SubmitVisualizerLevels(Snapshot, (int64_t)PositionMs, NumBars);
		const auto aVisualizerLevels = m_pImpl->VisualizerLevels();

		const bool SoftRounding = IsSoftVisualizerRounding();
		const float VisualStyleT = MiniFullTransition ? ExpandT : (RenderMiniLayout ? 0.0f : 1.0f);
		const float VisualInnerPadX = mix(MusicPlayerVisualizerInnerPadX(true, Scale, WidthScale), MusicPlayerVisualizerInnerPadX(false, Scale, WidthScale), VisualStyleT);
		const float VisualInnerPadY = mix(std::max(0.8f, 0.9f * Scale), 0.20f * Scale, VisualStyleT);
		const float VisualInnerW = std::max(0.0f, VisualRect.w - VisualInnerPadX * 2.0f);
		const float VisualInnerH = std::max(0.0f, VisualRect.h - VisualInnerPadY * 2.0f);
		const float Gap = mix(MusicPlayerVisualizerGap(true, Scale, WidthScale), MusicPlayerVisualizerGap(false, Scale, WidthScale), VisualStyleT);
		const float RequestedBarW = mix(MusicPlayerVisualizerBarWidth(true, Scale, WidthScale), MusicPlayerVisualizerBarWidth(false, Scale, WidthScale), VisualStyleT);
		const float BarW = std::max(PixelWidth, std::min(RequestedBarW, (VisualInnerW - Gap * (NumBars - 1)) / std::max(1.0f, (float)NumBars)));
		const float BarsTotalW = NumBars * BarW + (NumBars - 1) * Gap;
		const float BarsStartX = VisualRect.x + VisualInnerPadX + std::max(0.0f, (VisualInnerW - BarsTotalW) * 0.5f);
		const float LaneH = std::max(mix(2.8f * Scale, 5.2f * Scale, VisualStyleT), VisualInnerH);
		const float LaneY = VisualRect.y + VisualInnerPadY + (VisualInnerH - LaneH) * 0.5f;
		const float BaseMidY = LaneY + LaneH * 0.5f;
		const int VisualizerMode = std::clamp(g_Config.m_AmfMusicPlayerVisualizerMode, 0, 2);
		const bool CenterMode = VisualizerMode == 1;
		const bool UpMode = VisualizerMode == 2;
		const bool UseCoverVisualizerColor = CoverColorMode && (m_pImpl->m_HasCoverTint || m_pImpl->m_HasCoverBarTint);
		const bool CursorOverCompact = Cursor.m_Available && IsPointInsideRect(Metrics.m_CompactRect, Cursor.m_HudPos, 1.5f * Scale);
		const float ExpansionAlpha = MiniFullTransition && CursorOverCompact ? ExpandT : 1.0f;
		const float ContentAlpha = std::clamp((0.86f + 0.08f * HoverT) * Visibility * ExpansionAlpha, 0.0f, 1.0f);
		const std::array<ColorRGBA, COVER_BAR_TINT_CELLS> &aVisualizerBarColors = m_pImpl->UpdateVisualizerBarColors(NumBars, Delta, UseCoverVisualizerColor);
		const float BarsMaxHalf = std::max(0.95f, VisualInnerH * 0.48f);
		const float BarsDotHalf = std::max(0.55f, std::min(BarsMaxHalf, BarW * 0.42f));
		// Soft = full-width rounded pills; Cube = thinner sharp bars.
		float DrawW = SoftRounding ? BarW : std::max(PixelWidth, BarW * 0.82f);
		float SlotStep = BarW + Gap;
		float BarsOriginX = BarsStartX;
		float BarInsetX = (BarW - DrawW) * 0.5f;
		// Lock Cube geometry to whole screen pixels so every column matches
		// (subpixel X otherwise makes bars 1/2/5 thinner than 3/4).
		if(!SoftRounding && PixelWidth > 0.0f)
		{
			DrawW = std::max(PixelWidth, roundf(DrawW / PixelWidth) * PixelWidth);
			SlotStep = std::max(DrawW, roundf(SlotStep / PixelWidth) * PixelWidth);
			BarsOriginX = roundf(BarsStartX / PixelWidth) * PixelWidth;
			BarInsetX = roundf(((BarW - DrawW) * 0.5f) / PixelWidth) * PixelWidth;
		}
		for(int i = 0; i < NumBars; ++i)
		{
			const float Activity = std::clamp(aVisualizerLevels[i], 0.0f, 1.0f);
			const float HalfLen = BarsDotHalf + (BarsMaxHalf - BarsDotHalf) * Activity;
			const float FullH = HalfLen * 2.0f;
			const float BarRounding = SoftRounding ? std::min(DrawW, FullH) * 0.5f : 0.0f;
			const float BX = BarsOriginX + i * SlotStep + BarInsetX;
			float BY = BaseMidY - HalfLen;
			if(!CenterMode)
				BY = UpMode ? LaneY : (LaneY + LaneH - FullH);

			ColorRGBA BarColor = ResolveVisualizerBarColor(
				UseCoverVisualizerColor,
				StaticVisualizerColorMode,
				m_pImpl->m_HasCoverBarTint,
				m_pImpl->m_HasCoverTint,
				aVisualizerBarColors,
				i,
				ContentAlpha);
			Graphics()->DrawRect(BX, BY, DrawW, FullH, BarColor, IGraphics::CORNER_ALL, BarRounding);
		}
	}

	const float NewControlsClearance = NewStyle ? AmfMusicPlayerLayoutPolicy::AdvancedControlsOffset(Scale, TextScale, AnimatedLyricsRows, MiniMode) : 0.0f;
	const float ControlsYOffset = RenderMiniLayout ? 0.0f : (1.0f - ControlsT) * 0.75f * Scale;
	auto ToLayoutRect = [](const CUIRect &Rect) { return AmfMusicPlayerLayoutPolicy::SRect{Rect.x, Rect.y, Rect.w, Rect.h}; };
	auto FromLayoutRect = [](const AmfMusicPlayerLayoutPolicy::SRect &Rect) { return CUIRect{Rect.m_X, Rect.m_Y, Rect.m_W, Rect.m_H}; };
	const auto FullSizeGeometry = AmfMusicPlayerLayoutPolicy::ComputeFullSizeControlGeometry(
		ToLayoutRect(View), ToLayoutRect(Content), NewStyle ? NewTextContentBottom : (ShowArtist ? ArtistRect.y + ArtistRect.h : TitleRect.y + TitleRect.h),
		Scale, WidthScale, ControlsYOffset, PixelWidth, RenderMiniLayout ? 0.0f : NewControlsClearance, NewStyle);
	const float FullSizeButtonBottom = std::max({
		FullSizeGeometry.m_Previous.m_Y + FullSizeGeometry.m_Previous.m_H,
		FullSizeGeometry.m_PlayPause.m_Y + FullSizeGeometry.m_PlayPause.m_H,
		FullSizeGeometry.m_Next.m_Y + FullSizeGeometry.m_Next.m_H});
	const float ViewBottom = View.y + View.h;
	const float TransportClearance = std::min(ViewBottom - FullSizeButtonBottom,
		FullSizeGeometry.m_CurrentTime.m_Y - 0.1f * Scale - FullSizeButtonBottom);
	const float TransportReveal = std::clamp(TransportClearance / std::max(4.0f * Scale, 0.001f), 0.0f, 1.0f);
	const float ControlsRenderT = RenderMiniLayout ? HoverT : ControlsT * TransportReveal;
	const float SeekButtonBottom = std::max({
		FullSizeGeometry.m_PreviousHitbox.m_Y + FullSizeGeometry.m_PreviousHitbox.m_H,
		FullSizeGeometry.m_PlayPauseHitbox.m_Y + FullSizeGeometry.m_PlayPauseHitbox.m_H,
		FullSizeGeometry.m_NextHitbox.m_Y + FullSizeGeometry.m_NextHitbox.m_H});
	const float SeekTopClearance = FullSizeGeometry.m_SeekHitbox.m_Y - SeekButtonBottom;
	const float SeekBottomClearance = FullSizeGeometry.m_CurrentTime.m_Y -
		(FullSizeGeometry.m_SeekHitbox.m_Y + FullSizeGeometry.m_SeekHitbox.m_H) - 0.1f * Scale;
	const float SeekReveal = std::clamp(std::min(SeekTopClearance, SeekBottomClearance) / std::max(0.6f * Scale, 0.001f), 0.0f, 1.0f);
	const float VolumeBottom = std::max({
		FullSizeGeometry.m_MuteHitbox.m_Y + FullSizeGeometry.m_MuteHitbox.m_H,
		FullSizeGeometry.m_VolumeHitbox.m_Y + FullSizeGeometry.m_VolumeHitbox.m_H,
		FullSizeGeometry.m_VolumeValue.m_Y + FullSizeGeometry.m_VolumeValue.m_H});
	const float VolumeReveal = std::clamp((ViewBottom - VolumeBottom) / std::max(2.0f * Scale, 0.001f), 0.0f, 1.0f);
	const float FullSizeSeekAlpha = ControlsT * SeekReveal;
	const float FullSizeVolumeAlpha = ControlsT * VolumeReveal;
	CUIRect CurrentTimeRect = FromLayoutRect(FullSizeGeometry.m_CurrentTime);
	CUIRect TotalTimeRect = FromLayoutRect(FullSizeGeometry.m_TotalTime);
	CUIRect PrevRect;
	CUIRect PlayRect;
	CUIRect NextRect;
	if(RenderMiniLayout)
	{
		const float MiniControlScale = std::clamp(TextScale, 0.8f, 1.5f);
		const float MiniButtonH = 3.75f * Scale * MiniControlScale;
		const float MiniButtonW = 2.35f * Scale * WidthScale * MiniControlScale;
		const float MiniGap = 0.30f * Scale * WidthScale * std::max(0.85f, MiniControlScale);
		const float ButtonsTotalW = MiniButtonW * 3.0f + MiniGap * 2.0f;
		const float ButtonsX = VisualRect.x + std::max(0.0f, (VisualRect.w - ButtonsTotalW) * 0.5f);
		const float ButtonsY = View.y + (View.h - MiniButtonH) * 0.5f;
		PrevRect = {ButtonsX, ButtonsY, MiniButtonW, MiniButtonH};
		PlayRect = {ButtonsX + MiniButtonW + MiniGap, ButtonsY - 0.18f * Scale * MiniControlScale, MiniButtonW, MiniButtonH + 0.36f * Scale * MiniControlScale};
		NextRect = {ButtonsX + (MiniButtonW + MiniGap) * 2.0f, ButtonsY, MiniButtonW, MiniButtonH};
	}
	else
	{
		PrevRect = FromLayoutRect(FullSizeGeometry.m_Previous);
		PlayRect = FromLayoutRect(FullSizeGeometry.m_PlayPause);
		NextRect = FromLayoutRect(FullSizeGeometry.m_Next);
	}
	const CUIRect UiPrevRect = HudToUiRect(PrevRect, UiScreen, Width, Height);
	const CUIRect UiPlayRect = HudToUiRect(PlayRect, UiScreen, Width, Height);
	const CUIRect UiNextRect = HudToUiRect(NextRect, UiScreen, Width, Height);
	const bool PlayerInputAvailable = Cursor.m_Available && m_pImpl->m_HudVisibleTarget && Visibility >= 0.98f;
	const bool FullSizeInputAvailable = PlayerInputAvailable && !RenderMiniLayout && ControlsT > 0.45f;
	const bool ControlsInteractive = PlayerInputAvailable &&
		(RenderMiniLayout ? MiniControlsVisible : AmfMusicPlayerLayoutPolicy::FullSizeGroupVisible(ControlsT, FullSizeGeometry.m_TransportFits, true));
	const bool MousePressed = AmfMusicPlayerControls::MouseButtonPressed(
		Ui()->MouseButton(0), Ui()->LastMouseButton(0), Input()->KeyPress(KEY_MOUSE_1)
#if defined(CONF_PLATFORM_ANDROID)
			|| m_pImpl->m_TouchMousePressed
#endif
		);
	const bool Clicked = ControlsInteractive && MousePressed;
	const bool PrevHovered = ControlsInteractive && Snapshot.m_CanPrev &&
			(RenderMiniLayout ? IsPointInsideRect(PrevRect, Cursor.m_HudPos, 1.2f * Scale) : IsPointInsideRect(FromLayoutRect(FullSizeGeometry.m_PreviousHitbox), Cursor.m_HudPos));
	const bool PlayHovered = ControlsInteractive && Snapshot.m_CanPlayPause &&
			(RenderMiniLayout ? IsPointInsideRect(PlayRect, Cursor.m_HudPos, 1.2f * Scale) : IsPointInsideRect(FromLayoutRect(FullSizeGeometry.m_PlayPauseHitbox), Cursor.m_HudPos));
	const bool NextHovered = ControlsInteractive && Snapshot.m_CanNext &&
			(RenderMiniLayout ? IsPointInsideRect(NextRect, Cursor.m_HudPos, 1.2f * Scale) : IsPointInsideRect(FromLayoutRect(FullSizeGeometry.m_NextHitbox), Cursor.m_HudPos));
	const bool ShowSeekBar = !RenderMiniLayout && ControlsT > 0.001f && FullSizeGeometry.m_SeekFits && Snapshot.m_Valid;
	const CUIRect SeekBarRect = FromLayoutRect(FullSizeGeometry.m_SeekBar);
	const CUIRect SeekHitbox = FromLayoutRect(FullSizeGeometry.m_SeekHitbox);
	const bool SeekInteractive = ShowSeekBar && FullSizeInputAvailable && Snapshot.m_CanSeek && Snapshot.m_DurationMs > 0 && SeekBarRect.w > 0.0f;
	const bool ShowVolume = !RenderMiniLayout && ControlsT > 0.001f && FullSizeGeometry.m_VolumeFits && Snapshot.m_Valid;
	CUIRect VolumeIconRect = FromLayoutRect(FullSizeGeometry.m_Mute);
	CUIRect VolumeMuteHitbox = FromLayoutRect(FullSizeGeometry.m_MuteHitbox);
	const CUIRect VolumeBarRect = FromLayoutRect(FullSizeGeometry.m_VolumeBar);
	const CUIRect VolumeHitbox = FromLayoutRect(FullSizeGeometry.m_VolumeHitbox);
	CUIRect VolumeValueRect = FromLayoutRect(FullSizeGeometry.m_VolumeValue);
	const bool VolumeInteractive = ShowVolume && FullSizeInputAvailable && Snapshot.m_CanSetVolume && VolumeBarRect.w > 0.0f;
	const bool MouseDown = AmfMusicPlayerControls::MouseButtonHeld(
		Input()->KeyIsPressed(KEY_MOUSE_1), Ui()->MouseButton(0)
#if defined(CONF_PLATFORM_ANDROID)
			|| m_pImpl->m_TouchMouseDown
#endif
		);
	const bool SeekIdentityMatches = !m_pImpl->m_SeekDragging ||
		(Snapshot.m_Generation == m_pImpl->m_SeekGeneration && BuildSnapshotTrackKey(Snapshot) == m_pImpl->m_SeekTrackKey);
	const bool SeekStateValid = m_pImpl->m_HudVisibleTarget && Visibility >= 0.98f && Snapshot.m_Valid &&
		Snapshot.m_CanSeek && Snapshot.m_DurationMs > 0 && FullSizeGeometry.m_SeekFits && SeekBarRect.w > 0.0f && SeekIdentityMatches;
	if(MousePressed && Cursor.m_Available && IsPointInsideRect(SeekHitbox, Cursor.m_HudPos))
		MusicPlayerDebugLog(1, "seek_ui", "mouse press: source='%s' interactive=%d valid=%d can_seek=%d duration_ms=%lld geometry_fits=%d bar_width=%.3f",
			Snapshot.m_SourceAppUserModelId.c_str(), SeekInteractive ? 1 : 0, Snapshot.m_Valid ? 1 : 0,
			Snapshot.m_CanSeek ? 1 : 0, (long long)Snapshot.m_DurationMs, FullSizeGeometry.m_SeekFits ? 1 : 0, SeekBarRect.w);
	AmfMusicPlayerControls::SSliderDragState SeekDragState{
		m_pImpl->m_SeekDragging,
		Snapshot.m_DurationMs > 0 ? std::clamp(m_pImpl->m_SeekDragPositionMs / (float)Snapshot.m_DurationMs, 0.0f, 1.0f) : 0.0f,
		m_pImpl->m_SeekGeneration};
	const AmfMusicPlayerControls::SSliderDragInput SeekDragInput{
		SeekInteractive && MousePressed,
		MouseDown,
		SeekStateValid,
		Cursor.m_Available,
		Cursor.m_HudPos.x,
		Cursor.m_HudPos.y,
		SeekBarRect.x,
		SeekBarRect.w,
		SeekHitbox.x,
		SeekHitbox.y,
		SeekHitbox.w,
		SeekHitbox.h,
		Snapshot.m_DurationMs > 0 ? std::clamp(Snapshot.m_PositionMs / (float)Snapshot.m_DurationMs, 0.0f, 1.0f) : 0.0f,
		Snapshot.m_Generation};
	const auto SeekDragResult = AmfMusicPlayerControls::UpdateSliderDrag(SeekDragState, SeekDragInput);
	if(SeekDragResult == AmfMusicPlayerControls::ESliderDragResult::STARTED)
	{
		m_pImpl->m_Lyrics.ResetAdvancedPairAnimation();
		m_pImpl->m_SoundCloudSeekPending = false;
		m_pImpl->m_SoundCloudSeekPendingSinceTick = 0;
		m_pImpl->m_SoundCloudSeekPendingPreviousPositionMs = 0;
		m_pImpl->m_SoundCloudSeekPendingGeneration = 0;
		m_pImpl->m_SoundCloudSeekPendingSyncEpoch = 0;
		m_pImpl->m_SoundCloudSeekPendingWasPlaying = false;
		m_pImpl->m_SoundCloudSeekPendingTrackKey.clear();
		m_pImpl->m_SeekGeneration = SeekDragState.m_Generation;
		m_pImpl->m_SeekTrackKey = BuildSnapshotTrackKey(Snapshot);
		MusicPlayerDebugLog(1, "seek_ui", "drag started: source='%s' position_ms=%lld fraction=%.4f",
			Snapshot.m_SourceAppUserModelId.c_str(), (long long)Snapshot.m_PositionMs, SeekDragState.m_Fraction);
	}
	m_pImpl->m_SeekDragging = SeekDragState.m_Active;
	if(m_pImpl->m_SeekDragging)
		m_pImpl->m_Lyrics.ResetAdvancedPairAnimation();
	if(m_pImpl->m_SeekDragging)
		m_pImpl->m_SeekDragPositionMs = AmfMusicPlayerControls::ClampSeekOffset(
			{Snapshot.m_TimelineStartMs, Snapshot.m_TimelineEndMs, Snapshot.m_MinSeekMs, Snapshot.m_MaxSeekMs, Snapshot.m_CanSeek},
			(int64_t)std::llround(Snapshot.m_DurationMs * SeekDragState.m_Fraction));
	if(SeekDragResult == AmfMusicPlayerControls::ESliderDragResult::RELEASED)
	{
		m_pImpl->m_Lyrics.ResetAdvancedPairAnimation(true);
		const int64_t TargetPosition = AmfMusicPlayerControls::ClampSeekOffset(
			{Snapshot.m_TimelineStartMs, Snapshot.m_TimelineEndMs, Snapshot.m_MinSeekMs, Snapshot.m_MaxSeekMs, Snapshot.m_CanSeek},
			(int64_t)std::llround(Snapshot.m_DurationMs * SeekDragState.m_Fraction));
		m_pImpl->m_PlaybackAnchorPositionMs = TargetPosition;
		m_pImpl->m_PlaybackAnchorTick = time_get();
		if(Snapshot.m_SoundCloudFallbackTimeline)
		{
			m_pImpl->m_SoundCloudSeekPending = true;
			m_pImpl->m_SoundCloudSeekPendingSinceTick = m_pImpl->m_PlaybackAnchorTick;
			m_pImpl->m_SoundCloudSeekPendingPreviousPositionMs = DisplayPositionMs;
			m_pImpl->m_SoundCloudSeekPendingGeneration = Snapshot.m_Generation;
			m_pImpl->m_SoundCloudSeekPendingSyncEpoch = Snapshot.m_SoundCloudUiaSyncEpoch;
			m_pImpl->m_SoundCloudSeekPendingWasPlaying = Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING;
			m_pImpl->m_SoundCloudSeekPendingTrackKey = BuildSnapshotTrackKey(Snapshot);
		}
		MusicPlayerDebugLog(1, "seek_ui", "drag released: source='%s' target_track_ms=%lld duration_ms=%lld generation=%llu",
			Snapshot.m_SourceAppUserModelId.c_str(), (long long)TargetPosition, (long long)Snapshot.m_DurationMs,
			(unsigned long long)SeekDragState.m_Generation);
		AmfMusicPlayerControls::SSeekContext Context;
		Context.m_SourceAppId = Snapshot.m_SourceAppUserModelId;
		Context.m_Title = Snapshot.m_Title;
		Context.m_Artist = Snapshot.m_Artist;
		if(Snapshot.m_SoundCloudFallbackTimeline)
		{
			Context.m_FallbackDurationMs = Snapshot.m_DurationMs;
			Context.m_FallbackRequestId = Snapshot.m_SoundCloudUiaRequestId;
			Context.m_FallbackSessionIdentity = Snapshot.m_SoundCloudUiaSessionIdentity;
			Context.m_FallbackTrackIdentity = Snapshot.m_SoundCloudUiaTrackIdentity;
		}
		AmfMusicPlayerControls::DispatchSeekIfReleased(m_pImpl->m_pProvider.get(), SeekDragResult, TargetPosition, SeekDragState.m_Generation, Context);
		m_pImpl->m_Lyrics.ResetClockPauseCompensation();
	}
	if(VolumeInteractive && MousePressed && IsPointInsideRect(VolumeMuteHitbox, Cursor.m_HudPos) && m_pImpl->m_pProvider)
		m_pImpl->m_pProvider->ToggleSourceMute(Snapshot.m_Generation);
	const bool VolumeIdentityMatches = !m_pImpl->m_SourceVolumeDragging ||
		(Snapshot.m_Generation == m_pImpl->m_SourceVolumeGeneration && Snapshot.m_ServiceId == m_pImpl->m_SourceVolumeServiceId);
	const bool VolumeStateValid = AmfMusicPlayerControls::CanContinueVolumeDrag(
		m_pImpl->m_HudVisibleTarget && Visibility >= 0.98f, Snapshot.m_Valid, Snapshot.m_CanSetVolume,
		FullSizeGeometry.m_VolumeFits, m_pImpl->m_SourceVolumeDragging, VolumeIdentityMatches, VolumeBarRect.w);
	AmfMusicPlayerControls::SSliderDragState VolumeDragState{
		m_pImpl->m_SourceVolumeDragging, m_pImpl->m_SourceVolumeDragValue, m_pImpl->m_SourceVolumeGeneration};
	const AmfMusicPlayerControls::SSliderDragInput VolumeDragInput{
		VolumeInteractive && MousePressed,
		MouseDown,
		VolumeStateValid,
		Cursor.m_Available,
		Cursor.m_HudPos.x,
		Cursor.m_HudPos.y,
		VolumeBarRect.x,
		VolumeBarRect.w,
		VolumeHitbox.x,
		VolumeHitbox.y,
		VolumeHitbox.w,
		VolumeHitbox.h,
		Snapshot.m_SourceVolume,
		Snapshot.m_Generation};
	const auto VolumeDragResult = AmfMusicPlayerControls::UpdateSliderDrag(VolumeDragState, VolumeDragInput);
	if(VolumeDragResult == AmfMusicPlayerControls::ESliderDragResult::STARTED)
	{
		m_pImpl->m_SourceVolumeGeneration = VolumeDragState.m_Generation;
		m_pImpl->m_SourceVolumeServiceId = Snapshot.m_ServiceId;
	}
	m_pImpl->m_SourceVolumeDragging = VolumeDragState.m_Active;
	if(m_pImpl->m_SourceVolumeDragging)
		m_pImpl->m_SourceVolumeDragValue = VolumeDragState.m_Fraction;
	if(VolumeDragResult == AmfMusicPlayerControls::ESliderDragResult::RELEASED)
	{
		m_pImpl->m_SourceVolumeDragValue = VolumeDragState.m_Fraction;
		m_pImpl->m_SourceVolumePendingUntil = time_get() + time_freq();
	}
	AmfMusicPlayerControls::DispatchSourceVolumeDuringDrag(m_pImpl->m_pProvider.get(), VolumeDragResult,
		VolumeDragState.m_Fraction, m_pImpl->m_SourceVolumeLastDispatchedPercent, VolumeDragState.m_Generation);
	const int64_t SeekDisplayPositionMs = m_pImpl->m_SeekDragging ? m_pImpl->m_SeekDragPositionMs : DisplayPositionMs;
	const float SeekFraction = Snapshot.m_DurationMs > 0 ?
		std::clamp(SeekDisplayPositionMs / (float)Snapshot.m_DurationMs, 0.0f, 1.0f) : 0.0f;
	const float VolumeDisplayValue = (m_pImpl->m_SourceVolumeDragging || time_get() < m_pImpl->m_SourceVolumePendingUntil) ? m_pImpl->m_SourceVolumeDragValue : Snapshot.m_SourceVolume;
	const bool VolumeValueAvailable = Snapshot.m_CanSetVolume || m_pImpl->m_SourceVolumeDragging;
	if(ShowSeekBar)
	{
		const ColorRGBA TimelineBackground(135.0f / 255.0f, 139.0f / 255.0f, 145.0f / 255.0f, 1.0f);
		const ColorRGBA ActiveFill(231.0f / 255.0f, 232.0f / 255.0f, 235.0f / 255.0f, 1.0f);
		const ColorRGBA HoverFill(243.0f / 255.0f, 244.0f / 255.0f, 246.0f / 255.0f, 1.0f);
		const ColorRGBA DisabledFill(190.0f / 255.0f, 193.0f / 255.0f, 198.0f / 255.0f, 1.0f);
		const ColorRGBA ThumbFill(1.0f, 1.0f, 1.0f, 1.0f);
		const bool SeekHovered = Cursor.m_Available && IsPointInsideRect(SeekHitbox, Cursor.m_HudPos);
		const ColorRGBA TrackColor = WithAlpha(TimelineBackground, Visibility * FullSizeSeekAlpha);
		const ColorRGBA FillColor = Snapshot.m_CanSeek && Snapshot.m_DurationMs > 0 ?
			WithAlpha(SeekHovered ? HoverFill : ActiveFill, Visibility * FullSizeSeekAlpha) : WithAlpha(DisabledFill, 0.76f * Visibility * FullSizeSeekAlpha);
		Graphics()->DrawRect(SeekBarRect.x, SeekBarRect.y, SeekBarRect.w, SeekBarRect.h, TrackColor, IGraphics::CORNER_ALL, SeekBarRect.h * 0.5f);
		if(SeekFraction > 0.0f)
			Graphics()->DrawRect(SeekBarRect.x, SeekBarRect.y, SeekBarRect.w * SeekFraction, SeekBarRect.h, FillColor, IGraphics::CORNER_ALL, SeekBarRect.h * 0.5f);
		if(Snapshot.m_CanSeek && Snapshot.m_DurationMs > 0)
		{
			const float ThumbRadius = View.h * (3.0f / 97.0f);
			const float ThumbCenterX = SeekBarRect.x + SeekBarRect.w * SeekFraction;
			const float ThumbCenterY = SeekBarRect.y + SeekBarRect.h * 0.5f;
			Graphics()->DrawRect(ThumbCenterX - ThumbRadius, ThumbCenterY - ThumbRadius, ThumbRadius * 2.0f, ThumbRadius * 2.0f,
				WithAlpha(ThumbFill, Visibility * FullSizeSeekAlpha), IGraphics::CORNER_ALL, ThumbRadius);
		}
	}
	if(ShowVolume)
	{
		const ColorRGBA VolumeBackground(104.0f / 255.0f, 113.0f / 255.0f, 123.0f / 255.0f, 1.0f);
		const ColorRGBA ActiveFill(220.0f / 255.0f, 224.0f / 255.0f, 229.0f / 255.0f, 1.0f);
		const ColorRGBA HoverFill(230.0f / 255.0f, 233.0f / 255.0f, 237.0f / 255.0f, 1.0f);
		const ColorRGBA ThumbFill(1.0f, 1.0f, 1.0f, 1.0f);
		const bool VolumeHovered = Cursor.m_Available && (m_pImpl->m_SourceVolumeDragging || IsPointInsideRect(VolumeHitbox, Cursor.m_HudPos));
		const ColorRGBA VolumeTrack = WithAlpha(VolumeBackground, Visibility * FullSizeVolumeAlpha);
		const ColorRGBA VolumeFill = WithAlpha(VolumeHovered ? HoverFill : ActiveFill, Visibility * FullSizeVolumeAlpha);
		Graphics()->DrawRect(VolumeBarRect.x, VolumeBarRect.y, VolumeBarRect.w, VolumeBarRect.h, VolumeTrack, IGraphics::CORNER_ALL, VolumeBarRect.h * 0.5f);
		if(VolumeValueAvailable && VolumeDisplayValue > 0.0f)
			Graphics()->DrawRect(VolumeBarRect.x, VolumeBarRect.y, VolumeBarRect.w * VolumeDisplayValue, VolumeBarRect.h, VolumeFill, IGraphics::CORNER_ALL, VolumeBarRect.h * 0.5f);
		if(VolumeValueAvailable)
		{
			const float ThumbRadius = View.h * (3.0f / 97.0f);
			const float ThumbCenterX = VolumeBarRect.x + VolumeBarRect.w * VolumeDisplayValue;
			const float ThumbCenterY = VolumeBarRect.y + VolumeBarRect.h * 0.5f;
			Graphics()->DrawRect(ThumbCenterX - ThumbRadius, ThumbCenterY - ThumbRadius, ThumbRadius * 2.0f, ThumbRadius * 2.0f,
				WithAlpha(ThumbFill, Visibility * FullSizeVolumeAlpha), IGraphics::CORNER_ALL, ThumbRadius);
		}
	}

	AmfMusicPlayerControls::DispatchControlIfAvailable(m_pImpl->m_pProvider.get(), Clicked, PrevHovered,
		[](IMusicPlaybackProvider &Provider) { Provider.Previous(); });
	AmfMusicPlayerControls::DispatchControlIfAvailable(m_pImpl->m_pProvider.get(), Clicked, PlayHovered,
		[this, &Snapshot](IMusicPlaybackProvider &Provider) {
			m_pImpl->PredictPauseForUserToggle(Snapshot, time_get());
			Provider.PlayPause();
		});
	AmfMusicPlayerControls::DispatchControlIfAvailable(m_pImpl->m_pProvider.get(), Clicked, NextHovered,
		[](IMusicPlaybackProvider &Provider) { Provider.Next(); });

	const CUIRect UiTextArea = HudToUiRect(LayoutTextArea, UiScreen, Width, Height);
	const CUIRect UiTitleRect = HudToUiRect(TitleRect, UiScreen, Width, Height);
	const CUIRect UiArtistRect = HudToUiRect(ArtistRect, UiScreen, Width, Height);
	const CUIRect UiCurrentLyricsRect = NewStyle && NewLyricsRows > 0 ? HudToUiRect(NewCurrentLyricsRect, UiScreen, Width, Height) : CUIRect{};
	const CUIRect UiNextLyricsRect = NewStyle && NewLyricsRows > 1 ? HudToUiRect(NewNextLyricsRect, UiScreen, Width, Height) : CUIRect{};

	SLabelProperties Props;
	Props.m_EllipsisAtEnd = true;
	Props.m_MaxWidth = UiTextArea.w;

	Ui()->MapScreen();
	const float UiTitleFont = TitleFont * UiFontScale;
	if(LyricsEnabled && !NewStyle)
	{
		m_pImpl->m_Lyrics.Render(TextRender(), Ui(), UiTitleRect, UiTitleFont, Delta, UiTitleRect.x + UiTitleRect.w * 0.5f);
	}
	else
	{
	ColorRGBA TitleColor = WithAlpha(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), 0.98f * Visibility);
	TextRender()->TextColor(TitleColor);
	const float TitleWidth = ComputeMusicPlayerTextWidth(TextRender(), Title, UiTitleFont);
	if(ShowTimeline)
	{
		if(RenderMiniLayout)
		{
			if(TitleWidth > UiTitleRect.w)
			{
				CUIRect ClipRect = UiTitleRect;
				Ui()->ClipEnable(&ClipRect);
				const float CenteredX = ClipRect.x + (ClipRect.w - TitleWidth) * 0.5f;
				TextRender()->Text(CenteredX, ClipRect.y + (ClipRect.h - UiTitleFont) * 0.5f, UiTitleFont, Title.c_str(), -1.0f);
				Ui()->ClipDisable();
			}
			else
			{
				TextRender()->Text(UiTitleRect.x + (UiTitleRect.w - TitleWidth) * 0.5f, UiTitleRect.y + (UiTitleRect.h - UiTitleFont) * 0.5f, UiTitleFont, Title.c_str(), -1.0f);
			}
		}
		else if(TitleWidth > UiTitleRect.w)
		{
			CUIRect ClipRect = UiTitleRect;
			Ui()->ClipEnable(&ClipRect);
			const float RightAlignedX = ClipRect.x + ClipRect.w - TitleWidth;
			TextRender()->Text(RightAlignedX, ClipRect.y + (ClipRect.h - UiTitleFont) * 0.5f, UiTitleFont, Title.c_str(), -1.0f);
			Ui()->ClipDisable();
		}
		else
		{
			TextRender()->Text(UiTitleRect.x + UiTitleRect.w - TitleWidth, UiTitleRect.y + (UiTitleRect.h - UiTitleFont) * 0.5f, UiTitleFont, Title.c_str(), -1.0f);
		}
	}
	else
	{
		const float ScrollThreshold = UiTitleRect.w - 2.0f * UiFontScale;
		if(TitleWidth > ScrollThreshold)
		{
			CUIRect ClipRect = UiTitleRect;
			Ui()->ClipEnable(&ClipRect);
			const float Overflow = TitleWidth - ClipRect.w;
			const float PauseTime = 0.65f;
			const float TravelTime = std::max(1.4f, Overflow / std::max(18.0f * UiFontScale, 1.0f));
			const float Segment = TravelTime + PauseTime;
			const float Cycle = Segment * 2.0f;
			const float T = fmodf((float)(time_get() / (double)time_freq()), Cycle);
			float Offset = 0.0f;
			if(T < Segment)
			{
				const float MoveT = std::clamp((T - PauseTime) / std::max(TravelTime, 0.001f), 0.0f, 1.0f);
				Offset = -Overflow * EaseInOutCubic(MoveT);
			}
			else
			{
				const float BackT = T - Segment;
				const float MoveT = std::clamp((BackT - PauseTime) / std::max(TravelTime, 0.001f), 0.0f, 1.0f);
				Offset = -Overflow * (1.0f - EaseInOutCubic(MoveT));
			}
			TextRender()->Text(ClipRect.x + Offset, ClipRect.y + (ClipRect.h - UiTitleFont) * 0.5f, UiTitleFont, Title.c_str(), -1.0f);
			Ui()->ClipDisable();
		}
		else
		{
			Ui()->DoLabel(&UiTitleRect, Title.c_str(), UiTitleFont, TEXTALIGN_MC, Props);
		}
	}
	}
	if(DrawLyricsTimerTab)
	{
		const CUIRect UiTimeTab = HudToUiRect(LyricsTimerTab, UiScreen, Width, Height);
		const float TimerFont = LyricsBelowTimerFont(Scale, TextScale) * UiFontScale;
		const float RowHeight = UiTimeTab.h / std::max(1, TimeRowCount);
		int Row = 0;
		TextRender()->TextColor(WithAlpha(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), 0.92f * Visibility));
		if(MusicTimeInFooter)
		{
			const CUIRect RowRect = {UiTimeTab.x, UiTimeTab.y + RowHeight * Row++, UiTimeTab.w, RowHeight};
			Ui()->DoLabel(&RowRect, MusicPlayerCurrentTimeText(DisplayPositionMs, Snapshot).c_str(), TimerFont, TEXTALIGN_MC);
		}
		if(ShowServerTime)
		{
			const CUIRect RowRect = {UiTimeTab.x, UiTimeTab.y + RowHeight * Row++, UiTimeTab.w, RowHeight};
			Ui()->DoLabel(&RowRect, ServerTimeText.c_str(), TimerFont, TEXTALIGN_MC);
		}
	}
	if(ShowArtist)
	{
		TextRender()->TextColor(WithAlpha(MixColor(Palette.m_Light, ColorRGBA(0.78f, 0.81f, 0.86f, 1.0f), 0.35f), 0.94f * (NewStyle ? 1.0f : TextT) * Visibility));
		Ui()->DoLabel(&UiArtistRect, Artist.c_str(), ArtistFont * UiFontScale, TEXTALIGN_MC, Props);
	}
	if(!NewLyricsVisible)
		m_pImpl->m_Lyrics.ResetAdvancedPairAnimation();
	if(NewLyricsRows > 0)
		m_pImpl->m_Lyrics.RenderFixedPair(TextRender(), Ui(), NewLyrics, UiCurrentLyricsRect, UiNextLyricsRect,
			NewCurrentLyricsFont * UiFontScale, Delta, Visibility,
			std::max(g_Config.m_AmfAnimDuration, 40), Props);
	if(ShowSeekBar)
	{
		const float TimeFont = 1.35f * Scale * UiFontScale;
		const CUIRect UiSeekTimeLeft = HudToUiRect(CurrentTimeRect, UiScreen, Width, Height);
		const CUIRect UiSeekTimeRight = HudToUiRect(TotalTimeRect, UiScreen, Width, Height);
		const std::string CurrentTime = MusicPlayerCurrentTimeText(SeekDisplayPositionMs, Snapshot);
		const std::string TotalTime = AmfMusicPlayerControls::FormatTime(Snapshot.m_DurationMs);
		TextRender()->TextColor(WithAlpha(ColorRGBA(0.88f, 0.91f, 0.96f, 1.0f), (Snapshot.m_CanSeek ? 0.9f : 0.52f) * Visibility * FullSizeSeekAlpha));
		Ui()->DoLabel(&UiSeekTimeLeft, CurrentTime.c_str(), TimeFont, TEXTALIGN_ML);
		Ui()->DoLabel(&UiSeekTimeRight, TotalTime.c_str(), TimeFont, TEXTALIGN_MR);
	}
	if(ShowVolume)
	{
		const CUIRect UiVolumeIconRect = HudToUiRect(VolumeIconRect, UiScreen, Width, Height);
		const CUIRect UiVolumeValueRect = HudToUiRect(VolumeValueRect, UiScreen, Width, Height);
		TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
		TextRender()->TextColor(WithAlpha(ColorRGBA(225.0f / 255.0f, 228.0f / 255.0f, 234.0f / 255.0f, 1.0f),
			(VolumeValueAvailable ? 1.0f : 0.48f) * Visibility * FullSizeVolumeAlpha));
		Ui()->DoLabel(&UiVolumeIconRect, Snapshot.m_SourceMuted || (VolumeValueAvailable && VolumeDisplayValue <= 0.001f) ? FontIcon::VOLUME_XMARK : FontIcon::VOLUME_HIGH, UiVolumeIconRect.h * 0.76f, TEXTALIGN_MC);
		TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
		if(VolumeValueAvailable)
		{
			TextRender()->TextColor(WithAlpha(ColorRGBA(225.0f / 255.0f, 228.0f / 255.0f, 234.0f / 255.0f, 1.0f), Visibility * FullSizeVolumeAlpha));
			const std::string VolumePercent = AmfMusicPlayerControls::FormatVolumePercent(VolumeValueAvailable, VolumeDisplayValue);
			Ui()->DoLabel(&UiVolumeValueRect, VolumePercent.c_str(), 1.75f * Scale * UiFontScale, TEXTALIGN_MC);
		}
	}
	auto RenderButtonIcon = [&](const CUIRect &Rect, const char *pIcon, bool Enabled, bool Hovered, float Alpha) {
		TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
		ColorRGBA IconColor = Enabled ? MixColor(ColorRGBA(0.90f, 0.92f, 0.96f, 1.0f), ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), Hovered ? 0.65f : 0.0f) : ColorRGBA(0.46f, 0.49f, 0.54f, 1.0f);
		IconColor.a = (Enabled ? Alpha * (Hovered ? 1.0f : 0.88f) : Alpha * 0.72f) * Visibility;
		TextRender()->TextColor(IconColor);
		const float IconScale = Hovered ? 0.98f : 0.92f;
		Ui()->DoLabel(&Rect, pIcon, Rect.h * IconScale, TEXTALIGN_MC);
		TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	};
	if(AmfMusicPlayerLayoutPolicy::TransportGroupVisible(ControlsRenderT, RenderMiniLayout, MiniControlsVisible, FullSizeGeometry.m_TransportFits))
	{
		RenderButtonIcon(UiPrevRect, FontIcon::BACKWARD_STEP, Snapshot.m_CanPrev, PrevHovered, ControlsRenderT);
		RenderButtonIcon(UiPlayRect, Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING ? FontIcon::PAUSE : FontIcon::PLAY, Snapshot.m_CanPlayPause, PlayHovered, ControlsRenderT);
		RenderButtonIcon(UiNextRect, FontIcon::FORWARD_STEP, Snapshot.m_CanNext, NextHovered, ControlsRenderT);
	}
	if(MiniFullTransition)
	{
		const float MiniControlsAlpha = HoverT * (1.0f - ExpandT);
		if(MiniControlsAlpha > 0.001f)
		{
			const float MiniControlScale = std::clamp(TextScale, 0.8f, 1.5f);
			const float MiniButtonH = 3.75f * Scale * MiniControlScale;
			const float MiniButtonW = 2.35f * Scale * WidthScale * MiniControlScale;
			const float MiniGap = 0.30f * Scale * WidthScale * std::max(0.85f, MiniControlScale);
			const float ButtonsTotalW = MiniButtonW * 3.0f + MiniGap * 2.0f;
			const float ButtonsX = MiniFullTransitionVisualRect.x + std::max(0.0f, (MiniFullTransitionVisualRect.w - ButtonsTotalW) * 0.5f);
			const CUIRect &CompactView = Metrics.m_CompactRect;
			const float ButtonsY = CompactView.y + (CompactView.h - MiniButtonH) * 0.5f;
			const CUIRect MiniPrevRect{ButtonsX, ButtonsY, MiniButtonW, MiniButtonH};
			const CUIRect MiniPlayRect{ButtonsX + MiniButtonW + MiniGap, ButtonsY - 0.18f * Scale * MiniControlScale,
				MiniButtonW, MiniButtonH + 0.36f * Scale * MiniControlScale};
			const CUIRect MiniNextRect{ButtonsX + (MiniButtonW + MiniGap) * 2.0f, ButtonsY, MiniButtonW, MiniButtonH};
			const CUIRect UiMiniClip = HudToUiRect(View, UiScreen, Width, Height);
			const CUIRect UiMiniPrev = HudToUiRect(MiniPrevRect, UiScreen, Width, Height);
			const CUIRect UiMiniPlay = HudToUiRect(MiniPlayRect, UiScreen, Width, Height);
			const CUIRect UiMiniNext = HudToUiRect(MiniNextRect, UiScreen, Width, Height);
			Ui()->ClipEnable(&UiMiniClip);
			RenderButtonIcon(UiMiniPrev, FontIcon::BACKWARD_STEP, Snapshot.m_CanPrev, false, MiniControlsAlpha);
			RenderButtonIcon(UiMiniPlay, Snapshot.m_PlaybackState == EMusicPlaybackState::PLAYING ? FontIcon::PAUSE : FontIcon::PLAY, Snapshot.m_CanPlayPause, false, MiniControlsAlpha);
			RenderButtonIcon(UiMiniNext, FontIcon::FORWARD_STEP, Snapshot.m_CanNext, false, MiniControlsAlpha);
			Ui()->ClipDisable();
		}
	}

	Graphics()->MapScreen(0.0f, 0.0f, Width, Height);
	TextRender()->TextColor(TextRender()->DefaultTextColor());
	TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
#if defined(CONF_PLATFORM_ANDROID)
	if(!ForcePreview)
	{
		m_pImpl->m_TouchCursorAvailable = false;
		m_pImpl->m_TouchMousePressed = false;
		m_pImpl->m_TouchMouseDown = false;
	}
#endif
}
