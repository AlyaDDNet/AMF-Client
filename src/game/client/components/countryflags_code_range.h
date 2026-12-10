#ifndef GAME_CLIENT_COMPONENTS_COUNTRYFLAGS_CODE_RANGE_H
#define GAME_CLIENT_COMPONENTS_COUNTRYFLAGS_CODE_RANGE_H

#include <cstddef>

namespace AmfCountryFlags
{
constexpr int CODE_MINIMUM = -999;
constexpr int CODE_MAXIMUM = 999;
constexpr size_t CODE_COUNT = static_cast<size_t>(CODE_MAXIMUM - CODE_MINIMUM + 1);

constexpr bool IsCodeInRange(int Code)
{
	return Code >= CODE_MINIMUM && Code <= CODE_MAXIMUM;
}

constexpr size_t TableIndex(int Code)
{
	return static_cast<size_t>(Code - CODE_MINIMUM);
}
} // namespace AmfCountryFlags

#endif
