/* Copyright © 2026 BestProject Team */
#include "fgf_weather.h"

#include <base/math.h>

#include <engine/shared/config.h>

#include <base/time.h>

#include <generated/client_data.h>

#include <game/client/components/particles.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include "own_tee.h"
#include "weather_algorithms.h"

#include <algorithm>
#include <cmath>

static constexpr float VIEW_MARGIN = 120.0f;

void CFgfWeather::OnInit()
{
	m_GlowTexture = FgfGlow::CreateGlowTexture(Graphics());
	m_BeamTexture = FgfGlow::CreateBeamTexture(Graphics());
}

void CFgfWeather::OnReset()
{
	m_NumDrops = 0;
	m_NumSplashes = 0;
	m_SpawnAccumulator = 0.0f;
	m_NumLightningSegments = 0;
	m_NumLightningSparks = 0;
	m_NextLightningTime = 0.0f;
	m_LightningStartTime = 0.0f;
	m_LightningScheduleReady = false;
	m_LightningActive = false;
	m_ThunderPending = false;
	m_HasLightningImpact = false;
	m_LightningStrength = 1.0f;
	m_ThunderDueTime = 0.0f;
	m_MaskReady = false;
	m_Solid.clear();
	m_AirTiles.clear();
}

void CFgfWeather::BuildMask(const CScreenRect &View)
{
	const float Left = View.m_TopLeft.x - VIEW_MARGIN * 2.0f;
	const float Right = View.m_BottomRight.x + VIEW_MARGIN * 2.0f;
	const float Top = View.m_TopLeft.y - VIEW_MARGIN * 2.0f;
	const float Bottom = View.m_BottomRight.y + VIEW_MARGIN * 2.0f;
	const int X0 = std::max(0, std::min(round_to_int(Left), round_to_int(Right)) / 32);
	const int Y0 = std::max(0, std::min(round_to_int(Top), round_to_int(Bottom)) / 32);
	const int X1 = std::max(round_to_int(Left), round_to_int(Right)) / 32;
	const int Y1 = std::max(round_to_int(Top), round_to_int(Bottom)) / 32;
	const int Width = X1 - X0 + 1;
	const int Height = Y1 - Y0 + 1;
	if(Width <= 0 || Height <= 0 || Width > 400 || Height > 400)
	{
		m_MaskReady = false;
		m_Solid.clear();
		m_AirTiles.clear();
		return;
	}
	if(m_MaskReady && m_MaskOriginX == X0 && m_MaskOriginY == Y0 && m_MaskWidth == Width && m_MaskHeight == Height)
		return;

	const float SpawnLeft = View.m_TopLeft.x - VIEW_MARGIN;
	const float SpawnRight = View.m_BottomRight.x + VIEW_MARGIN;
	const float SpawnTop = View.m_TopLeft.y - VIEW_MARGIN;
	const float SpawnBottom = View.m_BottomRight.y + VIEW_MARGIN;
	m_MaskOriginX = X0;
	m_MaskOriginY = Y0;
	m_MaskWidth = Width;
	m_MaskHeight = Height;
	m_Solid.assign((size_t)Width * Height, 0);
	m_AirTiles.clear();
	m_AirTiles.reserve((size_t)Width * Height / 2);

	for(int y = 0; y < Height; y++)
	{
		for(int x = 0; x < Width; x++)
		{
			const int TileX = X0 + x;
			const int TileY = Y0 + y;
			const int Tile = Collision()->GetTile(TileX * 32 + 16, TileY * 32 + 16);
			const bool Solid = AmfWeatherAlgorithms::IsSolidTile(Tile);
			const int Index = y * Width + x;
			m_Solid[Index] = Solid ? 1 : 0;
			if(Solid)
				continue;
			const float TileLeft = TileX * 32.0f;
			const float TileRight = TileLeft + 31.0f;
			const float TileTop = TileY * 32.0f;
			const float TileBottom = TileTop + 31.0f;
			if(TileRight > SpawnLeft && TileLeft < SpawnRight && TileBottom > SpawnTop && TileTop < SpawnBottom)
				m_AirTiles.push_back(Index);
		}
	}
	m_MaskReady = true;
}

bool CFgfWeather::SolidAt(vec2 Pos) const
{
	if(!m_MaskReady)
		return Collision()->CheckPoint(Pos);
	const int TileX = round_to_int(Pos.x) / 32;
	const int TileY = round_to_int(Pos.y) / 32;
	const int LocalX = TileX - m_MaskOriginX;
	const int LocalY = TileY - m_MaskOriginY;
	if(LocalX < 0 || LocalY < 0 || LocalX >= m_MaskWidth || LocalY >= m_MaskHeight)
		return Collision()->CheckPoint(Pos);
	return m_Solid[LocalY * m_MaskWidth + LocalX] != 0;
}

