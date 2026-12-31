#include <engine/client/client_metadata.h>
#include <engine/message.h>
#include <engine/shared/packer.h>
#include <game/version.h>

#include <cstring>

#include <gtest/gtest.h>

TEST(AmfClientMetadata, PreservesEgoCompatibleUuidPayloadsAndAmfData)
{
	const auto Messages = AmfClientMetadata::BuildAmfClientInfoMessages("2.1.1 — Nova Edition", "0123456789abcdef0123456789abcdef", "Dec 31 2026", "12:34:56", 123456789);

	ASSERT_EQ(Messages.size(), 3);
	EXPECT_EQ(Messages[0].m_MsgId, NETMSG_IAMBESTCLIENT);
	EXPECT_STREQ(Messages[0].m_aPayload, "0123456789abcdef0123456789abcdef");
	EXPECT_EQ(Messages[1].m_MsgId, NETMSG_IAMTATER);
	EXPECT_STREQ(Messages[1].m_aPayload, "AMF Client 2.1.1 — Nova Edition built on Dec 31 2026, 12:34:56");
	EXPECT_EQ(Messages[2].m_MsgId, NETMSG_BESTCLIENT_EXESIZE);
	EXPECT_STREQ(Messages[2].m_aPayload, "123456789");

	for(const auto &Message : Messages)
	{
		CMsgPacker Packer(Message.m_MsgId, true);
		AmfClientMetadata::PackStringMessage(Packer, Message);
		EXPECT_EQ(Packer.m_MsgId, Message.m_MsgId);
		EXPECT_TRUE(Packer.m_System);
		EXPECT_FALSE(Packer.Error());
		CUnpacker Unpacker;
		Unpacker.Reset(Packer.Data(), Packer.Size());
		EXPECT_STREQ(Unpacker.GetString(), Message.m_aPayload);
		EXPECT_FALSE(Unpacker.Error());
	}
}

TEST(AmfClientMetadata, UsesUnavailableExecutableSentinelWhenSizeCannotBeRead)
{
	const auto Messages = AmfClientMetadata::BuildAmfClientInfoMessages(CLIENT_RELEASE_VERSION_DISPLAY, nullptr, "date", "time", -1);

	EXPECT_EQ(Messages[2].m_MsgId, NETMSG_BESTCLIENT_EXESIZE);
	EXPECT_STREQ(Messages[2].m_aPayload, "-1");
}

TEST(AmfClientMetadata, UsesEmptyLegacyHashWhenUnavailable)
{
	const auto Messages = AmfClientMetadata::BuildAmfClientInfoMessages(CLIENT_RELEASE_VERSION_DISPLAY, nullptr, "date", "time", 1);

	EXPECT_EQ(Messages[0].m_MsgId, NETMSG_IAMBESTCLIENT);
	EXPECT_STREQ(Messages[0].m_aPayload, "");
}

TEST(AmfClientMetadata, FormatsAmfVersionWithFullGitHashAndWithoutHash)
{
	char aVersion[128];
	constexpr const char *pGitHash = "0123456789abcdef0123456789abcdef";
	AmfClientMetadata::FormatClientVersionString(aVersion, sizeof(aVersion), CLIENT_NAME, CLIENT_RELEASE_VERSION_DISPLAY, pGitHash);
	EXPECT_STREQ(aVersion, "AMF Client 2.1.1 — Nova Edition (0123456789abcdef0123456789abcdef)");

	AmfClientMetadata::FormatClientVersionString(aVersion, sizeof(aVersion), CLIENT_NAME, CLIENT_RELEASE_VERSION_DISPLAY, nullptr);
	EXPECT_STREQ(aVersion, "AMF Client 2.1.1 — Nova Edition");
}

TEST(AmfClientMetadata, PacksClientVersionFieldsInBestClientOrder)
{
	CUuid ConnectionId{};
	for(size_t i = 0; i < sizeof(ConnectionId.m_aData); ++i)
		ConnectionId.m_aData[i] = static_cast<unsigned char>(i + 1);
	char aVersion[128];
	AmfClientMetadata::FormatClientVersionString(aVersion, sizeof(aVersion), CLIENT_NAME, CLIENT_RELEASE_VERSION_DISPLAY, "0123456789abcdef0123456789abcdef");

	CMsgPacker Packer(NETMSG_CLIENTVER, true);
	AmfClientMetadata::PackClientVersionMessage(Packer, ConnectionId, DDNET_VERSION_NUMBER, aVersion);
	EXPECT_EQ(Packer.m_MsgId, NETMSG_CLIENTVER);
	EXPECT_TRUE(Packer.m_System);
	EXPECT_FALSE(Packer.Error());

	CUnpacker Unpacker;
	Unpacker.Reset(Packer.Data(), Packer.Size());
	const unsigned char *pConnectionId = Unpacker.GetRaw(sizeof(ConnectionId));
	ASSERT_NE(pConnectionId, nullptr);
	EXPECT_EQ(std::memcmp(pConnectionId, &ConnectionId, sizeof(ConnectionId)), 0);
	EXPECT_EQ(Unpacker.GetInt(), DDNET_VERSION_NUMBER);
	EXPECT_STREQ(Unpacker.GetString(), "AMF Client 2.1.1 — Nova Edition (0123456789abcdef0123456789abcdef)");
	EXPECT_FALSE(Unpacker.Error());
}
