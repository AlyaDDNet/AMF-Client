/* Copyright © 2026 BestProject Team */
#ifndef GAME_CLIENT_COMPONENTS_FGF_WEATHER_H
#define GAME_CLIENT_COMPONENTS_FGF_WEATHER_H
#include <base/color.h>
#include <base/vmath.h>

#include <engine/graphics.h>

#include <game/client/component.h>
#include "fgf_glow.h"
#include "weather_algorithms.h"

#include <vector>

enum
{
	FGF_WEATHER_SNOW = 0,
	FGF_WEATHER_RAIN,
	FGF_WEATHER_FIREFLIES,
	FGF_WEATHER_DUST,
	FGF_WEATHER_THUNDERSTORM = AmfWeatherAlgorithms::THUNDERSTORM_WEATHER_KIND,
};

class CFgfWeather : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnInit() override;
	void OnReset() override;
	void OnRender() override;

private:
	static constexpr int MAX_DROPS = 1024;
	static constexpr int MAX_SPLASHES = 256;
	static constexpr int MAX_LIGHTNING_SEGMENTS = AmfWeatherAlgorithms::MAX_LIGHTNING_SEGMENTS;
	static constexpr int MAX_LIGHTNING_SPARKS = AmfWeatherAlgorithms::LIGHTNING_IMPACT_PARTICLES;

	struct CDrop
	{
		vec2 m_Pos;
		vec2 m_Vel;
		float m_Life;
		float m_LifeSpan;
		float m_Size;
		float m_Phase;
		bool m_Settled;
	};

	struct CSplash
	{
		vec2 m_Pos;
		vec2 m_Vel;
		float m_Life;
		float m_LifeSpan;
		float m_Size;
	};

	struct SLightningSegment
	{
		vec2 m_From;
		vec2 m_To;
		bool m_HitSolid;
	};

	struct SLightningSpark
	{
		vec2 m_Pos;
		vec2 m_Vel;
		float m_Life;
		float m_LifeSpan;
		float m_Length;
		float m_Width;
	};

	IGraphics::CTextureHandle m_GlowTexture;
	IGraphics::CTextureHandle m_BeamTexture;

	int m_Kind = FGF_WEATHER_SNOW;
	CDrop m_aDrops[MAX_DROPS];
	int m_NumDrops = 0;
	CSplash m_aSplashes[MAX_SPLASHES];
	int m_NumSplashes = 0;
	float m_SpawnAccumulator = 0.0f;
	float m_LastTime = 0.0f;
	bool m_MaskReady = false;
	int m_MaskOriginX = 0;
	int m_MaskOriginY = 0;
	int m_MaskWidth = 0;
	int m_MaskHeight = 0;
	std::vector<unsigned char> m_Solid;
	std::vector<int> m_AirTiles;
	SLightningSegment m_aLightningSegments[MAX_LIGHTNING_SEGMENTS];
	int m_NumLightningSegments = 0;
	SLightningSpark m_aLightningSparks[MAX_LIGHTNING_SPARKS];
	int m_NumLightningSparks = 0;
	float m_NextLightningTime = 0.0f;
	float m_LightningStartTime = 0.0f;
	vec2 m_LightningGlowPos;
	vec2 m_LightningSoundPos;
	vec2 m_LightningImpactPos;
	float m_LightningStrength = 1.0f;
	float m_ThunderDueTime = 0.0f;
	bool m_LightningScheduleReady = false;
	bool m_LightningActive = false;
	bool m_ThunderPending = false;
	bool m_HasLightningImpact = false;

	CDrop *NewDrop();
	void BuildMask(const CScreenRect &View);
	bool SolidAt(vec2 Pos) const;
	bool RandomAirPoint(const CScreenRect &View, vec2 &Pos) const;
	void Splash(vec2 Pos);
	void Spawn(const CScreenRect &View, float Passed, float Time);
	void Update(const CScreenRect &View, float Passed, float Time);
	void Draw(float Time);
	void UpdateLightning(const CScreenRect &View, float Time);
	void CreateLightning(const CScreenRect &View, float Time);
	bool AddLightningSegment(vec2 From, vec2 To, bool EmitImpactParticles);
	void SpawnLightningImpact(vec2 Pos);
	void DrawLightning(float Time);
	void AmbientDust();
};
#endif

