#include <game/client/components/tclient/inputs.h>
#include <game/client/components/tclient/cloud_input.h>
#include <game/client/components/tclient/amf_features/ui_theme/animation_speed.h>
#include <game/client/components/menus_settings_controls.h>
#include <game/client/components/controls.h>
#include <game/client/lineinput.h>
#include <engine/shared/config.h>

#include <algorithm>
#include <initializer_list>

#include "test.h"

namespace
{
	TEST(BindSlotOrdering, ModifierMaskTakesPrecedenceOverKey)
	{
		const CBindSlotUiElement CtrlZ{CBindSlot(KEY_Z, 1 << KeyModifier::CTRL)};
		const CBindSlotUiElement ShiftA{CBindSlot(KEY_A, 1 << KeyModifier::SHIFT)};

		EXPECT_TRUE(CtrlZ < ShiftA);
		EXPECT_FALSE(ShiftA < CtrlZ);
	}

	TEST(AmfInputCounter, NormalizesNonzeroConsoleValuesLikeLatestBestClient)
	{
		EXPECT_TRUE(AmfInputCounterPolicy::ShouldAdvanceCounter(0, 2));
		EXPECT_FALSE(AmfInputCounterPolicy::ShouldAdvanceCounter(1, 2));
		EXPECT_TRUE(AmfInputCounterPolicy::ShouldAdvanceCounter(1, 0));
		EXPECT_FALSE(AmfInputCounterPolicy::ShouldAdvanceCounter(0, 0));
		EXPECT_TRUE(AmfInputCounterPolicy::ShouldAdvanceCounter(0, -1));
		EXPECT_FALSE(AmfInputCounterPolicy::ShouldAdvanceCounter(1, -1));
	}

	TEST(LineInputPriority, UiCleanupPreservesChatAndConsoleInputs)
	{
		EXPECT_TRUE(CLineInput::UiMayDeactivateInput(EInputPriority::NONE));
		EXPECT_TRUE(CLineInput::UiMayDeactivateInput(EInputPriority::UI));
		EXPECT_FALSE(CLineInput::UiMayDeactivateInput(EInputPriority::CHAT));
		EXPECT_FALSE(CLineInput::UiMayDeactivateInput(EInputPriority::CONSOLE));
	}

	struct CInputConfigBackup
	{
		int m_InputMode = g_Config.m_AmfInputMode;
		int m_MeowAmount = g_Config.m_AmfMeowInputAmount;
		int m_MeowOthers = g_Config.m_AmfMeowInputOthers;
		int m_FastAmount = g_Config.m_AmfFastInputAmount;
		int m_BestAmount = g_Config.m_AmfBestInputAmount;
		int m_BestSmoothing = g_Config.m_AmfBestInputSmoothing;
		int m_BestLatencyComp = g_Config.m_AmfBestInputLatencyComp;
		int m_BestInterpolation = g_Config.m_AmfBestInputInterpolation;
		int m_SaikoAmount = g_Config.m_AmfSaikoInputAmount;
		int m_SaikoPlusAmount = g_Config.m_AmfSaikoPlusInputAmount;
		int m_DeltaAmount = g_Config.m_AmfDeltaInputAmount;
		int m_FAmount = g_Config.m_AmfFInputAmount;
		int m_CloudAmount = g_Config.m_AmfCloudInputAmount;
		int m_SalatikOffset = g_Config.m_AmfSalatikInputOffset;
		int m_SalatikSmoothing = g_Config.m_AmfSalatikInputSmoothing;
		int m_SalatikLatencyComp = g_Config.m_AmfSalatikInputLatencyComp;
		int m_SalatikInterpolation = g_Config.m_AmfSalatikInputInterpolation;
		int m_SalatikOthers = g_Config.m_AmfSalatikInputOthers;

