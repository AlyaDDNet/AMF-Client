#ifndef GAME_CLIENT_COMPONENTS_PARTICLES_TIMING_H
#define GAME_CLIENT_COMPONENTS_PARTICLES_TIMING_H

#include <cstdint>

class CParticleRenderClock
{
	std::int64_t m_LastRenderTime = 0;

public:
	void Reset()
	{
		m_LastRenderTime = 0;
	}

	std::int64_t Advance(std::int64_t Now)
	{
		const std::int64_t Delta = m_LastRenderTime == 0 ? 0 : Now - m_LastRenderTime;
		m_LastRenderTime = Now;
		return Delta;
	}
};

#endif
