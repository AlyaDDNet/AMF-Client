/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "controls.h"

#include <base/dbg.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>
#include <base/vmath.h>

#include <engine/client.h>
#include <engine/serverbrowser.h>
#include <engine/shared/config.h>
#include <engine/shared/console.h>

#include <generated/protocol.h>

#include <game/client/components/camera.h>
#include <game/client/components/chat.h>
#include <game/client/components/menus.h>
#include <game/client/components/scoreboard.h>
#include <game/client/gameclient.h>
#include <game/client/components/tclient/amf_aspect_ratio_policy.h>
#include <game/collision.h>
#include <game/localization.h>

#include <algorithm>

CControls::CControls()
{
	mem_zero(&m_aLastData, sizeof(m_aLastData));
	std::fill(std::begin(m_aMouseOnAction), std::end(m_aMouseOnAction), false);
	std::fill(std::begin(m_aMousePos), std::end(m_aMousePos), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aMousePosOnAction), std::end(m_aMousePosOnAction), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aTargetPos), std::end(m_aTargetPos), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aMouseInputType), std::end(m_aMouseInputType), EMouseInputType::ABSOLUTE);
}

void CControls::OnReset()
{
	ResetInput(0);
	ResetInput(1);

	std::fill(std::begin(m_aAmmoCount), std::end(m_aAmmoCount), 0);

	m_LastSendTime = 0;
}

void CControls::ResetInput(int Dummy)
{
	m_aInputDebounce[Dummy] = {};
	m_aLastData[Dummy].m_Direction = 0;
	// simulate releasing the fire button
	if((m_aLastData[Dummy].m_Fire & 1) != 0)
		m_aLastData[Dummy].m_Fire++;
	m_aLastData[Dummy].m_Fire &= INPUT_STATE_MASK;
	m_aLastData[Dummy].m_Jump = 0;
	m_aInputData[Dummy] = m_aLastData[Dummy];

	m_aInputDirectionLeft[Dummy] = 0;
	m_aInputDirectionRight[Dummy] = 0;
	m_aSnapTapAppliedDirection[Dummy] = 0;
	m_aSnapTapLastPressedDirection[Dummy] = 0;
	m_aSnapTapLastPressedTime[Dummy] = 0;
	m_aSnapTapPrevLeft[Dummy] = 0;
	m_aSnapTapPrevRight[Dummy] = 0;
}

void CControls::OnPlayerDeath()
{
	std::fill(std::begin(m_aAmmoCount), std::end(m_aAmmoCount), 0);
}

void CControls::UpdateGoresMode()
{
	if(!g_Config.m_AmfGoresMode || !GameClient()->m_Snap.m_pLocalCharacter)
	{
		m_AmfGoresHeavyWeapon = false;
		return;
	}

	const int CurWeapon = GameClient()->m_Snap.m_pLocalCharacter->m_Weapon;
	m_AmfGoresHeavyWeapon = CurWeapon == WEAPON_GRENADE || CurWeapon == WEAPON_LASER || CurWeapon == WEAPON_SHOTGUN;
	if(g_Config.m_AmfGoresModeDisableIfWeapons && m_AmfGoresHeavyWeapon)
		return;

	if(CurWeapon == WEAPON_HAMMER)
		m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = WEAPON_GUN + 1;
}

void CControls::OnGoresFireInput(int Pressed)
{
	if(!g_Config.m_AmfGoresMode)
		return;
	if(g_Config.m_AmfGoresModeDisableIfWeapons && m_AmfGoresHeavyWeapon)
		return;

	int *pPrevWeapon = &m_aInputData[g_Config.m_ClDummy].m_PrevWeapon;
	if(((*pPrevWeapon) & 1) != Pressed)
		(*pPrevWeapon)++;
	*pPrevWeapon &= INPUT_STATE_MASK;
	m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = 0;
}

struct CInputState
{
	CControls *m_pControls;
	int *m_apVariables[NUM_DUMMIES];
	bool m_IsMouseAction;
	int m_Input = -1;
};

namespace
{
	bool IsEgoDebounceServer(const CServerInfo *pInfo)
	{
		if(!pInfo)
			return false;
		return str_comp_nocase(pInfo->m_aCommunityId, "ego") == 0 ||
			str_find_nocase(pInfo->m_aGameType, "e-gores") != nullptr ||
			str_find_nocase(pInfo->m_aGameType, "e_gores") != nullptr ||
			str_find_nocase(pInfo->m_aName, "EGO |") != nullptr ||
			str_find_nocase(pInfo->m_aName, "eternal-gores") != nullptr ||
			str_find_nocase(pInfo->m_aName, "eternal gores") != nullptr;
	}

	bool IsEgoDebounceGameType(const char *pGameType)
	{
		return pGameType != nullptr && pGameType[0] != '\0' &&
			(str_find_nocase(pGameType, "e-gores") != nullptr || str_find_nocase(pGameType, "e_gores") != nullptr);
	}
}

bool CControls::InputDebounceEnabledForMode() const
{
	switch(g_Config.m_AmfInputMode)
	{
	case AMF_INPUTS_FAST: return g_Config.m_AmfInputDebounceFast != 0;
	case AMF_INPUTS_BEST: return g_Config.m_AmfInputDebounceBest != 0;
	case AMF_INPUTS_SAIKO: return g_Config.m_AmfInputDebounceSaiko != 0;
	case AMF_INPUTS_SAIKO_PLUS: return g_Config.m_AmfInputDebounceSaikoPlus != 0;
	case AMF_INPUTS_DELTA: return g_Config.m_AmfInputDebounceDelta != 0;
	case AMF_INPUTS_F: return g_Config.m_AmfInputDebounceF != 0;
	case AMF_INPUTS_SALATIK: return g_Config.m_AmfInputDebounceSalatik != 0;
	case AMF_INPUTS_MEOW: return g_Config.m_AmfInputDebounceMeow != 0;
	case AMF_INPUTS_CLOUD: return g_Config.m_AmfInputDebounceCloud != 0;
	default: return false;
	}
}