		~CInputConfigBackup()
		{
			g_Config.m_AmfInputMode = m_InputMode;
			g_Config.m_AmfMeowInputAmount = m_MeowAmount;
			g_Config.m_AmfMeowInputOthers = m_MeowOthers;
			g_Config.m_AmfFastInputAmount = m_FastAmount;
			g_Config.m_AmfBestInputAmount = m_BestAmount;
			g_Config.m_AmfBestInputSmoothing = m_BestSmoothing;
			g_Config.m_AmfBestInputLatencyComp = m_BestLatencyComp;
			g_Config.m_AmfBestInputInterpolation = m_BestInterpolation;
			g_Config.m_AmfSaikoInputAmount = m_SaikoAmount;
			g_Config.m_AmfSaikoPlusInputAmount = m_SaikoPlusAmount;
			g_Config.m_AmfDeltaInputAmount = m_DeltaAmount;
			g_Config.m_AmfFInputAmount = m_FAmount;
			g_Config.m_AmfCloudInputAmount = m_CloudAmount;
			g_Config.m_AmfSalatikInputOffset = m_SalatikOffset;
			g_Config.m_AmfSalatikInputSmoothing = m_SalatikSmoothing;
			g_Config.m_AmfSalatikInputLatencyComp = m_SalatikLatencyComp;
			g_Config.m_AmfSalatikInputInterpolation = m_SalatikInterpolation;
			g_Config.m_AmfSalatikInputOthers = m_SalatikOthers;
		}
	};
}

TEST(AmfInputAlgorithms, MeowOthersUsesFixedOneTickHorizon)
{
	CInputConfigBackup Backup;
	g_Config.m_AmfInputMode = AMF_INPUTS_MEOW;
	g_Config.m_AmfMeowInputAmount = 581;
	g_Config.m_AmfMeowInputOthers = 1;
	const float Offset = TClientInputs::EffectiveOffsetTicks();
	EXPECT_FLOAT_EQ(Offset, 5.81f);
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(Offset), 1);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(Offset, false), 1.0f);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(Offset, true), 5.81f);
	for(const float Amount : {0.01f, 0.75f, 1.0f, 5.81f})
		EXPECT_EQ(TClientInputs::MeowOthersPredictionTicks(Amount, true), 1);

	int RemoteTick = 10;
	float RemoteIntra = 0.25f;
	TClientInputs::ApplyOffset(TClientInputs::OffsetTicksForClient(Offset, false), RemoteTick, RemoteIntra);
	EXPECT_EQ(RemoteTick, 11);
	EXPECT_FLOAT_EQ(RemoteIntra, 0.25f);

	g_Config.m_AmfMeowInputOthers = 0;
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(Offset), 0);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(Offset, false), 0.0f);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(Offset, true), 5.81f);

	// Other modes keep their prior full-offset horizon and application.
	g_Config.m_AmfInputMode = AMF_INPUTS_BEST;
	g_Config.m_AmfBestInputAmount = 581;
	const float BestOffset = TClientInputs::EffectiveOffsetTicks();
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(BestOffset), 6);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(BestOffset, false), BestOffset);
}

TEST(AmfInputAlgorithms, CloudInputPreservesResolvedSnapTapDirection)
{
	EXPECT_EQ(TClientInputs::CloudMovementDirection(false, false, 0), 0);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(true, false, -1), -1);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(false, true, 1), 1);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(true, true, -1), -1);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(true, true, 1), 1);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(true, true, 2), 1);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(true, true, -2), -1);
	EXPECT_EQ(TClientInputs::CloudMovementDirection(false, false, 1), 0);
}

TEST(AmfInputAlgorithms, CloudInputOffsetPreservesSubtickPrecisionAtLargeTicks)
{
	CCloudInputOthersState CloudInputState;
	int Tick = 20'000'001;
	float Intra = 0.25f;
	ASSERT_TRUE(CloudInputState.ApplyOffset(true, false, 0.5f, 0.0f, Tick, Intra));
	EXPECT_EQ(Tick, 20'000'001);
	EXPECT_FLOAT_EQ(Intra, 0.75f);

	Tick = 20'000'001;
	Intra = 0.75f;
	ASSERT_TRUE(CloudInputState.ApplyOffset(true, false, 3.5f, 0.0f, Tick, Intra));
	EXPECT_EQ(Tick, 20'000'005);
	EXPECT_FLOAT_EQ(Intra, 0.25f);
}

