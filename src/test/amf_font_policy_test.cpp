#include <game/client/components/tclient/amf_font_policy.h>

#include <gtest/gtest.h>

TEST(AmfFontPolicy, EnhancedFontIsAppliedOnlyWhenBothFeaturesAreEnabled)
{
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(true, true, "My Custom Font"), "ActayWide Bold");
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(true, false, "My Custom Font"), "My Custom Font");
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(false, true, "My Custom Font"), "My Custom Font");
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(false, false, "My Custom Font"), "My Custom Font");
}

TEST(AmfFontPolicy, EmptySelectionUsesDefaultAndUnavailablePreferenceRemainsIntact)
{
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(false, false, nullptr), "DejaVu Sans");
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(false, false, ""), "DejaVu Sans");
	const char aSavedPreference[] = "Unavailable User Font";
	EXPECT_STREQ(AmfFontPolicy::EffectiveFace(false, false, aSavedPreference), aSavedPreference);
	EXPECT_STREQ(aSavedPreference, "Unavailable User Font");
}

TEST(AmfFontPolicy, SelectedFaceMatchingIsExactAndCaseInsensitive)
{
	EXPECT_TRUE(AmfFontPolicy::IsSelectedFace("My Font", "my font"));
	EXPECT_FALSE(AmfFontPolicy::IsSelectedFace("My Font", "My Font Bold"));
	EXPECT_FALSE(AmfFontPolicy::IsSelectedFace("My Font Bold", "My Font"));
	EXPECT_FALSE(AmfFontPolicy::IsSelectedFace(nullptr, "My Font"));
}
