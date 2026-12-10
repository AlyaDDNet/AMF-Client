#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_IMPACT_IMPACT_COLLISION_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_IMPACT_IMPACT_COLLISION_H

#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>

namespace AmfImpact
{
	inline bool IsSafeImpactMapTile(int Tile)
	{
		return Tile != TILE_DEATH && Tile != TILE_FREEZE && Tile != TILE_DFREEZE && Tile != TILE_LFREEZE;
	}

	inline bool IsSafeImpactMapPosition(const CCollision *pCollision, const vec2 &Pos)
	{
		if(pCollision == nullptr || pCollision->TestBox(Pos, CCharacterCore::PhysicalSizeVec2()))
			return false;

		const float HalfSize = CCharacterCore::PhysicalSize() * 0.5f;
		const vec2 aSamplePoints[] = {
			Pos,
			Pos + vec2(-HalfSize, -HalfSize),
			Pos + vec2(HalfSize, -HalfSize),
			Pos + vec2(-HalfSize, HalfSize),
			Pos + vec2(HalfSize, HalfSize),
		};
		for(const vec2 &SamplePos : aSamplePoints)
		{
			// GetTile/GetFrontTile expose only collision indices; semantic tiles like
			// freeze (TILE_FREEZE == 9) must be read from the raw map layers.
			const int MapIndex = pCollision->GetPureMapIndex(SamplePos);
			if(!IsSafeImpactMapTile(pCollision->GetTileIndex(MapIndex)) ||
				!IsSafeImpactMapTile(pCollision->GetFrontTileIndex(MapIndex)))
				return false;
		}
		return pCollision->IsOnGround(Pos, CCharacterCore::PhysicalSize());
	}

	inline bool HasImpactMapTileAtPosition(const CCollision *pCollision, const vec2 &Pos, int Tile)
	{
		if(pCollision == nullptr)
			return false;

		const float HalfSize = CCharacterCore::PhysicalSize() * 0.5f;
		const vec2 aSamplePoints[] = {
			Pos,
			Pos + vec2(-HalfSize, -HalfSize),
			Pos + vec2(HalfSize, -HalfSize),
			Pos + vec2(-HalfSize, HalfSize),
			Pos + vec2(HalfSize, HalfSize),
		};
		for(const vec2 &SamplePos : aSamplePoints)
		{
			const int MapIndex = pCollision->GetPureMapIndex(SamplePos);
			if(pCollision->GetTileIndex(MapIndex) == Tile || pCollision->GetFrontTileIndex(MapIndex) == Tile)
				return true;
		}
		return false;
	}
}

#endif
