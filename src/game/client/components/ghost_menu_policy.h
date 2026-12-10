#ifndef GAME_CLIENT_COMPONENTS_GHOST_MENU_POLICY_H
#define GAME_CLIENT_COMPONENTS_GHOST_MENU_POLICY_H

namespace GhostMenuPolicy
{
struct SCounts
{
	int m_NumGhosts = 0;
	int m_NumUnavailable = 0;
	int m_NumActivated = 0;
};

template<typename TGhostRange>
SCounts Count(const TGhostRange &vGhosts)
{
	SCounts Counts;
	Counts.m_NumGhosts = static_cast<int>(vGhosts.size());
	for(const auto &Ghost : vGhosts)
	{
		if(Ghost.m_Failed || !Ghost.HasFile())
			++Counts.m_NumUnavailable;
		else if(Ghost.Active())
			++Counts.m_NumActivated;
	}
	return Counts;
}

inline bool HasBulkAction(const SCounts &Counts)
{
	return Counts.m_NumGhosts - Counts.m_NumUnavailable > 0;
}

inline bool ShouldActivateAll(const SCounts &Counts, int FreeSlots)
{
	return (Counts.m_NumGhosts - Counts.m_NumUnavailable) != Counts.m_NumActivated && FreeSlots > 0;
}

// Fileless active ghosts exist only in memory; bulk actions must preserve them.
inline bool CanProcessInBulk(bool Failed, bool HasFile)
{
	return !Failed && HasFile;
}
}

#endif
