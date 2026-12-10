#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_WARLIST_ALGORITHMS_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_WARLIST_ALGORITHMS_H

#include <base/str.h>

#include <cstdint>

enum class EWarListMatch
{
	NONE,
	NAME,
	CLAN,
};

inline EWarListMatch ClassifyWarListMatch(const char *pClientName, const char *pClientClan, const char *pEntryName, const char *pEntryClan)
{
	if(pClientName && pEntryName && pEntryName[0] != '\0' && str_comp(pClientName, pEntryName) == 0)
		return EWarListMatch::NAME;
	if(pClientClan && pEntryClan && pEntryClan[0] != '\0' && str_comp(pClientClan, pEntryClan) == 0)
		return EWarListMatch::CLAN;
	return EWarListMatch::NONE;
}

inline bool ShouldPublishWarListResult(bool JobDone, bool Enabled, uint64_t JobRevision, uint64_t CurrentRevision, bool ClientSnapshotMatches)
{
	return JobDone && Enabled && JobRevision == CurrentRevision && ClientSnapshotMatches;
}

#endif
