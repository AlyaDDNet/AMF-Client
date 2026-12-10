#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_FREEZE_TILE_CACHE_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_FREEZE_TILE_CACHE_POLICY_H

#include <base/vmath.h>

namespace AmfFreezeTileCache
{
inline bool CanReuse(bool Valid, bool Overflow, float CachedReach, float Reach, vec2 CachedPosition, vec2 Position)
{
	return Valid && !Overflow && CachedReach == Reach && distance(CachedPosition, Position) <= 32.0f;
}

inline bool ShouldSkipOverflowRebuild(bool Valid, bool Overflow, float CachedReach, float Reach, vec2 CachedPosition, vec2 Position)
{
	return Valid && Overflow && CachedReach == Reach && distance(CachedPosition, Position) <= 32.0f;
}

inline bool HasNonFreezeNeighbor(const bool *pFreezeNeighbors, int Count)
{
	for(int i = 0; i < Count; ++i)
		if(!pFreezeNeighbors[i])
			return true;
	return false;
}
}

#endif