TEST(AmfInputAlgorithms, CloudOthersUsesPredictedAimOnlyWithActiveOthersPrediction)
{
	EXPECT_FALSE(CloudInputPolicy::UsePreInputAimAngles(false, false));
	EXPECT_FALSE(CloudInputPolicy::UsePreInputAimAngles(false, true));
	EXPECT_FALSE(CloudInputPolicy::UsePreInputAimAngles(true, false));
	EXPECT_TRUE(CloudInputPolicy::UsePreInputAimAngles(true, true));
}

TEST(AmfUiThemeAnimation, PerElementSpeedInheritsGlobalAndClampsOverrides)
{
	EXPECT_EQ(AmfUiTheme::ResolveAnimateSpeed(-1, 35), 35);
	EXPECT_EQ(AmfUiTheme::ResolveAnimateSpeed(0, 35), 0);
	EXPECT_EQ(AmfUiTheme::ResolveAnimateSpeed(72, 35), 72);
	EXPECT_EQ(AmfUiTheme::ResolveAnimateSpeed(120, 35), 100);
	EXPECT_EQ(AmfUiTheme::ResolveAnimateSpeed(-2, -5), 0);
}

TEST(AmfInputAlgorithms, SalatikOffsetMatchesSourceFormulaAndClampsSettings)
{
	EXPECT_FLOAT_EQ(TClientInputs::SalatikOffsetTicks(100, 0, 0), 1.0f);
	EXPECT_NEAR(TClientInputs::SalatikOffsetTicks(581, 64, 36), 5.373088f, 0.00001f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikOffsetTicks(1000, 100, 50), 7.5f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikOffsetTicks(-5, 20, 20), 0.0f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikOffsetTicks(1200, 150, 80), 7.5f);
}

TEST(AmfInputAlgorithms, HookLinkedOtherPredictionOnlyOverridesImprovedAntiping)
{
	EXPECT_TRUE(TClientInputs::UseHookLinkedOtherPrediction(true, true, false, false));
	EXPECT_FALSE(TClientInputs::UseHookLinkedOtherPrediction(false, true, false, false));
	EXPECT_FALSE(TClientInputs::UseHookLinkedOtherPrediction(true, false, false, false));
	EXPECT_FALSE(TClientInputs::UseHookLinkedOtherPrediction(true, true, true, true));
	EXPECT_TRUE(TClientInputs::UseHookLinkedOtherPrediction(true, true, true, false));
}

TEST(AmfInputAlgorithms, AntiPingPositionHistoryOnlyAdvancesOnNewPredictedTick)
{
	vec2 LastPos(10.0f, 20.0f);
	EXPECT_FALSE(TClientInputs::UpdateAntiPingPositionHistory(false, vec2(30.0f, 40.0f), LastPos));
	EXPECT_EQ(LastPos, vec2(10.0f, 20.0f));

	EXPECT_TRUE(TClientInputs::UpdateAntiPingPositionHistory(true, vec2(30.0f, 40.0f), LastPos));
	EXPECT_EQ(LastPos, vec2(30.0f, 40.0f));

	// A repeated OnPredict pass in the same tick must preserve the last real tick's position.
	EXPECT_FALSE(TClientInputs::UpdateAntiPingPositionHistory(false, vec2(50.0f, 60.0f), LastPos));
	EXPECT_EQ(LastPos, vec2(30.0f, 40.0f));
}

TEST(AmfInputAlgorithms, SalatikInterpolationMatchesThreeModes)
{
	EXPECT_FLOAT_EQ(TClientInputs::SalatikInterpolationAmount(0.25f, 500.0f, 1), 0.25f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikInterpolationAmount(0.25f, 500.0f, 2), 0.15625f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikInterpolationAmount(0.25f, 500.0f, 3), 0.203125f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikInterpolationAmount(-1.0f, 500.0f, 2), 0.0f);
	EXPECT_FLOAT_EQ(TClientInputs::SalatikInterpolationAmount(2.0f, 500.0f, 2), 1.0f);
}

