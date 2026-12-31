#include <game/client/components/tclient/amf_features/fx/effect_policy.h>
#include <game/client/components/ghost_menu_policy.h>
#include <game/client/components/tclient/amf_features/fx/hook_tip_policy.h>
#include <game/client/components/tclient/music_player/visualizer/frame_mailbox.h>
#include <game/client/components/tclient/amf_features/fx/fgf_iceward.h>
#include <game/client/components/tclient/amf_features/fx/freeze_tile_cache_policy.h>
#include <game/client/components/tclient/amf_features/fx/weather_algorithms.h>
#include <game/client/components/tclient/amf_features/settings_policy.h>
#include <game/client/components/tclient/amf_features/ui_theme/style.h>
#include <game/client/components/tclient/amf_features/ui_theme/settings_animation.h>
#include <game/client/components/tclient/amf_aspect_ratio_policy.h>
#include <game/client/components/tclient/amf_translate_policy.h>
#include <game/client/components/tclient/amf_bestclient_port_policy.h>
#include <game/client/components/tclient/fast_input_lifecycle.h>
#include <game/client/components/tclient/amf_pickup_visual_policy.h>
#include <game/client/components/tclient/amf_fps_display_policy.h>
#include <game/client/components/tclient/warlist_algorithms.h>
#include <game/client/components/tclient/amf_features/weapons/weapon_vfx.h>
#include <game/client/components/asset_organizer.h>
#include <game/client/components/asset_preview_policy.h>
#include <game/client/components/tclient/amf_gradient.h>
#include <game/client/components/tclient/amf_client_indicator_policy.h>
#include <game/client/smooth_ui.h>
#include <game/client/ui.h>
#include <base/log.h>
#include <engine/console.h>
#include <engine/shared/config.h>
#include <engine/shared/demo.h>
#include <engine/gfx/image_loader.h>
#include <engine/http.h>

#include <array>
#include <engine/storage.h>
#include <engine/server/authmanager.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "test.h"

TEST(DdnetConsole, LogLevelAdaptersPreserveValidMappings)
{
	EXPECT_EQ(IConsole::ToLogLevel(IConsole::OUTPUT_LEVEL_STANDARD), LEVEL_INFO);
	EXPECT_EQ(IConsole::ToLogLevel(IConsole::OUTPUT_LEVEL_ADDINFO), LEVEL_DEBUG);
	EXPECT_EQ(IConsole::ToLogLevel(IConsole::OUTPUT_LEVEL_DEBUG), LEVEL_TRACE);
	for(int Level = -3; Level <= 2; ++Level)
		EXPECT_EQ(IConsole::ToLogLevelFilter(Level), Level + 2);
}

TEST(DdnetDemo, MarkerStateResetsAcrossRecordings)
{
	std::unique_ptr<IStorage> pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);
	CTestInfo Info;
	unsigned char MapData = 0;
	SHA256_DIGEST Sha256{};
	CDemoRecorder Recorder(nullptr);

	ASSERT_EQ(Recorder.Start(pStorage.get(), Info.m_aFilename, "0.6", "testmap", Sha256, 0, "client", 0, &MapData, nullptr, nullptr, nullptr), 0);
	ASSERT_TRUE(Recorder.IsRecording());
	EXPECT_FALSE(Recorder.HasMarkers());

	const unsigned char SnapshotData[4]{};
	Recorder.RecordSnapshot(10, SnapshotData, sizeof(SnapshotData));
	Recorder.AddDemoMarker();
	EXPECT_TRUE(Recorder.HasMarkers());
	EXPECT_EQ(Recorder.Stop(IDemoRecorder::EStopMode::REMOVE_FILE), 0);

	ASSERT_EQ(Recorder.Start(pStorage.get(), Info.m_aFilename, "0.6", "testmap", Sha256, 0, "client", 0, &MapData, nullptr, nullptr, nullptr), 0);
	ASSERT_TRUE(Recorder.IsRecording());
	EXPECT_FALSE(Recorder.HasMarkers());
	EXPECT_EQ(Recorder.Stop(IDemoRecorder::EStopMode::REMOVE_FILE), 0);
}

TEST(DdnetGhostMenu, BulkActionsPreserveUnsavedInMemoryGhosts)
{
	struct SGhost
	{
		bool m_Failed;
		bool m_HasFile;
		bool m_Active;

		bool HasFile() const { return m_HasFile; }
		bool Active() const { return m_Active; }
	};

	const std::vector<SGhost> vGhosts{{false, false, true}, {false, true, true}, {false, true, false}};
	const GhostMenuPolicy::SCounts Counts = GhostMenuPolicy::Count(vGhosts);
	EXPECT_EQ(Counts.m_NumGhosts, 3);
	EXPECT_EQ(Counts.m_NumUnavailable, 1);
	EXPECT_EQ(Counts.m_NumActivated, 1);
	EXPECT_TRUE(GhostMenuPolicy::HasBulkAction(Counts));
	EXPECT_TRUE(GhostMenuPolicy::ShouldActivateAll(Counts, 1));
	EXPECT_FALSE(GhostMenuPolicy::CanProcessInBulk(vGhosts[0].m_Failed, vGhosts[0].HasFile()));
	EXPECT_TRUE(GhostMenuPolicy::CanProcessInBulk(vGhosts[2].m_Failed, vGhosts[2].HasFile()));

	// When all file-backed ghosts are active, bulk deactivation still leaves the
	// unsaved in-memory ghost out of the unload path.
	const std::vector<SGhost> vAllFileGhostsActive{{false, false, true}, {false, true, true}};
	const GhostMenuPolicy::SCounts AllActiveCounts = GhostMenuPolicy::Count(vAllFileGhostsActive);
	EXPECT_FALSE(GhostMenuPolicy::ShouldActivateAll(AllActiveCounts, 1));
	EXPECT_FALSE(GhostMenuPolicy::CanProcessInBulk(vAllFileGhostsActive[0].m_Failed, vAllFileGhostsActive[0].HasFile()));
	EXPECT_TRUE(GhostMenuPolicy::CanProcessInBulk(vAllFileGhostsActive[1].m_Failed, vAllFileGhostsActive[1].HasFile()));
}

TEST(DdnetGhostMenu, CountsUseCurrentListAfterRefresh)
{
	struct SGhost
	{
		bool m_Failed;
		bool m_HasFile;
		bool m_Active;

		bool HasFile() const { return m_HasFile; }
		bool Active() const { return m_Active; }
	};

	std::vector<SGhost> vGhosts{{false, true, false}, {false, true, true}, {true, true, false}};
	EXPECT_EQ(GhostMenuPolicy::Count(vGhosts).m_NumGhosts, 3);
	vGhosts.resize(1);
	const GhostMenuPolicy::SCounts CountsAfterRefresh = GhostMenuPolicy::Count(vGhosts);
	EXPECT_EQ(CountsAfterRefresh.m_NumGhosts, 1);
	EXPECT_EQ(CountsAfterRefresh.m_NumActivated, 0);
}

TEST(Ddnet2021AuthManager, RoleNameConversionRejectsUnknownNames)
{
	EXPECT_EQ(CAuthManager::RoleNameToAuthLevel(RoleName::ADMIN).value_or(-1), AUTHED_ADMIN);
	EXPECT_EQ(CAuthManager::RoleNameToAuthLevel(RoleName::MODERATOR).value_or(-1), AUTHED_MOD);
	EXPECT_EQ(CAuthManager::RoleNameToAuthLevel(RoleName::HELPER).value_or(-1), AUTHED_HELPER);
	EXPECT_FALSE(CAuthManager::RoleNameToAuthLevel("invalid-role").has_value());
	EXPECT_FALSE(CAuthManager::RoleNameToAuthLevel("").has_value());
}

TEST(AmfUiThemes, FontColorOnlyOverridesOrdinaryUiText)
{
	const ColorRGBA DefaultColor(1.0f, 1.0f, 1.0f, 1.0f);
	EXPECT_TRUE(AmfUiTheme::ShouldApplyUiTextTheme(false, DefaultColor, DefaultColor));
	EXPECT_FALSE(AmfUiTheme::ShouldApplyUiTextTheme(true, DefaultColor, DefaultColor)); // explicit label palette
	EXPECT_FALSE(AmfUiTheme::ShouldApplyUiTextTheme(false, ColorRGBA(0.3f, 0.8f, 0.4f, 1.0f), DefaultColor)); // semantic TextRender color
	EXPECT_TRUE(AmfUiTheme::ShouldApplyUiTextTheme(false, ColorRGBA(1.0f, 1.0f, 1.0f, 0.4f), DefaultColor)); // alpha-only UI modulation
}

TEST(AmfUiThemes, CachedTextGradientInvalidatesForPhasePaletteAndDisable)
{
	constexpr unsigned Color1 = 0xFF3366FFU;
	constexpr unsigned Color2 = 0xFFFFCC33U;
	EXPECT_EQ(AmfUiTheme::QuantizeUiTextGradientPhase(0.0f), 0);
	EXPECT_EQ(AmfUiTheme::QuantizeUiTextGradientPhase(0.5f), 32);
	EXPECT_EQ(AmfUiTheme::QuantizeUiTextGradientPhase(1.0f), 0);
	EXPECT_FALSE(AmfUiTheme::UiTextGradientCacheKeyChanged(32, Color1, Color2, 32, Color1, Color2));
	EXPECT_TRUE(AmfUiTheme::UiTextGradientCacheKeyChanged(32, Color1, Color2, 33, Color1, Color2));
	EXPECT_TRUE(AmfUiTheme::UiTextGradientCacheKeyChanged(32, Color1, Color2, 32, 0xFF6699FFU, Color2));
	EXPECT_TRUE(AmfUiTheme::UiTextGradientCacheKeyChanged(32, Color1, Color2, 32, Color1, 0xFFFF6633U));
	EXPECT_TRUE(AmfUiTheme::UiTextGradientCacheKeyChanged(32, Color1, Color2, -1, 0, 0));
}

TEST(AmfUiThemes, LegacyGlobalAnimateSpeedSeedsElementsBeforeExplicitOverrides)
{
	struct SElement
	{
		int *m_pAnimateSpeed;
	};
	int TextSpeed = 12;
	int ButtonSpeed = 44;
	std::array<SElement, 3> aElements{{{&TextSpeed}, {&ButtonSpeed}, {nullptr}}};

	AmfUiTheme::SetAllElementAnimateSpeeds(aElements, 70);
	EXPECT_EQ(TextSpeed, 70);
	EXPECT_EQ(ButtonSpeed, 70);

	// ImportTheme processes explicit per-element lines after the global line.
	ButtonSpeed = 35;
	EXPECT_EQ(TextSpeed, 70);
	EXPECT_EQ(ButtonSpeed, 35);
	AmfUiTheme::SetAllElementAnimateSpeeds(aElements, 120);
	EXPECT_EQ(TextSpeed, 100);
	EXPECT_EQ(ButtonSpeed, 100);
}

TEST(AmfFeaturePort, AirJumpParticleControlOnlyHidesEnabledLocalEffect)
{
	EXPECT_TRUE(AmfEffectPolicy::HideAirJumpParticles(true, true, false));
	EXPECT_FALSE(AmfEffectPolicy::HideAirJumpParticles(false, true, false));
	EXPECT_FALSE(AmfEffectPolicy::HideAirJumpParticles(true, false, false));
	EXPECT_FALSE(AmfEffectPolicy::HideAirJumpParticles(true, true, true));
}

