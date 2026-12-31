#include <engine/client/client_identity.h>
#include <engine/shared/protocol_ex.h>
#include <engine/shared/uuid_manager.h>
#include <game/version.h>

#include "test.h"

TEST(AmfClientIdentity, KeepsAmfIdentityAndRegistersLegacyEgoMetadataUuids)
{
	ASSERT_EQ(AmfClientIdentity::Announcements.size(), 1);
	EXPECT_EQ(AmfClientIdentity::Announcements[0], AmfClientIdentity::EAnnouncement::AMF);
	EXPECT_STREQ(CLIENT_NAME, "AMF Client");
	EXPECT_STREQ(g_UuidManager.GetName(NETMSG_IAMBESTCLIENT), "i-am-bestclient@bestclient.fun");
	EXPECT_STREQ(g_UuidManager.GetName(NETMSG_IAMTATER), "iamtater@sjrc6.github.io");
	EXPECT_STREQ(g_UuidManager.GetName(NETMSG_BESTCLIENT_EXESIZE), "exe-size@bestclient.fun");
}