TEST(AmfInputAlgorithms, SalatikModeRoutesSavedSettingsWithoutAffectingOtherModes)
{
	CInputConfigBackup Backup;
	g_Config.m_AmfInputMode = AMF_INPUTS_SALATIK;
	g_Config.m_AmfSalatikInputOffset = 581;
	g_Config.m_AmfSalatikInputSmoothing = 64;
	g_Config.m_AmfSalatikInputLatencyComp = 36;
	g_Config.m_AmfSalatikInputInterpolation = 3;
	g_Config.m_AmfSalatikInputOthers = 1;
	const float SalatikOffset = TClientInputs::EffectiveOffsetTicks();
	EXPECT_NEAR(SalatikOffset, 5.373088f, 0.00001f);
	EXPECT_EQ(TClientInputs::PredictionTicks(SalatikOffset), 6);
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(SalatikOffset), 6);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(SalatikOffset, false), SalatikOffset);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(SalatikOffset, true), SalatikOffset);
	EXPECT_FLOAT_EQ(TClientInputs::BestInterpolationAmount(0.25f, 500.0f, true), 0.203125f);

	g_Config.m_AmfSalatikInputOthers = 0;
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(SalatikOffset), 0);
	EXPECT_FLOAT_EQ(TClientInputs::OffsetTicksForClient(SalatikOffset, false), 0.0f);
	EXPECT_FALSE(TClientInputs::AnyOthers());

	g_Config.m_AmfInputMode = AMF_INPUTS_BEST;
	g_Config.m_AmfBestInputAmount = 100;
	g_Config.m_AmfBestInputInterpolation = 2;
	EXPECT_FLOAT_EQ(TClientInputs::BestInterpolationAmount(0.25f, 500.0f, true), 0.15625f);
}

TEST(AmfInputAlgorithms, ExistingModesRetainTheirInputOffsets)
{
	CInputConfigBackup Backup;
	g_Config.m_AmfFastInputAmount = 20;
	g_Config.m_AmfBestInputAmount = 100;
	g_Config.m_AmfBestInputSmoothing = 0;
	g_Config.m_AmfBestInputLatencyComp = 0;
	g_Config.m_AmfSaikoInputAmount = 100;
	g_Config.m_AmfSaikoPlusInputAmount = 100;
	g_Config.m_AmfDeltaInputAmount = 100;
	g_Config.m_AmfFInputAmount = 1000;
	g_Config.m_AmfCloudInputAmount = 100;
	g_Config.m_AmfMeowInputAmount = 100;
	const int Modes[] = {
		AMF_INPUTS_FAST, AMF_INPUTS_BEST, AMF_INPUTS_SAIKO, AMF_INPUTS_SAIKO_PLUS,
		AMF_INPUTS_DELTA, AMF_INPUTS_F, AMF_INPUTS_MEOW};
	for(const int Mode : Modes)
	{
		g_Config.m_AmfInputMode = Mode;
		EXPECT_FLOAT_EQ(TClientInputs::EffectiveOffsetTicks(), 1.0f) << "mode=" << Mode;
	}
	g_Config.m_AmfInputMode = AMF_INPUTS_OFF;
	EXPECT_FLOAT_EQ(TClientInputs::EffectiveOffsetTicks(), 0.0f);
	g_Config.m_AmfInputMode = AMF_INPUTS_CLOUD;
	EXPECT_FLOAT_EQ(TClientInputs::EffectiveOffsetTicks(), 0.0f);
}