TEST(AmfBestClientPort, FastInputRepredictsOnlyWhenInputChanges)
{
	bool Checked = false;
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldRepredictFastInput(false, [&] { Checked = true; return true; }));
	EXPECT_FALSE(Checked);
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldRepredictFastInput(true, [] { return false; }));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldRepredictFastInput(true, [] { return true; }));
}

TEST(AmfFastInputLifecycle, ActionFlagsResetAndHeldInputsKeepTheirCapturedAim)
{
	bool HookAction = false;
	bool FireAction = false;

	EXPECT_TRUE(AmfFastInputLifecycle::ShouldSetMousePosition(true, true, false, HookAction, FireAction, false));
	EXPECT_TRUE(HookAction);
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldSetMousePosition(true, false, false, HookAction, FireAction, false));

	AmfFastInputLifecycle::ResetActionFlags(HookAction, FireAction);
	EXPECT_FALSE(HookAction);
	EXPECT_FALSE(FireAction);
	EXPECT_TRUE(AmfFastInputLifecycle::ShouldSetMousePosition(true, false, false, HookAction, FireAction, false));

	EXPECT_TRUE(AmfFastInputLifecycle::ShouldSetMousePosition(true, false, true, HookAction, FireAction, false));
	EXPECT_TRUE(FireAction);
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldSetMousePosition(true, false, false, HookAction, FireAction, false));

	AmfFastInputLifecycle::ResetActionFlags(HookAction, FireAction);
	EXPECT_FALSE(HookAction);
	EXPECT_FALSE(FireAction);
	EXPECT_TRUE(AmfFastInputLifecycle::ShouldSetMousePosition(true, false, false, HookAction, FireAction, false));
}

TEST(AmfFastInputLifecycle, HookAimRefreshRequiresEnabledLocalFirstHookWithoutSubTickAiming)
{
	EXPECT_TRUE(AmfFastInputLifecycle::ShouldRefreshHookAim(true, false, 0, 0, true, false));
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRefreshHookAim(false, false, 0, 0, true, false));
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRefreshHookAim(true, true, 0, 0, true, false));
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRefreshHookAim(true, false, 1, 0, true, false));
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRefreshHookAim(true, false, 0, 0, false, false));
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRefreshHookAim(true, false, 0, 0, true, true));
}

TEST(AmfFastInputLifecycle, CursorMovementRepredictsOnlyChangedHookAim)
{
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRepredictHookAim(false, 120, 0, 100, 0));
	EXPECT_FALSE(AmfFastInputLifecycle::ShouldRepredictHookAim(true, 100, 0, 100, 0));
	EXPECT_TRUE(AmfFastInputLifecycle::ShouldRepredictHookAim(true, 120, 0, 100, 0));
	EXPECT_TRUE(AmfFastInputLifecycle::ShouldRepredictHookAim(true, 100, 20, 100, 0));
}

TEST(AmfFastInputLifecycle, WeaponChangesRemainDiscreteFastInputChanges)
{
	struct CInputState
	{
		int m_Direction = 0;
		int m_Hook = 0;
		int m_Fire = 0;
		int m_Jump = 0;
		int m_NextWeapon = 0;
		int m_PrevWeapon = 0;
		int m_WantedWeapon = 0;
	};

	CInputState FastInput;
	CInputState TestInput;
	EXPECT_FALSE(AmfFastInputLifecycle::HasDiscreteInputChanged(FastInput, TestInput));

	TestInput.m_NextWeapon = 1;
	EXPECT_TRUE(AmfFastInputLifecycle::HasDiscreteInputChanged(FastInput, TestInput));
	TestInput = FastInput;
	TestInput.m_PrevWeapon = 1;
	EXPECT_TRUE(AmfFastInputLifecycle::HasDiscreteInputChanged(FastInput, TestInput));
	TestInput = FastInput;
	TestInput.m_WantedWeapon = 5;
	EXPECT_TRUE(AmfFastInputLifecycle::HasDiscreteInputChanged(FastInput, TestInput));
}

TEST(AmfBestClientPort, ConfiguredInputRepredictionPreservesSaikoPlusLegacyPolicy)
{
	int CheckCount = 0;
	const auto CheckNewInput = [&CheckCount](bool HasNewInput) {
		++CheckCount;
		return HasNewInput;
	};

	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldRepredictConfiguredInput(false, true, [&] { return CheckNewInput(true); }));
	EXPECT_EQ(CheckCount, 0);
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldRepredictConfiguredInput(true, true, [&] { return CheckNewInput(false); }));
	EXPECT_EQ(CheckCount, 1);
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldRepredictConfiguredInput(true, false, [&] { return CheckNewInput(false); }));
	EXPECT_EQ(CheckCount, 2);
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldRepredictConfiguredInput(true, false, [&] { return CheckNewInput(true); }));
	EXPECT_EQ(CheckCount, 3);
}

TEST(AmfBestClientPort, FreezePickupUsesHealthSpriteLikeBestClient311)
{
	EXPECT_TRUE(AmfPickupVisualPolicy::UsesHealthSprite(POWERUP_HEALTH));
	EXPECT_TRUE(AmfPickupVisualPolicy::UsesHealthSprite(POWERUP_FREEZE));
	EXPECT_FALSE(AmfPickupVisualPolicy::UsesHealthSprite(POWERUP_ARMOR));
	EXPECT_FALSE(AmfPickupVisualPolicy::UsesHealthSprite(POWERUP_WEAPON));
}

TEST(AmfBestClientPort, FreezeTileCacheInvalidatesOnMovementReachResetAndOverflow)
{
	const vec2 Position(100.0f, 200.0f);
	EXPECT_FALSE(AmfFreezeTileCache::CanReuse(false, false, 96.0f, 96.0f, Position, Position));
	EXPECT_TRUE(AmfFreezeTileCache::CanReuse(true, false, 96.0f, 96.0f, Position, Position + vec2(20.0f, 0.0f)));
	EXPECT_FALSE(AmfFreezeTileCache::CanReuse(true, true, 96.0f, 96.0f, Position, Position));
	EXPECT_FALSE(AmfFreezeTileCache::CanReuse(true, false, 96.0f, 112.0f, Position, Position));
	EXPECT_FALSE(AmfFreezeTileCache::CanReuse(true, false, 96.0f, 96.0f, Position, Position + vec2(33.0f, 0.0f)));
	EXPECT_TRUE(AmfFreezeTileCache::ShouldSkipOverflowRebuild(true, true, 96.0f, 96.0f, Position, Position + vec2(20.0f, 0.0f)));
	EXPECT_FALSE(AmfFreezeTileCache::ShouldSkipOverflowRebuild(false, true, 96.0f, 96.0f, Position, Position));
	EXPECT_FALSE(AmfFreezeTileCache::ShouldSkipOverflowRebuild(true, false, 96.0f, 96.0f, Position, Position));
	EXPECT_FALSE(AmfFreezeTileCache::ShouldSkipOverflowRebuild(true, true, 96.0f, 112.0f, Position, Position));
	EXPECT_FALSE(AmfFreezeTileCache::ShouldSkipOverflowRebuild(true, true, 96.0f, 96.0f, Position, Position + vec2(33.0f, 0.0f)));
}

TEST(AmfBestClientPort, FreezeTileCacheKeepsOnlyTilesWithAnOpenNeighbor)
{
	bool aAllFreeze[8] = {true, true, true, true, true, true, true, true};
	EXPECT_FALSE(AmfFreezeTileCache::HasNonFreezeNeighbor(aAllFreeze, 8));
	aAllFreeze[5] = false;
	EXPECT_TRUE(AmfFreezeTileCache::HasNonFreezeNeighbor(aAllFreeze, 8));
}

TEST(AmfBestClientPort, MaximumFpsUsesFastestFrameInRollingWindow)
{
	AmfMaxFpsPolicy::SState State;
	int Fps = 0;
	for(int i = 0; i < 4; ++i)
		Fps = AmfMaxFpsPolicy::Update(State, 0.1f);
	EXPECT_EQ(Fps, 0);
	Fps = AmfMaxFpsPolicy::Update(State, 0.1f);
	EXPECT_EQ(Fps, 10);

	Fps = AmfMaxFpsPolicy::Update(State, 0.01f);
	for(int i = 0; i < 50; ++i)
		Fps = AmfMaxFpsPolicy::Update(State, 0.01f);
	EXPECT_EQ(Fps, 100);
}

TEST(AmfBestClientPort, MaximumFpsIgnoresInvalidFrameTimesAndCanReset)
{
	AmfMaxFpsPolicy::SState State;
	for(int i = 0; i < 4; ++i)
		EXPECT_EQ(AmfMaxFpsPolicy::Update(State, 0.1f), 0);
	const float WindowBeforeInvalidSamples = State.m_Window;
	const float ShortestBeforeInvalidSamples = State.m_ShortestFrameTime;
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, 0.0f), 0);
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, std::numeric_limits<float>::quiet_NaN()), 0);
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, std::numeric_limits<float>::infinity()), 0);
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, -0.1f), 0);
	EXPECT_FLOAT_EQ(State.m_Window, WindowBeforeInvalidSamples);
	EXPECT_FLOAT_EQ(State.m_ShortestFrameTime, ShortestBeforeInvalidSamples);
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, 0.1f), 10);
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, std::numeric_limits<float>::quiet_NaN()), 10);
	State.Reset();
	EXPECT_FLOAT_EQ(State.m_ShortestFrameTime, 1.0f);
	EXPECT_FLOAT_EQ(State.m_Window, 0.0f);
	EXPECT_EQ(State.m_MaxFps, 0);
}

TEST(AmfBestClientPort, MaximumFpsClampsTinyFiniteFrameTimesWithoutOverflow)
{
	AmfMaxFpsPolicy::SState State;
	EXPECT_EQ(AmfMaxFpsPolicy::Update(State, std::numeric_limits<float>::min()), 0);
	int Fps = 0;
	for(int i = 0; i < 5; ++i)
		Fps = AmfMaxFpsPolicy::Update(State, 0.1f);
	EXPECT_EQ(Fps, 99999);
}

TEST(AmfBestClientPort, SkinLoadingUsesBoundedUploadsAndPendingWorkBypassesThrottle)
{
	using namespace std::chrono_literals;
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldThrottleSkinUpdate(false, true, 49ms));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldThrottleSkinUpdate(true, true, 1ms));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldThrottleSkinUpdate(false, false, 1s));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldDeferSkinUpload(0, 1499us));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldDeferSkinUpload(0, 1500us));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldDeferSkinUpload(1, 0ns));
}

TEST(AmfBestClientPort, CopySkinReadinessTracksDecodedNonEmptySkinName)
{
	EXPECT_FALSE(AmfBestClientPortPolicy::HasDecodedSkinName(false, "skin"));
	EXPECT_FALSE(AmfBestClientPortPolicy::HasDecodedSkinName(true, ""));
	EXPECT_FALSE(AmfBestClientPortPolicy::HasDecodedSkinName(true, nullptr));
	EXPECT_TRUE(AmfBestClientPortPolicy::HasDecodedSkinName(true, "skin"));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldCopyPlayerSkin(false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldCopyPlayerSkin(true));
}