bool CFgfWeather::RandomAirPoint(const CScreenRect &View, vec2 &Pos) const
{
	if(m_AirTiles.empty())
		return false;
	const float SpawnLeft = View.m_TopLeft.x - VIEW_MARGIN;
	const float SpawnRight = View.m_BottomRight.x + VIEW_MARGIN;
	const float SpawnTop = View.m_TopLeft.y - VIEW_MARGIN;
	const float SpawnBottom = View.m_BottomRight.y + VIEW_MARGIN;
	const int Count = (int)m_AirTiles.size();
	for(int Attempt = 0; Attempt < 8; Attempt++)
	{
		const int Index = m_AirTiles[std::min(Count - 1, (int)(random_float() * Count))];
		const int TileX = m_MaskOriginX + Index % m_MaskWidth;
		const int TileY = m_MaskOriginY + Index / m_MaskWidth;
		const float Left = std::max(SpawnLeft, TileX * 32.0f);
		const float Right = std::min(SpawnRight, TileX * 32.0f + 31.0f);
		const float TileTop = std::max(SpawnTop, TileY * 32.0f);
		const float TileBottom = std::min(SpawnBottom, TileY * 32.0f + 31.0f);
		if(Right <= Left || TileBottom <= TileTop)
			continue;
		Pos = vec2(random_float(Left, Right), random_float(TileTop, TileBottom));
		if(!SolidAt(Pos))
			return true;
	}
	return false;
}

CFgfWeather::CDrop *CFgfWeather::NewDrop()
{
	if(m_NumDrops >= MAX_DROPS)
		return nullptr;
	CDrop *pDrop = &m_aDrops[m_NumDrops++];
	*pDrop = CDrop{};
	return pDrop;
}

void CFgfWeather::Splash(vec2 Pos)
{
	const float Size = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherRainSize);
	const float Speed = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherRainSpeed);
	const int Count = 2 + (int)random_float(0.0f, 2.99f);
	for(int i = 0; i < Count && m_NumSplashes < MAX_SPLASHES; i++)
	{
		CSplash &Splash = m_aSplashes[m_NumSplashes++];
		Splash.m_Pos = Pos;
		Splash.m_Vel = vec2(random_float(-70.0f, 70.0f), random_float(-120.0f, -50.0f)) * Speed;
		Splash.m_Life = 0.0f;
		Splash.m_LifeSpan = random_float(0.2f, 0.35f);
		Splash.m_Size = random_float(2.0f, 3.2f) * Size;
	}
}

void CFgfWeather::Spawn(const CScreenRect &View, float Passed, float Time)
{
	const float Amount = g_Config.m_AmfWeatherAmount / 100.0f;
	const float Width = View.m_BottomRight.x - View.m_TopLeft.x + VIEW_MARGIN * 2.0f;
	const float Height = View.m_BottomRight.y - View.m_TopLeft.y + VIEW_MARGIN * 2.0f;
	const float Area = Width / 1400.0f;

	if(m_Kind == FGF_WEATHER_FIREFLIES)
	{
		const float Size = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherFireflySize);
		const float Speed = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherFireflySpeed);
		const int Wanted = std::min(MAX_DROPS, (int)(24.0f * Amount * Area * Height / 800.0f));
		for(int Tries = 0; m_NumDrops < Wanted && Tries < 8; Tries++)
		{
			const vec2 Pos(random_float(View.m_TopLeft.x - VIEW_MARGIN, View.m_BottomRight.x + VIEW_MARGIN),
				random_float(View.m_TopLeft.y - VIEW_MARGIN, View.m_BottomRight.y + VIEW_MARGIN));
			if(SolidAt(Pos))
				continue;
			CDrop *pDrop = NewDrop();
			pDrop->m_Pos = Pos;
			pDrop->m_Vel = direction(random_float(0.0f, 2.0f * pi)) * random_float(10.0f, 25.0f) * Speed;
			pDrop->m_LifeSpan = random_float(5.0f, 10.0f);
			pDrop->m_Size = random_float(0.8f, 1.2f) * Size;
			pDrop->m_Phase = random_float(0.0f, 2.0f * pi);
		}
		return;
	}

	const bool Snow = m_Kind == FGF_WEATHER_SNOW;
	const float Size = AmfWeatherAlgorithms::PercentScale(Snow ? g_Config.m_AmfWeatherSnowSize : g_Config.m_AmfWeatherRainSize);
	const float Speed = AmfWeatherAlgorithms::PercentScale(Snow ? g_Config.m_AmfWeatherSnowSpeed : g_Config.m_AmfWeatherRainSpeed);
	const float AverageLife = Snow ? 5.0f : 0.45f;
	const float Wanted = (Snow ? 110.0f : 170.0f) * Amount * Area * Height / 800.0f;
	m_SpawnAccumulator += Passed * Wanted / AverageLife;
	if(m_MaskReady && m_AirTiles.empty())
	{
		m_SpawnAccumulator = 0.0f;
		return;
	}
	const int TryLimit = m_MaskReady ? 48 : 400;
	int Tries = 0;
	while(m_SpawnAccumulator >= 1.0f && Tries < TryLimit)
	{
		Tries++;
		vec2 Pos(random_float(View.m_TopLeft.x - VIEW_MARGIN, View.m_BottomRight.x + VIEW_MARGIN),
			random_float(View.m_TopLeft.y - VIEW_MARGIN, View.m_BottomRight.y + VIEW_MARGIN));
		if(SolidAt(Pos) && !RandomAirPoint(View, Pos))
			continue;
		m_SpawnAccumulator -= 1.0f;
		CDrop *pDrop = NewDrop();
		if(!pDrop)
		{
			m_SpawnAccumulator = 0.0f;
			break;
		}
		pDrop->m_Pos = Pos;
		pDrop->m_Phase = random_float(0.0f, 2.0f * pi);
		if(Snow)
		{
			pDrop->m_Vel = vec2(random_float(-15.0f, 15.0f), random_float(35.0f, 70.0f)) * Speed;
			pDrop->m_LifeSpan = random_float(3.0f, 7.0f);
			pDrop->m_Size = random_float(3.0f, 7.0f) * Size;
		}
		else
		{
			pDrop->m_Vel = AmfWeatherAlgorithms::RainVelocity(random_float(850.0f, 1050.0f),
				g_Config.m_AmfWeatherRainSpeed, g_Config.m_AmfWeatherRainTilt);
			pDrop->m_LifeSpan = random_float(0.3f, 0.6f);
			pDrop->m_Size = random_float(0.8f, 1.2f) * Size;
		}
	}
	m_SpawnAccumulator = std::min(m_SpawnAccumulator, 5.0f);
}

