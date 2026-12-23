#include "inputs.h"

#include <base/math.h>
#include <engine/shared/config.h>

#include <algorithm>
#include <cmath>

namespace
{
	float FastModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_FAST || g_Config.m_AmfFastInputAmount <= 0)
			return 0.0f;
		return g_Config.m_AmfFastInputAmount / 20.0f;
	}

	float BestModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_BEST || g_Config.m_AmfBestInputAmount <= 0)
			return 0.0f;
		float Offset = g_Config.m_AmfBestInputAmount / 100.0f;
		if(g_Config.m_AmfBestInputSmoothing > 0)
			Offset *= 1.0f - (g_Config.m_AmfBestInputSmoothing / 200.0f);
		if(g_Config.m_AmfBestInputLatencyComp > 0)
			Offset *= 1.0f + (g_Config.m_AmfBestInputLatencyComp / 100.0f);
		return Offset;
	}

	float SaikoModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_SAIKO || g_Config.m_AmfSaikoInputAmount <= 0)
			return 0.0f;
		return g_Config.m_AmfSaikoInputAmount / 100.0f;
	}

	float SaikoPlusModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_SAIKO_PLUS || g_Config.m_AmfSaikoPlusInputAmount <= 0)
			return 0.0f;
		return g_Config.m_AmfSaikoPlusInputAmount / 100.0f;
	}

	float DeltaModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_DELTA || g_Config.m_AmfDeltaInputAmount <= 0)
			return 0.0f;
		return g_Config.m_AmfDeltaInputAmount / 100.0f;
	}

	float FModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_F || g_Config.m_AmfFInputAmount <= 0)
			return 0.0f;
		return g_Config.m_AmfFInputAmount / 1000.0f;
	}

	float MeowModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_MEOW || g_Config.m_AmfMeowInputAmount <= 0)
			return 0.0f;
		return g_Config.m_AmfMeowInputAmount / 100.0f;
	}

	float SalatikModeOffsetTicks()
	{
		if(g_Config.m_AmfInputMode != AMF_INPUTS_SALATIK)
			return 0.0f;
		return TClientInputs::SalatikOffsetTicks(
			g_Config.m_AmfSalatikInputOffset,
			g_Config.m_AmfSalatikInputSmoothing,
			g_Config.m_AmfSalatikInputLatencyComp);
	}

} // namespace

int TClientInputs::CloudMovementDirection(bool LeftPressed, bool RightPressed, int ResolvedDirection)
{
	if(!LeftPressed && !RightPressed)
		return 0;
	return std::clamp(ResolvedDirection, -1, 1);
}

float TClientInputs::SalatikOffsetTicks(int OffsetHundredths, int SmoothingPercent, int LatencyCompensationPercent)
{
	const float Offset = std::clamp(OffsetHundredths, 0, 1000) / 100.0f;
	if(Offset <= 0.0f)
		return 0.0f;
	const float Smoothing = std::clamp(SmoothingPercent, 0, 100) / 200.0f;
	const float LatencyCompensation = std::clamp(LatencyCompensationPercent, 0, 50) / 100.0f;
	return Offset * (1.0f - Smoothing) * (1.0f + LatencyCompensation);
}

float TClientInputs::MeowOthersOffsetTicks(float OffsetTicks, bool Enabled)
{
	if(!Enabled || OffsetTicks <= 0.0f)
		return 0.0f;
	return std::min(OffsetTicks, 1.0f);
}

int TClientInputs::MeowOthersPredictionTicks(float OffsetTicks, bool Enabled)
{
	return Enabled && OffsetTicks > 0.0f ? 1 : 0;
}

float TClientInputs::OffsetTicksForClient(float OffsetTicks, bool IsLocalClient)
{
	if(IsLocalClient)
		return OffsetTicks;
	if(g_Config.m_AmfInputMode == AMF_INPUTS_MEOW)
		return MeowOthersOffsetTicks(OffsetTicks, MeowOthers());
	if(g_Config.m_AmfInputMode == AMF_INPUTS_SALATIK && !SalatikOthers())
		return 0.0f;
	return OffsetTicks;
}

float TClientInputs::SalatikInterpolationAmount(float Fraction, float DeltaLength, int Mode)
{
	const float T = std::clamp(Fraction, 0.0f, 1.0f);
	const float Smooth = T * T * (3.0f - 2.0f * T);
	switch(std::clamp(Mode, 1, 3))
	{
	case 2:
		return Smooth;
	case 3:
		return T + (Smooth - T) * std::clamp(DeltaLength / 1000.0f, 0.0f, 1.0f);
	default:
		return T;
	}
}