bool CControls::IsInputDebounceAllowed() const
{
	const int State = Client()->State();
	if(State != IClient::STATE_ONLINE && State != IClient::STATE_DEMOPLAYBACK)
		return false;
	if(IsEgoDebounceServer(&Client()->ServerInfo()))
		return true;
	if(GameClient()->m_ConnectServerInfo.has_value() && IsEgoDebounceServer(&*GameClient()->m_ConnectServerInfo))
		return true;
	const IServerBrowser::CServerEntry *pEntry = ServerBrowser()->Find(Client()->ServerAddress());
	if(pEntry && IsEgoDebounceServer(&pEntry->m_Info))
		return true;
	return IsEgoDebounceGameType(GameClient()->m_GameInfo.m_aGameType);
}

void CControls::InputDebounce(int Dummy, int Input)
{
	CInputDebounceState &State = m_aInputDebounce[Dummy];
	if(State.m_Mode != g_Config.m_AmfInputMode)
		State = {};
	State.m_Mode = g_Config.m_AmfInputMode;
	switch(Input)
	{
	case INPUT_LEFT:
		if(m_aLastData[Dummy].m_Direction != -1)
			State.m_Direction = -1;
		break;
	case INPUT_RIGHT:
		if(m_aLastData[Dummy].m_Direction != 1)
			State.m_Direction = 1;
		break;
	case INPUT_JUMP:
		State.m_Jump = m_aLastData[Dummy].m_Jump ? -1 : 1;
		break;
	case INPUT_HOOK:
		State.m_Hook = m_aLastData[Dummy].m_Hook ? -1 : 1;
		break;
	}
}

void CControls::ApplyInputDebounce(int Dummy, CNetObj_PlayerInput &Input)
{
	CInputDebounceState &State = m_aInputDebounce[Dummy];
	if(!InputDebounceEnabledForMode() || !IsInputDebounceAllowed() || (State.m_Mode != -1 && State.m_Mode != g_Config.m_AmfInputMode))
	{
		State = {};
		return;
	}
	if(Input.m_Direction == 0 && State.m_Direction)
		Input.m_Direction = State.m_Direction;
	if(State.m_Jump)
		Input.m_Jump = State.m_Jump > 0;
	if(State.m_Hook)
		Input.m_Hook = State.m_Hook > 0;
}

void CControls::ConKeyInputState(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;

	if(pState->m_pControls->GameClient()->m_GameInfo.m_BugDDRaceInput && pState->m_pControls->GameClient()->m_Snap.m_SpecInfo.m_Active)
		return;

	int *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
	const int Stroke = pResult->GetInteger(0);
	if(Stroke == 0 && *pVariable != 0 && pState->m_Input >= 0 &&
		pState->m_pControls->InputDebounceEnabledForMode() && pState->m_pControls->IsInputDebounceAllowed() &&
		static_cast<CConsole *>(pState->m_pControls->Console())->InstantStrokeDepth() == 0)
		pState->m_pControls->InputDebounce(g_Config.m_ClDummy, pState->m_Input);
	*pVariable = Stroke;

	if(Stroke != 0 && pState->m_IsMouseAction && g_Config.m_ClSubTickAiming && pState->m_pControls->GameClient()->m_Binds.m_HandlingNewBind)
		pState->m_pControls->m_aMouseOnAction[g_Config.m_ClDummy] = true;
}

void CControls::ConKeyInputCounter(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;

	if((pState->m_pControls->GameClient()->m_GameInfo.m_BugDDRaceInput && pState->m_pControls->GameClient()->m_Snap.m_SpecInfo.m_Active) || pState->m_pControls->GameClient()->m_Spectator.IsActive())
		return;

	int *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
	const int InputValue = pResult->GetInteger(0);
	const int Stroke = InputValue;
	const bool Pressed = Stroke != 0;
	if(AmfInputCounterPolicy::ShouldAdvanceCounter(*pVariable, InputValue))
	{
		(*pVariable)++;
		if(Stroke != 0 && pState->m_IsMouseAction && g_Config.m_ClSubTickAiming && pState->m_pControls->GameClient()->m_Binds.m_HandlingNewBind)
			pState->m_pControls->m_aMouseOnAction[g_Config.m_ClDummy] = true;
	}
	*pVariable &= INPUT_STATE_MASK;
	if(pVariable == &pState->m_pControls->m_aInputData[g_Config.m_ClDummy].m_Fire)
		pState->m_pControls->OnGoresFireInput(Pressed);
}

struct CInputSet
{
	CControls *m_pControls;
	int *m_apVariables[NUM_DUMMIES];
	int m_Value;
};

void CControls::ConKeyInputSet(IConsole::IResult *pResult, void *pUserData)
{
	CInputSet *pSet = (CInputSet *)pUserData;
	if(pResult->GetInteger(0))
	{
		*pSet->m_apVariables[g_Config.m_ClDummy] = pSet->m_Value;
	}
}

void CControls::ConKeyInputNextPrevWeapon(IConsole::IResult *pResult, void *pUserData)
{
	CInputSet *pSet = (CInputSet *)pUserData;
	ConKeyInputCounter(pResult, pSet);
	pSet->m_pControls->m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = 0;
}

