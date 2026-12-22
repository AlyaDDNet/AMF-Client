#include "test.h"

#include <game/client/components/player_render_state.h>

#include <gtest/gtest.h>

TEST(DemoPlayerRender, DemoPlaybackUsesSnapshotFreezeStateForRecordedLocalPlayer)
{
	EXPECT_FALSE(PlayerRenderState::ShouldUsePredictedFreezeState(true, true));
	EXPECT_FALSE(PlayerRenderState::ShouldUsePredictedFreezeState(true, false));
}

TEST(DemoPlayerRender, LiveLocalPlayerKeepsPredictedFreezeState)
{
	EXPECT_TRUE(PlayerRenderState::ShouldUsePredictedFreezeState(false, true));
	EXPECT_FALSE(PlayerRenderState::ShouldUsePredictedFreezeState(false, false));
}

TEST(DemoPlayerRender, LocalFrozenSkinTracksPredictedFreezeAndNaturalUnfreeze)
{
	EXPECT_TRUE(PlayerRenderState::IsFrozenForSkin(false, true, 1, false));
	EXPECT_FALSE(PlayerRenderState::IsFrozenForSkin(false, true, 0, true));
}

TEST(DemoPlayerRender, InputTicksDoNotSwitchLocalSkinEarly)
{
	EXPECT_EQ(PlayerRenderState::LocalSkinFreezeEnd(true, 1, 0), 0);
	EXPECT_EQ(PlayerRenderState::LocalSkinFreezeEnd(true, 1, 42), 42);
	EXPECT_EQ(PlayerRenderState::LocalSkinFreezeEnd(true, 0, 0), 0);
	EXPECT_EQ(PlayerRenderState::LocalSkinFreezeEnd(false, 42, 0), 42);
	EXPECT_EQ(PlayerRenderState::LocalSkinFreezeEnd(false, 0, 42), 0);
}

TEST(DemoPlayerRender, DemoAndRemoteFrozenSkinsUseSnapshotState)
{
	EXPECT_TRUE(PlayerRenderState::IsFrozenForSkin(true, true, 0, true));
	EXPECT_FALSE(PlayerRenderState::IsFrozenForSkin(true, true, 1, false));
	EXPECT_TRUE(PlayerRenderState::IsFrozenForSkin(false, false, 0, true));
}

TEST(DemoPlayerRender, PausedOrSpectatingLocalPlayerUsesSnapshotFreezeState)
{
	EXPECT_TRUE(PlayerRenderState::ShouldUsePredictedFreezeState(false, true));
	EXPECT_FALSE(PlayerRenderState::ShouldUsePredictedFreezeState(false, true, true));
	EXPECT_FALSE(PlayerRenderState::ShouldUsePredictedFreezeState(true, true, true));
}

TEST(DemoPlayerRender, WorldIndicatorUsesTheSameSnapshotTeeVisibility)
{
	EXPECT_TRUE(PlayerRenderState::HasVisibleServerTee(true, true, true));
	EXPECT_FALSE(PlayerRenderState::HasVisibleServerTee(false, true, true));
	EXPECT_FALSE(PlayerRenderState::HasVisibleServerTee(true, false, true));
	EXPECT_FALSE(PlayerRenderState::HasVisibleServerTee(true, true, false));
	EXPECT_FALSE(PlayerRenderState::HasVisibleWorldTee(true, true, 0));
	EXPECT_TRUE(PlayerRenderState::HasVisibleWorldTee(true, true, 25));
	EXPECT_TRUE(PlayerRenderState::HasVisibleWorldTee(true, false, 0));
	EXPECT_FALSE(PlayerRenderState::HasVisibleWorldTee(false, false, 100));
}
