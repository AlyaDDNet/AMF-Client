#include <game/client/components/particles_timing.h>

#include <gtest/gtest.h>

TEST(ParticlesTiming, ResetDropsElapsedTimeFromPreviousSession)
{
	CParticleRenderClock Clock;
	EXPECT_EQ(Clock.Advance(100), 0);
	EXPECT_EQ(Clock.Advance(116), 16);

	Clock.Reset();
	EXPECT_EQ(Clock.Advance(9000000), 0);
	EXPECT_EQ(Clock.Advance(9000017), 17);
}