TEST(AmfBestClientPort, DownloadedSkinCacheHonorsDownloadAndVanillaSettings)
{
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldSuppressSkinForGame(false, false, false, true, true));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldSuppressSkinForGame(false, false, false, true, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldSuppressSkinForGame(false, false, true, true, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldSuppressSkinForGame(true, false, true, false, true));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldSuppressSkinForGame(true, true, false, true, true));

	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldShowCacheOnlySkin(false, false, false, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldShowCacheOnlySkin(true, false, false, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldShowCacheOnlySkin(true, true, false, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldShowCacheOnlySkin(true, false, true, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldShowCacheOnlySkin(true, false, false, true));

	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldLoadSkinFromCache(true, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldLoadSkinFromCache(false, true));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldLoadSkinFromCache(false, false));
}

TEST(AmfBestClientPort, RandomizedSkinSelectionHonorsVanillaAndCacheFilters)
{
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(false, false, false, false, false, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(true, false, false, false, false, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(false, true, false, false, false, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(false, true, true, false, false, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(false, false, false, true, false, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(false, false, false, false, true, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldIncludeSkinInRandomization(false, false, false, false, false, true));
}

TEST(AmfBestClientPort, EmptyBackgroundDrawSkipsOnlyWhenThereIsNoItemOrInput)
{
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldSkipEmptyBackgroundDraw(true, false));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldSkipEmptyBackgroundDraw(true, true));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldSkipEmptyBackgroundDraw(false, false));
}

TEST(AmfBestClientPort, MovementHudTextRefreshIsTickThrottledAndHandlesRewind)
{
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateMovementInfoText(100, -1));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldUpdateMovementInfoText(100, 100));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldUpdateMovementInfoText(101, 100));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateMovementInfoText(102, 100));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateMovementInfoText(20, 100));
}

TEST(AmfBestClientPort, MovementHudAngleUsesCompactSingleLineLayout)
{
	EXPECT_FLOAT_EQ(AmfBestClientPortPolicy::MovementInfoBoxHeight(false, false, false, 8.0f, 2.0f), 0.0f);
	EXPECT_FLOAT_EQ(AmfBestClientPortPolicy::MovementInfoBoxHeight(false, false, true, 8.0f, 2.0f), 10.0f);
	EXPECT_FLOAT_EQ(AmfBestClientPortPolicy::MovementInfoBoxHeight(true, true, true, 8.0f, 2.0f), 58.0f);
}

TEST(AmfBestClientPort, FrozenHudCacheRefreshesWhenSkinResourcesChange)
{
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldRefreshFreezeSkinCache(false, 7, 7));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldRefreshFreezeSkinCache(true, 7, 7));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldRefreshFreezeSkinCache(true, 7, 8));
}

TEST(AmfBestClientPort, PracticePickupDeduplicationMatchesTypeSubtypeAndRadius)
{
	EXPECT_TRUE(AmfBestClientPortPolicy::IsMatchingPracticePickup(2, 3, 2, 3, 0.0f));
	EXPECT_TRUE(AmfBestClientPortPolicy::IsMatchingPracticePickup(2, 3, 2, 3, 16.99f));
	EXPECT_FALSE(AmfBestClientPortPolicy::IsMatchingPracticePickup(2, 3, 2, 3, 17.0f));
	EXPECT_FALSE(AmfBestClientPortPolicy::IsMatchingPracticePickup(1, 3, 2, 3, 0.0f));
	EXPECT_FALSE(AmfBestClientPortPolicy::IsMatchingPracticePickup(2, 1, 2, 3, 0.0f));
}

