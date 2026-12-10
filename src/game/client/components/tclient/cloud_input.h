/* Copyright © 2026 BestProject Team */
#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_CLOUD_INPUT_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_CLOUD_INPUT_H

#include <base/vmath.h>

#include <cmath>
#include <cstddef>

#include <engine/client/enums.h>

#include <generated/protocol.h>

#include <game/client/component.h>

class CControls;
class CGameClient;

namespace CloudInputPolicy
{
inline constexpr bool UsePreInputAimAngles(bool CloudInputMode, bool FastInputOthers)
{
	return CloudInputMode && FastInputOthers;
}
} // namespace CloudInputPolicy

class CCloudInputOthersState
{
	bool m_ReceivedPreInput = false;

public:
	void Reset() { m_ReceivedPreInput = false; }
	bool HasReceivedPreInput() const { return m_ReceivedPreInput; }
	bool CanUseOthers(bool Enabled) const { return Enabled && m_ReceivedPreInput; }

	template<typename TClientData, std::size_t NumClients>
	void ResetPreInputs(TClientData (&aClients)[NumClients])
	{
		Reset();
		for(auto &Client : aClients)
			for(auto &PreInput : Client.m_aPreInputs)
				PreInput.m_IntendedTick = -1;
	}

	bool ApplyOffset(bool IsLocalClient, bool OthersEnabled, float SelfOffset, float OthersOffset, int &Tick, float &Intra) const
	{
		if(!IsLocalClient && !CanUseOthers(OthersEnabled))
			return false;

		const float Offset = IsLocalClient ? SelfOffset : OthersOffset;
		if(Offset <= 0.0f)
			return false;

		const int WholeTicks = (int)std::floor(Offset);
		const float OffsetIntra = Offset - (float)WholeTicks;
		const float CombinedIntra = Intra + OffsetIntra;
		const int CarryOverTicks = (int)std::floor(CombinedIntra);
		Tick += WholeTicks + CarryOverTicks;
		Intra = CombinedIntra - (float)CarryOverTicks;
		return true;
	}

	template<typename TClientData, std::size_t NumClients>
	bool StorePreInput(const CNetMsg_Sv_PreInput &PreInput, TClientData (&aClients)[NumClients])
	{
		if(PreInput.m_Owner < 0 || static_cast<std::size_t>(PreInput.m_Owner) >= NumClients || PreInput.m_IntendedTick < 0)
			return false;

		aClients[PreInput.m_Owner].m_aPreInputs[PreInput.m_IntendedTick % 200] = PreInput;
		m_ReceivedPreInput = true;
		return true;
	}

	template<typename TClientData, std::size_t NumClients>
	const CNetMsg_Sv_PreInput *FindPreInputForTick(const TClientData (&aClients)[NumClients], int ClientId, int Tick) const
	{
		if(ClientId < 0 || static_cast<std::size_t>(ClientId) >= NumClients || Tick < 0)
			return nullptr;

		const CNetMsg_Sv_PreInput &PreInput = aClients[ClientId].m_aPreInputs[Tick % 200];
		return PreInput.m_IntendedTick == Tick ? &PreInput : nullptr;
	}

	template<typename TClientData, std::size_t NumClients, typename TCharacter>
	bool ApplyPreInputForTick(const TClientData (&aClients)[NumClients], int ClientId, int Tick, bool Direct, TCharacter &Character) const
	{
		const CNetMsg_Sv_PreInput *pPreInput = FindPreInputForTick(aClients, ClientId, Tick);
		if(!pPreInput)
			return false;

		CNetObj_PlayerInput Input = {};
		Input.m_Direction = pPreInput->m_Direction;
		Input.m_TargetX = pPreInput->m_TargetX;
		Input.m_TargetY = pPreInput->m_TargetY;
		Input.m_Jump = pPreInput->m_Jump;
		Input.m_Fire = pPreInput->m_Fire;
		Input.m_Hook = pPreInput->m_Hook;
		Input.m_WantedWeapon = pPreInput->m_WantedWeapon;
		Input.m_NextWeapon = pPreInput->m_NextWeapon;
		Input.m_PrevWeapon = pPreInput->m_PrevWeapon;

		if(Direct)
			Character.OnDirectInput(&Input);
		else
			Character.OnPredictedInput(&Input);
		return true;
	}
};

// Cloud Input predicts the locally supplied player input ahead by a configurable
// fraction of a game tick. Text input remains on DDNet's regular line-input path.
class CCloudInput : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }

	bool IsActive() const;
	float Amount() const;
	int SelfTickOffset() const;
	int OthersTickOffset() const;
	CNetObj_PlayerInput &Input(int Dummy);
	const CNetObj_PlayerInput &Input(int Dummy) const;
	bool CheckNewInput(CControls &Controls);
	void ApplyOffset(const CGameClient &GameClient, int ClientId, int &Tick, float &Intra) const;
	bool TryGetPredPos(const CGameClient &GameClient, int ClientId, int Tick, float Intra, vec2 &OutPos) const;

private:
	CNetObj_PlayerInput m_aInput[NUM_DUMMIES] = {};
};

#endif