void CFgfWeather::Update(const CScreenRect &View, float Passed, float Time)
{
	const float Left = View.m_TopLeft.x - VIEW_MARGIN * 2.0f;
	const float Right = View.m_BottomRight.x + VIEW_MARGIN * 2.0f;
	const float Top = View.m_TopLeft.y - VIEW_MARGIN * 2.0f;
	const float Bottom = View.m_BottomRight.y + VIEW_MARGIN * 2.0f;

	for(int i = 0; i < m_NumDrops;)
	{
		CDrop &Drop = m_aDrops[i];
		Drop.m_Life += Passed;
		bool Dead = Drop.m_Life >= Drop.m_LifeSpan ||
			    Drop.m_Pos.x < Left || Drop.m_Pos.x > Right || Drop.m_Pos.y < Top || Drop.m_Pos.y > Bottom;

		if(!Dead && !Drop.m_Settled)
		{
			vec2 Vel = Drop.m_Vel;
			if(m_Kind == FGF_WEATHER_SNOW)
			{
				const float Speed = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherSnowSpeed);
				Vel.x += std::sin(Time * 1.3f + Drop.m_Phase) * 25.0f * Speed;
			}
			else if(m_Kind == FGF_WEATHER_FIREFLIES)
			{
				const float SpeedScale = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherFireflySpeed);
				const float Turn = std::sin(Time * 0.7f + Drop.m_Phase * 3.0f) * 1.6f;
				const float Speed = length(Drop.m_Vel);
				Drop.m_Vel = direction(angle(Drop.m_Vel) + Turn * Passed) * Speed;
				Vel = Drop.m_Vel + vec2(0.0f, std::sin(Time * 2.1f + Drop.m_Phase) * 8.0f * SpeedScale);
			}

			const vec2 Next = Drop.m_Pos + Vel * Passed;
			if(SolidAt(Next))
			{
				if(AmfWeatherAlgorithms::IsRainWeather(m_Kind))
				{
					vec2 Hit = Drop.m_Pos;
					Collision()->IntersectLine(Drop.m_Pos, Next, &Hit, nullptr);
					Splash(Hit - vec2(0.0f, 1.0f));
					Dead = true;
				}
				else if(m_Kind == FGF_WEATHER_SNOW)
				{
					Drop.m_Settled = true;
					Drop.m_LifeSpan = Drop.m_Life + random_float(1.5f, 3.0f);
				}
				else
				{
					Drop.m_Vel = -Drop.m_Vel;
				}
			}
			else
				Drop.m_Pos = Next;
		}

		if(Dead)
		{
			Drop = m_aDrops[--m_NumDrops];
			continue;
		}
		i++;
	}

	for(int i = 0; i < m_NumSplashes;)
	{
		CSplash &Splash = m_aSplashes[i];
		Splash.m_Life += Passed;
		if(Splash.m_Life >= Splash.m_LifeSpan)
		{
			Splash = m_aSplashes[--m_NumSplashes];
			continue;
		}
		Splash.m_Vel.y += 600.0f * Passed;
		Splash.m_Pos += Splash.m_Vel * Passed;
		i++;
	}

	for(int i = 0; i < m_NumLightningSparks;)
	{
		SLightningSpark &Spark = m_aLightningSparks[i];
		Spark.m_Life += Passed;
		if(Spark.m_Life >= Spark.m_LifeSpan)
		{
			Spark = m_aLightningSparks[--m_NumLightningSparks];
			continue;
		}
		Spark.m_Vel.y += 100.0f * Passed;
		Spark.m_Pos += Spark.m_Vel * Passed;
		Spark.m_Vel *= std::pow(0.82f, Passed * 12.0f);
		i++;
	}
}

