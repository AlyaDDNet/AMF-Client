#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_WEATHER_ALGORITHMS_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_WEATHER_ALGORITHMS_H

#include <base/math.h>
#include <base/vmath.h>

#include <game/mapitems.h>

#include <algorithm>
#include <cmath>

namespace AmfWeatherAlgorithms
{
constexpr int THUNDERSTORM_WEATHER_KIND = 4;
constexpr int MAX_LIGHTNING_SEGMENTS = 32;
constexpr int MAX_LIGHTNING_COLLISION_SAMPLES_PER_SEGMENT = 16;
constexpr int LIGHTNING_IMPACT_PARTICLES = 3;
constexpr float LIGHTNING_EFFECT_LIFETIME = 0.42f;

inline float PercentScale(int Value)
{
	return std::clamp(Value, 25, 300) / 100.0f;
}

inline float ScaleSize(float Size, int Percent)
{
	return Size * PercentScale(Percent);
}

inline vec2 ScaleVelocity(vec2 Velocity, int Percent)
{
	return Velocity * PercentScale(Percent);
}

inline vec2 RainVelocity(float FallSpeed, int SpeedPercent, int TiltDegrees)
{
	const float Tilt = std::clamp(TiltDegrees, -75, 75) * (pi / 180.0f);
	return direction(pi / 2.0f - Tilt) * FallSpeed * PercentScale(SpeedPercent);
}

inline bool IsSolidTile(int Tile)
{
	return Tile == TILE_SOLID || Tile == TILE_NOHOOK;
}

inline bool IsRainWeather(int Kind)
{
	return Kind == 1 || Kind == THUNDERSTORM_WEATHER_KIND;
}

inline bool ShouldUpdateLightning(bool AtmosphereEnabled, int Kind)
{
	return AtmosphereEnabled && Kind == THUNDERSTORM_WEATHER_KIND;
}

inline float LightningInterval(float UnitRandom, int Intensity = 100)
{
	const float BaseInterval = 2.5f + std::clamp(UnitRandom, 0.0f, 1.0f) * 2.5f;
	const float IntensityScale = std::sqrt(PercentScale(Intensity));
	return std::clamp(BaseInterval / IntensityScale, 2.0f, 32.0f);
}

inline float LightningFlashAlpha(float Age)
{
	if(Age < 0.0f || Age >= LIGHTNING_EFFECT_LIFETIME)
		return 0.0f;
	const float Primary = std::clamp(Age / 0.012f, 0.0f, 1.0f) *
		std::clamp((0.20f - Age) / 0.18f, 0.0f, 1.0f);
	const float EchoAge = Age - 0.095f;
	const float Echo = 0.42f * std::clamp(EchoAge / 0.012f, 0.0f, 1.0f) *
		std::clamp((0.37f - Age) / 0.26f, 0.0f, 1.0f);
	return std::clamp(std::max(Primary, Echo), 0.0f, 1.0f);
}
} // namespace AmfWeatherAlgorithms

#endif