TEST(AmfInputAlgorithms, SaikoPlusKeepsLegacyAdditionalLocalPredictionTick)
{
	CInputConfigBackup Backup;
	g_Config.m_AmfSaikoPlusInputAmount = 100;
	g_Config.m_AmfInputMode = AMF_INPUTS_SAIKO_PLUS;
	const float SaikoPlusOffset = TClientInputs::EffectiveOffsetTicks();
	EXPECT_FLOAT_EQ(SaikoPlusOffset, 1.0f);
	EXPECT_EQ(TClientInputs::PredictionTicks(SaikoPlusOffset), 2);
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(SaikoPlusOffset), 1);

	g_Config.m_AmfSaikoPlusInputAmount = 0;
	EXPECT_FLOAT_EQ(TClientInputs::EffectiveOffsetTicks(), 0.0f);
	EXPECT_EQ(TClientInputs::PredictionTicks(0.0f), 0);

	g_Config.m_AmfSaikoInputAmount = 100;
	g_Config.m_AmfInputMode = AMF_INPUTS_SAIKO;
	const float SaikoOffset = TClientInputs::EffectiveOffsetTicks();
	EXPECT_FLOAT_EQ(SaikoOffset, 1.0f);
	EXPECT_EQ(TClientInputs::PredictionTicks(SaikoOffset), 1);
	EXPECT_EQ(TClientInputs::PredictionTicksOthers(SaikoOffset), 1);
}
TEST(AmfInputAlgorithms, SalatikConfigDefaultsArePersistentConfigDefaults)
{
	EXPECT_EQ(DefaultConfig::AmfSalatikInputOffset, 0);
	EXPECT_EQ(DefaultConfig::AmfSalatikInputSmoothing, 0);
	EXPECT_EQ(DefaultConfig::AmfSalatikInputLatencyComp, 0);
	EXPECT_EQ(DefaultConfig::AmfSalatikInputInterpolation, 1);
	EXPECT_EQ(DefaultConfig::AmfSalatikInputOthers, 0);
}

TEST(CloudInputOthersState, WaitsForValidStoredPreInputAndHonorsToggle)
{
	struct CTestClientData
	{
		CNetMsg_Sv_PreInput m_aPreInputs[200] = {};
	};

	CCloudInputOthersState State;
	CTestClientData aClients[2] = {};
	EXPECT_FALSE(State.HasReceivedPreInput());
	EXPECT_FALSE(State.CanUseOthers(true));
	EXPECT_FALSE(State.CanUseOthers(false));
	int Tick = 100;
	float Intra = 0.25f;
	EXPECT_FALSE(State.ApplyOffset(false, true, 1.0f, 1.0f, Tick, Intra));
	EXPECT_EQ(Tick, 100);
	EXPECT_FLOAT_EQ(Intra, 0.25f);
	int LocalTick = 100;
	float LocalIntra = 0.25f;
	EXPECT_TRUE(State.ApplyOffset(true, false, 0.5f, 1.0f, LocalTick, LocalIntra));
	EXPECT_EQ(LocalTick, 100);
	EXPECT_FLOAT_EQ(LocalIntra, 0.75f);

	CNetMsg_Sv_PreInput PreInput = {};
	PreInput.m_Owner = 1;
	PreInput.m_IntendedTick = 205;
	PreInput.m_Direction = -1;
	ASSERT_TRUE(State.StorePreInput(PreInput, aClients));
	EXPECT_EQ(aClients[1].m_aPreInputs[5].m_IntendedTick, 205);
	EXPECT_EQ(aClients[1].m_aPreInputs[5].m_Direction, -1);
	EXPECT_TRUE(State.HasReceivedPreInput());
	EXPECT_TRUE(State.CanUseOthers(true));
	EXPECT_FALSE(State.CanUseOthers(false));
	const CNetMsg_Sv_PreInput *pStored = State.FindPreInputForTick(aClients, 1, 205);
	ASSERT_NE(pStored, nullptr);
	EXPECT_EQ(pStored->m_Direction, -1);
	EXPECT_EQ(State.FindPreInputForTick(aClients, 1, 204), nullptr);
	EXPECT_TRUE(State.ApplyOffset(false, true, 1.0f, 1.0f, Tick, Intra));
	EXPECT_EQ(Tick, 101);
	EXPECT_FLOAT_EQ(Intra, 0.25f);
	Tick = 100;
	Intra = 0.25f;
	EXPECT_FALSE(State.ApplyOffset(false, false, 1.0f, 1.0f, Tick, Intra));
	EXPECT_EQ(Tick, 100);
	EXPECT_FLOAT_EQ(Intra, 0.25f);
}