TEST(AmfBestClientPort, NameplateRefreshTracksTickAlphaPauseAndLiveInput)
{
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateNameplate(false, false, 10, 10, 0.5f, 0.5f, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateNameplate(true, false, 10, 11, 0.5f, 0.5f, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateNameplate(true, false, 10, 10, 0.4f, 0.5f, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateNameplate(true, true, 10, 10, 0.5f, 0.5f, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldUpdateNameplate(true, false, 10, 10, 0.5f, 0.5f, true));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldUpdateNameplate(true, false, 10, 10, 0.5f, 0.52f, false));
}

TEST(AmfBestClientPort, SkinProfileCountryFlagsAreBoundedAndKeepUnchangedSentinel)
{
	EXPECT_EQ(AmfBestClientPortPolicy::NormalizeCountryFlag(-2, 0, 255, 0), -2);
	EXPECT_EQ(AmfBestClientPortPolicy::NormalizeCountryFlag(5, 0, 255, 0), 5);
	EXPECT_EQ(AmfBestClientPortPolicy::NormalizeCountryFlag(-1, 0, 255, 0), 0);
	EXPECT_EQ(AmfBestClientPortPolicy::NormalizeCountryFlag(256, 0, 255, 0), 0);
}

TEST(AmfFeaturePort, EnhancedWeaponsKeepExactDonorModeValues)
{
	EXPECT_EQ(CWeaponVfx::MODE_CLASSIC, 0);
	EXPECT_EQ(CWeaponVfx::MODE_PRISM, 1);
	EXPECT_EQ(CWeaponVfx::MODE_PULSE, 2);
	EXPECT_EQ(CWeaponVfx::MODE_CRYSTAL, 3);
	EXPECT_EQ(CWeaponVfx::NUM_MODES, 4);
}

TEST(AmfFeaturePort, EnhancedWeaponsKeepIndependentThreeWeaponDefaults)
{
	EXPECT_EQ(DefaultConfig::AmfLaserGlow, 0);
	EXPECT_EQ(DefaultConfig::AmfShotgunGlow, 0);
	EXPECT_EQ(DefaultConfig::AmfRocketGlow, 0);
	EXPECT_EQ(DefaultConfig::AmfLaserGlowPower, 50);
	EXPECT_EQ(DefaultConfig::AmfShotgunGlowPower, 50);
	EXPECT_EQ(DefaultConfig::AmfRocketGlowPower, 50);
	EXPECT_EQ(DefaultConfig::AmfLaserGlowMode, 0);
	EXPECT_EQ(DefaultConfig::AmfShotgunGlowMode, 0);
	EXPECT_EQ(DefaultConfig::AmfRocketGlowMode, 0);
	EXPECT_EQ(DefaultConfig::AmfLaserGlowColor, 5635840U);
	EXPECT_EQ(DefaultConfig::AmfShotgunGlowColor, 5635840U);
	EXPECT_EQ(DefaultConfig::AmfRocketGlowColor, 2555648U);
	EXPECT_EQ(DefaultConfig::AmfMemeNukeExplosion, 0);
	EXPECT_EQ(DefaultConfig::AmfMemeNukeShake, 100);
	EXPECT_EQ(DefaultConfig::AmfMemeNukeScale, 100);
}

TEST(AmfGradient, SkinNicknameColorDoesNotInheritNameplateTeamTint)
{
	const ColorRGBA DefaultTextColor(0.92f, 0.88f, 0.76f, 1.0f);
	const ColorRGBA TeamColors[] = {
		DefaultTextColor.WithAlpha(0.7f), // Team 0.
		ColorRGBA(1.0f, 0.5f, 0.5f, 0.7f), // Nonzero team, same as local player.
		ColorRGBA(0.7f, 0.7f, 1.0f, 0.7f), // Nonzero team, different from local player.
		ColorRGBA(0.2f, 0.9f, 0.4f, 0.7f), // War/team indicator tint.
	};
	for(const ColorRGBA &TeamColor : TeamColors)
	{
		const ColorRGBA Resolved = AmfGradient::ResolveNameplateNicknameBaseColor(
			TeamColor, DefaultTextColor, true, 0);
		EXPECT_FLOAT_EQ(Resolved.r, DefaultTextColor.r);
		EXPECT_FLOAT_EQ(Resolved.g, DefaultTextColor.g);
		EXPECT_FLOAT_EQ(Resolved.b, DefaultTextColor.b);
		EXPECT_FLOAT_EQ(Resolved.a, TeamColor.a);
	}
}

TEST(AmfGradient, OtherNicknameSourcesAndDisabledGradientKeepNameplateColor)
{
	const ColorRGBA DefaultTextColor(1.0f, 1.0f, 1.0f, 1.0f);
	const ColorRGBA TeamColor(0.7f, 0.7f, 1.0f, 0.6f);
	EXPECT_EQ(AmfGradient::ResolveNameplateNicknameBaseColor(TeamColor, DefaultTextColor, true, 1), TeamColor);
	EXPECT_EQ(AmfGradient::ResolveNameplateNicknameBaseColor(TeamColor, DefaultTextColor, false, 0), TeamColor);
}

TEST(AmfGradient, SystemMessageGradientRequiresCanonicalUniqueParticipant)
{
	const std::array<std::string_view, 3> Names = {"DARKA", "Кириллица 'special' ♫", "Inactive"};
	const std::array<bool, 3> Active = {true, true, false};

	const auto TeamJoin = AmfGradient::ResolveSystemMessageNickname("'DARKA' joined team 1", Names.data(), Active.data(), (int)Names.size());
	ASSERT_TRUE(TeamJoin.Valid());
	EXPECT_EQ(TeamJoin.m_ClientId, 0);
	EXPECT_EQ(TeamJoin.m_ByteOffset, 1);
	EXPECT_EQ(TeamJoin.m_ByteLength, (int)Names[0].size());

	const auto Connect = AmfGradient::ResolveSystemMessageNickname("'Кириллица 'special' ♫' entered and joined the game", Names.data(), Active.data(), (int)Names.size());
	ASSERT_TRUE(Connect.Valid());
	EXPECT_EQ(Connect.m_ClientId, 1);
	EXPECT_EQ(Connect.m_ByteLength, (int)Names[1].size());

	const auto Disconnect = AmfGradient::ResolveSystemMessageNickname("'DARKA' has left the game (quit)", Names.data(), Active.data(), (int)Names.size());
	EXPECT_TRUE(Disconnect.Valid());
	EXPECT_FALSE(AmfGradient::ResolveSystemMessageNickname("Player DARKA joined team 1", Names.data(), Active.data(), (int)Names.size()).Valid());
	EXPECT_FALSE(AmfGradient::ResolveSystemMessageNickname("'DARKA' mentioned team 1", Names.data(), Active.data(), (int)Names.size()).Valid());
	EXPECT_FALSE(AmfGradient::ResolveSystemMessageNickname("'Inactive' joined team 1", Names.data(), Active.data(), (int)Names.size()).Valid());
}

TEST(AmfGradient, SystemMessageGradientRejectsDuplicateNicknames)
{
	const std::array<std::string_view, 2> Names = {"same", "same"};
	const std::array<bool, 2> Active = {true, true};
	EXPECT_FALSE(AmfGradient::ResolveSystemMessageNickname("'same' joined the game", Names.data(), Active.data(), (int)Names.size()).Valid());
}

TEST(AmfGradient, SystemMessageLifecycleRecognizesJoinAndLeaveWithoutGuessing)
{
	EXPECT_TRUE(AmfGradient::IsPotentialSystemNicknameJoinMessage("'DARKA' entered and joined the game"));
	EXPECT_TRUE(AmfGradient::IsPotentialSystemNicknameJoinMessage("'DARKA' joined the spectators"));
	EXPECT_TRUE(AmfGradient::IsPotentialSystemNicknameJoinMessage("'DARKA' joined team 0"));
	EXPECT_FALSE(AmfGradient::IsPotentialSystemNicknameJoinMessage("DARKA joined team 0"));
	EXPECT_FALSE(AmfGradient::IsPotentialSystemNicknameJoinMessage("'DARKA' has left the game"));

	EXPECT_TRUE(AmfGradient::IsSystemNicknameLeaveMessageForName("'DARKA' has left the game (quit)", "DARKA"));
	EXPECT_FALSE(AmfGradient::IsSystemNicknameLeaveMessageForName("'DARKA2' has left the game", "DARKA"));
	EXPECT_FALSE(AmfGradient::IsSystemNicknameLeaveMessageForName("'DARKA' joined the game", "DARKA"));
	EXPECT_TRUE(AmfGradient::IsSystemNicknameLeaveMessageForName("'Кириллица 'special' ♫' has left the game", "Кириллица 'special' ♫"));
}

TEST(AmfGradient, SystemLeaveDoesNotChooseBetweenCurrentAndRecentlyDepartedIdentity)
{
	const std::array<std::string_view, 2> Names = {"DARKA", "DARKA"};
	const std::array<bool, 2> Eligible = {true, true}; // active slot plus recent departed generation
	EXPECT_FALSE(AmfGradient::ResolveSystemMessageNickname("'DARKA' has left the game", Names.data(), Eligible.data(), (int)Names.size()).Valid());
}

TEST(AmfGradient, NicknameAnimationPhaseAndWaveFollowDonorTiming)
{
	EXPECT_FLOAT_EQ(AmfGradient::NicknameAnimationPhase(10.0, 35), 0.5f);
	EXPECT_FLOAT_EQ(AmfGradient::NicknameAnimationPhase(-2.0, 35), 0.3f);
	EXPECT_FLOAT_EQ(AmfGradient::NicknameAnimationPhase(10.0, 0), 0.0f);
	EXPECT_FLOAT_EQ(AmfGradient::AnimatedNicknameGradientAmount(0.0f, 0.0f), 1.0f);
	EXPECT_FLOAT_EQ(AmfGradient::AnimatedNicknameGradientAmount(0.5f, 0.0f), 0.0f);
	EXPECT_NEAR(AmfGradient::AnimatedNicknameGradientAmount(0.0f, 0.25f), 0.5f, 0.00001f);
}

TEST(AmfGradient, NicknameAnimationUpdatesOnlyAfterMeaningfulPhaseChangeAndHandlesToggle)
{
	EXPECT_TRUE(AmfGradient::ShouldUpdateNicknameAnimation(true, false, -1.0f, 0.1f));
	EXPECT_FALSE(AmfGradient::ShouldUpdateNicknameAnimation(false, false, -1.0f, 0.1f));
	EXPECT_FALSE(AmfGradient::ShouldUpdateNicknameAnimation(true, true, 0.1f, 0.11f));
	EXPECT_TRUE(AmfGradient::ShouldUpdateNicknameAnimation(true, true, 0.1f, 0.12f));
	EXPECT_TRUE(AmfGradient::ShouldUpdateNicknameAnimation(true, true, 0.99f, 0.01f));
	EXPECT_TRUE(AmfGradient::ShouldUpdateNicknameAnimation(false, true, 0.5f, 0.5f));
	EXPECT_FALSE(AmfGradient::ShouldUpdateNicknameAnimation(false, false, -1.0f, 0.5f));
}

TEST(AmfGradient, NicknameColorSplitsAreScopedToTheNicknameSegment)
{
	CTextCursor Cursor;
	const ColorRGBA PrefixColor(0.2f, 0.3f, 0.4f, 1.0f);
	const ColorRGBA NicknameColor(0.8f, 0.7f, 0.6f, 1.0f);
	Cursor.m_vColorSplits.emplace_back(0, 3, PrefixColor);
	{
		AmfGradient::CNicknameColorSplitScope Scope(Cursor);
		Cursor.m_vColorSplits.emplace_back(3, 5, NicknameColor);
		EXPECT_EQ(Cursor.m_vColorSplits.size(), 2U);
	}
	ASSERT_EQ(Cursor.m_vColorSplits.size(), 1U);
	EXPECT_EQ(Cursor.m_vColorSplits[0].m_Color, PrefixColor);
}

TEST(AmfFeaturePort, HammerParticleControlOnlyHidesEnabledLocalEffect)
{
	EXPECT_TRUE(AmfEffectPolicy::HideHammerHitParticles(true, true, false));
	EXPECT_FALSE(AmfEffectPolicy::HideHammerHitParticles(false, true, false));
	EXPECT_FALSE(AmfEffectPolicy::HideHammerHitParticles(true, false, false));
	EXPECT_FALSE(AmfEffectPolicy::HideHammerHitParticles(true, true, true));
}

TEST(AmfFeaturePort, FreezeLifestyleMatchesDonorDefaultsAndIsAClientComponent)
{
	EXPECT_EQ(DefaultConfig::AmfFreezePull, 0);
	EXPECT_EQ(DefaultConfig::AmfFreezePullColor, 9240520U);
	EXPECT_EQ(DefaultConfig::AmfFreezePullRange, 140);
	EXPECT_EQ(DefaultConfig::AmfFreezePullStrands, 4);
	EXPECT_EQ(DefaultConfig::AmfFreezePullShield, 1);
	EXPECT_EQ(DefaultConfig::AmfFreezePullSparks, 100);
	EXPECT_EQ(DefaultConfig::AmfFreezePullHookColor, 0);
	EXPECT_GT(sizeof(CFgfIceWard), 0U);
}

TEST(AmfFeaturePort, WeatherParticleScalesClampAndPreserveDefaults)
{
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::ScaleSize(4.0f, 100), 4.0f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::ScaleSize(4.0f, 25), 1.0f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::ScaleSize(4.0f, 300), 12.0f);
	EXPECT_EQ(AmfWeatherAlgorithms::ScaleVelocity(vec2(10.0f, -4.0f), 100), vec2(10.0f, -4.0f));
	EXPECT_EQ(AmfWeatherAlgorithms::ScaleVelocity(vec2(10.0f, -4.0f), 0), vec2(2.5f, -1.0f));
	EXPECT_EQ(AmfWeatherAlgorithms::ScaleVelocity(vec2(10.0f, -4.0f), 400), vec2(30.0f, -12.0f));
}

TEST(AmfFeaturePort, WeatherCollisionMaskMatchesCollisionSolidSemantics)
{
	EXPECT_TRUE(AmfWeatherAlgorithms::IsSolidTile(TILE_SOLID));
	EXPECT_TRUE(AmfWeatherAlgorithms::IsSolidTile(TILE_NOHOOK));
	EXPECT_FALSE(AmfWeatherAlgorithms::IsSolidTile(TILE_FREEZE));
	EXPECT_FALSE(AmfWeatherAlgorithms::IsSolidTile(0));
	const vec2 Vertical = AmfWeatherAlgorithms::RainVelocity(100.0f, 100, 0);
	EXPECT_NEAR(Vertical.x, 0.0f, 0.001f);
	EXPECT_NEAR(Vertical.y, 100.0f, 0.001f);
	const vec2 Tilted = AmfWeatherAlgorithms::RainVelocity(100.0f, 200, 30);
	EXPECT_GT(Tilted.x, 0.0f);
	EXPECT_NEAR(length(Tilted), 200.0f, 0.001f);
}

TEST(AmfFeaturePort, ThunderstormWorkIsBoundedAndOnlyEnabledForStormMode)
{
	EXPECT_TRUE(AmfWeatherAlgorithms::IsRainWeather(1));
	EXPECT_TRUE(AmfWeatherAlgorithms::IsRainWeather(AmfWeatherAlgorithms::THUNDERSTORM_WEATHER_KIND));
	EXPECT_FALSE(AmfWeatherAlgorithms::IsRainWeather(0));
	EXPECT_FALSE(AmfWeatherAlgorithms::IsRainWeather(2));
	EXPECT_FALSE(AmfWeatherAlgorithms::IsRainWeather(3));

	EXPECT_FALSE(AmfWeatherAlgorithms::ShouldUpdateLightning(false, AmfWeatherAlgorithms::THUNDERSTORM_WEATHER_KIND));
	EXPECT_FALSE(AmfWeatherAlgorithms::ShouldUpdateLightning(true, 1));
	EXPECT_TRUE(AmfWeatherAlgorithms::ShouldUpdateLightning(true, AmfWeatherAlgorithms::THUNDERSTORM_WEATHER_KIND));

	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(0.0f), 2.5f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(0.5f), 3.75f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(1.0f), 5.0f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(-1.0f), 2.5f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(2.0f), 5.0f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(0.0f, 25), 5.0f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningInterval(0.0f, 300), 2.0f);
	EXPECT_NEAR(AmfWeatherAlgorithms::LightningInterval(1.0f, 300), 5.0f / std::sqrt(3.0f), 0.001f);

	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningFlashAlpha(0.0f), 0.0f);
	EXPECT_GT(AmfWeatherAlgorithms::LightningFlashAlpha(0.018f), 0.9f);
	EXPECT_GT(AmfWeatherAlgorithms::LightningFlashAlpha(0.12f), 0.3f);
	EXPECT_FLOAT_EQ(AmfWeatherAlgorithms::LightningFlashAlpha(AmfWeatherAlgorithms::LIGHTNING_EFFECT_LIFETIME), 0.0f);
	EXPECT_EQ(AmfWeatherAlgorithms::MAX_LIGHTNING_SEGMENTS, 32);
	EXPECT_EQ(AmfWeatherAlgorithms::MAX_LIGHTNING_SEGMENTS * AmfWeatherAlgorithms::MAX_LIGHTNING_COLLISION_SAMPLES_PER_SEGMENT, 512);
	EXPECT_EQ(AmfWeatherAlgorithms::LIGHTNING_IMPACT_PARTICLES, 3);
}

TEST(AmfBestClientPort, ScoreboardFriendMarkRequiresKnownEnabledFriend)
{
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldShowScoreboardFriendMark(false, true, true));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldShowScoreboardFriendMark(true, false, true));
	EXPECT_FALSE(AmfBestClientPortPolicy::ShouldShowScoreboardFriendMark(true, true, false));
	EXPECT_TRUE(AmfBestClientPortPolicy::ShouldShowScoreboardFriendMark(true, true, true));
}

