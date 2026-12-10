#include <engine/client/client_identity.h>

#include "test.h"

TEST(AmfClientIdentity, AdvertisesOnlyItsOwnIdentity)
{
	ASSERT_EQ(AmfClientIdentity::Announcements.size(), 1);
	EXPECT_EQ(AmfClientIdentity::Announcements[0], AmfClientIdentity::EAnnouncement::AMF);
	EXPECT_STREQ(AmfClientIdentity::NetworkName, "AMF-Client");
}
