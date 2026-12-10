#include <game/client/components/countryflags_code_range.h>

#include <gtest/gtest.h>

#include <array>

TEST(CountryFlagsCodeRange, EverySpecialNegativeFlagIdFitsTheLookupTable)
{
	constexpr std::array<int, 29> s_aSpecialIds{
		-101, -102, -103, -104, -105,
		-201, -202, -203, -204, -205, -206,
		-301, -302, -303,
		-401, -402, -403, -404, -405, -406, -407, -408, -409, -410, -411, -412, -413, -414, -415,
	};
	for(const int Code : s_aSpecialIds)
	{
		ASSERT_TRUE(AmfCountryFlags::IsCodeInRange(Code)) << "special flag id " << Code;
		EXPECT_LT(AmfCountryFlags::TableIndex(Code), AmfCountryFlags::CODE_COUNT) << "special flag id " << Code;
	}
}

TEST(CountryFlagsCodeRange, CustomNegativeIdsStayInsideLookupTable)
{
	for(const int Code : {-415, -404, -301, -206, -101, -1, 0, 999})
	{
		ASSERT_TRUE(AmfCountryFlags::IsCodeInRange(Code));
		const size_t Index = AmfCountryFlags::TableIndex(Code);
		EXPECT_LT(Index, AmfCountryFlags::CODE_COUNT);
		EXPECT_EQ(Index, static_cast<size_t>(Code - AmfCountryFlags::CODE_MINIMUM));
	}
	EXPECT_FALSE(AmfCountryFlags::IsCodeInRange(-1000));
	EXPECT_FALSE(AmfCountryFlags::IsCodeInRange(1000));
}

