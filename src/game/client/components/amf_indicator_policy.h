#ifndef GAME_CLIENT_COMPONENTS_AMF_INDICATOR_POLICY_H
#define GAME_CLIENT_COMPONENTS_AMF_INDICATOR_POLICY_H

namespace AmfIndicatorPolicy
{
	constexpr int LOCAL = -1;
	constexpr int NONE = -2;

	constexpr bool ValidClient(int Id, int MaxClients)
	{
		return Id >= 0 && Id < MaxClients;
	}

	// A free-view camera has no player input to display.
	constexpr int ResolveTarget(bool Demo, bool LocalPlaying, bool Spectating, int SpectatorId, int DemoId, int LocalId, int MaxClients)
	{
		if(Demo)
		{
			if(ValidClient(DemoId, MaxClients))
				return DemoId;
			return !Spectating && ValidClient(LocalId, MaxClients) ? LocalId : NONE;
		}
		if(LocalPlaying)
			return LOCAL;
		return Spectating && ValidClient(SpectatorId, MaxClients) ? SpectatorId : NONE;
	}
}

#endif
