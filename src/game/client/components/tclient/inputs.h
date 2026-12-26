#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_INPUTS_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_INPUTS_H

#include <base/vmath.h>

namespace TClientInputs
{
	int CloudMovementDirection(bool LeftPressed, bool RightPressed, int ResolvedDirection);
	float SalatikOffsetTicks(int OffsetHundredths, int SmoothingPercent, int LatencyCompensationPercent);
	float MeowOthersOffsetTicks(float OffsetTicks, bool Enabled);
	int MeowOthersPredictionTicks(float OffsetTicks, bool Enabled);
	float OffsetTicksForClient(float OffsetTicks, bool IsLocalClient);
	float SalatikInterpolationAmount(float Fraction, float DeltaLength, int Mode);
	float EffectiveOffsetTicks();
	int PredictionTicks(float OffsetTicks);
	int PredictionTicksOthers(float OffsetTicks);
	void ApplyOffset(float OffsetTicks, int &Tick, float &Intra);

	float BestInterpolationAmount(float Fraction, float DeltaLength, bool Enable);
	vec2 BestInterpolate(vec2 PrevPos, vec2 CurPos, float Fraction, bool Enable);
	float BestInterpolate(float PrevPos, float CurPos, float Fraction, bool Enable);
	bool FastOthers();
	bool BestOthers();
	bool SaikoOthers();
	bool SaikoPlusOthers();
	bool DeltaOthers();
	bool FOthers();
	bool CloudOthers();
	bool MeowOthers();
	bool SalatikOthers();
	bool AnyOthers();
	bool ImmediateOthers();
	bool UseHookLinkedOtherPrediction(bool HookLinked, bool ImprovedAntiping, bool RemoveAntipingInFreeze, bool LocalFrozen);
	inline bool UpdateAntiPingPositionHistory(bool NewPredictedTick, vec2 PredictedPos, vec2 &LastPos)
	{
		if(!NewPredictedTick)
			return false;
		LastPos = PredictedPos;
		return true;
	}
} // namespace TClientInputs

#endif
