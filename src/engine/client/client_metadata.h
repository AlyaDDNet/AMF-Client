#ifndef ENGINE_CLIENT_CLIENT_METADATA_H
#define ENGINE_CLIENT_CLIENT_METADATA_H

#include "client_identity.h"

#include <base/str.h>
#include <engine/shared/protocol_ex.h>

#include <array>
#include <cstdint>
#include <inttypes.h>

namespace AmfClientMetadata
{
struct CStringMessage
{
	int m_MsgId;
	char m_aPayload[128];
};

inline std::array<CStringMessage, 2> BuildAmfClientInfoMessages(const char *pReleaseVersion, const char *pBuildDate, const char *pBuildTime, int64_t ExeSize)
{
	std::array<CStringMessage, 2> aMessages{};
	aMessages[0].m_MsgId = NETMSG_IAMAMF;
	str_format(aMessages[0].m_aPayload, sizeof(aMessages[0].m_aPayload), "%s %s built on %s, %s",
		AmfClientIdentity::NetworkName, pReleaseVersion, pBuildDate, pBuildTime);

	aMessages[1].m_MsgId = NETMSG_BESTCLIENT_EXESIZE;
	str_format(aMessages[1].m_aPayload, sizeof(aMessages[1].m_aPayload), "%" PRId64, ExeSize);
	return aMessages;
}

inline void FormatClientVersionString(char *pBuffer, int BufferSize, const char *pClientName, const char *pReleaseVersion, const char *pGitHash)
{
	if(pGitHash)
		str_format(pBuffer, BufferSize, "%s %s (%s)", pClientName, pReleaseVersion, pGitHash);
	else
		str_format(pBuffer, BufferSize, "%s %s", pClientName, pReleaseVersion);
}
}

#endif // ENGINE_CLIENT_CLIENT_METADATA_H
