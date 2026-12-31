#include <engine/client/client_identity.h>
#include <engine/client/client_metadata.h>
#include <engine/message.h>
#include <engine/shared/packer.h>

#include <gtest/gtest.h>

TEST(AmfClientMetadata, BuildsAnnouncementAndExecutableSizeMessagesInOrder)
{
	const auto Messages = AmfClientMetadata::BuildAmfClientInfoMessages("2.1.77-test", "Dec 31 2026", "12:34:56", 123456789);

	ASSERT_EQ(AmfClientIdentity::Announcements.size(), 1);
	EXPECT_EQ(AmfClientIdentity::Announcements[0], AmfClientIdentity::EAnnouncement::AMF);
	ASSERT_EQ(Messages.size(), 2);
	EXPECT_EQ(Messages[0].m_MsgId, NETMSG_IAMAMF);
	EXPECT_STREQ(Messages[0].m_aPayload, "AMF-Client 2.1.77-test built on Dec 31 2026, 12:34:56");
	EXPECT_EQ(Messages[1].m_MsgId, NETMSG_BESTCLIENT_EXESIZE);
	EXPECT_STREQ(Messages[1].m_aPayload, "123456789");

	for(const auto &Message : Messages)
	{
		CMsgPacker Packer(Message.m_MsgId, true);
		Packer.AddString(Message.m_aPayload);
		CUnpacker Unpacker;
		Unpacker.Reset(Packer.Data(), Packer.Size());
		EXPECT_STREQ(Unpacker.GetString(), Message.m_aPayload);
		EXPECT_FALSE(Unpacker.Error());
	}
}

TEST(AmfClientMetadata, ReportsUnavailableExecutableWithBestClientSentinel)
{
	const auto Messages = AmfClientMetadata::BuildAmfClientInfoMessages("2.1.1", "date", "time", -1);

	EXPECT_STREQ(Messages[1].m_aPayload, "-1");
}

TEST(AmfClientMetadata, FormatsAmfVersionWithOrWithoutGitHashAndHonorsOverride)
{
	char aVersion[64];
	AmfClientMetadata::FormatClientVersionString(aVersion, sizeof(aVersion), "AMF Client", "9.8.7-test", "0123456789abcdef");
	EXPECT_STREQ(aVersion, "AMF Client 9.8.7-test (0123456789abcdef)");

	AmfClientMetadata::FormatClientVersionString(aVersion, sizeof(aVersion), "AMF Client", "9.8.7-test", nullptr);
	EXPECT_STREQ(aVersion, "AMF Client 9.8.7-test");
}