void CControls::OnConsoleInit()
{
	// game commands
	{
		static CInputState s_State = {this, {&m_aInputDirectionLeft[0], &m_aInputDirectionLeft[1]}, false, INPUT_LEFT};
		Console()->Register("+left", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Move left");
	}
	{
		static CInputState s_State = {this, {&m_aInputDirectionRight[0], &m_aInputDirectionRight[1]}, false, INPUT_RIGHT};
		Console()->Register("+right", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Move right");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Jump, &m_aInputData[1].m_Jump}, false, INPUT_JUMP};
		Console()->Register("+jump", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Jump");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Hook, &m_aInputData[1].m_Hook}, true, INPUT_HOOK};
		Console()->Register("+hook", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Hook");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Fire, &m_aInputData[1].m_Fire}, true};
		Console()->Register("+fire", "", CFGFLAG_CLIENT, ConKeyInputCounter, &s_State, "Fire");
	}
	{
		static CInputState s_State = {this, {&m_aShowHookColl[0], &m_aShowHookColl[1]}, false};
		Console()->Register("+showhookcoll", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Show Hook Collision");
	}

	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 1};
		Console()->Register("+weapon1", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to hammer");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 2};
		Console()->Register("+weapon2", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to gun");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 3};
		Console()->Register("+weapon3", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to shotgun");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 4};
		Console()->Register("+weapon4", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to grenade");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 5};
		Console()->Register("+weapon5", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to laser");
	}

	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_NextWeapon, &m_aInputData[1].m_NextWeapon}, 0};
		Console()->Register("+nextweapon", "", CFGFLAG_CLIENT, ConKeyInputNextPrevWeapon, &s_Set, "Switch to next weapon");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_PrevWeapon, &m_aInputData[1].m_PrevWeapon}, 0};
		Console()->Register("+prevweapon", "", CFGFLAG_CLIENT, ConKeyInputNextPrevWeapon, &s_Set, "Switch to previous weapon");
	}
	Console()->Register("tp_to_cursor", "", CFGFLAG_CLIENT, ConTpToCursor, this, "Practice: teleport yourself to your cursor");
	Console()->Register("tp_dummy_to_cursor", "", CFGFLAG_CLIENT, ConTpDummyToCursor, this, "Practice: teleport the other tee to your cursor");
}

void CControls::ConTpToCursor(IConsole::IResult *pResult, void *pUserData)
{
	CControls *pSelf = (CControls *)pUserData;
	if(pSelf->Client()->State() != IClient::STATE_ONLINE)
		return;

	pSelf->SendPracticeTeleportToCursor(g_Config.m_ClDummy ? IClient::CONN_DUMMY : IClient::CONN_MAIN);
}

void CControls::ConTpDummyToCursor(IConsole::IResult *pResult, void *pUserData)
{
	CControls *pSelf = (CControls *)pUserData;
	if(pSelf->Client()->State() != IClient::STATE_ONLINE)
		return;

	if(!pSelf->Client()->DummyConnected())
	{
		pSelf->GameClient()->Echo(Localize("Dummy is not connected"));
		return;
	}

	// Send on the inactive connection; the server only teleports the sender.
	pSelf->SendPracticeTeleportToCursor(g_Config.m_ClDummy ? IClient::CONN_MAIN : IClient::CONN_DUMMY);
}

vec2 CControls::CursorWorldPos() const
{
	const vec2 Center = GameClient()->m_Camera.m_Center;
	const vec2 TargetPos = m_aTargetPos[g_Config.m_ClDummy];
	return Center + (TargetPos - Center) * GameClient()->m_Camera.m_Zoom;
}

void CControls::SendPracticeTeleportToCursor(int Conn)
{
	const vec2 CursorPos = CursorWorldPos();
	CNetMsg_Cl_PracticeTeleport Msg;
	Msg.m_X = round_to_int(CursorPos.x);
	Msg.m_Y = round_to_int(CursorPos.y);
	Client()->SendPackMsg(Conn, &Msg, MSGFLAG_VITAL);
}

void CControls::OnMessage(int Msg, void *pRawMsg)
{
	if(Msg == NETMSGTYPE_SV_WEAPONPICKUP)
	{
		CNetMsg_Sv_WeaponPickup *pMsg = (CNetMsg_Sv_WeaponPickup *)pRawMsg;
		if(g_Config.m_ClAutoswitchWeapons)
			m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = pMsg->m_Weapon + 1;
		// We don't really know ammo count, until we'll switch to that weapon, but any non-zero count will suffice here
		m_aAmmoCount[std::max(0, pMsg->m_Weapon % NUM_WEAPONS)] = 10;
	}
}

int CControls::SnapInput(int *pData)
{
	const int UnlatchedJump = m_aInputData[g_Config.m_ClDummy].m_Jump;
	const int UnlatchedHook = m_aInputData[g_Config.m_ClDummy].m_Hook;
	UpdateGoresMode();

	// update player state
	if(GameClient()->m_Chat.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_CHATTING;
	else if(GameClient()->m_Menus.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_IN_MENU;
	else
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_PLAYING;

	if(GameClient()->m_Scoreboard.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_SCOREBOARD;

	if(Client()->ServerCapAnyPlayerFlag() && GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy])
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_AIM;

	if(Client()->ServerCapAnyPlayerFlag() && GameClient()->m_Camera.CamType() == CCamera::CAMTYPE_SPEC)
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_SPEC_CAM;

	switch(m_aMouseInputType[g_Config.m_ClDummy])
	{
	case CControls::EMouseInputType::AUTOMATED:
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE;
		break;
	case CControls::EMouseInputType::ABSOLUTE:
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE | PLAYERFLAG_INPUT_MANUAL;
		break;
	case CControls::EMouseInputType::RELATIVE:
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_MANUAL;
		break;
	}

	if(g_Config.m_TcHideChatBubbles && Client()->RconAuthed())
		for(auto &InputData : m_aInputData)
			InputData.m_PlayerFlags &= ~PLAYERFLAG_CHATTING;

	if(g_Config.m_TcNameplatePingCircle)
		for(auto &InputData : m_aInputData)
			InputData.m_PlayerFlags |= PLAYERFLAG_SCOREBOARD;

	bool Send = m_aLastData[g_Config.m_ClDummy].m_PlayerFlags != m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;

	m_aLastData[g_Config.m_ClDummy].m_PlayerFlags = m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;
	const auto ScaleMouseDistance = [&](vec2 Pos) {
		if(g_Config.m_TcScaleMouseDistance && !GameClient()->m_Snap.m_SpecInfo.m_Active)
		{
			const int MaxDistance = g_Config.m_ClDyncam ? g_Config.m_ClDyncamMaxDistance : g_Config.m_ClMouseMaxDistance;
			if(MaxDistance > 5 && MaxDistance < 1000)
				Pos *= 1000.0f / (float)MaxDistance;
		}
		return Pos;
	};

	// we freeze the input if chat or menu is activated
	if(!(m_aInputData[g_Config.m_ClDummy].m_PlayerFlags & PLAYERFLAG_PLAYING))
	{
		if(!GameClient()->m_GameInfo.m_BugDDRaceInput)
			ResetInput(g_Config.m_ClDummy);

		mem_copy(pData, &m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));

		// set the target anyway though so that we can keep seeing our surroundings,
		// even if chat or menu are activated
		const vec2 Target = ScaleMouseDistance(m_aMousePos[g_Config.m_ClDummy]);
		m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)Target.x;
		m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)Target.y;
		if(!m_aInputData[g_Config.m_ClDummy].m_TargetX && !m_aInputData[g_Config.m_ClDummy].m_TargetY)
			m_aInputData[g_Config.m_ClDummy].m_TargetX = 1;

		// send once a second just to be sure
		Send = Send || time_get() > m_LastSendTime + time_freq();
	}
	else
	{
		m_FastInputHookAction = false;
		m_FastInputFireAction = false;

		vec2 Target = m_aMousePos[g_Config.m_ClDummy];

		if(g_Config.m_ClSubTickAiming && m_aMousePosOnAction[g_Config.m_ClDummy] != vec2(0.0f, 0.0f))
		{
			Target = m_aMousePosOnAction[g_Config.m_ClDummy];
			m_aMousePosOnAction[g_Config.m_ClDummy] = vec2(0.0f, 0.0f);
		}
		Target = ScaleMouseDistance(Target);
		m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)Target.x;
		m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)Target.y;

		if(!m_aInputData[g_Config.m_ClDummy].m_TargetX && !m_aInputData[g_Config.m_ClDummy].m_TargetY)
			m_aInputData[g_Config.m_ClDummy].m_TargetX = 1;

		// set direction
		const bool LeftPressed = m_aInputDirectionLeft[g_Config.m_ClDummy] != 0;
		const bool RightPressed = m_aInputDirectionRight[g_Config.m_ClDummy] != 0;
		m_aInputData[g_Config.m_ClDummy].m_Direction = ResolveMovementDirection(g_Config.m_ClDummy, LeftPressed, RightPressed, /*UpdateState=*/true);
		ApplyInputDebounce(g_Config.m_ClDummy, m_aInputData[g_Config.m_ClDummy]);

		// dummy copy moves
		if(g_Config.m_ClDummyCopyMoves)
		{
			CNetObj_PlayerInput *pDummyInput = &GameClient()->m_DummyInput;

			// Don't copy any input to dummy when spectating others
			if(!GameClient()->m_Snap.m_SpecInfo.m_Active || GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
			{
				pDummyInput->m_Direction = m_aInputData[g_Config.m_ClDummy].m_Direction;
				pDummyInput->m_Hook = m_aInputData[g_Config.m_ClDummy].m_Hook;
				pDummyInput->m_Jump = m_aInputData[g_Config.m_ClDummy].m_Jump;
				pDummyInput->m_PlayerFlags = m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;
				pDummyInput->m_TargetX = m_aInputData[g_Config.m_ClDummy].m_TargetX;
				pDummyInput->m_TargetY = m_aInputData[g_Config.m_ClDummy].m_TargetY;
				pDummyInput->m_WantedWeapon = m_aInputData[g_Config.m_ClDummy].m_WantedWeapon;

				if(!g_Config.m_ClDummyControl)
					pDummyInput->m_Fire += m_aInputData[g_Config.m_ClDummy].m_Fire - m_aLastData[g_Config.m_ClDummy].m_Fire;

				pDummyInput->m_NextWeapon += m_aInputData[g_Config.m_ClDummy].m_NextWeapon - m_aLastData[g_Config.m_ClDummy].m_NextWeapon;
				pDummyInput->m_PrevWeapon += m_aInputData[g_Config.m_ClDummy].m_PrevWeapon - m_aLastData[g_Config.m_ClDummy].m_PrevWeapon;
			}

			m_aInputData[!g_Config.m_ClDummy] = *pDummyInput;
		}

		if(g_Config.m_ClDummyControl)
		{
			CNetObj_PlayerInput *pDummyInput = &GameClient()->m_DummyInput;
			pDummyInput->m_Jump = g_Config.m_ClDummyJump;

			if(g_Config.m_ClDummyFire)
				pDummyInput->m_Fire = g_Config.m_ClDummyFire;
			else if((pDummyInput->m_Fire & 1) != 0)
				pDummyInput->m_Fire++;

			pDummyInput->m_Hook = g_Config.m_ClDummyHook;
			m_aInputData[!g_Config.m_ClDummy] = *pDummyInput;
		}

		// stress testing
		if(g_Config.m_DbgStress)
		{
			float t = Client()->LocalTime();
			mem_zero(&m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));

			m_aInputData[g_Config.m_ClDummy].m_Direction = ((int)t / 2) & 1;
			m_aInputData[g_Config.m_ClDummy].m_Jump = ((int)t);
			m_aInputData[g_Config.m_ClDummy].m_Fire = ((int)(t * 10));
			m_aInputData[g_Config.m_ClDummy].m_Hook = ((int)(t * 2)) & 1;
			m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = ((int)t) % NUM_WEAPONS;
			m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)(std::sin(t * 3) * 100.0f);
			m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)(std::cos(t * 3) * 100.0f);
		}

		// check if we need to send input
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Direction != m_aLastData[g_Config.m_ClDummy].m_Direction;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Jump != m_aLastData[g_Config.m_ClDummy].m_Jump;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Fire != m_aLastData[g_Config.m_ClDummy].m_Fire;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Hook != m_aLastData[g_Config.m_ClDummy].m_Hook;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_WantedWeapon != m_aLastData[g_Config.m_ClDummy].m_WantedWeapon;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_NextWeapon != m_aLastData[g_Config.m_ClDummy].m_NextWeapon;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_PrevWeapon != m_aLastData[g_Config.m_ClDummy].m_PrevWeapon;
		Send = Send || time_get() > m_LastSendTime + time_freq() / 25; // send at least 25 Hz
		Send = Send || (GameClient()->m_Snap.m_pLocalCharacter && GameClient()->m_Snap.m_pLocalCharacter->m_Weapon == WEAPON_NINJA && (m_aInputData[g_Config.m_ClDummy].m_Direction || m_aInputData[g_Config.m_ClDummy].m_Jump || m_aInputData[g_Config.m_ClDummy].m_Hook));
	}

	// Copy the debounced input for the outgoing snapshot, then restore one-frame
	// jump/hook presses locally so the existing Input mode remains unchanged.
	const CInputDebounceState DebounceState = m_aInputDebounce[g_Config.m_ClDummy];
	const bool DebounceActive = InputDebounceEnabledForMode() && IsInputDebounceAllowed();
	if(Send)
	{
		m_LastSendTime = time_get();
		mem_copy(pData, &m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));
	}
	// Preserve AMF's original last-sent state when debounce is off. The donor
	// updates this snapshot every frame, but that also changes AMF's no-send path.
	if(Send || DebounceActive)
		m_aLastData[g_Config.m_ClDummy] = m_aInputData[g_Config.m_ClDummy];
	if(DebounceState.m_Jump)
		m_aInputData[g_Config.m_ClDummy].m_Jump = UnlatchedJump;
	if(DebounceState.m_Hook)
		m_aInputData[g_Config.m_ClDummy].m_Hook = UnlatchedHook;
	m_aInputDebounce[g_Config.m_ClDummy] = {};
	return Send ? sizeof(m_aInputData[0]) : 0;
}