static ColorRGBA WeatherColor(int Kind)
{
	unsigned Packed = g_Config.m_AmfWeatherSnowColor;
	if(AmfWeatherAlgorithms::IsRainWeather(Kind))
		Packed = g_Config.m_AmfWeatherRainColor;
	else if(Kind == FGF_WEATHER_FIREFLIES)
		Packed = g_Config.m_AmfWeatherFireflyColor;
	return color_cast<ColorRGBA>(ColorHSLA(Packed));
}

void CFgfWeather::Draw(float Time)
{
	Graphics()->TextureSet(m_GlowTexture);
	const ColorRGBA Color = WeatherColor(m_Kind);

	if(m_Kind == FGF_WEATHER_FIREFLIES)
	{
		const ColorRGBA Core = FgfGlow::Whiten(Color, 0.55f);
		Graphics()->BlendAdditive();
		Graphics()->QuadsBegin();
		Graphics()->QuadsSetRotation(0.0f);
		for(int i = 0; i < m_NumDrops; i++)
		{
			const CDrop &Drop = m_aDrops[i];
			const float Fade = std::min(1.0f, std::min(Drop.m_Life, Drop.m_LifeSpan - Drop.m_Life) / 1.0f);
			const float Blink = std::pow(0.5f + 0.5f * std::sin(Time * 2.2f + Drop.m_Phase), 3.0f);
			const float Alpha = Fade * mix(0.15f, 1.0f, Blink);
			Graphics()->SetColor(Color.r, Color.g, Color.b, 0.45f * Alpha);
			IGraphics::CQuadItem Glow(Drop.m_Pos.x, Drop.m_Pos.y, 30.0f * Drop.m_Size, 30.0f * Drop.m_Size);
			Graphics()->QuadsDraw(&Glow, 1);
			Graphics()->SetColor(Core.r, Core.g, Core.b, Alpha);
			IGraphics::CQuadItem CoreQuad(Drop.m_Pos.x, Drop.m_Pos.y, 6.0f * Drop.m_Size, 6.0f * Drop.m_Size);
			Graphics()->QuadsDraw(&CoreQuad, 1);
		}
		Graphics()->QuadsEnd();
		Graphics()->BlendNormal();
		return;
	}

	if(m_Kind == FGF_WEATHER_SNOW)
	{
		const IGraphics::CTextureHandle FlakeTexture = GameClient()->m_ExtrasSkin.m_SpriteParticleSnowflake;
		const bool Sprite = g_Config.m_AmfWeatherSnowflakes != 0 && FlakeTexture.IsValid();
		Graphics()->TextureSet(Sprite ? FlakeTexture : m_GlowTexture);
		Graphics()->BlendNormal();
		Graphics()->QuadsBegin();
		Graphics()->QuadsSetSubset(0.0f, 0.0f, 1.0f, 1.0f);
		for(int i = 0; i < m_NumDrops; i++)
		{
			const CDrop &Drop = m_aDrops[i];
			const float Fade = std::clamp(std::min(Drop.m_Life / 0.5f, (Drop.m_LifeSpan - Drop.m_Life) / 1.0f), 0.0f, 1.0f);
			const float Spin = Drop.m_Phase + Time * (Drop.m_Phase < pi ? 0.4f : -0.4f);
			Graphics()->QuadsSetRotation(Sprite ? Spin : 0.0f);
			Graphics()->SetColor(Color.r, Color.g, Color.b, 0.9f * Fade);
			const float Size = Sprite ? Drop.m_Size * 3.4f : Drop.m_Size;
			IGraphics::CQuadItem Flake(Drop.m_Pos.x, Drop.m_Pos.y, Size, Size);
			Graphics()->QuadsDraw(&Flake, 1);
		}
		Graphics()->QuadsSetRotation(0.0f);
		Graphics()->QuadsEnd();
		return;
	}

	Graphics()->BlendNormal();
	Graphics()->QuadsBegin();
	for(int i = 0; i < m_NumDrops; i++)
	{
		const CDrop &Drop = m_aDrops[i];
		Graphics()->QuadsSetRotation(angle(Drop.m_Vel));
		const float Fade = std::clamp(std::min(Drop.m_Life / 0.06f, (Drop.m_LifeSpan - Drop.m_Life) / 0.06f), 0.0f, 1.0f);
		Graphics()->SetColor(Color.r, Color.g, Color.b, 0.55f * Drop.m_Size * Fade);
		IGraphics::CQuadItem Streak(Drop.m_Pos.x, Drop.m_Pos.y, 26.0f * Drop.m_Size, 2.2f);
		Graphics()->QuadsDraw(&Streak, 1);
	}
	Graphics()->QuadsSetRotation(0.0f);
	const ColorRGBA SplashColor = FgfGlow::Whiten(Color, 0.45f);
	for(int i = 0; i < m_NumSplashes; i++)
	{
		const CSplash &Splash = m_aSplashes[i];
		const float Fade = 1.0f - Splash.m_Life / Splash.m_LifeSpan;
		Graphics()->SetColor(SplashColor.r, SplashColor.g, SplashColor.b, 0.7f * Fade);
		IGraphics::CQuadItem Droplet(Splash.m_Pos.x, Splash.m_Pos.y, Splash.m_Size, Splash.m_Size);
		Graphics()->QuadsDraw(&Droplet, 1);
	}
	Graphics()->QuadsEnd();
	if(m_Kind == FGF_WEATHER_THUNDERSTORM)
		DrawLightning(Time);
}