TEST(CloudInputOthersState, RejectsInvalidOwnerAndTickWithoutActivating)
{
	struct CTestClientData
	{
		CNetMsg_Sv_PreInput m_aPreInputs[200] = {};
	};

	CCloudInputOthersState State;
	CTestClientData aClients[2] = {};
	CNetMsg_Sv_PreInput PreInput = {};
	PreInput.m_Owner = 2;
	PreInput.m_IntendedTick = 1;
	EXPECT_FALSE(State.StorePreInput(PreInput, aClients));
	EXPECT_FALSE(State.HasReceivedPreInput());
	EXPECT_FALSE(State.CanUseOthers(true));
	PreInput.m_Owner = -1;
	PreInput.m_IntendedTick = 1;
	EXPECT_FALSE(State.StorePreInput(PreInput, aClients));
	EXPECT_FALSE(State.HasReceivedPreInput());
	EXPECT_FALSE(State.CanUseOthers(true));

	PreInput.m_Owner = 0;
	PreInput.m_IntendedTick = -1;
	EXPECT_FALSE(State.StorePreInput(PreInput, aClients));
	EXPECT_FALSE(State.HasReceivedPreInput());
	EXPECT_FALSE(State.CanUseOthers(true));
}

TEST(CloudInputOthersState, AppliesStoredInputToTheMatchingCharacterPath)
{
	struct CTestClientData
	{
		CNetMsg_Sv_PreInput m_aPreInputs[200] = {};
	};
	struct CTestCharacter
	{
		CNetObj_PlayerInput m_DirectInput = {};
		CNetObj_PlayerInput m_PredictedInput = {};
		bool m_DirectCalled = false;
		bool m_PredictedCalled = false;

		void OnDirectInput(const CNetObj_PlayerInput *pInput)
		{
			m_DirectInput = *pInput;
			m_DirectCalled = true;
		}
		void OnPredictedInput(const CNetObj_PlayerInput *pInput)
		{
			m_PredictedInput = *pInput;
			m_PredictedCalled = true;
		}
	};

	CCloudInputOthersState State;
	CTestClientData aClients[2] = {};
	CNetMsg_Sv_PreInput PreInput = {};
	PreInput.m_Owner = 1;
	PreInput.m_IntendedTick = 205;
	PreInput.m_Direction = -1;
	PreInput.m_TargetX = 123;
	PreInput.m_TargetY = -456;
	PreInput.m_Jump = 1;
	PreInput.m_Fire = 2;
	PreInput.m_Hook = 1;
	PreInput.m_WantedWeapon = 3;
	PreInput.m_NextWeapon = 1;
	PreInput.m_PrevWeapon = 0;
	ASSERT_TRUE(State.StorePreInput(PreInput, aClients));

	CTestCharacter Character;
	EXPECT_FALSE(State.ApplyPreInputForTick(aClients, 1, 204, true, Character));
	EXPECT_FALSE(Character.m_DirectCalled);
	EXPECT_FALSE(Character.m_PredictedCalled);

	ASSERT_TRUE(State.ApplyPreInputForTick(aClients, 1, 205, true, Character));
	EXPECT_TRUE(Character.m_DirectCalled);
	EXPECT_FALSE(Character.m_PredictedCalled);
	EXPECT_EQ(Character.m_DirectInput.m_Direction, -1);
	EXPECT_EQ(Character.m_DirectInput.m_TargetX, 123);
	EXPECT_EQ(Character.m_DirectInput.m_TargetY, -456);
	EXPECT_EQ(Character.m_DirectInput.m_Jump, 1);
	EXPECT_EQ(Character.m_DirectInput.m_Fire, 2);
	EXPECT_EQ(Character.m_DirectInput.m_Hook, 1);
	EXPECT_EQ(Character.m_DirectInput.m_WantedWeapon, 3);
	EXPECT_EQ(Character.m_DirectInput.m_NextWeapon, 1);
	EXPECT_EQ(Character.m_DirectInput.m_PrevWeapon, 0);

	Character.m_DirectCalled = false;
	ASSERT_TRUE(State.ApplyPreInputForTick(aClients, 1, 205, false, Character));
	EXPECT_FALSE(Character.m_DirectCalled);
	EXPECT_TRUE(Character.m_PredictedCalled);
	EXPECT_EQ(Character.m_PredictedInput.m_Direction, -1);
	EXPECT_EQ(Character.m_PredictedInput.m_WantedWeapon, 3);
}