void CControls::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	if(g_Config.m_ClAutoswitchWeaponsOutOfAmmo && !GameClient()->m_GameInfo.m_UnlimitedAmmo && GameClient()->m_Snap.m_pLocalCharacter)
	{
		// Keep track of ammo count, we know weapon ammo only when we switch to that weapon, this is tracked on server and protocol does not track that
		m_aAmmoCount[std::max(0, GameClient()->m_Snap.m_pLocalCharacter->m_Weapon % NUM_WEAPONS)] = GameClient()->m_Snap.m_pLocalCharacter->m_AmmoCount;
		// Autoswitch weapon if we're out of ammo
		if(m_aInputData[g_Config.m_ClDummy].m_Fire % 2 != 0 &&
			GameClient()->m_Snap.m_pLocalCharacter->m_AmmoCount == 0 &&
			GameClient()->m_Snap.m_pLocalCharacter->m_Weapon != WEAPON_HAMMER &&
			GameClient()->m_Snap.m_pLocalCharacter->m_Weapon != WEAPON_NINJA)
		{
			int Weapon;
			for(Weapon = WEAPON_LASER; Weapon > WEAPON_GUN; Weapon--)
			{
				if(Weapon == GameClient()->m_Snap.m_pLocalCharacter->m_Weapon)
					continue;
				if(m_aAmmoCount[Weapon] > 0)
					break;
			}
			if(Weapon != GameClient()->m_Snap.m_pLocalCharacter->m_Weapon)
				m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = Weapon + 1;
		}
	}

	// update target pos
	if(GameClient()->m_Snap.m_pGameInfoObj && !GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		// make sure to compensate for smooth dyncam to ensure the cursor stays still in world space if zoomed
		vec2 DyncamOffsetDelta = GameClient()->m_Camera.m_DyncamTargetCameraOffset - GameClient()->m_Camera.m_aDyncamCurrentCameraOffset[g_Config.m_ClDummy];
		float Zoom = GameClient()->m_Camera.m_Zoom;
		m_aTargetPos[g_Config.m_ClDummy] = GameClient()->m_LocalCharacterPos + m_aMousePos[g_Config.m_ClDummy] - DyncamOffsetDelta + DyncamOffsetDelta / Zoom;
	}
	else if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_UsePosition)
	{
		m_aTargetPos[g_Config.m_ClDummy] = GameClient()->m_Snap.m_SpecInfo.m_Position + m_aMousePos[g_Config.m_ClDummy];
	}
	else
	{
		m_aTargetPos[g_Config.m_ClDummy] = m_aMousePos[g_Config.m_ClDummy];
	}
}

