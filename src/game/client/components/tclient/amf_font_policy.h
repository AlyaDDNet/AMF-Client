#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FONT_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FONT_POLICY_H

#include <base/str.h>

namespace AmfFontPolicy
{
inline const char *EffectiveFace(bool ImprovedUiEnabled, bool ImprovedFontEnabled, const char *pSelectedCustomFace)
{
	if(ImprovedUiEnabled && ImprovedFontEnabled)
		return "ActayWide Bold";
	if(pSelectedCustomFace != nullptr && pSelectedCustomFace[0] != '\0')
		return pSelectedCustomFace;
	return "DejaVu Sans";
}

inline bool IsSelectedFace(const char *pSelectedFace, const char *pCandidateFace)
{
	return pSelectedFace != nullptr && pCandidateFace != nullptr && str_comp_nocase(pSelectedFace, pCandidateFace) == 0;
}
} // namespace AmfFontPolicy

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FONT_POLICY_H
