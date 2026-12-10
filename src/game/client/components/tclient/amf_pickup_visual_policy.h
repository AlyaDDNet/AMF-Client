#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_PICKUP_VISUAL_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_PICKUP_VISUAL_POLICY_H

#include <generated/protocol.h>

namespace AmfPickupVisualPolicy
{
inline bool UsesHealthSprite(int PickupType)
{
	return PickupType == POWERUP_HEALTH || PickupType == POWERUP_FREEZE;
}
} // namespace AmfPickupVisualPolicy

#endif
