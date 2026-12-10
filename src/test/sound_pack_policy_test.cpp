#include <engine/client/sound_pack_policy.h>

#include <gtest/gtest.h>

#include <string>

TEST(SoundPackPolicy, ImportsLegacyPreferenceWhenCurrentIsDefault)
{
	EXPECT_TRUE(SoundPackPolicy::ShouldImportPreviousPreference(false, false, "default", "JuKKi", true, 0));
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(false, false, "default", "JuKKi", false, 0));
}

TEST(SoundPackPolicy, PreservesCurrentCustomPreferenceOnFirstSynchronization)
{
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(false, false, "CurrentPack", "JuKKi", true, 0));
}

TEST(SoundPackPolicy, ImportsNewBestClientChoiceButPreservesUnchangedBaseline)
{
	EXPECT_TRUE(SoundPackPolicy::ShouldImportPreviousPreference(true, true, "default", "JuKKi", true, 2));
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(true, false, "default", "JuKKi", true, 2));
	EXPECT_TRUE(SoundPackPolicy::ShouldImportPreviousPreference(true, true, "CurrentPack", "default", true, 2));
}

TEST(SoundPackPolicy, ResolvesStaleDefaultFromLegacyBaselineOnce)
{
	EXPECT_TRUE(SoundPackPolicy::ShouldImportPreviousPreference(true, false, "default", "JuKKi", true, 1));
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(true, false, "default", "JuKKi", true, 2));
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(true, false, "default", "JuKKi", true, 1, true));
}

TEST(SoundPackPolicy, PreservesAmfSelectionWhenBestClientHasNotChanged)
{
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(true, false, "default", "JuKKi", true, 2));
	EXPECT_FALSE(SoundPackPolicy::ShouldImportPreviousPreference(true, false, "MyPack", "JuKKi", true, 2));
}

TEST(SoundPackPolicy, TemporarilyMissingPreferenceFallsBackWithoutMutatingIt)
{
	char aPreference[] = "MyPack";
	EXPECT_STREQ(SoundPackPolicy::ResolveEffectivePack(aPreference, false, true), "default");
	EXPECT_STREQ(aPreference, "MyPack");
}

TEST(SoundPackPolicy, ExistingPreferenceRemainsEffective)
{
	EXPECT_STREQ(SoundPackPolicy::ResolveEffectivePack("MyPack", true, true), "MyPack");
}

TEST(SoundPackPolicy, MissingPreferenceWithoutDefaultIsSafe)
{
	EXPECT_EQ(SoundPackPolicy::ResolveEffectivePack("MyPack", false, false), nullptr);
	EXPECT_STREQ(SoundPackPolicy::ResolveEffectivePack("", false, true), "default");
}

TEST(SoundPackPolicy, FiveSequentialProfileTransitionsPreserveLatestExplicitChoices)
{
	std::string Amf = "default";
	std::string BestClient = "JuKKi";
	std::string Baseline;
	int SyncVersion = 0;
	bool HasBaseline = false;
	bool ExplicitAmfChoice = false;
	auto Sync = [&]() {
		const bool Changed = HasBaseline && Baseline != BestClient;
		const bool Import = SoundPackPolicy::ShouldImportPreviousPreference(
			HasBaseline, Changed, Amf.c_str(), BestClient.c_str(), true, SyncVersion, ExplicitAmfChoice);
		if(Import)
		{
			Amf = BestClient;
			ExplicitAmfChoice = false;
		}
		Baseline = BestClient;
		HasBaseline = true;
		SyncVersion = SoundPackPolicy::CURRENT_SYNC_VERSION;
		return Import;
	};

	EXPECT_TRUE(Sync()); // 1: fresh AMF imports JuKKi.
	EXPECT_FALSE(Sync()); // 2: same pack on the next launch is stable.
	Amf = "default";
	ExplicitAmfChoice = true;
	EXPECT_FALSE(Sync()); // 3: explicit AMF Default is preserved.
	BestClient = "default";
	EXPECT_TRUE(Sync()); // 4: a later BestClient choice wins.
	EXPECT_FALSE(Sync()); // 5: repeated transition keeps that choice.
}
