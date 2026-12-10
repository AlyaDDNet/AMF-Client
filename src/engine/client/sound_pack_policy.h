#ifndef ENGINE_CLIENT_SOUND_PACK_POLICY_H
#define ENGINE_CLIENT_SOUND_PACK_POLICY_H

#include <cstring>

namespace SoundPackPolicy
{
constexpr int CURRENT_SYNC_VERSION = 2;

inline bool IsDefaultPreference(const char *pPreference)
{
	return !pPreference || !pPreference[0] || std::strcmp(pPreference, "default") == 0;
}

inline bool ShouldImportPreviousPreference(
	bool HasBestClientBaseline,
	bool BestClientPreferenceChanged,
	const char *pCurrentPreference,
	const char *pPreviousPreference,
	bool PreviousPackExists,
	int SyncVersion,
	bool CurrentPreferenceExplicit = false)
{
	if(!PreviousPackExists || !pPreviousPreference || !pPreviousPreference[0])
		return false;
	if(HasBestClientBaseline)
	{
		if(BestClientPreferenceChanged)
			return true;
		// Resolve a stale pre-v2 migration only when the current AMF value was
		// never explicitly selected. A new BestClient choice above still wins.
		return !CurrentPreferenceExplicit && SyncVersion < CURRENT_SYNC_VERSION && IsDefaultPreference(pCurrentPreference) && std::strcmp(pPreviousPreference, "default") != 0;
	}
	return !CurrentPreferenceExplicit && IsDefaultPreference(pCurrentPreference);
}

inline const char *ResolveEffectivePack(const char *pPreference, bool PreferenceExists, bool DefaultExists)
{
	if(!pPreference || !pPreference[0] || std::strcmp(pPreference, "default") == 0)
		return DefaultExists ? "default" : nullptr;
	if(PreferenceExists)
		return pPreference;
	return DefaultExists ? "default" : nullptr;
}
}

#endif
