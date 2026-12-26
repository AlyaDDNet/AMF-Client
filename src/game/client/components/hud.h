/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_HUD_H
#define GAME_CLIENT_COMPONENTS_HUD_H
#include <engine/client.h>
#include <engine/graphics.h>
#include <engine/shared/protocol.h>
#include <engine/textrender.h>

#include <generated/protocol.h>

#include <game/client/component.h>
#include <game/client/components/hud_layout.h>
#include <game/client/components/tclient/amf_fps_display_policy.h>
#include <game/client/render.h>

#include <cstdint>

struct SScoreInfo
{
	SScoreInfo()
	{
		Reset();
	}

	void Reset()
	{
		m_TextRankContainerIndex.Reset();
		m_TextScoreContainerIndex.Reset();
		m_RoundRectQuadContainerIndex = -1;
		m_OptionalNameTextContainerIndex.Reset();
		m_aScoreText[0] = 0;
		m_aRankText[0] = 0;
		m_aPlayerNameText[0] = 0;
		m_PlayerNameClientId = -1;
		m_PlayerNameGradientAnimated = false;
		m_PlayerNameGradientLastPhase = -1.0f;
		m_ScoreTextWidth = 0.f;
		m_Initialized = false;
	}

	STextContainerIndex m_TextRankContainerIndex;
	STextContainerIndex m_TextScoreContainerIndex;
	float m_ScoreTextWidth;
	char m_aScoreText[16];
	char m_aRankText[16];
	char m_aPlayerNameText[MAX_NAME_LENGTH];
	int m_PlayerNameClientId;
	bool m_PlayerNameGradientAnimated;
	float m_PlayerNameGradientLastPhase;
	int m_RoundRectQuadContainerIndex;
	STextContainerIndex m_OptionalNameTextContainerIndex;

	bool m_Initialized;
};

class CHud : public CComponent
{
	float m_Width, m_Height;
	HudLayout::SModuleRect m_GameTimerBounds{};
	HudLayout::SModuleRect m_DummyActionsBounds{};
	float m_AmfKeyIndicatorVisibility = 0.0f;
	int64_t m_aaAmfKeyIndicatorClickTimes[2][32] = {};
	int m_aAmfKeyIndicatorClickTimeOffsets[2] = {};
	bool m_aAmfKeyIndicatorMousePressed[2] = {};
	int m_aAmfKeyIndicatorCps[2] = {};
	IGraphics::CTextureHandle m_AmfMouseIndicatorTexture;
	IGraphics::CTextureHandle m_AmfMouseIndicatorWhiteTexture;
	int m_AmfIndicatorTarget = -2;
	int m_AmfIndicatorAttackTick = -1;
	int64_t m_AmfMouseIndicatorMouse1EndTime = 0;
	int64_t m_AmfMouseIndicatorWheelUpEndTime = 0;
	int64_t m_AmfMouseIndicatorWheelDownEndTime = 0;

	int m_HudQuadContainerIndex;
	SScoreInfo m_aScoreInfo[2];
	std::uint64_t m_ScoreNicknameGradientSettingsSignature = 0;
	STextContainerIndex m_FPSTextContainerIndex;
	AmfMaxFpsPolicy::SState m_MaxFpsState;
	int m_LastFps = -1;
	float m_LastFpsWidth = -1.0f;
	float m_FastPracticeStatusWidth = -1.0f;
	STextContainerIndex m_DDRaceEffectsTextContainerIndex;
	STextContainerIndex m_PlayerAngleTextContainerIndex;
	float m_PlayerPrevAngle;
	STextContainerIndex m_aPlayerSpeedTextContainers[2];
	float m_aPlayerPrevSpeed[2];
	int m_aPlayerSpeed[2];
	enum class ESpeedChange
	{
		NONE,
		INCREASE,
		DECREASE
	};
	ESpeedChange m_aLastPlayerSpeedChange[2];
	STextContainerIndex m_aPlayerPositionContainers[2];
	float m_aPlayerPrevPosition[2];
	int m_LastMovementInfoTick = -1;
	CTeeRenderInfo m_CachedFreezeInfo;
	std::uint64_t m_CachedFreezeSkinRevision = 0;
	bool m_FreezeInfoInitialized = false;

	void RenderCursor();

	void RenderTextInfo();
	void RenderConnectionWarning();
	void RenderTeambalanceWarning();

	void PrepareAmmoHealthAndArmorQuads();
	void RenderAmmoHealthAndArmor(const CNetObj_Character *pCharacter);

	void PreparePlayerStateQuads();
	void RenderPlayerState(int ClientId);

	int m_LastSpectatorCountTick;
	void RenderSpectatorCount();
	void RenderDummyActions();
	void RenderMovementInformation();

	void UpdateMovementInformationTextContainer(STextContainerIndex &TextContainer, float FontSize, float Value, float &PrevValue, bool AllowUpdate);
	void RenderMovementInformationTextContainer(STextContainerIndex &TextContainer, const ColorRGBA &Color, float X, float Y);

