#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_ASPECT_RATIO_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_ASPECT_RATIO_POLICY_H

#include <base/vmath.h>

#include <algorithm>

namespace AmfAspectRatioPolicy
{
inline bool IsBlockedByZoomPolicy(bool IsOnline, bool ZoomAllowed)
{
	return IsOnline && !ZoomAllowed;
}

inline bool ShouldScaleCursor(bool Enabled, bool AspectBlocked, int ApplyMode, bool IsActiveGameplay)
{
	return Enabled && !AspectBlocked && (ApplyMode == 1 || IsActiveGameplay);
}

inline bool ShouldDisableGameAspectForMusicPlayer(bool UseGameNoHudAspect, bool IsMusicPlayer)
{
	return UseGameNoHudAspect && IsMusicPlayer;
}

inline bool ShouldRestoreGameAspectAfterMusicPlayer(bool UseGameNoHudAspect, bool MusicPlayerAspectDisabled, bool IsMusicPlayer)
{
	return UseGameNoHudAspect && MusicPlayerAspectDisabled && !IsMusicPlayer;
}

inline float EffectiveAspectRatio(int Mode, int RatioHundredths, int Numerator, int Denominator)
{
	const int EffectiveMode = Mode >= 0 ? Mode : (RatioHundredths > 0 ? 1 : 0);
	if(EffectiveMode <= 0 || RatioHundredths < 100)
		return 0.0f;
	if(EffectiveMode == 2 && Numerator > 0 && Denominator > 0)
		return (float)Numerator / (float)Denominator;
	return RatioHundredths / 100.0f;
}

inline vec2 ScaleCursorDelta(vec2 Delta, float ForcedWidth, float ForcedHeight, float NativeWidth, float NativeHeight)
{
	if(ForcedWidth <= 0.0f || ForcedHeight <= 0.0f || NativeWidth <= 0.001f || NativeHeight <= 0.001f)
		return Delta;
	return vec2(Delta.x * ForcedWidth / NativeWidth, Delta.y * ForcedHeight / NativeHeight);
}
} // namespace AmfAspectRatioPolicy

#endif
