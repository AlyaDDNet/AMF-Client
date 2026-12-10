#ifndef ENGINE_CLIENT_UPDATER_VERSION_POLICY_H
#define ENGINE_CLIENT_UPDATER_VERSION_POLICY_H

#include <base/str.h>

#include <algorithm>
#include <cctype>
#include <vector>

namespace UpdaterVersionPolicy
{
inline void NormalizeVersionString(const char *pVersion, char *pBuf, int BufSize)
{
	if(BufSize <= 0)
		return;
	if(!pVersion)
	{
		pBuf[0] = '\0';
		return;
	}
	while(*pVersion != '\0' && std::isspace(static_cast<unsigned char>(*pVersion)))
		++pVersion;
	if((pVersion[0] == 'v' || pVersion[0] == 'V') && std::isdigit(static_cast<unsigned char>(pVersion[1])))
		++pVersion;
	str_copy(pBuf, pVersion, BufSize);
}

inline std::vector<int> ExtractVersionNumbers(const char *pVersion)
{
	std::vector<int> vNumbers;
	if(!pVersion)
		return vNumbers;

	int Current = -1;
	for(const unsigned char *p = reinterpret_cast<const unsigned char *>(pVersion); *p != '\0'; ++p)
	{
		if(std::isdigit(*p))
		{
			if(Current < 0)
				Current = 0;
			Current = Current > 100000000 ? 1000000000 : Current * 10 + (*p - '0');
		}
		else if(Current >= 0)
		{
			vNumbers.push_back(Current);
			Current = -1;
		}
	}
	if(Current >= 0)
		vNumbers.push_back(Current);
	return vNumbers;
}

// Human-readable decorations never decide release ordering; compare the
// numeric components so 2.1.0 is newer than 2.0.1.
inline int CompareVersionStrings(const char *pLeft, const char *pRight)
{
	char aLeftNormalized[64];
	char aRightNormalized[64];
	NormalizeVersionString(pLeft, aLeftNormalized, sizeof(aLeftNormalized));
	NormalizeVersionString(pRight, aRightNormalized, sizeof(aRightNormalized));
	const std::vector<int> vLeft = ExtractVersionNumbers(aLeftNormalized);
	const std::vector<int> vRight = ExtractVersionNumbers(aRightNormalized);
	if(!vLeft.empty() || !vRight.empty())
	{
		const size_t Num = std::max(vLeft.size(), vRight.size());
		for(size_t i = 0; i < Num; ++i)
		{
			const int Left = i < vLeft.size() ? vLeft[i] : 0;
			const int Right = i < vRight.size() ? vRight[i] : 0;
			if(Left < Right)
				return -1;
			if(Left > Right)
				return 1;
		}
		return 0;
	}
	return str_comp_nocase(aLeftNormalized, aRightNormalized);
}
}

#endif