	class CMovementInformation
	{
	public:
		vec2 m_Pos;
		vec2 m_Speed;
		float m_Angle = 0.0f;
	};
	class CMovementInformation GetMovementInformation(int ClientId, int Conn) const;

	void RenderGameTimer();
	void RenderPauseNotification();
	void RenderSuddenDeath();

	void RenderScoreHud();
	int m_LastLocalClientId = -1;

	void RenderSpectatorHud();
	void RenderWarmupTimer();
	void RenderLocalTime(float x);
	void RenderAmfKeyIndicator();
	void RenderAmfMouseIndicator();
	void UpdateAmfIndicatorTarget();
	bool GetAmfMouseIndicatorTrackedAim(int TrackedClientId, float Intra, vec2 &OutAim) const;

	static constexpr float MOVEMENT_INFORMATION_LINE_HEIGHT = 8.0f;

public:
	CHud();
	int Sizeof() const override { return sizeof(*this); }

	void ResetHudContainers();
	void OnWindowResize() override;
	void OnReset() override;
	void OnRender() override;
	void OnInit() override;
	void OnConsoleInit() override;
	void OnNewSnapshot() override;
	bool GetGameTimerSeconds(int &Seconds) const;
	float GetPlayerRecordSeconds(int Dummy) const { return m_aPlayerRecord[Dummy]; }
	HudLayout::SModuleRect GetAmfKeyIndicatorBounds() const;
	HudLayout::SModuleRect GetAmfMouseIndicatorBounds() const;
	HudLayout::SModuleRect GetLocalTimeBounds() const;
	HudLayout::SModuleRect GetGameTimerBounds() const { return m_GameTimerBounds; }
	HudLayout::SModuleRect GetDummyActionsBounds() const { return m_DummyActionsBounds; }
	HudLayout::SModuleRect GetPredictionTimeBounds() const { return m_PredictionTimeBounds; }
	HudLayout::SModuleRect GetMovementInformationBounds() const { return m_MovementInformationBounds; }
	HudLayout::SModuleRect GetScoreHudBounds() const { return m_ScoreHudBounds; }
	HudLayout::SModuleRect GetPlayerStateBounds() const { return m_PlayerStateBounds; }
	HudLayout::SModuleRect GetRemainingPlayersBounds() const { return m_RemainingPlayersBounds; }
	HudLayout::SModuleRect GetFreezeTypesBounds() const { return m_FreezeTypesBounds; }
	HudLayout::SModuleRect GetSpectatorIndicatorBounds() const { return m_SpectatorIndicatorBounds; }

	// DDRace

	void OnMessage(int MsgType, void *pRawMsg) override;
	void RenderNinjaBarPos(float x, float y, float Width, float Height, float Progress, float Alpha = 1.0f);

private:
	void RenderRecord();
	void RenderDDRaceEffects();
	float m_TimeCpDiff;
	float m_aPlayerRecord[NUM_DUMMIES];
	float m_FinishTimeDiff;
	int m_DDRaceTime;
	int m_FinishTimeLastReceivedTick;
	int m_TimeCpLastReceivedTick;
	bool m_ShowFinishTime;
	HudLayout::SModuleRect m_PredictionTimeBounds{};
	HudLayout::SModuleRect m_MovementInformationBounds{};
	HudLayout::SModuleRect m_ScoreHudBounds{};
	HudLayout::SModuleRect m_PlayerStateBounds{};
	HudLayout::SModuleRect m_RemainingPlayersBounds{};
	HudLayout::SModuleRect m_FreezeTypesBounds{};
	HudLayout::SModuleRect m_SpectatorIndicatorBounds{};
	float m_ScoreHudLastRight = -1.0f;
	float m_ScoreHudLastTop = -1.0f;
	int m_aScoreHudLastCorners[2] = {-1, -1};

	inline float GetMovementInformationBoxHeight();
	inline int GetDigitsIndex(int Value, int Max);

	// Quad Offsets
	int m_aAmmoOffset[NUM_WEAPONS];
	int m_HealthOffset;
	int m_EmptyHealthOffset;
	int m_ArmorOffset;
	int m_EmptyArmorOffset;
	int m_aCursorOffset[NUM_WEAPONS];
	int m_FlagOffset;
	int m_AirjumpOffset;
	int m_AirjumpEmptyOffset;
	int m_aWeaponOffset[NUM_WEAPONS];
	int m_EndlessJumpOffset;
	int m_EndlessHookOffset;
	int m_JetpackOffset;
	int m_TeleportGrenadeOffset;
	int m_TeleportGunOffset;
	int m_TeleportLaserOffset;
	int m_SoloOffset;
	int m_CollisionDisabledOffset;
	int m_HookHitDisabledOffset;
	int m_HammerHitDisabledOffset;
	int m_GunHitDisabledOffset;
	int m_ShotgunHitDisabledOffset;
	int m_GrenadeHitDisabledOffset;
	int m_LaserHitDisabledOffset;
	int m_DeepFrozenOffset;
	int m_LiveFrozenOffset;
	int m_DummyHammerOffset;
	int m_DummyCopyOffset;
	int m_PracticeModeOffset;
	int m_Team0ModeOffset;
	int m_LockModeOffset;
};

#endif
