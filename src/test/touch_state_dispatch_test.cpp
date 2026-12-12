#include <gtest/gtest.h>

#include <game/client/components/touch_state_dispatch.h>

TEST(TouchStateDispatch, DispatchesOneReleaseUpdateAfterLastFingerLeaves)
{
	CTouchStateDispatch Dispatch;

	EXPECT_FALSE(Dispatch.ShouldDispatch(false));
	EXPECT_TRUE(Dispatch.ShouldDispatch(true));
	EXPECT_TRUE(Dispatch.ShouldDispatch(true));
	EXPECT_TRUE(Dispatch.ShouldDispatch(false));
	EXPECT_FALSE(Dispatch.ShouldDispatch(false));
}
