#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_UI_THEME_ANIMATION_SPEED_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_UI_THEME_ANIMATION_SPEED_H

#include <algorithm>

namespace AmfUiTheme
{
inline int ResolveAnimateSpeed(int ElementSpeed, int GlobalSpeed)
{
	return std::clamp(ElementSpeed < 0 ? GlobalSpeed : ElementSpeed, 0, 100);
}

template<typename TElements>
inline void SetAllElementAnimateSpeeds(TElements &Elements, int Speed)
{
	Speed = std::clamp(Speed, 0, 100);
	for(auto &Element : Elements)
	{
		if(Element.m_pAnimateSpeed != nullptr)
			*Element.m_pAnimateSpeed = Speed;
	}
}
} // namespace AmfUiTheme

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_UI_THEME_ANIMATION_SPEED_H