TEST(CloudInputOthersState, ResetRequiresFreshPacketAndAcceptsNewSessionData)
{
	struct CTestClientData
	{
		CNetMsg_Sv_PreInput m_aPreInputs[200] = {};
		void Reset()
		{
			for(auto &PreInput : m_aPreInputs)
				PreInput.m_IntendedTick = -1;
		}
	};

	CCloudInputOthersState State;
	CTestClientData aClients[2] = {};
	CNetMsg_Sv_PreInput PreInput = {};
	PreInput.m_Owner = 0;
	PreInput.m_IntendedTick = 17;
	ASSERT_TRUE(State.StorePreInput(PreInput, aClients));
	EXPECT_TRUE(State.CanUseOthers(true));

	for(auto &Client : aClients)
		Client.Reset();
	State.Reset();
	EXPECT_FALSE(State.HasReceivedPreInput());
	EXPECT_FALSE(State.CanUseOthers(true));
	EXPECT_EQ(State.FindPreInputForTick(aClients, 0, 17), nullptr);
	int Tick = 100;
	float Intra = 0.25f;
	EXPECT_FALSE(State.ApplyOffset(false, true, 1.0f, 1.0f, Tick, Intra));
	EXPECT_EQ(Tick, 100);
	EXPECT_FLOAT_EQ(Intra, 0.25f);

	PreInput.m_Owner = 1;
	PreInput.m_IntendedTick = 29;
	ASSERT_TRUE(State.StorePreInput(PreInput, aClients));
	EXPECT_TRUE(State.HasReceivedPreInput());
	EXPECT_TRUE(State.CanUseOthers(true));
	EXPECT_EQ(aClients[1].m_aPreInputs[29].m_IntendedTick, 29);
	EXPECT_NE(State.FindPreInputForTick(aClients, 1, 29), nullptr);
	EXPECT_TRUE(State.ApplyOffset(false, true, 1.0f, 1.0f, Tick, Intra));
	EXPECT_EQ(Tick, 101);
	EXPECT_FLOAT_EQ(Intra, 0.25f);
}

TEST(CloudInputOthersState, MapLoadResetRejectsOldRingEntryWhenTickRepeats)
{
	struct CTestClientData
	{
		CNetMsg_Sv_PreInput m_aPreInputs[200] = {};
	};

	CCloudInputOthersState State;
	CTestClientData aClients[2] = {};
	CNetMsg_Sv_PreInput OldInput = {};
	OldInput.m_Owner = 0;
	OldInput.m_IntendedTick = 17;
	OldInput.m_Direction = -1;
	ASSERT_TRUE(State.StorePreInput(OldInput, aClients));
	ASSERT_TRUE(State.CanUseOthers(true));
	const CNetMsg_Sv_PreInput *pOldInput = State.FindPreInputForTick(aClients, 0, 17);
	ASSERT_NE(pOldInput, nullptr);
	EXPECT_EQ(pOldInput->m_Direction, -1);

	State.ResetPreInputs(aClients);
	EXPECT_FALSE(State.HasReceivedPreInput());
	EXPECT_FALSE(State.CanUseOthers(true));
	EXPECT_EQ(aClients[0].m_aPreInputs[17].m_IntendedTick, -1);
	EXPECT_EQ(State.FindPreInputForTick(aClients, 0, 17), nullptr);

	CNetMsg_Sv_PreInput NewInput = {};
	NewInput.m_Owner = 0;
	NewInput.m_IntendedTick = 17;
	NewInput.m_Direction = 1;
	ASSERT_TRUE(State.StorePreInput(NewInput, aClients));
	EXPECT_TRUE(State.CanUseOthers(true));
	const CNetMsg_Sv_PreInput *pFreshInput = State.FindPreInputForTick(aClients, 0, 17);
	ASSERT_NE(pFreshInput, nullptr);
	EXPECT_EQ(pFreshInput->m_Direction, 1);
}