TEST(AmfFeaturePort, AspectRatioCursorPolicyPreservesLegacyDefaultsAndUsesCustomRatio)
{
	EXPECT_TRUE(AmfAspectRatioPolicy::IsBlockedByZoomPolicy(true, false));
	EXPECT_FALSE(AmfAspectRatioPolicy::IsBlockedByZoomPolicy(true, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::IsBlockedByZoomPolicy(false, false));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldScaleCursor(false, false, 1, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldScaleCursor(true, true, 1, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldScaleCursor(true, false, 0, false));
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldScaleCursor(true, false, 1, false)); // Full mode also scales the menu cursor
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldScaleCursor(true, false, 1, true));
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldScaleCursor(true, false, 2, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldScaleCursor(true, false, 2, false));
	EXPECT_FLOAT_EQ(AmfAspectRatioPolicy::EffectiveAspectRatio(-1, 0, 16, 9), 0.0f);
	EXPECT_FLOAT_EQ(AmfAspectRatioPolicy::EffectiveAspectRatio(-1, 133, 16, 9), 1.33f);
	EXPECT_NEAR(AmfAspectRatioPolicy::EffectiveAspectRatio(2, 178, 16, 9), 16.0f / 9.0f, 0.0001f);
	EXPECT_NEAR(AmfAspectRatioPolicy::EffectiveAspectRatio(2, 133, 4, 3), 4.0f / 3.0f, 0.0001f);
	EXPECT_NEAR(AmfAspectRatioPolicy::EffectiveAspectRatio(2, 177, 21, 9), 21.0f / 9.0f, 0.0001f);
	EXPECT_EQ(AmfAspectRatioPolicy::ScaleCursorDelta(vec2(3.0f, -4.0f), 1600.0f, 900.0f, 1200.0f, 900.0f), vec2(4.0f, -4.0f));
	EXPECT_EQ(AmfAspectRatioPolicy::ScaleCursorDelta(vec2(4.0f, 5.0f), 0.0f, 1.0f, 1.0f, 1.0f), vec2(4.0f, 5.0f));
}

TEST(AmfFeaturePort, GameNoHudAspectUsesWindowAspectForAllHudAndUi)
{
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldDisableGameAspectForHudAndUi(true, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldDisableGameAspectForHudAndUi(false, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldDisableGameAspectForHudAndUi(true, false));
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldRestoreGameAspectAfterHudAndUi(true, true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldRestoreGameAspectAfterHudAndUi(true, false));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldRestoreGameAspectAfterHudAndUi(false, true));
}

TEST(AmfFeaturePort, CursorUsesGameAspectOnlyForActiveGameWithoutHudAndRestoresHudAspect)
{
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 0)); // Off
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 1)); // Full already keeps game aspect for HUD
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 2)); // Game without HUD
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(false, false, 2)); // Menus
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, true, 2)); // Aspect blocked
	EXPECT_TRUE(AmfAspectRatioPolicy::ShouldRestoreHudAspectAfterCursor(true));
	EXPECT_FALSE(AmfAspectRatioPolicy::ShouldRestoreHudAspectAfterCursor(false));
}

TEST(AmfFeaturePort, TranslateEndpointAddsHttpSchemeWithoutChangingSecureEndpoints)
{
	EXPECT_EQ(AmfTranslatePolicy::NormalizeEndpoint(" localhost:5000/translate "), "http://localhost:5000/translate");
	EXPECT_EQ(AmfTranslatePolicy::NormalizeEndpoint("https://translate.example/api"), "https://translate.example/api");
	EXPECT_EQ(AmfTranslatePolicy::NormalizeEndpoint("http://127.0.0.1:5000"), "http://127.0.0.1:5000");
	EXPECT_TRUE(AmfTranslatePolicy::NormalizeEndpoint("  \t ").empty());
}

TEST(BestClientPort, WarlistAsyncSnapshotPreservesNamePriorityAndEmptyEntrySemantics)
{
	EXPECT_EQ(ClassifyWarListMatch("Player", "Clan", "Player", "Clan"), EWarListMatch::NAME);
	EXPECT_EQ(ClassifyWarListMatch("Other", "Clan", "Player", "Clan"), EWarListMatch::CLAN);
	EXPECT_EQ(ClassifyWarListMatch("Other", "OtherClan", "", ""), EWarListMatch::NONE);
	EXPECT_EQ(ClassifyWarListMatch("", "Clan", "", "Clan"), EWarListMatch::CLAN);
	EXPECT_EQ(ClassifyWarListMatch("Player", "Clan", "Player", ""), EWarListMatch::NAME);
}

TEST(BestClientPort, WarlistPublishesOnlyCurrentCompletedSnapshots)
{
	EXPECT_TRUE(ShouldPublishWarListResult(true, true, 7, 7, true));
	EXPECT_FALSE(ShouldPublishWarListResult(false, true, 7, 7, true));
	EXPECT_FALSE(ShouldPublishWarListResult(true, false, 7, 7, true));
	EXPECT_FALSE(ShouldPublishWarListResult(true, true, 6, 7, true));
	EXPECT_FALSE(ShouldPublishWarListResult(true, true, 7, 7, false));
}

TEST(AmfFeaturePort, SubpageDestinationDoesNotSelectSibling)
{
	const AmfSettingsPolicy::SDestination Visual{11, 1, "Visual"};
	const AmfSettingsPolicy::SDestination General{11, 0, "General"};
	EXPECT_TRUE(Visual.IsActive(11, 1));
	EXPECT_FALSE(Visual.IsActive(11, 0));
	EXPECT_TRUE(General.IsActive(11, 0));
	EXPECT_FALSE(General.IsActive(11, 1));
	EXPECT_FALSE(Visual.IsActive(1, 1));
}

TEST(AmfFeaturePort, CompactBallActionsKeepDonorDimensions)
{
	EXPECT_FLOAT_EQ(AmfSettingsPolicy::BallPlayerWidth, 110.0f);
	EXPECT_FLOAT_EQ(AmfSettingsPolicy::BallCursorWidth, 130.0f);
	EXPECT_FLOAT_EQ(AmfSettingsPolicy::BallButtonHeight, 25.0f);
	EXPECT_FLOAT_EQ(AmfSettingsPolicy::SectionGap, 8.0f);
}

TEST(AmfFeaturePort, RgbEffectSwatchIsOpaqueWithoutAlphaByte)
{
	for(unsigned Value : {255U, 10063569U, 3791782U, 1981660U, 9371558U})
		EXPECT_FLOAT_EQ(AmfSettingsPolicy::ColorPreview(Value, false).a, 1.0f);
}

TEST(AmfFeaturePort, ThemeSwatchPreservesAlphaAndCurrentColor)
{
	EXPECT_FLOAT_EQ(AmfSettingsPolicy::ColorPreview(0x00FFFFFFU, true).a, 0.0f);
	EXPECT_FLOAT_EQ(AmfSettingsPolicy::ColorPreview(0xFFFFFFFFU, true).a, 1.0f);
	EXPECT_NE(AmfSettingsPolicy::ColorPreview(0x00000000U, false).r,
		AmfSettingsPolicy::ColorPreview(0x000000FFU, false).r);
}

TEST(AmfUiThemes, ConditionalSectionsUseSmoothHudAndSnapWhenDisabled)
{
	CSmoothUiSectionAnimation Style, Gradient, Accent, Opacity, Background;
	for(CSmoothUiSectionAnimation *pSection : {&Style, &Gradient, &Accent, &Opacity, &Background})
		EXPECT_FLOAT_EQ(pSection->Update(false, 0.0f, 180, true), 0.0f);

	const float StyleOpen = Style.Update(true, 0.09f, 180, true);
	const float GradientOpen = Gradient.Update(true, 0.09f, 180, true);
	const float AccentOpen = Accent.Update(true, 0.09f, 180, true);
	const float OpacityOpen = Opacity.Update(true, 0.09f, 180, true);
	const float BackgroundOpen = Background.Update(true, 0.09f, 180, true);
	for(float Progress : {StyleOpen, GradientOpen, AccentOpen, OpacityOpen, BackgroundOpen})
	{
		EXPECT_GT(Progress, 0.0f);
		EXPECT_LT(Progress, 1.0f);
	}

	for(CSmoothUiSectionAnimation *pSection : {&Style, &Gradient, &Accent, &Opacity, &Background})
	{
		const float ClosingProgress = pSection->Update(false, 0.045f, 180, true);
		EXPECT_GT(ClosingProgress, 0.0f);
		EXPECT_LT(ClosingProgress, 1.0f);
		EXPECT_TRUE(pSection->IsVisible());
	}

	EXPECT_FLOAT_EQ(Style.Update(false, 0.09f, 180, false), 0.0f);
	EXPECT_FLOAT_EQ(Gradient.Update(false, 0.09f, 180, false), 0.0f);
	EXPECT_FLOAT_EQ(Accent.Update(false, 0.09f, 180, false), 0.0f);
	EXPECT_FLOAT_EQ(Opacity.Update(false, 0.09f, 180, false), 0.0f);
	EXPECT_FLOAT_EQ(Background.Update(false, 0.09f, 180, false), 0.0f);
	EXPECT_FALSE(Style.IsVisible());
	EXPECT_FALSE(Gradient.IsVisible());
	EXPECT_FALSE(Accent.IsVisible());
	EXPECT_FALSE(Opacity.IsVisible());
	EXPECT_FALSE(Background.IsVisible());

	CSmoothUiSectionAnimation Instant;
	EXPECT_FLOAT_EQ(Instant.Update(true, 0.016f, 180, false), 1.0f);
	EXPECT_TRUE(Instant.AcceptsInput());
	EXPECT_FLOAT_EQ(Instant.Update(false, 0.016f, 180, false), 0.0f);
}

TEST(AmfUiThemes, ConditionalSectionHeightsStayBoundedAndReserveFollowingRows)
{
	const auto Closed = AmfUiTheme::MakeSettingsAnimationLayout(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 25.0f, 30.0f, 20.0f, 5.0f);
	const auto MidTransition = AmfUiTheme::MakeSettingsAnimationLayout(0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 25.0f, 30.0f, 20.0f, 5.0f);
	const auto Open = AmfUiTheme::MakeSettingsAnimationLayout(1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 25.0f, 30.0f, 20.0f, 5.0f);
	const auto OpenWithoutOpacity = AmfUiTheme::MakeSettingsAnimationLayout(1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 25.0f, 30.0f, 20.0f, 5.0f);

	EXPECT_FLOAT_EQ(Closed.m_TotalDetailsHeight, 105.0f);
	EXPECT_FLOAT_EQ(MidTransition.m_StyleVisibleHeight, 67.5f);
	EXPECT_FLOAT_EQ(MidTransition.m_GradientVisibleHeight, 27.5f);
	EXPECT_FLOAT_EQ(MidTransition.m_AccentVisibleHeight, 15.0f);
	EXPECT_FLOAT_EQ(MidTransition.m_OpacityVisibleHeight, 12.5f);
	EXPECT_FLOAT_EQ(MidTransition.m_BackgroundColorVisibleHeight, 15.0f);
	EXPECT_FLOAT_EQ(Open.m_TotalDetailsHeight, 325.0f);
	EXPECT_FLOAT_EQ(OpenWithoutOpacity.m_TotalDetailsHeight, 300.0f);
	EXPECT_GT(MidTransition.m_GradientTargetHeight, 0.0f);
	EXPECT_GT(MidTransition.m_AccentTargetHeight, 0.0f);
	EXPECT_GT(MidTransition.m_OpacityTargetHeight, 0.0f);
	EXPECT_GE(MidTransition.m_StyleVisibleHeight, 0.0f);
	EXPECT_GE(MidTransition.m_GradientVisibleHeight, 0.0f);
	EXPECT_GE(MidTransition.m_AccentVisibleHeight, 0.0f);
	EXPECT_GE(MidTransition.m_BackgroundColorVisibleHeight, 0.0f);
	EXPECT_GT(MidTransition.m_BackgroundToggleOffset, 0.0f);
	EXPECT_GE(MidTransition.m_BackgroundColorOffset, MidTransition.m_BackgroundToggleOffset + 25.0f);
	EXPECT_GE(MidTransition.m_ExportOffset, MidTransition.m_BackgroundColorOffset + MidTransition.m_BackgroundColorVisibleHeight);
	EXPECT_GE(MidTransition.m_TotalDetailsHeight, MidTransition.m_ExportOffset + 25.0f);
	EXPECT_GT(MidTransition.m_TotalDetailsHeight, Closed.m_TotalDetailsHeight);
	EXPECT_LT(MidTransition.m_TotalDetailsHeight, Open.m_TotalDetailsHeight);
}