bool CFgfWeather::AddLightningSegment(vec2 From, vec2 To, bool EmitImpactParticles)
{
	if(m_NumLightningSegments >= MAX_LIGHTNING_SEGMENTS)
		return true;
	if(SolidAt(From))
		return true;
	const vec2 Delta = To - From;
	const float SegmentLength = length(Delta);
	if(SegmentLength <= 0.01f)
		return false;

	vec2 CollisionPos, BeforeCollisionPos;
	const bool HitSolid = Collision()->IntersectLine(From, To, &CollisionPos, &BeforeCollisionPos) != 0;
	if(HitSolid)
	{
		vec2 FreePos = BeforeCollisionPos;
		vec2 SolidPos = CollisionPos;
		for(int Step = 0; Step < 5; ++Step)
		{
			const vec2 Mid = (FreePos + SolidPos) * 0.5f;
			if(SolidAt(Mid))
				SolidPos = Mid;
			else
				FreePos = Mid;
		}
		To = FreePos;
	}
	if(distance(From, To) > 0.01f)
		m_aLightningSegments[m_NumLightningSegments++] = {From, To, HitSolid};
	if(HitSolid && EmitImpactParticles && !m_HasLightningImpact)
	{
		m_HasLightningImpact = true;
		m_LightningImpactPos = To;
		SpawnLightningImpact(To);
	}
	return HitSolid;
}

void CFgfWeather::SpawnLightningImpact(vec2 Pos)
{
	m_NumLightningSparks = 0;
	for(int i = 0; i < MAX_LIGHTNING_SPARKS; ++i)
	{
		SLightningSpark &Spark = m_aLightningSparks[m_NumLightningSparks++];
		Spark.m_Pos = Pos;
		Spark.m_Vel = random_direction() * random_float(95.0f, 175.0f);
		Spark.m_Life = 0.0f;
		Spark.m_LifeSpan = random_float(0.16f, 0.27f);
		Spark.m_Length = random_float(8.0f, 14.0f);
		Spark.m_Width = random_float(1.0f, 1.7f);
	}
}

void CFgfWeather::CreateLightning(const CScreenRect &View, float Time)
{
	(void)Time;
	m_NumLightningSegments = 0;
	const float Left = View.m_TopLeft.x + 24.0f;
	const float Right = View.m_BottomRight.x - 24.0f;
	if(Right <= Left)
		return;

	const float ViewHeight = View.m_BottomRight.y - View.m_TopLeft.y;
	const float StartTop = View.m_TopLeft.y + 2.0f;
	const float StartBottom = std::min(View.m_BottomRight.y - 1.0f, StartTop + std::max(64.0f, ViewHeight * 0.20f));
	vec2 Start;
	bool FoundFreeStart = false;
	for(int Attempt = 0; Attempt < 24; ++Attempt)
	{
		Start = vec2(random_float(Left, Right), random_float(StartTop, StartBottom));
		if(!SolidAt(Start))
		{
			FoundFreeStart = true;
			break;
		}
	}
	if(!FoundFreeStart)
		return;

	const float Bottom = View.m_BottomRight.y + 55.0f;
	const int MainSegmentCount = round_to_int(random_float(9.0f, 13.0f));
	const float SegmentHeight = (Bottom - Start.y) / MainSegmentCount;
	const float BranchLeft = Left;
	const float BranchRight = Right;
	vec2 Current = Start;
	vec2 MainEnd = Start;
	for(int i = 0; i < MainSegmentCount && m_NumLightningSegments < MAX_LIGHTNING_SEGMENTS; ++i)
	{
		vec2 Next(
			std::clamp(Current.x + random_float(-43.0f, 43.0f), Left, Right),
			std::min(Bottom, Current.y + SegmentHeight * random_float(0.72f, 1.28f)));
		if(AddLightningSegment(Current, Next, true))
		{
			if(m_NumLightningSegments == 0)
				return;
			MainEnd = m_aLightningSegments[m_NumLightningSegments - 1].m_To;
			break;
		}
		Current = Next;
		MainEnd = Current;

		if((i == 2 || i == 5 || i == 8) && m_NumLightningSegments < MAX_LIGHTNING_SEGMENTS)
		{
			vec2 Branch = Current;
			const float Side = random_float() < 0.5f ? -1.0f : 1.0f;
			for(int BranchStep = 0; BranchStep < 3 && m_NumLightningSegments < MAX_LIGHTNING_SEGMENTS; ++BranchStep)
			{
				const vec2 BranchNext(
					std::clamp(Branch.x + Side * random_float(14.0f, 38.0f) + random_float(-6.0f, 6.0f), BranchLeft, BranchRight),
					Branch.y + SegmentHeight * random_float(0.28f, 0.56f));
				if(AddLightningSegment(Branch, BranchNext, true))
					break;
				Branch = BranchNext;
			}
		}
	}
	m_LightningGlowPos = (Start + MainEnd) * 0.5f;
	m_LightningSoundPos = MainEnd;
}