bool CControls::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(GameClient()->IsWorldPaused())
		return false;

	if(CursorType == IInput::CURSOR_JOYSTICK && g_Config.m_InpControllerAbsolute && GameClient()->m_Snap.m_pGameInfoObj && !GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		vec2 AbsoluteDirection;
		if(Input()->GetActiveJoystick()->Absolute(&AbsoluteDirection.x, &AbsoluteDirection.y))
		{
			m_aMousePos[g_Config.m_ClDummy] = AbsoluteDirection * GetMaxMouseDistance();
			GameClient()->m_Controls.m_aMouseInputType[g_Config.m_ClDummy] = CControls::EMouseInputType::ABSOLUTE;
		}
		return true;
	}

	float Factor = 1.0f;
	if(g_Config.m_ClDyncam && g_Config.m_ClDyncamMousesens)
	{
		Factor = g_Config.m_ClDyncamMousesens / 100.0f;
	}
	else
	{
		switch(CursorType)
		{
		case IInput::CURSOR_MOUSE:
			Factor = g_Config.m_InpMousesens / 100.0f;
			break;
		case IInput::CURSOR_JOYSTICK:
			Factor = g_Config.m_InpControllerSens / 100.0f;
			break;
		default:
			dbg_assert_failed("CControls::OnCursorMove CursorType %d", (int)CursorType);
		}
	}

	if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
		Factor *= GameClient()->m_Camera.m_Zoom;
	const int State = Client()->State();
	const bool IsActiveGameplay = State == IClient::STATE_ONLINE || State == IClient::STATE_DEMOPLAYBACK;
	if(AmfAspectRatioPolicy::ShouldScaleCursor(g_Config.m_AmfCustomAspectRatioCursorNative != 0,
		GameClient()->IsAspectRatioBlocked(), g_Config.m_AmfCustomAspectRatioApplyMode, IsActiveGameplay))
	{
		const float ForcedAspect = AmfAspectRatioPolicy::EffectiveAspectRatio(g_Config.m_AmfCustomAspectRatioMode,
			g_Config.m_AmfCustomAspectRatio, g_Config.m_AmfCustomAspectRatioNum, g_Config.m_AmfCustomAspectRatioDen);
		const int ScreenWidth = Graphics()->ScreenWidth();
		const int ScreenHeight = Graphics()->ScreenHeight();
		if(ForcedAspect > 0.0f && ScreenWidth > 0 && ScreenHeight > 0)
		{
			float ForcedWidth, ForcedHeight, NativeWidth, NativeHeight;
			Graphics()->CalcScreenParams(ForcedAspect, 1.0f, &ForcedWidth, &ForcedHeight);
			Graphics()->CalcScreenParams((float)ScreenWidth / ScreenHeight, 1.0f, &NativeWidth, &NativeHeight);
			const vec2 Scaled = AmfAspectRatioPolicy::ScaleCursorDelta(vec2(x, y), ForcedWidth, ForcedHeight, NativeWidth, NativeHeight);
			x = Scaled.x;
			y = Scaled.y;
		}
	}

	m_aMousePos[g_Config.m_ClDummy] += vec2(x, y) * Factor;
	GameClient()->m_Controls.m_aMouseInputType[g_Config.m_ClDummy] = CControls::EMouseInputType::RELATIVE;
	ClampMousePos();
	return true;
}

