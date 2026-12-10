#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FPS_DISPLAY_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FPS_DISPLAY_POLICY_H

#include <algorithm>
#include <cmath>

namespace AmfMaxFpsPolicy
{
struct SState
{
	float m_ShortestFrameTime = 1.0f;
	float m_Window = 0.0f;
	int m_MaxFps = 0;

	void Reset()
	{
		m_ShortestFrameTime = 1.0f;
		m_Window = 0.0f;
		m_MaxFps = 0;
	}
};

inline int Update(SState &State, float FrameTime)
{
	if(!std::isfinite(FrameTime) || FrameTime <= 0.0f)
		return State.m_MaxFps;

	State.m_ShortestFrameTime = std::min(State.m_ShortestFrameTime, FrameTime);
	State.m_Window += FrameTime;
	if(State.m_Window >= 0.5f)
	{
		const double Fps = 1.0 / static_cast<double>(State.m_ShortestFrameTime);
		State.m_MaxFps = static_cast<int>(std::lround(std::clamp(Fps, 1.0, 99999.0)));
		State.m_Window = 0.0f;
		State.m_ShortestFrameTime = 1.0f;
	}
	return State.m_MaxFps;
}
} // namespace AmfMaxFpsPolicy

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FPS_DISPLAY_POLICY_H