void CFgfWeather::UpdateLightning(const CScreenRect &View, float Time)
{
	if(!AmfWeatherAlgorithms::ShouldUpdateLightning(g_Config.m_AmfAtmosphere != 0, m_Kind))
		return;
	if(m_ThunderPending)
	{
		if(!g_Config.m_AmfWeatherThunder)
			m_ThunderPending = false;
		else if(Time >= m_ThunderDueTime)
		{
			const float Volume = std::clamp(0.72f * m_LightningStrength, 0.25f, 0.9f);
			GameClient()->m_Sounds.PlayAt(CSounds::CHN_WORLD, SOUND_AMF_THUNDER, Volume, m_LightningSoundPos);
			m_ThunderPending = false;
		}
	}
	if(!m_LightningScheduleReady)
	{
		m_NextLightningTime = Time + AmfWeatherAlgorithms::LightningInterval(random_float(), g_Config.m_AmfWeatherLightningIntensity);
		m_LightningScheduleReady = true;
		return;
	}
	if(m_LightningActive && Time - m_LightningStartTime < AmfWeatherAlgorithms::LIGHTNING_EFFECT_LIFETIME)
		return;
	m_LightningActive = false;
	if(Time < m_NextLightningTime)
		return;

	m_LightningStartTime = Time;
	const float VisualIntensity = std::sqrt(AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherLightningIntensity));
	m_LightningStrength = VisualIntensity * random_float(0.72f, 1.0f);
	m_HasLightningImpact = false;
	CreateLightning(View, Time);
	m_LightningActive = m_NumLightningSegments > 0;
	if(m_LightningActive)
	{
		m_ThunderPending = g_Config.m_AmfWeatherThunder != 0;
		m_ThunderDueTime = Time + random_float(0.20f, 0.75f);
	}
	m_NextLightningTime = Time + AmfWeatherAlgorithms::LightningInterval(random_float(), g_Config.m_AmfWeatherLightningIntensity);
}

