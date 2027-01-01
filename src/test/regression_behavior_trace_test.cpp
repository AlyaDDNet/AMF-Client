#include <engine/client/client_metadata.h>
#include <engine/message.h>
#include <engine/shared/packer.h>
#include <engine/shared/protocol_ex.h>
#include <game/client/components/tclient/amf_aspect_ratio_policy.h>
#include <game/client/components/tclient/amf_presence_policy.h>
#include <game/client/components/tclient/fast_input_lifecycle.h>
#include <game/client/components/tclient/impact/impact_checkpoint_policy.h>
#include <game/client/components/tclient/music_player/music_player_layout_policy.h>

#include <iomanip>
#include <iostream>
#include <sstream>

#include "test.h"

TEST(RegressionTrace, StablePolicyVectors)
{
	bool HookAction = true;
	bool FireAction = true;
	AmfFastInputLifecycle::ResetActionFlags(HookAction, FireAction);
	const bool FirstHookRefresh = AmfFastInputLifecycle::ShouldRefreshHookAim(true, false, 0, 0, true, false);
	const bool SubTickRefresh = AmfFastInputLifecycle::ShouldRefreshHookAim(true, true, 0, 0, true, false);
	const bool ChangedHookAim = AmfFastInputLifecycle::ShouldRepredictHookAim(true, 120, 0, 100, 0);
	const bool SameHookAim = AmfFastInputLifecycle::ShouldRepredictHookAim(true, 100, 0, 100, 0);

	const float EffectiveRatio = AmfAspectRatioPolicy::EffectiveAspectRatio(2, 160, 16, 10);
	const bool UseGameAspect = AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 2);
	const bool DoNotUseFullMode = AmfAspectRatioPolicy::ShouldUseGameAspectForCursor(true, false, 1);
	const vec2 ScaledDelta = AmfAspectRatioPolicy::ScaleCursorDelta(vec2(10.0f, -10.0f), 1600.0f, 900.0f, 1920.0f, 1080.0f);

	const auto Compact = AmfMusicPlayerLayoutPolicy::ComputePlayerFrameRect(800.0f, 400.0f, 200.0f, 40.0f, 420.0f, 76.0f, 0.0f, 12.0f, {});
	const auto MidExpansion = AmfMusicPlayerLayoutPolicy::ComputePlayerFrameRect(800.0f, 400.0f, 200.0f, 40.0f, 420.0f, 76.0f, 0.5f, 12.0f, {});
	const auto Expanded = AmfMusicPlayerLayoutPolicy::ComputePlayerFrameRect(800.0f, 400.0f, 200.0f, 40.0f, 420.0f, 76.0f, 1.0f, 12.0f, {});
	const AmfMusicPlayerLayoutPolicy::SCurtainTopAnchor Curtain{Compact.m_Y, true};
	const auto CurtainExpanded = AmfMusicPlayerLayoutPolicy::PositionPlayerPanel(800.0f, 400.0f, 420.0f, 76.0f, 12.0f, Curtain);
	const float ExpandedHeight = AmfMusicPlayerLayoutPolicy::FullSizeExpandedHeight(1.0f);

	const bool SaveCheckpoint = AmfImpact::ShouldSaveActiveCheckpoint(true, true, false, false, false, true);
	const bool SaveFinalized = AmfImpact::ShouldSaveActiveCheckpoint(true, true, true, false, false, true);
	const bool RemoveExpired = AmfImpact::ShouldRemoveExpiredActiveCheckpoint(true, false, 0);
	const bool KeepWhenPending = AmfImpact::ShouldRemoveExpiredActiveCheckpoint(true, false, 1);

	const bool PublishConnection = AmfPresence::LocalConnectionIsPublishable(true, true, 2, 16);
	const bool RejectInvalidClient = AmfPresence::LocalConnectionIsPublishable(true, true, -1, 16);
	const bool LeaseValid = AmfPresence::PublishedClaimLeaseIsValid(30, 0, 10);
	const bool LeaseExpired = AmfPresence::PublishedClaimLeaseIsValid(3000, 0, 10);

	// Deterministic fixture values exercise production formatting and packing. They are not build metadata.
	const auto Messages = AmfClientMetadata::BuildAmfClientInfoMessages("2.1.1", "Jan 1 2027", "01:02:03", 123456789);
	std::array<std::string, 3> aInfoPayloadHex;
	std::array<bool, 3> aInfoPayloadRoundTrips{};
	for(size_t i = 0; i < Messages.size(); ++i)
	{
		CMsgPacker InfoPacker(Messages[i].m_MsgId, true);
		AmfClientMetadata::PackStringMessage(InfoPacker, Messages[i]);
		std::ostringstream PayloadHex;
		PayloadHex << std::hex << std::setfill('0');
		for(int j = 0; j < InfoPacker.Size(); ++j)
			PayloadHex << std::setw(2) << static_cast<unsigned int>(InfoPacker.Data()[j]);
		aInfoPayloadHex[i] = PayloadHex.str();
		CUnpacker InfoUnpacker;
		InfoUnpacker.Reset(InfoPacker.Data(), InfoPacker.Size());
		const char *pPayload = InfoUnpacker.GetString();
		aInfoPayloadRoundTrips[i] = !InfoUnpacker.Error() && pPayload != nullptr && str_comp(pPayload, Messages[i].m_aPayload) == 0;
	}
	char aClientVersion[64];
	constexpr const char *pGitHash = "0123456789abcdef0123456789abcdef";
	AmfClientMetadata::FormatClientVersionString(aClientVersion, sizeof(aClientVersion), CLIENT_NAME, CLIENT_RELEASE_VERSION, pGitHash);
	CUuid ConnectionId{};
	for(size_t i = 0; i < sizeof(ConnectionId.m_aData); ++i)
		ConnectionId.m_aData[i] = static_cast<unsigned char>(i + 1);
	CMsgPacker VersionPacker(NETMSG_CLIENTVER, true);
	AmfClientMetadata::PackClientVersionMessage(VersionPacker, ConnectionId, DDNET_VERSION_NUMBER, aClientVersion);
	CUnpacker VersionUnpacker;
	VersionUnpacker.Reset(VersionPacker.Data(), VersionPacker.Size());
	const unsigned char *pUnpackedConnectionId = VersionUnpacker.GetRaw(sizeof(ConnectionId));
	ASSERT_NE(pUnpackedConnectionId, nullptr);
	const int UnpackedDdnetVersion = VersionUnpacker.GetInt();
	const char *pUnpackedClientVersion = VersionUnpacker.GetString();
	ASSERT_FALSE(VersionUnpacker.Error());
	ASSERT_NE(pUnpackedClientVersion, nullptr);
	const bool ClientVersionPacketRoundTrips = std::memcmp(pUnpackedConnectionId, &ConnectionId, sizeof(ConnectionId)) == 0 &&
		UnpackedDdnetVersion == DDNET_VERSION_NUMBER && str_comp(pUnpackedClientVersion, aClientVersion) == 0;
	std::ostringstream PacketHex;
	PacketHex << std::hex << std::setfill('0');
	for(int i = 0; i < VersionPacker.Size(); ++i)
		PacketHex << std::setw(2) << static_cast<unsigned int>(VersionPacker.Data()[i]);

	EXPECT_FALSE(HookAction);
	EXPECT_FALSE(FireAction);
	EXPECT_TRUE(FirstHookRefresh);
	EXPECT_FALSE(SubTickRefresh);
	EXPECT_TRUE(ChangedHookAim);
	EXPECT_FALSE(SameHookAim);
	EXPECT_FLOAT_EQ(EffectiveRatio, 1.6f);
	EXPECT_TRUE(UseGameAspect);
	EXPECT_FALSE(DoNotUseFullMode);
	EXPECT_NEAR(ScaledDelta.x, 8.333333f, 0.00001f);
	EXPECT_NEAR(ScaledDelta.y, -8.333333f, 0.00001f);
	EXPECT_FLOAT_EQ(ExpandedHeight, 35.5f);
	EXPECT_FLOAT_EQ(Compact.m_X, 700.0f);
	EXPECT_FLOAT_EQ(MidExpansion.m_X, 645.0f);
	EXPECT_FLOAT_EQ(Expanded.m_X, 590.0f);
	EXPECT_FLOAT_EQ(Compact.m_Y, 374.0f);
	EXPECT_FLOAT_EQ(MidExpansion.m_Y, 365.0f);
	EXPECT_FLOAT_EQ(Expanded.m_Y, 356.0f);
	EXPECT_FLOAT_EQ(CurtainExpanded.m_Y, Compact.m_Y);
	EXPECT_FLOAT_EQ(CurtainExpanded.m_X, 590.0f);
	ASSERT_EQ(Messages.size(), 3);
	EXPECT_EQ(Messages[0].m_MsgId, NETMSG_IAMBESTCLIENT);
	EXPECT_STREQ(Messages[0].m_aPayload, "2.1.1 built on Jan 1 2027, 01:02:03");
	EXPECT_EQ(Messages[1].m_MsgId, NETMSG_IAMTATER);
	EXPECT_STREQ(Messages[1].m_aPayload, "2.1.1 built on Jan 1 2027, 01:02:03");
	EXPECT_EQ(Messages[2].m_MsgId, NETMSG_BESTCLIENT_EXESIZE);
	EXPECT_STREQ(Messages[2].m_aPayload, "123456789");
	for(bool RoundTrips : aInfoPayloadRoundTrips)
		EXPECT_TRUE(RoundTrips);
	EXPECT_STREQ(aClientVersion, "AMF Client 2.1.1 (0123456789abcdef0123456789abcdef)");
	EXPECT_TRUE(ClientVersionPacketRoundTrips);
	EXPECT_TRUE(SaveCheckpoint);
	EXPECT_FALSE(SaveFinalized);
	EXPECT_TRUE(RemoveExpired);
	EXPECT_FALSE(KeepWhenPending);
	EXPECT_TRUE(PublishConnection);
	EXPECT_FALSE(RejectInvalidClient);
	EXPECT_TRUE(LeaseValid);
	EXPECT_FALSE(LeaseExpired);

	std::ostringstream Trace;
	Trace << std::boolalpha << std::fixed << std::setprecision(6);
	Trace << "{\"schema\":1"
		 << ",\"fast_input\":{\"reset\":[" << HookAction << ',' << FireAction << "],\"refresh\":[" << FirstHookRefresh << ',' << SubTickRefresh << "],\"repredict\":[" << SameHookAim << ',' << ChangedHookAim << "]}"
		 << ",\"aspect_ratio\":{\"effective\":" << EffectiveRatio << ",\"game_nohud\":[" << UseGameAspect << ',' << DoNotUseFullMode << "],\"cursor_delta\":[" << ScaledDelta.x << ',' << ScaledDelta.y << "]}"
		 << ",\"music_player\":{\"expanded_height\":" << ExpandedHeight << ",\"frames\":[[" << Compact.m_X << ',' << Compact.m_Y << ',' << Compact.m_W << ',' << Compact.m_H << "],[" << MidExpansion.m_X << ',' << MidExpansion.m_Y << ',' << MidExpansion.m_W << ',' << MidExpansion.m_H << "],[" << Expanded.m_X << ',' << Expanded.m_Y << ',' << Expanded.m_W << ',' << Expanded.m_H << "]],\"curtain\":[" << CurtainExpanded.m_X << ',' << CurtainExpanded.m_Y << ',' << CurtainExpanded.m_W << ',' << CurtainExpanded.m_H << "]}"
		 << ",\"impact\":{\"checkpoint\":[" << SaveCheckpoint << ',' << SaveFinalized << "],\"remove_expired\":[" << RemoveExpired << ',' << KeepWhenPending << "]}"
		 << ",\"presence\":{\"publish\":[" << PublishConnection << ',' << RejectInvalidClient << "],\"lease\":[" << LeaseValid << ',' << LeaseExpired << "]}"
		 << ",\"network_metadata\":{\"messages\":[[" << Messages[0].m_MsgId << ",\"" << Messages[0].m_aPayload << "\"],[" << Messages[1].m_MsgId << ",\"" << Messages[1].m_aPayload << "\"],[" << Messages[2].m_MsgId << ",\"" << Messages[2].m_aPayload << "\"]],\"payload_hex\":[\"" << aInfoPayloadHex[0] << "\",\"" << aInfoPayloadHex[1] << "\",\"" << aInfoPayloadHex[2] << "\"],\"payload_roundtrip\":[" << aInfoPayloadRoundTrips[0] << ',' << aInfoPayloadRoundTrips[1] << ',' << aInfoPayloadRoundTrips[2] << "],\"clientver\":\"" << aClientVersion << "\",\"clientver_packet_hex\":\"" << PacketHex.str() << "\",\"clientver_roundtrip\":" << ClientVersionPacketRoundTrips << "}"
		 << '}';
	std::cout << "AMF_REGRESSION_TRACE " << Trace.str() << std::endl;
}
