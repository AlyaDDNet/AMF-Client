#include "test.h"

#include <engine/config.h>
#include <engine/console.h>
#include <engine/shared/config.h>
#include <game/client/components/hud_layout.h>
#include <game/client/components/amf_indicator_policy.h>
#include <game/client/components/amf_key_indicator_layout.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
	class CTestConfigManager final : public IConfigManager
	{
	public:
		struct SLine
		{
			ConfigDomain m_Domain;
			std::string m_Line;
		};

	private:
		struct SCallback
		{
			SAVECALLBACKFUNC m_pfnCallback;
			void *m_pUserData;
			ConfigDomain m_Domain;
		};

		std::vector<SCallback> m_vCallbacks;

	public:
		std::vector<SLine> m_vLines;

		void Init() override {}
		void Reset(const char *pScriptName) override { (void)pScriptName; }
		void ResetGameSettings() override {}
		void SetReadOnly(const char *pScriptName, bool ReadOnly) override
		{
			(void)pScriptName;
			(void)ReadOnly;
		}
		void SetGameSettingsReadOnly(bool ReadOnly) override { (void)ReadOnly; }
		bool Save() override { return true; }
		bool SaveDomain(ConfigDomain Domain) override
		{
			for(const SCallback &Callback : m_vCallbacks)
			{
				if(Callback.m_Domain == Domain)
					Callback.m_pfnCallback(this, Callback.m_pUserData);
			}
			return true;
		}
		unsigned long long DomainHash(ConfigDomain Domain) const override
		{
			(void)Domain;
			return 0;
		}
		CConfig *Values() override { return &g_Config; }
		void RegisterCallback(SAVECALLBACKFUNC pfnFunc, void *pUserData, ConfigDomain Domain) override
		{
			m_vCallbacks.push_back({pfnFunc, pUserData, Domain});
		}
		void WriteLine(const char *pLine, ConfigDomain Domain) override
		{
			m_vLines.push_back({Domain, pLine});
		}
		void StoreUnknownCommand(const char *pCommand) override { (void)pCommand; }
		void PossibleConfigVariables(const char *pStr, int FlagMask, POSSIBLECFGFUNC pfnCallback, void *pUserData) override
		{
			(void)pStr;
			(void)FlagMask;
			(void)pfnCallback;
			(void)pUserData;
		}
	};

	struct SHudLayoutTestContext
	{
		std::unique_ptr<IConsole> m_pConsole = CreateConsole(CFGFLAG_CLIENT);
		CTestConfigManager m_ConfigManager;

		SHudLayoutTestContext()
		{
			HudLayout::OnConsoleInit(m_pConsole.get(), &m_ConfigManager);
		}

		void Execute(const std::string &Line)
		{
			m_pConsole->ExecuteLine(Line.c_str(), IConsole::CLIENT_ID_UNSPECIFIED);
		}
	};

	SHudLayoutTestContext &HudLayoutTestContext()
	{
		// Keep the console and config callback alive for the test process. HudLayout
		// registers its production callback once, matching the real client lifetime.
		static SHudLayoutTestContext s_Context;
		return s_Context;
	}

	const std::string *FindLayoutLine(const CTestConfigManager &ConfigManager, HudLayout::EModule Module)
	{
		const std::string Prefix = "hud_layout_set " + std::to_string(Module) + " ";
		const auto It = std::find_if(ConfigManager.m_vLines.begin(), ConfigManager.m_vLines.end(), [&](const CTestConfigManager::SLine &Line) {
			return Line.m_Domain == ConfigDomain::AMFHUDLAYOUT && Line.m_Line.compare(0, Prefix.size(), Prefix) == 0;
		});
		return It == ConfigManager.m_vLines.end() ? nullptr : &It->m_Line;
	}

	struct SRestoreHudConfig
	{
		int m_ClShowhudTimer = g_Config.m_ClShowhudTimer;
		int m_ClShowKillMessages = g_Config.m_ClShowKillMessages;
		int m_ClShowFinishMessages = g_Config.m_ClShowFinishMessages;
		int m_ClShowhudSpectatorCount = g_Config.m_ClShowhudSpectatorCount;
		int m_AmfFinishPrediction = g_Config.m_AmfFinishPrediction;
		int m_TcShowFrozenHud = g_Config.m_TcShowFrozenHud;

		~SRestoreHudConfig()
		{
			g_Config.m_ClShowhudTimer = m_ClShowhudTimer;
			g_Config.m_ClShowKillMessages = m_ClShowKillMessages;
			g_Config.m_ClShowFinishMessages = m_ClShowFinishMessages;
			g_Config.m_ClShowhudSpectatorCount = m_ClShowhudSpectatorCount;
			g_Config.m_AmfFinishPrediction = m_AmfFinishPrediction;
			g_Config.m_TcShowFrozenHud = m_TcShowFrozenHud;
		}
	};
} // namespace

