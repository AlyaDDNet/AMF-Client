/* Copyright © 2026 BestProject Team */
#ifndef GAME_CLIENT_COMPONENTS_ASSET_PREVIEW_POLICY_H
#define GAME_CLIENT_COMPONENTS_ASSET_PREVIEW_POLICY_H

#include <array>
#include <cstddef>

namespace AssetPreviewPolicy
{

template<std::size_t N>
bool IsFirstOwnedTexture(const std::array<int, N> &aTextureIds, std::size_t Index)
{
	if(Index >= N || aTextureIds[Index] <= 0)
		return false;
	for(std::size_t Previous = 0; Previous < Index; ++Previous)
	{
		if(aTextureIds[Previous] == aTextureIds[Index])
			return false;
	}
	return true;
}

} // namespace AssetPreviewPolicy

#endif // GAME_CLIENT_COMPONENTS_ASSET_PREVIEW_POLICY_H
