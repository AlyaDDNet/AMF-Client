#include <game/version.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>

TEST(GitRevision, HasBestClientLengthLowercaseHexHash)
{
	ASSERT_NE(GIT_SHORTREV_HASH, nullptr);
	ASSERT_STRNE(GIT_SHORTREV_HASH, "");
	EXPECT_EQ(std::strlen(GIT_SHORTREV_HASH), 32);
	EXPECT_TRUE(std::all_of(GIT_SHORTREV_HASH, GIT_SHORTREV_HASH + std::strlen(GIT_SHORTREV_HASH), [](char Character) {
		return (Character >= '0' && Character <= '9') || (Character >= 'a' && Character <= 'f');
	}));
}
