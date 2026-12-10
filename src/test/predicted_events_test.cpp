#include <engine/shared/config.h>
#include <game/client/prediction/gameworld.h>
#include <generated/protocol.h>

#include <gtest/gtest.h>

TEST(PredictedEvents, PendingSnapshotMatchRetainsExistingBehavior)
{
	CGameWorld World;
	const vec2 Position(128.0f, 256.0f);
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, Position, 4, 100, SOUND_GUN_FIRE);

	EXPECT_FALSE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, Position, -1, 101, SOUND_GUN_FIRE)));
	ASSERT_EQ(World.m_PredictedEvents.size(), 1U);
	EXPECT_FALSE(World.m_PredictedEvents.front().m_Handled);
}

TEST(PredictedEvents, AlreadyPlayedSnapshotMatchIsSuppressedAndConsumed)
{
	CGameWorld World;
	const vec2 Position(128.0f, 256.0f);
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, Position, 4, 100, SOUND_HOOK_ATTACH_PLAYER);
	World.m_PredictedEvents.back().m_Handled = true;

	EXPECT_TRUE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, Position, -1, 101, SOUND_HOOK_ATTACH_PLAYER)));
	EXPECT_TRUE(World.m_PredictedEvents.empty());
}

TEST(PredictedEvents, PlayerActionSoundMatchesSerializedIntegerPosition)
{
	CGameWorld World;
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, vec2(128.75f, 256.25f), 4, 100, SOUND_HAMMER_FIRE);
	World.m_PredictedEvents.back().m_Handled = true;

	EXPECT_TRUE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), -1, 101, SOUND_HAMMER_FIRE)));
	EXPECT_TRUE(World.m_PredictedEvents.empty());
}

TEST(PredictedEvents, OtherSoundWorldEventKeepsIntegerPositionMatching)
{
	CGameWorld World;
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, vec2(64.75f, 96.25f), 4, 100, SOUND_PICKUP_HEALTH);
	World.m_PredictedEvents.back().m_Handled = true;

	EXPECT_TRUE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(64.0f, 96.0f), -1, 101, SOUND_PICKUP_HEALTH)));
	EXPECT_TRUE(World.m_PredictedEvents.empty());
}

TEST(PredictedEvents, DifferentSnapshotPositionDoesNotConsumePrediction)
{
	CGameWorld World;
	const vec2 PredictedPosition(128.0f, 256.0f);
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, PredictedPosition, 4, 100, SOUND_HOOK_ATTACH_PLAYER);
	World.m_PredictedEvents.front().m_Handled = true;

	EXPECT_FALSE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(129.0f, 256.0f), -1, 101, SOUND_HOOK_ATTACH_PLAYER)));
	ASSERT_EQ(World.m_PredictedEvents.size(), 1U);
	EXPECT_EQ(World.m_PredictedEvents.front().m_Pos, PredictedPosition);
}

TEST(PredictedEvents, DifferentSoundDoesNotConsumePrediction)
{
	CGameWorld World;
	const vec2 Position(128.0f, 256.0f);
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, Position, 4, 100, SOUND_HOOK_ATTACH_PLAYER);
	World.m_PredictedEvents.front().m_Handled = true;

	EXPECT_FALSE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, Position, -1, 101, SOUND_HOOK_ATTACH_PLAYER + 1)));
	ASSERT_EQ(World.m_PredictedEvents.size(), 1U);
	EXPECT_EQ(World.m_PredictedEvents.front().m_ExtraInfo, SOUND_HOOK_ATTACH_PLAYER);
}

TEST(PredictedEvents, SnapshotEarlierThanPredictionDoesNotConsumeIt)
{
	CGameWorld World;
	const vec2 Position(128.0f, 256.0f);
	World.m_PredictedEvents.emplace_back(NETEVENTTYPE_SOUNDWORLD, Position, 4, 102, SOUND_HOOK_ATTACH_PLAYER);
	World.m_PredictedEvents.front().m_Handled = true;

	EXPECT_FALSE(World.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, Position, -1, 101, SOUND_HOOK_ATTACH_PLAYER)));
	ASSERT_EQ(World.m_PredictedEvents.size(), 1U);
	EXPECT_EQ(World.m_PredictedEvents.front().m_Tick, 102);
}

TEST(PredictedEvents, RepredictionKeepsPositionPartOfExistingEventIdentity)
{
	const int PreviousPredictEvents = g_Config.m_ClPredictEvents;
	g_Config.m_ClPredictEvents = 1;

	CGameWorld World;
	World.m_WorldConfig.m_PredictEvents = true;
	World.m_GameTick = 100;
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 4, 100, SOUND_GUN_FIRE));
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(129.0f, 257.0f), 4, 100, SOUND_GUN_FIRE));

	g_Config.m_ClPredictEvents = PreviousPredictEvents;
	EXPECT_EQ(World.m_PredictedEvents.size(), 2U);
}