void CControls::ClampMousePos()
{
	if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
	{
		m_aMousePos[g_Config.m_ClDummy].x = std::clamp(m_aMousePos[g_Config.m_ClDummy].x, -201.0f * 32, (Collision()->GetWidth() + 201.0f) * 32.0f);
		m_aMousePos[g_Config.m_ClDummy].y = std::clamp(m_aMousePos[g_Config.m_ClDummy].y, -201.0f * 32, (Collision()->GetHeight() + 201.0f) * 32.0f);
	}
	else
	{
		const float MouseMin = GetMinMouseDistance();
		const float MouseMax = GetMaxMouseDistance();

		float MouseDistance = length(m_aMousePos[g_Config.m_ClDummy]);
		if(MouseDistance < 0.001f)
		{
			m_aMousePos[g_Config.m_ClDummy].x = 0.001f;
			m_aMousePos[g_Config.m_ClDummy].y = 0;
			MouseDistance = 0.001f;
		}
		if(MouseDistance < MouseMin)
			m_aMousePos[g_Config.m_ClDummy] = normalize_pre_length(m_aMousePos[g_Config.m_ClDummy], MouseDistance) * MouseMin;
		MouseDistance = length(m_aMousePos[g_Config.m_ClDummy]);
		if(MouseDistance > MouseMax)
			m_aMousePos[g_Config.m_ClDummy] = normalize_pre_length(m_aMousePos[g_Config.m_ClDummy], MouseDistance) * MouseMax;

		if(g_Config.m_TcLimitMouseToScreen)
		{
			float Width, Height;
			Graphics()->CalcScreenParams(Graphics()->ScreenAspect(), 1.0f, &Width, &Height);
			Height /= 2.0f;
			Width /= 2.0f;
			if(g_Config.m_TcLimitMouseToScreen == 2)
				Width = Height;
			m_aMousePos[g_Config.m_ClDummy].y = std::clamp(m_aMousePos[g_Config.m_ClDummy].y, -Height, Height);
			m_aMousePos[g_Config.m_ClDummy].x = std::clamp(m_aMousePos[g_Config.m_ClDummy].x, -Width, Width);
		}
	}
}

float CControls::GetMinMouseDistance() const
{
	return g_Config.m_ClDyncam ? g_Config.m_ClDyncamMinDistance : g_Config.m_ClMouseMinDistance;
}

float CControls::GetMaxMouseDistance() const
{
	float CameraMaxDistance = 200.0f;
	float FollowFactor = (g_Config.m_ClDyncam ? g_Config.m_ClDyncamFollowFactor : g_Config.m_ClMouseFollowfactor) / 100.0f;
	float DeadZone = g_Config.m_ClDyncam ? g_Config.m_ClDyncamDeadzone : g_Config.m_ClMouseDeadzone;
	float MaxDistance = g_Config.m_ClDyncam ? g_Config.m_ClDyncamMaxDistance : g_Config.m_ClMouseMaxDistance;
	return std::min(FollowFactor != 0.0f ? CameraMaxDistance / FollowFactor + DeadZone : MaxDistance, MaxDistance);
}