float TClientInputs::EffectiveOffsetTicks()
{
	switch(g_Config.m_AmfInputMode)
	{
	case AMF_INPUTS_FAST: return FastModeOffsetTicks();
	case AMF_INPUTS_BEST: return BestModeOffsetTicks();
	case AMF_INPUTS_SAIKO: return SaikoModeOffsetTicks();
	case AMF_INPUTS_SAIKO_PLUS: return SaikoPlusModeOffsetTicks();
	case AMF_INPUTS_DELTA: return DeltaModeOffsetTicks();
	case AMF_INPUTS_F: return FModeOffsetTicks();
	case AMF_INPUTS_MEOW: return MeowModeOffsetTicks();
	case AMF_INPUTS_SALATIK: return SalatikModeOffsetTicks();
	default: return 0.0f;
	}
}

int TClientInputs::PredictionTicks(float OffsetTicks)
{
	if(OffsetTicks <= 0.0f)
		return 0;
	// BestClient's Saiko+ path predicts one additional local tick so the
	// selected input is visible immediately. Other modes retain their
	// established rounding semantics.
	if(g_Config.m_AmfInputMode == AMF_INPUTS_SAIKO_PLUS)
		return (int)std::ceil(OffsetTicks + 1.0f);
	return (int)std::ceil(OffsetTicks);
}

int TClientInputs::PredictionTicksOthers(float OffsetTicks)
{
	if(g_Config.m_AmfInputMode == AMF_INPUTS_MEOW)
		return MeowOthersPredictionTicks(OffsetTicks, MeowOthers());
	if(g_Config.m_AmfInputMode == AMF_INPUTS_SAIKO_PLUS)
		return OffsetTicks <= 0.0f ? 0 : (int)std::ceil(OffsetTicks);
	if(g_Config.m_AmfInputMode == AMF_INPUTS_SALATIK && !SalatikOthers())
		return 0;
	return PredictionTicks(OffsetTicks);
}

void TClientInputs::ApplyOffset(float OffsetTicks, int &Tick, float &Intra)
{
	if(OffsetTicks <= 0.0f)
		return;
	const int WholeTicks = (int)OffsetTicks;
	const float OffsetIntra = OffsetTicks - WholeTicks;
	const float CombinedIntra = Intra + OffsetIntra;
	const int CarryOverTicks = (int)CombinedIntra;
	Tick += WholeTicks + CarryOverTicks;
	Intra = CombinedIntra - CarryOverTicks;
}

float TClientInputs::BestInterpolationAmount(float Fraction, float DeltaLength, bool Enable)
{
	if(!Enable)
		return Fraction;
	const int Mode = g_Config.m_AmfInputMode == AMF_INPUTS_SALATIK ?
		g_Config.m_AmfSalatikInputInterpolation : g_Config.m_AmfBestInputInterpolation;
	return SalatikInterpolationAmount(Fraction, DeltaLength, Mode);
}

vec2 TClientInputs::BestInterpolate(vec2 PrevPos, vec2 CurPos, float Fraction, bool Enable)
{
	return mix(PrevPos, CurPos, BestInterpolationAmount(Fraction, length(CurPos - PrevPos), Enable));
}

float TClientInputs::BestInterpolate(float PrevPos, float CurPos, float Fraction, bool Enable)
{
	return mix(PrevPos, CurPos, BestInterpolationAmount(Fraction, absolute(CurPos - PrevPos), Enable));
}

bool TClientInputs::FastOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_FAST && g_Config.m_AmfFastInputOthers != 0;
}

bool TClientInputs::BestOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_BEST && g_Config.m_AmfBestInputOthers != 0;
}

bool TClientInputs::SaikoOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_SAIKO && g_Config.m_AmfSaikoInputOthers != 0;
}

bool TClientInputs::SaikoPlusOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_SAIKO_PLUS && g_Config.m_AmfSaikoPlusInputOthers != 0;
}

bool TClientInputs::DeltaOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_DELTA && g_Config.m_AmfDeltaInputOthers != 0;
}

bool TClientInputs::FOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_F && g_Config.m_AmfFInputOthers != 0;
}

bool TClientInputs::CloudOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_CLOUD && g_Config.m_AmfCloudInputOthers != 0;
}

bool TClientInputs::MeowOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_MEOW && g_Config.m_AmfMeowInputOthers != 0;
}

bool TClientInputs::SalatikOthers()
{
	return g_Config.m_AmfInputMode == AMF_INPUTS_SALATIK && g_Config.m_AmfSalatikInputOthers != 0;
}

bool TClientInputs::AnyOthers()
{
	return FastOthers() || BestOthers() || SaikoOthers() || SaikoPlusOthers() || DeltaOthers() || FOthers() || CloudOthers() || MeowOthers() || SalatikOthers();
}

bool TClientInputs::ImmediateOthers()
{
	return BestOthers() || SaikoOthers() || SaikoPlusOthers() || DeltaOthers() || MeowOthers() || SalatikOthers();
}

bool TClientInputs::UseHookLinkedOtherPrediction(bool HookLinked, bool ImprovedAntiping, bool RemoveAntipingInFreeze, bool LocalFrozen)
{
	return HookLinked && ImprovedAntiping && !(RemoveAntipingInFreeze && LocalFrozen);
}