namespace
{
struct SLayoutRect
{
	float x, y, w, h;
};
}

TEST(AmfFeaturePort, VisualColumnsStartTogetherAndAdvanceIndependently)
{
	SLayoutRect Left{0, 40, 300, 600}, Right{320, 40, 300, 600};
	const auto ImprovedUi = AmfSettingsPolicy::TakeCard(Left, 120);
	const auto FlyingNameplates = AmfSettingsPolicy::TakeCard(Right, 50);
	EXPECT_FLOAT_EQ(ImprovedUi.y, FlyingNameplates.y);
	const auto Themes = AmfSettingsPolicy::TakeCard(Left, 50);
	EXPECT_FLOAT_EQ(Themes.y, ImprovedUi.y + ImprovedUi.h + AmfSettingsPolicy::SectionGap);
	EXPECT_FLOAT_EQ(Left.y, 226);
	EXPECT_FLOAT_EQ(Right.y, 98);
	const auto SmoothHud = AmfSettingsPolicy::TakeCard(Left, 160);
	const auto Weather = AmfSettingsPolicy::TakeCard(Left, 90);
	const auto Hook = AmfSettingsPolicy::TakeCard(Left, 200);
	EXPECT_GE(Weather.y, SmoothHud.y + SmoothHud.h + AmfSettingsPolicy::SectionGap);
	EXPECT_GE(Hook.y, Weather.y + Weather.h + AmfSettingsPolicy::SectionGap);
	EXPECT_FLOAT_EQ(Right.y, 98);
}

TEST(AmfFeaturePort, VisualRightColumnKeepsExactRequestedOrderAndGaps)
{
	for(float StatisticsHeight : {70.0f, 80.5f, 110.0f})
	{
		SLayoutRect Right{320, 40, 300, 600};
		const auto Aspect = AmfSettingsPolicy::TakeCard(Right, 170);
		const auto Statistics = AmfSettingsPolicy::TakeCard(Right, StatisticsHeight);
		const auto EnhancedWeapons = AmfSettingsPolicy::TakeCard(Right, 420);
		const auto PhysicBalls = AmfSettingsPolicy::TakeCard(Right, 150);
		const auto FreezeLifestyle = AmfSettingsPolicy::TakeCard(Right, 190);
		const auto FlyingNameplates = AmfSettingsPolicy::TakeCard(Right, 145);
		const auto TuneZoneColors = AmfSettingsPolicy::TakeCard(Right, 60);
		const auto MusicPlayer = AmfSettingsPolicy::TakeCard(Right, 220);
		const auto KeyIndicator = AmfSettingsPolicy::TakeCard(Right, 90);
		const auto GradientNames = AmfSettingsPolicy::TakeCard(Right, 360);
		const auto MotionBlur = AmfSettingsPolicy::TakeCard(Right, 80);

		const SLayoutRect aCards[] = {
			Aspect,
			Statistics,
			EnhancedWeapons,
			PhysicBalls,
			FreezeLifestyle,
			FlyingNameplates,
			TuneZoneColors,
			MusicPlayer,
			KeyIndicator,
			GradientNames,
			MotionBlur};
		int OverlapCount = 0;
		int TouchingCount = 0;
		for(size_t i = 1; i < std::size(aCards); ++i)
		{
			const float PreviousBottom = aCards[i - 1].y + aCards[i - 1].h;
			if(aCards[i].y < PreviousBottom)
				++OverlapCount;
			if(aCards[i].y == PreviousBottom)
				++TouchingCount;
			EXPECT_GE(aCards[i].y, PreviousBottom + AmfSettingsPolicy::SectionGap);
		}
		EXPECT_EQ(OverlapCount, 0);
		EXPECT_EQ(TouchingCount, 0);
	}
}

TEST(AmfFeaturePort, TuneZonePresetSelectorAnimatesAndSnapsWithSmoothHud)
{
	CSmoothUiSectionAnimation Selector;
	EXPECT_FLOAT_EQ(Selector.Update(false, 0.0f, 180, true), 0.0f);
	EXPECT_FALSE(Selector.IsVisible());

	const float OpeningProgress = Selector.Update(true, 0.09f, 180, true);
	EXPECT_GT(OpeningProgress, 0.0f);
	EXPECT_LT(OpeningProgress, 1.0f);
	EXPECT_TRUE(Selector.IsVisible());
	const float AnimatedHeight = std::round(28.0f * OpeningProgress);
	EXPECT_GT(AnimatedHeight, 0.0f);
	EXPECT_LT(AnimatedHeight, 28.0f);

	const float ClosingProgress = Selector.Update(false, 0.045f, 180, true);
	EXPECT_GT(ClosingProgress, 0.0f);
	EXPECT_LT(ClosingProgress, OpeningProgress);
	EXPECT_TRUE(Selector.IsVisible());
	EXPECT_FLOAT_EQ(Selector.Update(false, 0.016f, 180, false), 0.0f);
	EXPECT_FALSE(Selector.IsVisible());

	EXPECT_FLOAT_EQ(Selector.Update(true, 0.016f, 180, false), 1.0f);
	EXPECT_TRUE(Selector.AcceptsInput());
	EXPECT_FLOAT_EQ(Selector.Update(false, 0.016f, 180, false), 0.0f);
}

TEST(AmfFeaturePort, EveryGeneralAndVisualCardHasPositiveSectionGap)
{
	// Covers variable/animated heights and content taller than the viewport;
	// scroll extent, not viewport clamping, determines the next card position.
	SLayoutRect Column{0, 40, 300, 100};
	float PreviousBottom = Column.y - AmfSettingsPolicy::SectionGap;
	for(float Height : {120.0f, 50.0f, 82.5f, 200.0f, 35.0f})
	{
		const auto Card = AmfSettingsPolicy::TakeCard(Column, Height);
		EXPECT_FLOAT_EQ(Card.y, PreviousBottom + AmfSettingsPolicy::SectionGap);
		EXPECT_GT(Card.y, PreviousBottom);
		PreviousBottom = Card.y + Card.h;
	}
}

TEST(AssetOrganizer, ItemContextPopupOpenRetargetCloseAndReopenLifecycle)
{
	AssetOrganizer::SItemContextPopupState Popup;
	int VisiblePopupCount = 0;
	CUIRect Screen{0.0f, 0.0f, 800.0f, 600.0f};
	CUIRect VisibleRect;
	auto RightClick = [&](int Tab, const char *pAsset, float AnchorX, float AnchorY) {
		const bool CreatePopup = Popup.Retarget(Tab, pAsset, AnchorX, AnchorY);
		if(CreatePopup)
			++VisiblePopupCount;
		VisibleRect = CUi::CalculatePopupMenuRect(Screen, Popup.m_AnchorX, Popup.m_AnchorY, 178.0f, 112.0f);
		EXPECT_TRUE(Popup.m_Visible);
		EXPECT_LE(VisiblePopupCount, 1);
	};

	EXPECT_FALSE(Popup.m_Visible);
	RightClick(AssetOrganizer::ASSET_ENTITIES, "tiles_a.png", 70.0f, 80.0f);
	EXPECT_EQ(VisiblePopupCount, 1);
	EXPECT_EQ(Popup.m_Tab, AssetOrganizer::ASSET_ENTITIES);
	EXPECT_EQ(Popup.m_AssetId, "tiles_a.png");
	const CUIRect PositionA = VisibleRect;

	RightClick(AssetOrganizer::ASSET_ENTITIES, "tiles_a.png", 70.0f, 80.0f);
	EXPECT_EQ(VisiblePopupCount, 1);
	for(int Click = 0; Click < 10; ++Click)
		RightClick(AssetOrganizer::ASSET_ENTITIES, "tiles_a.png", 70.0f, 80.0f);
	EXPECT_EQ(VisiblePopupCount, 1);
	EXPECT_TRUE(Popup.m_Visible);

	RightClick(AssetOrganizer::ASSET_GAME, "texture_b.png", 680.0f, 510.0f);
	EXPECT_EQ(Popup.m_Tab, AssetOrganizer::ASSET_GAME);
	EXPECT_EQ(Popup.m_AssetId, "texture_b.png");
	EXPECT_EQ(VisiblePopupCount, 1);
	const CUIRect PositionB = VisibleRect;
	EXPECT_NE(PositionA.x, PositionB.x);
	EXPECT_NE(PositionA.y, PositionB.y);
	EXPECT_LE(PositionB.x + PositionB.w, Screen.w - 5.0f);
	EXPECT_LE(PositionB.y + PositionB.h, Screen.h - 5.0f);

	// A scrolled card reports its current screen-space mouse anchor, not its
	// pre-scroll content coordinate.
	RightClick(AssetOrganizer::ASSET_GAME, "texture_c.png", 260.0f, 420.0f);
	EXPECT_EQ(Popup.m_AssetId, "texture_c.png");
	EXPECT_NE(VisibleRect.y, PositionB.y);
	const CUIRect PositionC = VisibleRect;

	// Synchronize against the actual UI popup registry after outside-click,
	// selection, Escape or page exit closes the item popup.
	Popup.SyncVisibility(false);
	VisiblePopupCount = 0;
	EXPECT_FALSE(Popup.m_Visible);
	EXPECT_EQ(Popup.m_Tab, -1);
	EXPECT_TRUE(Popup.m_AssetId.empty());
	EXPECT_FLOAT_EQ(Popup.m_AnchorX, 0.0f);
	EXPECT_FLOAT_EQ(Popup.m_AnchorY, 0.0f);
	EXPECT_EQ(VisiblePopupCount, 0);

	RightClick(AssetOrganizer::ASSET_ENTITIES, "tiles_d.png", 400.0f, 200.0f);
	EXPECT_EQ(VisiblePopupCount, 1);
	EXPECT_EQ(Popup.m_AssetId, "tiles_d.png");
	EXPECT_NE(VisibleRect.x, PositionC.x);
	EXPECT_NE(VisibleRect.y, PositionC.y);
}