void CFgfWeather::DrawLightning(float Time)
{
	if(!m_LightningActive)
		return;
	const float Flash = AmfWeatherAlgorithms::LightningFlashAlpha(Time - m_LightningStartTime);
	if(Flash <= 0.001f || m_NumLightningSegments <= 0)
		return;

	const float Strength = m_LightningStrength;
	Graphics()->TextureSet(m_GlowTexture);
	Graphics()->BlendAdditive();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(0.78f, 0.86f, 1.0f, std::min(0.18f, 0.12f * Strength) * Flash);
	const float GlowSize = 440.0f + 90.0f * std::min(Strength, 1.5f);
	IGraphics::CQuadItem Glow(m_LightningGlowPos.x - GlowSize * 0.5f, m_LightningGlowPos.y - GlowSize * 0.5f, GlowSize, GlowSize);
	Graphics()->QuadsDraw(&Glow, 1);
	if(m_HasLightningImpact)
	{
		Graphics()->SetColor(0.82f, 0.94f, 1.0f, std::min(0.40f, 0.30f * Strength) * Flash);
		IGraphics::CQuadItem ImpactGlow(m_LightningImpactPos.x - 28.0f, m_LightningImpactPos.y - 28.0f, 56.0f, 56.0f);
		Graphics()->QuadsDraw(&ImpactGlow, 1);
	}
	Graphics()->QuadsEnd();

	Graphics()->TextureSet(m_BeamTexture);
	Graphics()->BlendAdditive();
	Graphics()->QuadsBegin();
	for(int i = 0; i < m_NumLightningSegments; ++i)
	{
		const SLightningSegment &Segment = m_aLightningSegments[i];
		const vec2 Delta = Segment.m_To - Segment.m_From;
		const float Length = length(Delta);
		const vec2 Center = (Segment.m_From + Segment.m_To) * 0.5f;
		Graphics()->QuadsSetRotation(angle(Delta));
		const float OuterWidth = 5.0f + 1.5f * std::min(Strength, 1.5f);
		Graphics()->SetColor(0.50f, 0.68f, 1.0f, std::min(0.82f, 0.62f * Strength) * Flash);
		IGraphics::CQuadItem Outer(Center.x - Length * 0.5f, Center.y - OuterWidth * 0.5f, Length, OuterWidth);
		Graphics()->QuadsDraw(&Outer, 1);
	}
	Graphics()->QuadsSetRotation(0.0f);
	Graphics()->QuadsEnd();

	Graphics()->TextureSet(m_GlowTexture);
	Graphics()->QuadsBegin();
	for(int i = 1; i < m_NumLightningSegments; ++i)
	{
		const vec2 Pos = m_aLightningSegments[i].m_From;
		const float JointSize = 12.0f + 2.0f * std::min(Strength, 1.5f);
		Graphics()->SetColor(0.62f, 0.80f, 1.0f, 0.28f * Flash);
		IGraphics::CQuadItem Joint(Pos.x - JointSize * 0.5f, Pos.y - JointSize * 0.5f, JointSize, JointSize);
		Graphics()->QuadsDraw(&Joint, 1);
		const float CoreJointSize = 4.8f;
		Graphics()->SetColor(0.90f, 0.97f, 1.0f, 0.82f * Flash);
		IGraphics::CQuadItem CoreJoint(Pos.x - CoreJointSize * 0.5f, Pos.y - CoreJointSize * 0.5f, CoreJointSize, CoreJointSize);
		Graphics()->QuadsDraw(&CoreJoint, 1);
	}
	for(int i = 0; i < m_NumLightningSegments; ++i)
	{
		const SLightningSegment &Segment = m_aLightningSegments[i];
		if(!Segment.m_HitSolid)
			continue;
		const float CapSize = 10.0f + 2.0f * std::min(Strength, 1.5f);
		Graphics()->SetColor(0.72f, 0.88f, 1.0f, 0.45f * Flash);
		IGraphics::CQuadItem Cap(Segment.m_To.x - CapSize * 0.5f, Segment.m_To.y - CapSize * 0.5f, CapSize, CapSize);
		Graphics()->QuadsDraw(&Cap, 1);
		const float CoreCapSize = 4.8f;
		Graphics()->SetColor(0.94f, 0.98f, 1.0f, 0.88f * Flash);
		IGraphics::CQuadItem CoreCap(Segment.m_To.x - CoreCapSize * 0.5f, Segment.m_To.y - CoreCapSize * 0.5f, CoreCapSize, CoreCapSize);
		Graphics()->QuadsDraw(&CoreCap, 1);
	}
	Graphics()->QuadsEnd();

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	for(int i = 0; i < m_NumLightningSegments; ++i)
	{
		const SLightningSegment &Segment = m_aLightningSegments[i];
		const vec2 Delta = Segment.m_To - Segment.m_From;
		const float Length = length(Delta);
		const vec2 Center = (Segment.m_From + Segment.m_To) * 0.5f;
		Graphics()->QuadsSetRotation(angle(Delta));
		const float CoreWidth = 2.2f + 0.65f * std::min(Strength, 1.5f);
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, std::min(1.0f, 0.9f * Strength) * Flash);
		IGraphics::CQuadItem Core(Center.x - Length * 0.5f, Center.y - CoreWidth * 0.5f, Length, CoreWidth);
		Graphics()->QuadsDraw(&Core, 1);
	}
	for(int i = 0; i < m_NumLightningSparks; ++i)
	{
		const SLightningSpark &Spark = m_aLightningSparks[i];
		const float Progress = std::clamp(Spark.m_Life / Spark.m_LifeSpan, 0.0f, 1.0f);
		const float Remaining = 1.0f - Progress;
		const float Fade = Remaining * Remaining * (3.0f - 2.0f * Remaining);
		const float Speed = length(Spark.m_Vel);
		const vec2 Direction = Speed > 0.01f ? Spark.m_Vel / Speed : vec2(1.0f, 0.0f);
		const float Length = Spark.m_Length * mix(0.62f, 1.0f, Remaining);
		const vec2 Center = Spark.m_Pos - Direction * (Length * 0.5f);
		Graphics()->QuadsSetRotation(angle(Direction));
		Graphics()->SetColor(0.38f, 0.76f, 1.0f, 0.65f * Fade);
		IGraphics::CQuadItem SparkGlow(Center.x - Length * 0.5f, Center.y - 1.4f, Length, 2.8f);
		Graphics()->QuadsDraw(&SparkGlow, 1);
		Graphics()->SetColor(0.88f, 0.97f, 1.0f, Fade);
		const float CoreLength = Length * 0.72f;
		IGraphics::CQuadItem SparkCore(Center.x - CoreLength * 0.5f, Center.y - Spark.m_Width * 0.5f, CoreLength, Spark.m_Width);
		Graphics()->QuadsDraw(&SparkCore, 1);
	}
	Graphics()->QuadsSetRotation(0.0f);
	Graphics()->QuadsEnd();
	Graphics()->TextureClear();
	Graphics()->BlendNormal();
}