int CControls::ResolveMovementDirection(int Dummy, bool LeftPressed, bool RightPressed, bool UpdateState)
{
	if(UpdateState)
		UpdateSnapTapState(Dummy, LeftPressed, RightPressed);

	if(IsSnapTapActive() || !UseGammaInputMovement())
		return ResolveSnapTapDirection(Dummy, LeftPressed, RightPressed);

	int Direction = 0;
	if(LeftPressed && !RightPressed)
		Direction = -1;
	if(!LeftPressed && RightPressed)
		Direction = 1;
	return Direction;
}

bool CControls::IsSnapTapActive() const
{
	return g_Config.m_AmfSnapTap != 0 &&
		!GameClient()->IsSnapTapBlockedByCommunity();
}

bool CControls::UseGammaInputMovement() const
{
	return false;
}

void CControls::UpdateSnapTapState(int Dummy, bool LeftPressed, bool RightPressed)
{
	const int64_t Now = time_get();
	if(LeftPressed && !m_aSnapTapPrevLeft[Dummy])
	{
		m_aSnapTapLastPressedDirection[Dummy] = -1;
		m_aSnapTapLastPressedTime[Dummy] = Now;
	}
	if(RightPressed && !m_aSnapTapPrevRight[Dummy])
	{
		m_aSnapTapLastPressedDirection[Dummy] = 1;
		m_aSnapTapLastPressedTime[Dummy] = Now;
	}

	m_aSnapTapPrevLeft[Dummy] = LeftPressed ? 1 : 0;
	m_aSnapTapPrevRight[Dummy] = RightPressed ? 1 : 0;
}

int CControls::ResolveSnapTapDirection(int Dummy, bool LeftPressed, bool RightPressed)
{
	if(LeftPressed == RightPressed)
	{
		if(!LeftPressed)
		{
			m_aSnapTapAppliedDirection[Dummy] = 0;
			return 0;
		}

		if(!IsSnapTapActive())
			return 0;

		int CandidateDirection = m_aSnapTapLastPressedDirection[Dummy];
		if(CandidateDirection != -1 && CandidateDirection != 1)
			CandidateDirection = m_aSnapTapAppliedDirection[Dummy] != 0 ? m_aSnapTapAppliedDirection[Dummy] : -1;

		if(m_aSnapTapAppliedDirection[Dummy] == 0)
		{
			m_aSnapTapAppliedDirection[Dummy] = CandidateDirection;
		}
		else if(m_aSnapTapAppliedDirection[Dummy] != CandidateDirection)
		{
			const int64_t Delay = (time_freq() * (int64_t)g_Config.m_AmfSnapTapDelay) / 1000;
			if(time_get() - m_aSnapTapLastPressedTime[Dummy] >= Delay)
				m_aSnapTapAppliedDirection[Dummy] = CandidateDirection;
		}

		return m_aSnapTapAppliedDirection[Dummy];
	}

	m_aSnapTapAppliedDirection[Dummy] = LeftPressed ? -1 : 1;
	return m_aSnapTapAppliedDirection[Dummy];
}