TEST(MusicPlayerVisualizer, FrameMailboxPublishesCompleteLatestFrames)
{
	using namespace BestClientVisualizer;
	CVisualizerFrameMailbox Mailbox;
	std::atomic<int> Published{0};
	std::atomic<int> Consumed{0};
	constexpr int NUM_FRAMES = 10000;
	std::thread Producer([&] {
		for(int Sequence = 1; Sequence <= NUM_FRAMES; ++Sequence)
		{
			SVisualizerFrame Frame;
			Frame.m_BackendStatus = EVisualizerBackendStatus::LIVE;
			Frame.m_HasRealtimeSignal = true;
			Frame.m_IsPassiveFallback = false;
			Frame.m_SampleRate = Sequence;
			Frame.m_Rms = static_cast<float>(Sequence);
			Frame.m_Peak = static_cast<float>(Sequence);
			Frame.m_aBands.fill(static_cast<float>(Sequence));
			Mailbox.Store(Frame);
			Published.store(Sequence, std::memory_order_release);
			while(Consumed.load(std::memory_order_acquire) < Sequence)
				std::this_thread::yield();
		}
	});

	bool CompleteFramesOnly = true;
	for(int Sequence = 1; Sequence <= NUM_FRAMES; ++Sequence)
	{
		while(Published.load(std::memory_order_acquire) < Sequence)
			std::this_thread::yield();
		const SVisualizerFrame Frame = Mailbox.Load();
		const float Expected = static_cast<float>(Sequence);
		CompleteFramesOnly &= Frame.m_SampleRate == Sequence;
		CompleteFramesOnly &= Frame.m_BackendStatus == EVisualizerBackendStatus::LIVE;
		CompleteFramesOnly &= Frame.m_HasRealtimeSignal && !Frame.m_IsPassiveFallback;
		CompleteFramesOnly &= Frame.m_Rms == Expected && Frame.m_Peak == Expected;
		for(const float Band : Frame.m_aBands)
			CompleteFramesOnly &= Band == Expected;
		Consumed.store(Sequence, std::memory_order_release);
	}
	Producer.join();

	const SVisualizerFrame Latest = Mailbox.Load();
	EXPECT_TRUE(CompleteFramesOnly);
	EXPECT_EQ(Latest.m_SampleRate, NUM_FRAMES);
	EXPECT_FLOAT_EQ(Latest.m_Rms, static_cast<float>(NUM_FRAMES));
}

TEST(AssetPreview, SharedFallbackTextureIsReleasedOnce)
{
	const std::array<int, 6> aTextureIds{17, 17, 0, -1, 29, 17};
	EXPECT_TRUE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, 0));
	EXPECT_FALSE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, 1));
	EXPECT_FALSE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, 2));
	EXPECT_FALSE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, 3));
	EXPECT_TRUE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, 4));
	EXPECT_FALSE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, 5));
	EXPECT_FALSE(AssetPreviewPolicy::IsFirstOwnedTexture(aTextureIds, aTextureIds.size()));
}

TEST(AmfFeaturePort, HookTipPolicyPreservesCurrentDefaultAndAllowsDisablingTipEffects)
{
	EXPECT_EQ(DefaultConfig::AmfHookTip, 1);
	EXPECT_TRUE(AmfHookTipPolicy::IsTipEnabled(DefaultConfig::AmfHookTip));
	EXPECT_TRUE(AmfHookTipPolicy::IsTipEnabled(1));
	EXPECT_FALSE(AmfHookTipPolicy::IsTipEnabled(0));
}

TEST(AmfFeaturePort, ClientIndicatorCatStyleDefaultsToFestiveAndSwitchesWithFallback)
{
	EXPECT_EQ(DefaultConfig::AmfClientIndicatorCatStyle, AmfClientIndicatorPolicy::CAT_STYLE_FESTIVE);
	EXPECT_FALSE(AmfClientIndicatorPolicy::UsesLunarTexture(AmfClientIndicatorPolicy::CAT_STYLE_CLASSIC, true));
	EXPECT_TRUE(AmfClientIndicatorPolicy::UsesLunarTexture(AmfClientIndicatorPolicy::CAT_STYLE_LUNAR, true));
	EXPECT_FALSE(AmfClientIndicatorPolicy::UsesLunarTexture(AmfClientIndicatorPolicy::CAT_STYLE_LUNAR, false));
	EXPECT_FALSE(AmfClientIndicatorPolicy::UsesFestiveTexture(AmfClientIndicatorPolicy::CAT_STYLE_CLASSIC, true));
	EXPECT_FALSE(AmfClientIndicatorPolicy::UsesFestiveTexture(AmfClientIndicatorPolicy::CAT_STYLE_LUNAR, true));
	EXPECT_TRUE(AmfClientIndicatorPolicy::UsesFestiveTexture(AmfClientIndicatorPolicy::CAT_STYLE_FESTIVE, true));
	EXPECT_FALSE(AmfClientIndicatorPolicy::UsesFestiveTexture(AmfClientIndicatorPolicy::CAT_STYLE_FESTIVE, false));
}

TEST(AmfFeaturePort, ClientIndicatorVisibilitySettingsAreIndependentForSelfAndOtherPlayers)
{
	EXPECT_EQ(DefaultConfig::AmfClientIndicatorHideSelf, 0);
	EXPECT_EQ(DefaultConfig::AmfClientIndicatorHideOthers, 0);
	for(const int HideSelf : {0, 1})
	{
		for(const int HideOthers : {0, 1})
		{
			EXPECT_EQ(AmfClientIndicatorPolicy::ShouldShowForRole(true, true, HideSelf, HideOthers), HideSelf == 0);
			EXPECT_EQ(AmfClientIndicatorPolicy::ShouldShowForRole(true, false, HideSelf, HideOthers), HideOthers == 0);
		}
	}
	EXPECT_FALSE(AmfClientIndicatorPolicy::ShouldShowForRole(false, true, 0, 0));
	EXPECT_TRUE(AmfClientIndicatorPolicy::IsLocalClientId(4, 4, 9));
	EXPECT_TRUE(AmfClientIndicatorPolicy::IsLocalClientId(9, 4, 9));
	EXPECT_TRUE(AmfClientIndicatorPolicy::IsLocalClientId(4, 9, 4));
	EXPECT_TRUE(AmfClientIndicatorPolicy::IsLocalClientId(9, 9, 4));
	EXPECT_FALSE(AmfClientIndicatorPolicy::IsLocalClientId(9, 4, -1));
	EXPECT_FALSE(AmfClientIndicatorPolicy::IsLocalClientId(3, 4, 9));
	EXPECT_FALSE(AmfClientIndicatorPolicy::IsLocalClientId(-1, 4, 9));

	int Position = 2;
	int HideSelf = 0;
	EXPECT_TRUE(AmfClientIndicatorPolicy::MigrateLegacyHideSelf(Position, HideSelf));
	EXPECT_EQ(Position, 1);
	EXPECT_EQ(HideSelf, 1);
	EXPECT_FALSE(AmfClientIndicatorPolicy::MigrateLegacyHideSelf(Position, HideSelf));
}

TEST(AmfFeaturePort, ClientIndicatorStylesFitTheSameBoundsWithoutDistortion)
{
	constexpr float ClassicAspect = 327.0f / 287.0f;
	constexpr float LunarAspect = 1238.0f / 1229.0f;
	constexpr float FestiveAspect = 1.0f;
	constexpr float ClassicAlphaAreaPerHeightSquared = 0.7766455541f;
	constexpr float LunarAlphaAreaPerHeightSquared = 0.5638963356f;
	constexpr float FestiveAlphaAreaPerHeightSquared = 0.5710467337f;
	for(const float Scale : {0.5f, 1.0f, 2.0f})
	{
		const auto Classic = AmfClientIndicatorPolicy::FitTextureAspect(14.0f, 9.0f, 327.0f * Scale, 287.0f * Scale, ClassicAspect);
		const auto LunarFitted = AmfClientIndicatorPolicy::FitTextureAspect(14.0f, 9.0f, 327.0f * Scale, 287.0f * Scale, LunarAspect);
		const auto Lunar = AmfClientIndicatorPolicy::ScaleAroundCenter(LunarFitted, AmfClientIndicatorPolicy::LUNAR_VISIBLE_AREA_SCALE);
		const auto FestiveFitted = AmfClientIndicatorPolicy::FitTextureAspect(14.0f, 9.0f, 327.0f * Scale, 287.0f * Scale, FestiveAspect);
		const auto Festive = AmfClientIndicatorPolicy::ScaleAroundCenter(FestiveFitted, AmfClientIndicatorPolicy::FESTIVE_VISIBLE_AREA_SCALE);
		EXPECT_NEAR(Classic.m_Width / Classic.m_Height, ClassicAspect, 0.0001f);
		EXPECT_NEAR(Lunar.m_Width / Lunar.m_Height, LunarAspect, 0.0001f);
		EXPECT_NEAR(Festive.m_Width / Festive.m_Height, FestiveAspect, 0.0001f);
		EXPECT_FLOAT_EQ(Classic.m_X + Classic.m_Width / 2.0f, Lunar.m_X + Lunar.m_Width / 2.0f);
		EXPECT_FLOAT_EQ(Classic.m_Y + Classic.m_Height / 2.0f, Lunar.m_Y + Lunar.m_Height / 2.0f);
		EXPECT_FLOAT_EQ(Classic.m_X + Classic.m_Width / 2.0f, Festive.m_X + Festive.m_Width / 2.0f);
		EXPECT_FLOAT_EQ(Classic.m_Y + Classic.m_Height / 2.0f, Festive.m_Y + Festive.m_Height / 2.0f);
		const float ClassicVisibleArea = ClassicAlphaAreaPerHeightSquared * Classic.m_Height * Classic.m_Height / (Scale * Scale);
		const float LunarVisibleArea = LunarAlphaAreaPerHeightSquared * Lunar.m_Height * Lunar.m_Height / (Scale * Scale);
		const float FestiveVisibleArea = FestiveAlphaAreaPerHeightSquared * Festive.m_Height * Festive.m_Height / (Scale * Scale);
		EXPECT_NEAR(ClassicVisibleArea, LunarVisibleArea, 0.02f);
		EXPECT_NEAR(ClassicVisibleArea, FestiveVisibleArea, 0.02f);
	}
	EXPECT_TRUE(AmfClientIndicatorPolicy::PreviewIconOnLeft(0));
	EXPECT_FALSE(AmfClientIndicatorPolicy::PreviewIconOnLeft(1));
	EXPECT_FALSE(AmfClientIndicatorPolicy::PreviewIconOnLeft(2));
	for(const float NameplateSize : {-50.0f, 0.0f, 50.0f, 100.0f})
	{
		const float FontSize = 18.0f + 20.0f * NameplateSize / 100.0f;
		const float PreviewHeight = AmfClientIndicatorPolicy::NameplateIconHeight(FontSize);
		EXPECT_FLOAT_EQ(PreviewHeight, std::clamp(FontSize * 1.05f, 19.5f, 34.0f));
	}
}

TEST(AmfFeaturePort, TranslateBackendEndpointUsesConfiguredEndpointOnlyWhenRequired)
{
	EXPECT_EQ(
		AmfTranslatePolicy::ResolveEndpoint("localhost:5000/translate", "https://translate.googleapis.com/translate_a/single", false),
		"https://translate.googleapis.com/translate_a/single");
	EXPECT_EQ(
		AmfTranslatePolicy::ResolveEndpoint(" localhost:5000/translate ", "http://localhost:5000/translate", true),
		"http://localhost:5000/translate");
	EXPECT_EQ(
		AmfTranslatePolicy::ResolveEndpoint("", "http://localhost:5000/translate", true),
		"http://localhost:5000/translate");
	EXPECT_EQ(
		AmfTranslatePolicy::ResolveEndpoint(" \t ", "http://localhost:5000/translate", true),
		"http://localhost:5000/translate");
}