void CFgfWeather::AmbientDust()
{
	static int64_t s_LastUpdate = 0;
	const int64_t Now = time_get();
	const float Speed = GameClient()->GetAnimationPlaybackSpeed();
	if((Now - s_LastUpdate) / (float)time_freq() * Speed <= 1.0f / 5.0f)
		return;
	s_LastUpdate = Now;

	const vec2 Center = GameClient()->m_Camera.m_Center;
	const CScreenRect View = Graphics()->MapScreenToWorld(Center.x, Center.y, 100.0f, 100.0f, 100.0f,
		0.0f, 0.0f, Graphics()->ScreenAspect(), GameClient()->m_Camera.m_Zoom);
	const ColorRGBA Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_AmfAmbientDustColor));
	const int Amount = round_to_int(6.0f * g_Config.m_AmfAmbientDustAmount / 100.0f);
	const float Size = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherDustSize);
	const float DustSpeed = AmfWeatherAlgorithms::PercentScale(g_Config.m_AmfWeatherDustSpeed);

	for(int i = 0; i < Amount; i++)
	{
		const float LifeSpan = random_float(4.0f, 8.0f);
		const bool Sparkle = (i % 4) == 0;

		CParticle p;
		p.SetDefault();
		p.m_Spr = Sparkle ? SPRITE_PART_SPARKLE : SPRITE_PART_BALL;
		p.m_Pos = vec2(random_float(View.m_TopLeft.x, View.m_BottomRight.x), random_float(View.m_TopLeft.y, View.m_BottomRight.y));
		p.m_Vel = vec2(random_float(-14.0f, 14.0f), random_float(-18.0f, 6.0f)) * DustSpeed;
		p.m_LifeSpan = LifeSpan;
		p.m_StartSize = (Sparkle ? random_float(8.0f, 16.0f) : random_float(5.0f, 14.0f)) * Size;
		p.m_EndSize = 0.0f;
		p.m_Rot = random_angle();
		p.m_Rotspeed = random_float(-0.2f, 0.2f) * DustSpeed;
		p.m_Gravity = random_float(-4.0f, 2.0f) * DustSpeed;
		p.m_Friction = 1.0f;
		p.m_UseAlphaFading = true;
		p.m_StartAlpha = 0.5f;
		p.m_EndAlpha = 0.0f;
		p.m_Collides = false;
		p.m_Color = Color;
		GameClient()->m_Particles.Add(Sparkle ? CParticles::GROUP_TRAIL_EXTRA : CParticles::GROUP_PROJECTILE_TRAIL, &p, random_float(0.0f, LifeSpan));
	}
}

void CFgfWeather::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;
	if(AmfFxSuppressed(GameClient()))
		return;

	const float Time = LocalTime();
	const float Passed = std::clamp(Time - m_LastTime, 0.0f, 0.1f) * GameClient()->GetAnimationPlaybackSpeed();
	m_LastTime = Time;
	if(AmfFxSuppressed(GameClient()))
		return;

	if(!g_Config.m_AmfAtmosphere)
	{
		if(m_NumDrops != 0 || m_NumSplashes != 0 || m_LightningActive || m_LightningScheduleReady)
			OnReset();
		return;
	}

	const int Kind = std::clamp(g_Config.m_AmfWeather, 0, (int)FGF_WEATHER_THUNDERSTORM);
	if(Kind != m_Kind)
	{
		m_Kind = Kind;
		OnReset();
	}
	if(m_Kind == FGF_WEATHER_DUST)
	{
		AmbientDust();
		return;
	}

	const vec2 Center = GameClient()->m_Camera.m_Center;
	const CScreenRect View = Graphics()->MapScreenToWorld(Center.x, Center.y, 100.0f, 100.0f, 100.0f,
		0.0f, 0.0f, Graphics()->ScreenAspect(), GameClient()->m_Camera.m_Zoom);

	BuildMask(View);
	if(m_Kind == FGF_WEATHER_THUNDERSTORM)
		UpdateLightning(View, Time);
	Spawn(View, Passed, Time);
	Update(View, Passed, Time);
	Draw(Time);
}

