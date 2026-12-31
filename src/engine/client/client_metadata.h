#ifndef ENGINE_CLIENT_CLIENT_METADATA_H
#define ENGINE_CLIENT_CLIENT_METADATA_H

#include <base/str.h>
#include <engine/message.h>
#include <engine/shared/protocol_ex.h>
#include <game/version.h>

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

inline void PackStringMessage(CMsgPacker &Message, const CStringMessage &StringMessage)
{
	Message.AddString(StringMessage.m_aPayload);
}

inline std::array<CStringMessage, 3> BuildAmfClientInfoMessages(const char *pReleaseVersionDisplay, const char *pGitHash, const char *pBuildDate, const char *pBuildTime, int64_t ExeSize)
{
	std::array<CStringMessage, 3> aMessages{};
	char aLegacyClientInfo[sizeof(aMessages[0].m_aPayload)];
	str_format(aLegacyClientInfo, sizeof(aLegacyClientInfo), "%s %s built on %s, %s",
		CLIENT_NAME, pReleaseVersionDisplay, pBuildDate, pBuildTime);

	// Keep the UUIDs and payload meanings used by AMF 2.0.1 for EGO compatibility.
	// The standard CLIENTVER message carries the full AMF name, version, and hash.
	aMessages[0].m_MsgId = NETMSG_IAMBESTCLIENT;
	str_copy(aMessages[0].m_aPayload, pGitHash ? pGitHash : "");
	aMessages[1].m_MsgId = NETMSG_IAMTATER;
	str_copy(aMessages[1].m_aPayload, aLegacyClientInfo);

	aMessages[2].m_MsgId = NETMSG_BESTCLIENT_EXESIZE;
	str_format(aMessages[2].m_aPayload, sizeof(aMessages[2].m_aPayload), "%" PRId64, ExeSize);
	return aMessages;
}

inline void FormatClientVersionString(char *pBuffer, int BufferSize, const char *pClientName, const char *pReleaseVersion, const char *pGitHash)
{
	if(pGitHash)
		str_format(pBuffer, BufferSize, "%s %s (%s)", pClientName, pReleaseVersion, pGitHash);
	else
		str_format(pBuffer, BufferSize, "%s %s", pClientName, pReleaseVersion);
}

inline void PackClientVersionMessage(CMsgPacker &Message, const CUuid &ConnectionId, int DDNetVersion, const char *pVersionString)
{
	Message.AddRaw(&ConnectionId, sizeof(ConnectionId));
	Message.AddInt(DDNetVersion);
	Message.AddString(pVersionString);
}
}

#endif // ENGINE_CLIENT_CLIENT_METADATA_H