TEST(AmfBestClientPort, PngliteCompatibilityUsesOriginalPngFormat)
{
	// 1x1 indexed-color PNG: the loader expands palette pixels to RGB, but
	// pnglite compatibility must describe the input PNG's original color type.
	const std::array<uint8_t, 85> aPalettePng{{
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
		0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x03, 0x00, 0x00, 0x00, 0x28, 0xcb, 0x34,
		0xbb, 0x00, 0x00, 0x00, 0x06, 0x50, 0x4c, 0x54, 0x45, 0xff, 0x00, 0x00, 0x00, 0xff, 0x00, 0xd2,
		0x87, 0xef, 0x71, 0x00, 0x00, 0x00, 0x0a, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60, 0x00,
		0x00, 0x00, 0x02, 0x00, 0x01, 0x48, 0xaf, 0xa4, 0x71, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
		0x44, 0xae, 0x42, 0x60, 0x82,
	}};
	CByteBufferReader PaletteReader(aPalettePng.data(), aPalettePng.size());
	CImageInfo PaletteImage;
	int PaletteIncompatible = 0;
	ASSERT_TRUE(CImageLoader::LoadPng(PaletteReader, "indexed PNG fixture", PaletteImage, PaletteIncompatible));
	EXPECT_EQ(PaletteImage.m_Format, CImageInfo::FORMAT_RGB);
	ASSERT_NE(PaletteImage.m_pData, nullptr);
	EXPECT_EQ(PaletteImage.m_pData[0], 255);
	EXPECT_EQ(PaletteImage.m_pData[1], 0);
	EXPECT_EQ(PaletteImage.m_pData[2], 0);
	EXPECT_NE(PaletteIncompatible & CImageLoader::PNGLITE_COLOR_TYPE, 0);

	// 1x1 1-bit grayscale PNG: the loader expands samples to 8 bits, while the
	// compatibility result must still report the source's unsupported bit depth.
	const std::array<uint8_t, 67> aGray1Png{{
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
		0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x37, 0x6e, 0xf9,
		0x24, 0x00, 0x00, 0x00, 0x0a, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60, 0x00, 0x00, 0x00,
		0x02, 0x00, 0x01, 0x48, 0xaf, 0xa4, 0x71, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
		0x42, 0x60, 0x82,
	}};
	CByteBufferReader Gray1Reader(aGray1Png.data(), aGray1Png.size());
	CImageInfo Gray1Image;
	int Gray1Incompatible = 0;
	ASSERT_TRUE(CImageLoader::LoadPng(Gray1Reader, "1-bit grayscale PNG fixture", Gray1Image, Gray1Incompatible));
	EXPECT_EQ(Gray1Image.m_Format, CImageInfo::FORMAT_R);
	ASSERT_NE(Gray1Image.m_pData, nullptr);
	EXPECT_EQ(Gray1Image.m_pData[0], 0);
	EXPECT_NE(Gray1Incompatible & CImageLoader::PNGLITE_BIT_DEPTH, 0);

	// A baseline 8-bit RGB file remains compatible.
	const std::array<uint8_t, 69> aRgbPng{{
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
		0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
		0xde, 0x00, 0x00, 0x00, 0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x10, 0x50, 0x30, 0x00,
		0x00, 0x00, 0xa4, 0x00, 0x61, 0x34, 0x66, 0x7d, 0x72, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
		0x44, 0xae, 0x42, 0x60, 0x82,
	}};
	CByteBufferReader RgbReader(aRgbPng.data(), aRgbPng.size());
	CImageInfo RgbImage;
	int RgbIncompatible = 0;
	ASSERT_TRUE(CImageLoader::LoadPng(RgbReader, "RGB PNG fixture", RgbImage, RgbIncompatible));
	EXPECT_EQ(RgbImage.m_Format, CImageInfo::FORMAT_RGB);
	ASSERT_NE(RgbImage.m_pData, nullptr);
	EXPECT_EQ(RgbImage.m_pData[0], 0x10);
	EXPECT_EQ(RgbImage.m_pData[1], 0x20);
	EXPECT_EQ(RgbImage.m_pData[2], 0x30);
	EXPECT_EQ(RgbIncompatible, 0);
}

TEST(AmfBestClientPort, PngSaveRowStreamingRoundTripsPixelsAndRejectsTruncation)
{
	CImageInfo Source;
	Source.m_Width = 2;
	Source.m_Height = 2;
	Source.m_Format = CImageInfo::FORMAT_RGBA;
	Source.Allocate();
	const std::array<uint8_t, 16> aPixels{{
		0xff, 0x00, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff,
		0x00, 0x00, 0xff, 0xff, 0x7f, 0x80, 0x81, 0xff,
	}};
	std::copy(aPixels.begin(), aPixels.end(), Source.m_pData);

	CByteBufferWriter Writer;
	ASSERT_TRUE(CImageLoader::SavePng(Writer, Source));
	CByteBufferReader Reader(Writer.Data(), Writer.Size());
	CImageInfo Decoded;
	int PngliteIncompatible = 0;
	ASSERT_TRUE(CImageLoader::LoadPng(Reader, "SavePng round-trip fixture", Decoded, PngliteIncompatible));
	EXPECT_EQ(Decoded.m_Width, Source.m_Width);
	EXPECT_EQ(Decoded.m_Height, Source.m_Height);
	EXPECT_EQ(Decoded.m_Format, Source.m_Format);
	ASSERT_NE(Decoded.m_pData, nullptr);
	EXPECT_TRUE(std::equal(aPixels.begin(), aPixels.end(), Decoded.m_pData));

	// A valid signature with a truncated IHDR/IDAT path must fail cleanly.
	const std::array<uint8_t, 12> aTruncatedPng{{
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
	}};
	CByteBufferReader TruncatedReader(aTruncatedPng.data(), aTruncatedPng.size());
	CImageInfo TruncatedImage;
	int TruncatedIncompatible = 0;
	EXPECT_FALSE(CImageLoader::LoadPng(TruncatedReader, "truncated PNG fixture", TruncatedImage, TruncatedIncompatible));
}


namespace
{
class CDDNet304TestRequest final : public IHttpRequest
{
public:
	CDDNet304TestRequest() : IHttpRequest("https://http-304-test.invalid/") {}
	void Header(const char *) override {}

	void ConfigureFileResponse(const std::filesystem::path &Destination, const std::filesystem::path &Temporary, bool WriteToMemory, int64_t IfModifiedSince)
	{
		const std::string Dest = Destination.string();
		const std::string Tmp = Temporary.string();
		str_copy(m_aDest, "http-304-test.bin", sizeof(m_aDest));
		str_copy(m_aDestAbsolute, Dest.c_str(), sizeof(m_aDestAbsolute));
		str_copy(m_aDestAbsoluteTmp, Tmp.c_str(), sizeof(m_aDestAbsoluteTmp));
		m_WriteToFile = true;
		m_WriteToMemory = WriteToMemory;
		m_StatusCode = 304;
		m_IfModifiedSince = IfModifiedSince;
	}

	void CompleteSuccessfully() { OnCompletionInternal(EHttpState::DONE); }
	void ValidateSuccessfully()
	{
		m_ValidateBeforeOverwrite = true;
		m_State = EHttpState::DONE;
		OnValidation(true);
	}
};

class CDDNet304TemporaryDirectory
{
	std::filesystem::path m_Path;
	bool m_Ready = false;

public:
	CDDNet304TemporaryDirectory()
	{
		const auto Unique = std::chrono::steady_clock::now().time_since_epoch().count();
		m_Path = std::filesystem::temp_directory_path() / ("ddnet_http_304_" + std::to_string(Unique));
		std::error_code Error;
		m_Ready = std::filesystem::create_directories(m_Path, Error) && !Error;
	}
	~CDDNet304TemporaryDirectory()
	{
		std::error_code Error;
		std::filesystem::remove_all(m_Path, Error);
	}
	bool Ready() const { return m_Ready; }
	const std::filesystem::path &Path() const { return m_Path; }
};

bool WriteHttp304TestFile(const std::filesystem::path &Path, const char *pData)
{
	std::ofstream File(Path, std::ios::binary);
	File << pData;
	return File.good();
}
} // namespace

TEST(DDNetHttpUnexpected304, CompletionWithoutConditionalTimestampFailsAndRemovesTemporaryFile)
{
	CDDNet304TemporaryDirectory Temporary;
	ASSERT_TRUE(Temporary.Ready());
	const auto Destination = Temporary.Path() / "download.bin";
	const auto Tmp = Temporary.Path() / "download.bin.tmp";
	ASSERT_TRUE(WriteHttp304TestFile(Tmp, "partial"));

	CDDNet304TestRequest Request;
	Request.ConfigureFileResponse(Destination, Tmp, false, -1);
	Request.CompleteSuccessfully();

	EXPECT_EQ(Request.State(), EHttpState::ERROR);
	EXPECT_FALSE(std::filesystem::exists(Tmp));
	EXPECT_FALSE(std::filesystem::exists(Destination));
}

TEST(DDNetHttpUnexpected304, ValidationWithoutConditionalTimestampFailsAndRemovesTemporaryFile)
{
	CDDNet304TemporaryDirectory Temporary;
	ASSERT_TRUE(Temporary.Ready());
	const auto Destination = Temporary.Path() / "download.bin";
	const auto Tmp = Temporary.Path() / "download.bin.tmp";
	ASSERT_TRUE(WriteHttp304TestFile(Tmp, "partial"));

	CDDNet304TestRequest Request;
	Request.ConfigureFileResponse(Destination, Tmp, false, -1);
	Request.ValidateSuccessfully();

	EXPECT_EQ(Request.State(), EHttpState::ERROR);
	EXPECT_FALSE(std::filesystem::exists(Tmp));
	EXPECT_FALSE(std::filesystem::exists(Destination));
}

TEST(DDNetHttpUnexpected304, ConditionalNotModifiedKeepsAndReturnsCachedFile)
{
	CDDNet304TemporaryDirectory Temporary;
	ASSERT_TRUE(Temporary.Ready());
	const auto Destination = Temporary.Path() / "download.bin";
	const auto Tmp = Temporary.Path() / "download.bin.tmp";
	ASSERT_TRUE(WriteHttp304TestFile(Destination, "cached"));
	ASSERT_TRUE(WriteHttp304TestFile(Tmp, "partial"));

	CDDNet304TestRequest Request;
	Request.ConfigureFileResponse(Destination, Tmp, true, 1700000000);
	Request.CompleteSuccessfully();

	EXPECT_EQ(Request.State(), EHttpState::DONE);
	EXPECT_TRUE(std::filesystem::exists(Destination));
	EXPECT_FALSE(std::filesystem::exists(Tmp));
	unsigned char *pResult = nullptr;
	size_t ResultLength = 0;
	Request.Result(&pResult, &ResultLength);
	ASSERT_NE(pResult, nullptr);
	EXPECT_EQ(std::string(reinterpret_cast<const char *>(pResult), ResultLength), "cached");
}
