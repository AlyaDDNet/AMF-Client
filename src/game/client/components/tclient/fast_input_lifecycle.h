#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_FAST_INPUT_LIFECYCLE_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_FAST_INPUT_LIFECYCLE_H

namespace AmfFastInputLifecycle
{
template<typename TInput>
bool HasDiscreteInputChanged(const TInput &FastInput, const TInput &TestInput)
{
	return FastInput.m_Direction != TestInput.m_Direction ||
		FastInput.m_Hook != TestInput.m_Hook ||
		FastInput.m_Fire != TestInput.m_Fire ||
		FastInput.m_Jump != TestInput.m_Jump ||
		FastInput.m_NextWeapon != TestInput.m_NextWeapon ||
		FastInput.m_PrevWeapon != TestInput.m_PrevWeapon ||
		FastInput.m_WantedWeapon != TestInput.m_WantedWeapon;
}

inline void ResetActionFlags(bool &HookAction, bool &FireAction)
{
	HookAction = false;
	FireAction = false;
}

inline bool ShouldRefreshHookAim(
	bool Enabled, bool SubTickAiming, int Dummy, int ActiveDummy, bool HookPressed, bool LastHookPressed)
{
	return Enabled && !SubTickAiming && Dummy == ActiveDummy && HookPressed && !LastHookPressed;
}

inline bool ShouldSetMousePosition(
	bool IsLocalDummy, bool HookPressedEdge, bool FirePressedEdge,
	bool &HookAction, bool &FireAction, bool RefreshHookAim)
{
	bool SetMousePos = RefreshHookAim;
	if(IsLocalDummy)
	{
		if(HookPressedEdge)
		{
			HookAction = true;
			SetMousePos = true;
		}
		if(FirePressedEdge)
		{
			FireAction = true;
			SetMousePos = true;
		}
		if(!HookAction && !FireAction)
			SetMousePos = true;
	}
	return SetMousePos;
}

inline bool ShouldRepredictHookAim(bool RefreshHookAim, int TargetX, int TargetY, int FastTargetX, int FastTargetY)
{
	return RefreshHookAim && (TargetX != FastTargetX || TargetY != FastTargetY);
}
} // namespace AmfFastInputLifecycle

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_FAST_INPUT_LIFECYCLE_H
