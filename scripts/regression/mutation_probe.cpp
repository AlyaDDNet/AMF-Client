#include <engine/client/client_identity.h>
#include <game/client/components/tclient/amf_aspect_ratio_policy.h>
#include <game/client/components/tclient/amf_presence_policy.h>
#include <game/client/components/tclient/fast_input_lifecycle.h>
#include <game/client/components/tclient/impact/impact_checkpoint_policy.h>
#include <game/client/components/tclient/music_player/music_player_layout_policy.h>

#include <string_view>

int main(int argc, char **argv)
{
	if(argc != 2)
		return 64;
	const std::string_view Mode = argv[1];
	if(Mode == "fast-input")
	{
		bool HookAction = true;
		bool FireAction = true;
		AmfFastInputLifecycle::ResetActionFlags(HookAction, FireAction);
		return (!HookAction && !FireAction) ? 0 : 1;
	}
	if(Mode == "aspect-ratio")
	{
		if(!AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 2))
			return 2;
		if(AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 1))
			return 3;
		return 0;
	}
	if(Mode == "impact")
	{
		if(!AmfImpact::ShouldSaveActiveCheckpoint(true, true, false, false, false, true))
			return 4;
		if(AmfImpact::ShouldSaveActiveCheckpoint(true, true, true, false, false, true))
			return 5;
		return 0;
	}
	if(Mode == "hud")
	{
		const auto Rect = AmfMusicPlayerLayoutPolicy::CenteredRect(500.0f, 300.0f, 200.0f, 40.0f);
		return (Rect.m_X == 400.0f && Rect.m_X + Rect.m_W * 0.5f == 500.0f) ? 0 : 6;
	}
	if(Mode == "presence")
	{
		if(!AmfPresence::LocalConnectionIsPublishable(true, true, 0, 16))
			return 7;
		if(AmfPresence::LocalConnectionIsPublishable(true, true, -1, 16))
			return 8;
		return 0;
	}
	if(Mode == "identity")
		return AmfClientIdentity::Announcements.size() == 1 && AmfClientIdentity::Announcements[0] == AmfClientIdentity::EAnnouncement::AMF ? 0 : 9;
	return 65;
}