TEST(PredictedEvents, RepredictionKeepsSameSoundFromDifferentActors)
{
	const int PreviousPredictEvents = g_Config.m_ClPredictEvents;
	g_Config.m_ClPredictEvents = 1;

	CGameWorld World;
	World.m_WorldConfig.m_PredictEvents = true;
	World.m_GameTick = 100;
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 4, 100, SOUND_GUN_FIRE));
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 5, 100, SOUND_GUN_FIRE));

	g_Config.m_ClPredictEvents = PreviousPredictEvents;
	EXPECT_EQ(World.m_PredictedEvents.size(), 2U);
}

TEST(PredictedEvents, RepredictionKeepsDifferentActionTicks)
{
	const int PreviousPredictEvents = g_Config.m_ClPredictEvents;
	g_Config.m_ClPredictEvents = 1;

	CGameWorld World;
	World.m_WorldConfig.m_PredictEvents = true;
	World.m_GameTick = 101;
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 4, 100, SOUND_GUN_FIRE));
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 4, 101, SOUND_GUN_FIRE));

	g_Config.m_ClPredictEvents = PreviousPredictEvents;
	EXPECT_EQ(World.m_PredictedEvents.size(), 2U);
}

TEST(PredictedEvents, SamePositionRepredictionRemainsDeduplicated)
{
	const int PreviousPredictEvents = g_Config.m_ClPredictEvents;
	g_Config.m_ClPredictEvents = 1;

	CGameWorld World;
	World.m_WorldConfig.m_PredictEvents = true;
	World.m_GameTick = 100;
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 4, 100, SOUND_GUN_FIRE));
	World.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, vec2(128.0f, 256.0f), 4, 100, SOUND_GUN_FIRE));

	g_Config.m_ClPredictEvents = PreviousPredictEvents;
	EXPECT_EQ(World.m_PredictedEvents.size(), 1U);
}

TEST(PredictedEvents, HandledStateSurvivesRegularWorldRestoreAtInputBoundary)
{
	const int PreviousPredictEvents = g_Config.m_ClPredictEvents;
	const vec2 Position(1999.0f, 5937.0f);
	const int aFastInputTicks[] = {0, 1, 2, 4};
	const int aPredictEvents[] = {0, 1};
	const int aSoundIds[] = {SOUND_GUN_FIRE, SOUND_SHOTGUN_FIRE, SOUND_GRENADE_FIRE, SOUND_LASER_FIRE, SOUND_NINJA_FIRE, SOUND_HAMMER_FIRE, SOUND_HOOK_ATTACH_PLAYER};

	for(const int PredictEvents : aPredictEvents) // Input OFF/ON is represented by zero/nonzero additional ticks.
	{
		g_Config.m_ClPredictEvents = PredictEvents;
		for(const int FastInputTicks : aFastInputTicks)
		{
			for(const int SoundId : aSoundIds)
			{
				CGameWorld PredictedWorld;
				CGameWorld RegularWorld;
				PredictedWorld.m_WorldConfig = {};
				RegularWorld.m_WorldConfig = {};
				PredictedWorld.m_WorldConfig.m_PredictEvents = PredictEvents != 0;
				PredictedWorld.m_GameTick = 12233461;
				PredictedWorld.CreatePredictedEvent(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, Position, 98, 12233460, SoundId));

				// The regular world snapshot is captured before dispatch at the boundary tick.
				RegularWorld.CopyWorldClean(&PredictedWorld);
				int AudioEngineCalls = 0;
				auto DispatchPredictedEvents = [&AudioEngineCalls](CGameWorld &World, int Tick) {
					for(auto &Event : World.m_PredictedEvents)
						if(!Event.m_Handled && Event.m_Tick <= Tick)
						{
							++AudioEngineCalls;
							Event.m_Handled = true;
						}
				};
				DispatchPredictedEvents(PredictedWorld, 12233461);

				if(FastInputTicks > 0)
				{
					RegularWorld.m_PredictedEvents = PredictedWorld.m_PredictedEvents;
					PredictedWorld.CopyWorld(&RegularWorld);
				}

				if(PredictEvents == 0)
				{
					EXPECT_TRUE(PredictedWorld.m_PredictedEvents.empty());
					EXPECT_EQ(AudioEngineCalls, 0);
					continue;
				}

				EXPECT_EQ(PredictedWorld.m_PredictedEvents.size(), 1U);
				if(PredictedWorld.m_PredictedEvents.size() != 1U)
					continue;
				DispatchPredictedEvents(PredictedWorld, 12233462);
				EXPECT_EQ(AudioEngineCalls, 1);
				EXPECT_TRUE(PredictedWorld.m_PredictedEvents.front().m_Handled);
				EXPECT_TRUE(PredictedWorld.CheckPredictedEventHandled(CGameWorld::CPredictedEvent(NETEVENTTYPE_SOUNDWORLD, Position, -1, 12233462, SoundId)));
				EXPECT_TRUE(PredictedWorld.m_PredictedEvents.empty());
			}
		}
	}

	g_Config.m_ClPredictEvents = PreviousPredictEvents;
}
