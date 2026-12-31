#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_CLIENT_INDICATOR_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_CLIENT_INDICATOR_POLICY_H

#include <algorithm>

namespace AmfClientIndicatorPolicy
{
constexpr int CAT_STYLE_CLASSIC = 0;
constexpr int CAT_STYLE_LUNAR = 1;
constexpr int CAT_STYLE_FESTIVE = 2;
// Alpha-weighted visible-area match between the Classic UV crop (327x287)
// and the Lunar image (1238x1229). This preserves Lunar's native aspect ratio.
constexpr float LUNAR_VISIBLE_AREA_SCALE = 1.17357755f;
// Alpha-weighted visible-area match between the Classic UV crop and the
// Festive image (1254x1254). This preserves the Festive image's native aspect.
constexpr float FESTIVE_VISIBLE_AREA_SCALE = 1.16620689f;

inline bool IsLocalClientId(int ClientId, int MainClientId, int DummyClientId)
{
	return ClientId >= 0 && (ClientId == MainClientId || (DummyClientId >= 0 && ClientId == DummyClientId));
}

inline bool ShouldShowForRole(bool Enabled, bool IsLocalClient, int HideSelf, int HideOthers)
{
	if(!Enabled)
		return false;
	return IsLocalClient ? HideSelf == 0 : HideOthers == 0;
}

inline bool MigrateLegacyHideSelf(int &Position, int &HideSelf)
{
	if(Position != 2)
		return false;
	Position = 1;
	HideSelf = 1;
	return true;
}

struct SIconRect
{
	float m_X;
	float m_Y;
	float m_Width;
	float m_Height;
};

inline SIconRect FitTextureAspect(float BoundsX, float BoundsY, float BoundsWidth, float BoundsHeight, float Aspect)
{
	if(BoundsWidth <= 0.0f || BoundsHeight <= 0.0f || Aspect <= 0.0f)
		return {};

	const float HeightAtMaxWidth = BoundsWidth / Aspect;
	float Width;
	float Height;
	if(HeightAtMaxWidth <= BoundsHeight)
	{
		Width = BoundsWidth;
		Height = HeightAtMaxWidth;
	}
	else
	{
		Width = BoundsHeight * Aspect;
		Height = BoundsHeight;
	}
	return {BoundsX + (BoundsWidth - Width) / 2.0f, BoundsY + (BoundsHeight - Height) / 2.0f, Width, Height};
}

inline SIconRect ScaleAroundCenter(const SIconRect &Rect, float Scale)
{
	if(Rect.m_Width <= 0.0f || Rect.m_Height <= 0.0f || Scale <= 0.0f)
		return {};

	const float Width = Rect.m_Width * Scale;
	const float Height = Rect.m_Height * Scale;
	return {Rect.m_X + (Rect.m_Width - Width) / 2.0f, Rect.m_Y + (Rect.m_Height - Height) / 2.0f, Width, Height};
}

inline bool PreviewIconOnLeft(int IndicatorPosition)
{
	return IndicatorPosition == 0;
}

inline float NameplateIconHeight(float NameplateFontSize)
{
	return std::clamp(NameplateFontSize * 1.05f, 19.5f, 34.0f);
}

inline bool UsesLunarTexture(int Style, bool LunarTextureAvailable)
{
	return Style == CAT_STYLE_LUNAR && LunarTextureAvailable;
}

inline bool UsesFestiveTexture(int Style, bool FestiveTextureAvailable)
{
	return Style == CAT_STYLE_FESTIVE && FestiveTextureAvailable;
}
}

#endif