bool CControls::CheckNewInput()
{
	if(g_Config.m_AmfInputMode == AMF_INPUTS_SALATIK && g_Config.m_AmfSalatikInputOffset > 0)
	{
		const int Dummy = g_Config.m_ClDummy;
		CNetObj_PlayerInput TestInput = m_aInputData[Dummy];
		const bool LeftPressed = m_aInputDirectionLeft[Dummy] != 0;
		const bool RightPressed = m_aInputDirectionRight[Dummy] != 0;
		TestInput.m_Direction = ResolveMovementDirection(Dummy, LeftPressed, RightPressed, /*UpdateState=*/false);
		ApplyInputDebounce(Dummy, TestInput);
		if(g_Config.m_ClSubTickAiming)
		{
			TestInput.m_TargetX = (int)m_aMousePos[Dummy].x;
			TestInput.m_TargetY = (int)m_aMousePos[Dummy].y;
		}

		const CNetObj_PlayerInput &OldInput = m_aFastInput[Dummy];
		const bool NewInput = OldInput.m_Direction != TestInput.m_Direction ||
			OldInput.m_PlayerFlags != TestInput.m_PlayerFlags ||
			OldInput.m_Fire != TestInput.m_Fire ||
			OldInput.m_Hook != TestInput.m_Hook ||
			OldInput.m_Jump != TestInput.m_Jump ||
			OldInput.m_NextWeapon != TestInput.m_NextWeapon ||
			OldInput.m_PrevWeapon != TestInput.m_PrevWeapon;
		m_aFastInput[Dummy] = TestInput;
		return NewInput;
	}

	// Saiko+ keeps a continuously refreshed local fast-input snapshot, matching
	// the donor path. Keep this separate from the existing Saiko branch below so
	// its established movement handling remains unchanged.
	if(g_Config.m_AmfInputMode == AMF_INPUTS_SAIKO_PLUS && g_Config.m_AmfSaikoPlusInputAmount > 0)
	{
		CNetObj_PlayerInput TestInput = m_aInputData[g_Config.m_ClDummy];
		TestInput.m_Direction = 0;
		if(m_aInputDirectionLeft[g_Config.m_ClDummy] && !m_aInputDirectionRight[g_Config.m_ClDummy])
			TestInput.m_Direction = -1;
		if(!m_aInputDirectionLeft[g_Config.m_ClDummy] && m_aInputDirectionRight[g_Config.m_ClDummy])
			TestInput.m_Direction = 1;
		ApplyInputDebounce(g_Config.m_ClDummy, TestInput);

		bool NewInput = false;
		if(m_aFastInput[g_Config.m_ClDummy].m_Direction != TestInput.m_Direction)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_Hook != TestInput.m_Hook)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_Fire != TestInput.m_Fire)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_Jump != TestInput.m_Jump)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_NextWeapon != TestInput.m_NextWeapon)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_PrevWeapon != TestInput.m_PrevWeapon)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_WantedWeapon != TestInput.m_WantedWeapon)
			NewInput = true;

		if(g_Config.m_ClSubTickAiming)
		{
			TestInput.m_TargetX = (int)m_aMousePos[g_Config.m_ClDummy].x;
			TestInput.m_TargetY = (int)m_aMousePos[g_Config.m_ClDummy].y;
		}

		m_aFastInput[g_Config.m_ClDummy] = TestInput;
		return NewInput;
	}

	if(g_Config.m_AmfInputMode == AMF_INPUTS_SAIKO && g_Config.m_AmfSaikoInputAmount > 0)
	{
		CNetObj_PlayerInput TestInput = m_aInputData[g_Config.m_ClDummy];
		const bool LeftPressed = m_aInputDirectionLeft[g_Config.m_ClDummy] != 0;
		const bool RightPressed = m_aInputDirectionRight[g_Config.m_ClDummy] != 0;
		TestInput.m_Direction = ResolveMovementDirection(g_Config.m_ClDummy, LeftPressed, RightPressed, /*UpdateState=*/false);
		ApplyInputDebounce(g_Config.m_ClDummy, TestInput);

		bool NewInput = false;
		if(m_aFastInput[g_Config.m_ClDummy].m_Direction != TestInput.m_Direction)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_Hook != TestInput.m_Hook)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_Fire != TestInput.m_Fire)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_Jump != TestInput.m_Jump)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_NextWeapon != TestInput.m_NextWeapon)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_PrevWeapon != TestInput.m_PrevWeapon)
			NewInput = true;
		if(m_aFastInput[g_Config.m_ClDummy].m_WantedWeapon != TestInput.m_WantedWeapon)
			NewInput = true;

		if(g_Config.m_ClSubTickAiming)
		{
			TestInput.m_TargetX = (int)m_aMousePos[g_Config.m_ClDummy].x;
			TestInput.m_TargetY = (int)m_aMousePos[g_Config.m_ClDummy].y;
		}

		m_aFastInput[g_Config.m_ClDummy] = TestInput;
		return NewInput;
	}

	bool NewInput[2] = {};
	for(int Dummy = 0; Dummy < NUM_DUMMIES; Dummy++)
	{
		CNetObj_PlayerInput TestInput = m_aInputData[Dummy];
		if(Dummy == g_Config.m_ClDummy)
		{
			const bool LeftPressed = m_aInputDirectionLeft[Dummy] != 0;
			const bool RightPressed = m_aInputDirectionRight[Dummy] != 0;
			TestInput.m_Direction = ResolveMovementDirection(Dummy, LeftPressed, RightPressed, /*UpdateState=*/false);
			ApplyInputDebounce(Dummy, TestInput);
		}

		if(m_aFastInput[Dummy].m_Direction != TestInput.m_Direction)
			NewInput[Dummy] = true;
		if(m_aFastInput[Dummy].m_Hook != TestInput.m_Hook)
			NewInput[Dummy] = true;
		if(m_aFastInput[Dummy].m_Fire != TestInput.m_Fire)
			NewInput[Dummy] = true;
		if(m_aFastInput[Dummy].m_Jump != TestInput.m_Jump)
			NewInput[Dummy] = true;
		if(m_aFastInput[Dummy].m_NextWeapon != TestInput.m_NextWeapon)
			NewInput[Dummy] = true;
		if(m_aFastInput[Dummy].m_PrevWeapon != TestInput.m_PrevWeapon)
			NewInput[Dummy] = true;
		if(m_aFastInput[Dummy].m_WantedWeapon != TestInput.m_WantedWeapon)
			NewInput[Dummy] = true;

		// Before the hook input is sent, allow its aim to be repredicted on mouse movement.
		const bool RefreshHookAim = g_Config.m_TcFastInputRepredictHook && !g_Config.m_ClSubTickAiming &&
			Dummy == g_Config.m_ClDummy && TestInput.m_Hook && !m_aLastData[Dummy].m_Hook;
		bool SetMousePos = RefreshHookAim;
		// We need to be careful about how we manage the mouse position to avoid mispredicted hooks and fires
		// on the first tick that they activate before we know what mouse position we actually sent to the server
		if(Dummy == g_Config.m_ClDummy)
		{
			if(m_aFastInput[Dummy].m_Hook == 0 && TestInput.m_Hook == 1)
			{
				m_FastInputHookAction = true;
				SetMousePos = true;
			}
			if(m_aFastInput[Dummy].m_Fire != TestInput.m_Fire && TestInput.m_Fire % 2 == 1)
			{
				m_FastInputFireAction = true;
				SetMousePos = true;
			}
			if(!m_FastInputHookAction && !m_FastInputFireAction)
			{
				SetMousePos = true;
			}
		}

		if(SetMousePos)
		{
			TestInput.m_TargetX = (int)m_aMousePos[Dummy].x;
			TestInput.m_TargetY = (int)m_aMousePos[Dummy].y;
			if(RefreshHookAim && (TestInput.m_TargetX != m_aFastInput[Dummy].m_TargetX || TestInput.m_TargetY != m_aFastInput[Dummy].m_TargetY))
				NewInput[Dummy] = true;
		}
		else
		{
			TestInput.m_TargetX = m_aFastInput[Dummy].m_TargetX;
			TestInput.m_TargetY = m_aFastInput[Dummy].m_TargetY;
		}

		m_aFastInput[Dummy] = TestInput;
	}

	if(NewInput[0] || NewInput[1])
		return true;
	else
		return false;
}