TEST(HudLayout, CanonicalDefaultsAndPersistenceRoundTrips)
{
	auto &Context = HudLayoutTestContext();
	SRestoreHudConfig RestoreConfig;

	// An unconfigured layout starts from the source defaults.
	const auto FreshKillfeed = HudLayout::Get(HudLayout::MODULE_KILLFEED, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(FreshKillfeed.m_X, 500.0f);
	EXPECT_FLOAT_EQ(FreshKillfeed.m_Y, 25.0f);
	EXPECT_FALSE(HudLayout::HasPositionOverride(HudLayout::MODULE_KILLFEED));

	const auto PredictionTimeDefault = HudLayout::GetDefault(HudLayout::MODULE_PING, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(PredictionTimeDefault.m_Y, 20.0f);

	// These coordinates were read from the active user's module-18 config row
	// before changing the source default. Position is the only promoted property.
	constexpr float FinishPredictionX = 105.158f;
	constexpr float FinishPredictionY = 0.0f;
	const auto FreshFinishPrediction = HudLayout::Get(HudLayout::MODULE_FINISH_PREDICTION, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(FreshFinishPrediction.m_X, FinishPredictionX);
	EXPECT_FLOAT_EQ(FreshFinishPrediction.m_Y, FinishPredictionY);
	EXPECT_FALSE(HudLayout::HasPositionOverride(HudLayout::MODULE_FINISH_PREDICTION));
	const auto FinishPredictionDefault = HudLayout::GetDefault(HudLayout::MODULE_FINISH_PREDICTION, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(FinishPredictionDefault.m_X, FinishPredictionX);
	EXPECT_FLOAT_EQ(FinishPredictionDefault.m_Y, FinishPredictionY);
	EXPECT_EQ(FinishPredictionDefault.m_Scale, 100);
	EXPECT_EQ(FinishPredictionDefault.m_Mode, HudLayout::POSITION_MODE_TOP_LEFT);
	EXPECT_FALSE(FinishPredictionDefault.m_Enabled);
	EXPECT_TRUE(FinishPredictionDefault.m_BackgroundEnabled);
	EXPECT_EQ(FinishPredictionDefault.m_BackgroundColor, 0x66000000U);
	EXPECT_EQ(FinishPredictionDefault.m_Style, HudLayout::STYLE_CLASSIC);

	// Exercise the production save callback, then reload its emitted console line
	// through the same hud_layout_set command used by the config loader.
	constexpr float TimerX = 177.25f;
	constexpr float TimerY = 41.5f;
	HudLayout::SetPosition(HudLayout::MODULE_GAME_TIMER, TimerX, TimerY, HudLayout::POSITION_MODE_TOP_LEFT);
	Context.m_ConfigManager.m_vLines.clear();
	ASSERT_TRUE(Context.m_ConfigManager.SaveDomain(ConfigDomain::AMFHUDLAYOUT));
	const std::string *pTimerLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_GAME_TIMER);
	ASSERT_NE(pTimerLine, nullptr);
	const std::string TimerLine = *pTimerLine;
	EXPECT_NE(TimerLine.find("hud_layout_set 6 177.250 41.500"), std::string::npos);

	HudLayout::ResetSettings(HudLayout::MODULE_GAME_TIMER);
	Context.Execute(TimerLine);
	const auto ReloadedTimer = HudLayout::Get(HudLayout::MODULE_GAME_TIMER, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ReloadedTimer.m_X, TimerX);
	EXPECT_FLOAT_EQ(ReloadedTimer.m_Y, TimerY);
	EXPECT_TRUE(HudLayout::HasPositionOverride(HudLayout::MODULE_GAME_TIMER));

	// The Reset All action dispatches RESET_KIND_ALL to ResetSettings for every
	// collected module; verify the Game Timer and Killfeed reset targets here.
	HudLayout::SetPosition(HudLayout::MODULE_GAME_TIMER, 12.0f, 34.0f);
	HudLayout::ResetSettings(HudLayout::MODULE_GAME_TIMER);
	const auto TimerDefault = HudLayout::GetDefault(HudLayout::MODULE_GAME_TIMER, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	const auto ResetTimer = HudLayout::Get(HudLayout::MODULE_GAME_TIMER, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ResetTimer.m_X, TimerDefault.m_X);
	EXPECT_FLOAT_EQ(ResetTimer.m_Y, TimerDefault.m_Y);
	EXPECT_FALSE(HudLayout::HasPositionOverride(HudLayout::MODULE_GAME_TIMER));

	HudLayout::SetPosition(HudLayout::MODULE_KILLFEED, 320.0f, 80.0f);
	HudLayout::ResetSettings(HudLayout::MODULE_KILLFEED);
	const auto ResetKillfeed = HudLayout::Get(HudLayout::MODULE_KILLFEED, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ResetKillfeed.m_X, 500.0f);
	EXPECT_FLOAT_EQ(ResetKillfeed.m_Y, 25.0f);
	EXPECT_FALSE(HudLayout::HasPositionOverride(HudLayout::MODULE_KILLFEED));

	// ResetSettings is the operation reached by Reset All for this editor module.
	HudLayout::SetPosition(HudLayout::MODULE_FINISH_PREDICTION, 321.0f, 88.0f);
	HudLayout::ResetSettings(HudLayout::MODULE_FINISH_PREDICTION);
	const auto ResetFinishPrediction = HudLayout::Get(HudLayout::MODULE_FINISH_PREDICTION, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ResetFinishPrediction.m_X, FinishPredictionX);
	EXPECT_FLOAT_EQ(ResetFinishPrediction.m_Y, FinishPredictionY);
	EXPECT_FALSE(HudLayout::HasPositionOverride(HudLayout::MODULE_FINISH_PREDICTION));

	// Loading a pre-existing custom layout must keep its literal coordinates;
	// changing the canonical default does not rewrite it at startup.
	constexpr unsigned HighBitBackgroundColor = 0xF1234567U;
	const std::string ExistingKillfeedLayout = "hud_layout_set 17 420.000 71.000 100 0 0 " + std::to_string(HighBitBackgroundColor) + " 1 0";
	Context.Execute(ExistingKillfeedLayout);
	const auto ExistingKillfeed = HudLayout::Get(HudLayout::MODULE_KILLFEED, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ExistingKillfeed.m_X, 420.0f);
	EXPECT_FLOAT_EQ(ExistingKillfeed.m_Y, 71.0f);
	EXPECT_EQ(ExistingKillfeed.m_BackgroundColor, HighBitBackgroundColor);
	EXPECT_TRUE(HudLayout::HasPositionOverride(HudLayout::MODULE_KILLFEED));
	Context.m_ConfigManager.m_vLines.clear();
	ASSERT_TRUE(Context.m_ConfigManager.SaveDomain(ConfigDomain::AMFHUDLAYOUT));
	const std::string *pExistingKillfeedLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_KILLFEED);
	ASSERT_NE(pExistingKillfeedLine, nullptr);
	EXPECT_NE(pExistingKillfeedLine->find("hud_layout_set 17 420.000 71.000"), std::string::npos);
	const std::string SavedKillfeedLine = *pExistingKillfeedLine;
	EXPECT_NE(SavedKillfeedLine.find(std::to_string(HighBitBackgroundColor)), std::string::npos);
	HudLayout::ResetSettings(HudLayout::MODULE_KILLFEED);
	Context.Execute(SavedKillfeedLine);
	const auto ReloadedKillfeed = HudLayout::Get(HudLayout::MODULE_KILLFEED, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_EQ(ReloadedKillfeed.m_BackgroundColor, HighBitBackgroundColor);

	// A previously saved source-default row is also kept verbatim on ordinary
	// load/save; adopting a new default is not a startup migration.
	HudLayout::ResetSettings(HudLayout::MODULE_KILLFEED);
	Context.Execute("hud_layout_set 17 490.000 5.000 100 0 0 1711276032 1 0");
	const auto LegacyKillfeed = HudLayout::Get(HudLayout::MODULE_KILLFEED, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(LegacyKillfeed.m_X, 490.0f);
	EXPECT_FLOAT_EQ(LegacyKillfeed.m_Y, 5.0f);
	Context.m_ConfigManager.m_vLines.clear();
	ASSERT_TRUE(Context.m_ConfigManager.SaveDomain(ConfigDomain::AMFHUDLAYOUT));
	const std::string *pLegacyKillfeedLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_KILLFEED);
	ASSERT_NE(pLegacyKillfeedLine, nullptr);
	EXPECT_NE(pLegacyKillfeedLine->find("hud_layout_set 17 490.000 5.000"), std::string::npos);

	// A separately saved Finish Prediction override remains literal on load/save.
	const std::string ExistingFinishPredictionLayout = "hud_layout_set 18 321.000 88.000 100 0 1 1711276032 0 0";
	Context.Execute(ExistingFinishPredictionLayout);
	const auto ExistingFinishPrediction = HudLayout::Get(HudLayout::MODULE_FINISH_PREDICTION, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ExistingFinishPrediction.m_X, 321.0f);
	EXPECT_FLOAT_EQ(ExistingFinishPrediction.m_Y, 88.0f);
	EXPECT_TRUE(HudLayout::HasPositionOverride(HudLayout::MODULE_FINISH_PREDICTION));
	Context.m_ConfigManager.m_vLines.clear();
	ASSERT_TRUE(Context.m_ConfigManager.SaveDomain(ConfigDomain::AMFHUDLAYOUT));
	const std::string *pExistingFinishPredictionLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_FINISH_PREDICTION);
	ASSERT_NE(pExistingFinishPredictionLine, nullptr);
	EXPECT_NE(pExistingFinishPredictionLine->find("hud_layout_set 18 321.000 88.000"), std::string::npos);

	HudLayout::ResetSettings(HudLayout::MODULE_GAME_TIMER);
	HudLayout::ResetSettings(HudLayout::MODULE_KILLFEED);
	HudLayout::ResetSettings(HudLayout::MODULE_FINISH_PREDICTION);
}

TEST(HudLayout, FreezeTypesAndSpectatorIndicatorUseEditablePersistentModules)
{
	auto &Context = HudLayoutTestContext();
	SRestoreHudConfig RestoreConfig;

	const float TeeSize = g_Config.m_TcFrozenHudTeeSize;
	const auto FreezeTypes43 = HudLayout::Get(HudLayout::MODULE_FREEZE_TYPES, 400.0f, 300.0f);
	EXPECT_NEAR(FreezeTypes43.m_X, 200.0f + 38.0f * (400.0f / 300.0f) / 1.78f - TeeSize * 0.5f, 0.001f);
	const auto FreezeTypes169 = HudLayout::Get(HudLayout::MODULE_FREEZE_TYPES, 533.333f, 300.0f);
	EXPECT_NEAR(FreezeTypes169.m_X, 533.333f * 0.5f + 38.0f * (533.333f / 300.0f) / 1.78f - TeeSize * 0.5f, 0.001f);
	EXPECT_TRUE(HudLayout::IsEditableModule(HudLayout::MODULE_FREEZE_TYPES));
	EXPECT_TRUE(HudLayout::IsEditableModule(HudLayout::MODULE_SPECTATOR_COUNT));
	EXPECT_STREQ(HudLayout::Name(HudLayout::MODULE_FREEZE_TYPES), "Display Freeze Types");
	EXPECT_STREQ(HudLayout::Name(HudLayout::MODULE_SPECTATOR_COUNT), "Spectator Indicator");
	const auto SpectatorDefault = HudLayout::GetDefault(HudLayout::MODULE_SPECTATOR_COUNT, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(SpectatorDefault.m_X, 479.414f);
	EXPECT_FLOAT_EQ(SpectatorDefault.m_Y, 178.723f);
	EXPECT_EQ(SpectatorDefault.m_Mode, HudLayout::POSITION_MODE_TOP_LEFT);
	const auto MusicPlayerDefault = HudLayout::GetDefault(HudLayout::MODULE_MUSIC_PLAYER, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(MusicPlayerDefault.m_X, 250.0f);
	EXPECT_FLOAT_EQ(MusicPlayerDefault.m_Y, 30.550f);
	EXPECT_EQ(MusicPlayerDefault.m_Mode, HudLayout::POSITION_MODE_CENTER);
	Context.Execute("hud_layout_set 11 201.125 32.500 100 0 0 509191019 1 0");
	const auto ExistingMusicPlayer = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ExistingMusicPlayer.m_X, 201.125f);
	EXPECT_FLOAT_EQ(ExistingMusicPlayer.m_Y, 32.500f);
	EXPECT_TRUE(HudLayout::HasPositionOverride(HudLayout::MODULE_MUSIC_PLAYER));
	const auto SpectatorDefault43 = HudLayout::GetDefault(HudLayout::MODULE_SPECTATOR_COUNT, 400.0f, 300.0f);
	EXPECT_NEAR(SpectatorDefault43.m_X, 479.414f * 0.8f, 0.001f);
	const auto SpectatorDefault169 = HudLayout::GetDefault(HudLayout::MODULE_SPECTATOR_COUNT, 533.333f, 300.0f);
	EXPECT_NEAR(SpectatorDefault169.m_X, 479.414f * (533.333f / HudLayout::CANVAS_WIDTH), 0.001f);

	HudLayout::SetPosition(HudLayout::MODULE_FREEZE_TYPES, 74.0f, 28.0f);
	HudLayout::SetScale(HudLayout::MODULE_FREEZE_TYPES, 135);
	HudLayout::SetEnabled(HudLayout::MODULE_FREEZE_TYPES, false);
	EXPECT_EQ(g_Config.m_TcShowFrozenHud, 0);
	HudLayout::SetEnabled(HudLayout::MODULE_FREEZE_TYPES, true);
	EXPECT_EQ(g_Config.m_TcShowFrozenHud, 1);
	const auto MovedFreezeTypes = HudLayout::Get(HudLayout::MODULE_FREEZE_TYPES, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(MovedFreezeTypes.m_X, 74.0f);
	EXPECT_FLOAT_EQ(MovedFreezeTypes.m_Y, 28.0f);
	EXPECT_EQ(MovedFreezeTypes.m_Scale, 135);

	HudLayout::SetPosition(HudLayout::MODULE_SPECTATOR_COUNT, 321.0f, 211.0f);
	HudLayout::SetScale(HudLayout::MODULE_SPECTATOR_COUNT, 120);
	HudLayout::SetEnabled(HudLayout::MODULE_SPECTATOR_COUNT, false);
	EXPECT_EQ(g_Config.m_ClShowhudSpectatorCount, 0);
	HudLayout::SetEnabled(HudLayout::MODULE_SPECTATOR_COUNT, true);
	EXPECT_EQ(g_Config.m_ClShowhudSpectatorCount, 1);

	Context.m_ConfigManager.m_vLines.clear();
	ASSERT_TRUE(Context.m_ConfigManager.SaveDomain(ConfigDomain::AMFHUDLAYOUT));
	const std::string *pFreezeTypesLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_FREEZE_TYPES);
	ASSERT_NE(pFreezeTypesLine, nullptr);
	EXPECT_NE(pFreezeTypesLine->find("hud_layout_set 23 74.000 28.000 135"), std::string::npos);
	const std::string FreezeTypesLine = *pFreezeTypesLine;
	const std::string *pSpectatorLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_SPECTATOR_COUNT);
	ASSERT_NE(pSpectatorLine, nullptr);
	EXPECT_NE(pSpectatorLine->find("hud_layout_set 9 321.000 211.000 120"), std::string::npos);
	const std::string SpectatorLine = *pSpectatorLine;

	HudLayout::ResetSettings(HudLayout::MODULE_FREEZE_TYPES);
	HudLayout::ResetSettings(HudLayout::MODULE_SPECTATOR_COUNT);
	const auto ResetSpectator = HudLayout::Get(HudLayout::MODULE_SPECTATOR_COUNT, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ResetSpectator.m_X, 479.414f);
	EXPECT_FLOAT_EQ(ResetSpectator.m_Y, 178.723f);
	EXPECT_FALSE(HudLayout::HasPositionOverride(HudLayout::MODULE_SPECTATOR_COUNT));
	HudLayout::SetPosition(HudLayout::MODULE_MUSIC_PLAYER, 123.0f, 99.0f);
	HudLayout::ResetPosition(HudLayout::MODULE_MUSIC_PLAYER);
	const auto ResetMusicPlayer = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ResetMusicPlayer.m_X, 250.0f);
	EXPECT_FLOAT_EQ(ResetMusicPlayer.m_Y, 30.550f);
	EXPECT_EQ(ResetMusicPlayer.m_Mode, HudLayout::POSITION_MODE_CENTER);
	HudLayout::SetPosition(HudLayout::MODULE_MUSIC_PLAYER, 245.125f, 88.5f, HudLayout::POSITION_MODE_CENTER);
	HudLayout::SetScale(HudLayout::MODULE_MUSIC_PLAYER, 150);
	Context.m_ConfigManager.m_vLines.clear();
	ASSERT_TRUE(Context.m_ConfigManager.SaveDomain(ConfigDomain::AMFHUDLAYOUT));
	const std::string *pMusicLine = FindLayoutLine(Context.m_ConfigManager, HudLayout::MODULE_MUSIC_PLAYER);
	ASSERT_NE(pMusicLine, nullptr);
	const std::string MusicLine = *pMusicLine;
	EXPECT_NE(MusicLine.find("hud_layout_set 11 245.125 88.500 150 2"), std::string::npos);
	HudLayout::ResetSettings(HudLayout::MODULE_MUSIC_PLAYER);
	Context.Execute(MusicLine);
	const auto ReloadedMusic = HudLayout::Get(HudLayout::MODULE_MUSIC_PLAYER, 400.0f, HudLayout::CANVAS_HEIGHT);
	EXPECT_NEAR(ReloadedMusic.m_X, 245.125f * 400.0f / HudLayout::CANVAS_WIDTH, 0.001f);
	EXPECT_FLOAT_EQ(ReloadedMusic.m_Y, 88.5f);
	EXPECT_EQ(ReloadedMusic.m_Mode, HudLayout::POSITION_MODE_CENTER);
	EXPECT_EQ(ReloadedMusic.m_Scale, 150);
	HudLayout::ResetSettings(HudLayout::MODULE_MUSIC_PLAYER);
	Context.Execute(FreezeTypesLine);
	Context.Execute(SpectatorLine);
	const auto ReloadedFreezeTypes = HudLayout::Get(HudLayout::MODULE_FREEZE_TYPES, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ReloadedFreezeTypes.m_X, 74.0f);
	EXPECT_FLOAT_EQ(ReloadedFreezeTypes.m_Y, 28.0f);
	EXPECT_EQ(ReloadedFreezeTypes.m_Scale, 135);
	EXPECT_TRUE(HudLayout::IsEnabled(HudLayout::MODULE_FREEZE_TYPES));
	const auto ReloadedSpectator = HudLayout::Get(HudLayout::MODULE_SPECTATOR_COUNT, HudLayout::CANVAS_WIDTH, HudLayout::CANVAS_HEIGHT);
	EXPECT_FLOAT_EQ(ReloadedSpectator.m_X, 321.0f);
	EXPECT_FLOAT_EQ(ReloadedSpectator.m_Y, 211.0f);
	EXPECT_EQ(ReloadedSpectator.m_Scale, 120);
	EXPECT_TRUE(HudLayout::IsEnabled(HudLayout::MODULE_SPECTATOR_COUNT));
	HudLayout::ResetSettings(HudLayout::MODULE_FREEZE_TYPES);
	HudLayout::ResetSettings(HudLayout::MODULE_SPECTATOR_COUNT);
}

TEST(AmfIndicatorPolicy, SwitchesBetweenLocalPlayersAndFreeView)
{
	using namespace AmfIndicatorPolicy;
	constexpr int MAX = 64;
	EXPECT_EQ(ResolveTarget(false, true, true, 7, -1, 3, MAX), LOCAL);
	EXPECT_EQ(ResolveTarget(false, false, true, 7, -1, 3, MAX), 7);
	EXPECT_EQ(ResolveTarget(false, false, true, 12, -1, 3, MAX), 12);
	EXPECT_EQ(ResolveTarget(false, false, true, -1, -1, 3, MAX), NONE);
	EXPECT_EQ(ResolveTarget(false, false, true, MAX, -1, 3, MAX), NONE);
	EXPECT_EQ(ResolveTarget(false, true, true, 12, -1, 3, MAX), LOCAL);
	EXPECT_EQ(ResolveTarget(false, false, false, -1, -1, -1, MAX), NONE);
}

TEST(AmfIndicatorPolicy, DemoUsesOnlyValidRecordedPlayers)
{
	using namespace AmfIndicatorPolicy;
	EXPECT_EQ(ResolveTarget(true, true, true, 5, 9, 3, 64), 9);
	EXPECT_EQ(ResolveTarget(true, false, false, -1, -1, 3, 64), 3);
	EXPECT_EQ(ResolveTarget(true, false, true, -1, -1, 3, 64), NONE);
	EXPECT_EQ(ResolveTarget(true, false, false, -1, 64, -1, 64), NONE);
}

TEST(AmfKeyIndicatorLayout, FitsEveryVisibilityCombination)
{
	using namespace AmfKeyIndicatorLayout;
	constexpr float Key = 21.0f;
	constexpr float Gap = 1.12f;
	const auto Default = Calculate(true, true, true, true, Key, Gap);
	EXPECT_FLOAT_EQ(Default.m_Width, 3 * Key + 2 * Gap);
	EXPECT_FLOAT_EQ(Default.m_Height, 4 * Key + 3 * Gap);
	const auto ADOnly = Calculate(true, false, false, false, Key, Gap);
	EXPECT_FLOAT_EQ(ADOnly.m_Width, 2 * Key + Gap);
	EXPECT_FLOAT_EQ(ADOnly.m_Height, Key);
	EXPECT_TRUE(ADOnly.m_aCells[A].m_Visible);
	EXPECT_TRUE(ADOnly.m_aCells[D].m_Visible);
	EXPECT_FALSE(ADOnly.m_aCells[W].m_Visible);
	for(int Mask = 0; Mask < 16; ++Mask)
	{
		const auto Layout = Calculate(Mask & 1, Mask & 2, Mask & 4, Mask & 8, Key, Gap);
		for(const auto &Cell : Layout.m_aCells)
		{
			if(!Cell.m_Visible)
				continue;
			EXPECT_GE(Cell.m_X, 0.0f);
			EXPECT_GE(Cell.m_Y, 0.0f);
			EXPECT_LE(Cell.m_X + Cell.m_Width, Layout.m_Width + 0.001f);
			EXPECT_LE(Cell.m_Y + Key, Layout.m_Height + 0.001f);
		}
	}
}
