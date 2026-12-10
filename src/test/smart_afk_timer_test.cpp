#include <game/client/components/smart_afk_timer.h>

#include <gtest/gtest.h>

TEST(SmartAfkTimer, FirstObservedSleepingPlayerUsesGreaterThanPrefix)
{
	using SmartAfkTimerPolicy::EObservation;
	EXPECT_EQ(SmartAfkTimerPolicy::Observe(false, false, false, true, true), EObservation::FIRST_SEEN_AFK);
	char aText[16];
	SmartAfkTimerPolicy::Format(aText, sizeof(aText), SmartAfkTimerPolicy::DisplaySeconds(1000, 1000, 1000), true);
	EXPECT_STREQ(aText, ">05:00");
	SmartAfkTimerPolicy::Format(aText, sizeof(aText), SmartAfkTimerPolicy::DisplaySeconds(2000, 1000, 1000), true);
	EXPECT_STREQ(aText, ">05:01");
}

TEST(SmartAfkTimer, ObservedAfkTransitionStartsAtFiveMinutesWithoutPrefix)
{
	using SmartAfkTimerPolicy::EObservation;
	EXPECT_EQ(SmartAfkTimerPolicy::Observe(true, true, false, true, true), EObservation::STARTED_AFK);
	char aText[16];
	SmartAfkTimerPolicy::Format(aText, sizeof(aText), SmartAfkTimerPolicy::DisplaySeconds(3000, 3000, 1000), false);
	EXPECT_STREQ(aText, "05:00");
	EXPECT_EQ(SmartAfkTimerPolicy::DisplaySeconds(5000, 3000, 1000), 302);
}

TEST(SmartAfkTimer, WakeDisconnectAndIdentityReuseResetTheTimer)
{
	using SmartAfkTimerPolicy::EObservation;
	EXPECT_EQ(SmartAfkTimerPolicy::Observe(true, true, true, true, false), EObservation::STOPPED_AFK);
	EXPECT_EQ(SmartAfkTimerPolicy::Observe(true, true, true, false, false), EObservation::RESET);
	EXPECT_EQ(SmartAfkTimerPolicy::Observe(true, false, true, true, true), EObservation::FIRST_SEEN_AFK);
	EXPECT_EQ(SmartAfkTimerPolicy::DisplaySeconds(7000, 7000, 1000), 300);
}

TEST(SmartAfkTimer, TextIsOnlyUpdatedWhenDisplayedSecondChanges)
{
	EXPECT_FALSE(SmartAfkTimerPolicy::ShouldUpdateText(300, 300));
	EXPECT_TRUE(SmartAfkTimerPolicy::ShouldUpdateText(300, 301));
	EXPECT_TRUE(SmartAfkTimerPolicy::ShouldUpdateText(-1, 300));
}
