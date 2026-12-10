#include <game/client/components/tclient/amf_kog_stats.h>
#include <game/client/components/tclient/amf_settings_tab_policy.h>

#include <gtest/gtest.h>

#include <initializer_list>
#include <string>

TEST(AmfKogStats, ClassifiesNetworkAndHttpFailures)
{
	using AmfKogStats::ERequestStage;
	using AmfKogStats::EResponseResult;
	EXPECT_EQ(AmfKogStats::ClassifyResponse(false, false, 0, ERequestStage::LANDING_PAGE, "", "", nullptr, 0), EResponseResult::NETWORK_ERROR);
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, false, 0, ERequestStage::LANDING_PAGE, "", "", nullptr, 0), EResponseResult::NETWORK_ERROR); // timeout/transport error
	for(const int Status : {403, 404, 429, 500})
		EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, Status, ERequestStage::PLAYER_DATA, "application/json", "", "error", 5), EResponseResult::HTTP_ERROR);
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 403, ERequestStage::PLAYER_DATA, "text/html", "challenge", "<html>blocked</html>", 20), EResponseResult::CLOUDFLARE_CHALLENGE);
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::LANDING_PAGE, "", "", nullptr, 0), EResponseResult::EMPTY_BODY);
}

TEST(AmfKogStats, DoesNotClassifyGenericCloudflareMentionsAsChallenges)
{
	using AmfKogStats::ERequestStage;
	using AmfKogStats::EResponseResult;
	const char *pHtml = "<!doctype html><html><body>KoG uses Cloudflare. Please wait a moment for the page to load.<script src='/cdn-cgi/challenge-platform/scripts/jsd/api.js'></script></body></html>";
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::LANDING_PAGE, "text/html; charset=utf-8", "", pHtml, std::char_traits<char>::length(pHtml)), EResponseResult::SUCCESS);
	EXPECT_FALSE(AmfKogStats::HasCloudflareChallengeSignature("text/html", pHtml, std::char_traits<char>::length(pHtml)));
	const char *pJustAMoment = "<!doctype html><html><body>The phrase just a moment appears in this article.</body></html>";
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::LANDING_PAGE, "text/html", "", pJustAMoment, std::char_traits<char>::length(pJustAMoment)), EResponseResult::SUCCESS);
	EXPECT_FALSE(AmfKogStats::HasCloudflareChallengeSignature("text/html", pJustAMoment, std::char_traits<char>::length(pJustAMoment)));
}

TEST(AmfKogStats, DetectsExplicitAndCharacteristicCloudflareChallenges)
{
	using AmfKogStats::ERequestStage;
	using AmfKogStats::EResponseResult;
	const char *pChallenge = "<!doctype html><html><head><script src='/cdn-cgi/challenge-platform/script.js'></script></head><body><div id='cf-challenge-running'></div></body></html>";
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::LANDING_PAGE, "text/html", "", pChallenge, std::char_traits<char>::length(pChallenge)), EResponseResult::CLOUDFLARE_CHALLENGE);
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::PLAYER_DATA, "application/json", " challenge ", "{}", 2), EResponseResult::CLOUDFLARE_CHALLENGE);
	EXPECT_TRUE(AmfKogStats::HasCloudflareChallengeSignature("text/html", pChallenge, std::char_traits<char>::length(pChallenge)));
}

TEST(AmfKogStats, ParsesNonceAndBuildsEscapedUnicodeRequest)
{
	const char *pToken = R"json({"nonce":"nonce-123"})json";
	std::string Nonce;
	ASSERT_TRUE(AmfKogStats::ParseCsrfTokenResponse(pToken, std::char_traits<char>::length(pToken), &Nonce));
	EXPECT_EQ(Nonce, "nonce-123");
	const char *pInvalidToken = R"json({"nonce":4})json";
	EXPECT_FALSE(AmfKogStats::ParseCsrfTokenResponse(pInvalidToken, std::char_traits<char>::length(pInvalidToken), &Nonce));
	const char *pMissingToken = R"json({"data":[]})json";
	EXPECT_FALSE(AmfKogStats::ParseCsrfTokenResponse(pMissingToken, std::char_traits<char>::length(pMissingToken), &Nonce));
	EXPECT_FALSE(AmfKogStats::ParseCsrfTokenResponse(nullptr, 0, &Nonce));
	const std::string Body = AmfKogStats::BuildPlayerRequestBody(Nonce, "Кіт \"мяу\"");
	EXPECT_NE(Body.find("Кіт "), std::string::npos);
	EXPECT_NE(Body.find("\\\"мяу\\\""), std::string::npos);
	const std::string SpacedNameBody = AmfKogStats::BuildPlayerRequestBody(Nonce, "Player With Spaces");
	EXPECT_NE(SpacedNameBody.find("Player With Spaces"), std::string::npos);
}

TEST(AmfKogStats, RejectsAnOversizedCsrfNonce)
{
	const std::string Response = std::string(R"json({"nonce":")json") + std::string(256, 'x') + R"json("})json";
	std::string Nonce = "previous";
	EXPECT_FALSE(AmfKogStats::ParseCsrfTokenResponse(Response.data(), Response.size(), &Nonce));
	EXPECT_TRUE(Nonce.empty());
}

TEST(AmfKogStats, ParsesPlayerProfileAndOnlyMarksReturnedFields)
{
	const char *pResponse = R"json({"data":"{\"points\":{\"Name\":\"fixture-player\",\"TPoints\":430},\"mapsFinished\":[{},{}]}"})json";
	AmfKogStats::SPlayer Player;
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pResponse, std::char_traits<char>::length(pResponse), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_Name, "fixture-player");
	EXPECT_EQ(Player.m_TotalPointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_TotalPoints, 430);
	EXPECT_EQ(Player.m_MapsFinishedState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_MapsFinished, 2);

	const char *pPartial = R"json({"data":"{\"p\":{\"Name\":\"partial-player\"}}"})json";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pPartial, std::char_traits<char>::length(pPartial), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_TotalPointsState, AmfKogStats::EValueState::MISSING);
	EXPECT_EQ(Player.m_MapsFinishedState, AmfKogStats::EValueState::MISSING);
}

TEST(AmfKogStats, ParsesTheRecoveredMeowProfileFieldsAndOrdersHistory)
{
	const char *pResponse = R"json({"data":"{\"points\":{\"Name\":\"fixture-player\",\"Rank\":\"7\",\"TPoints\":\"430\",\"Points\":400,\"Seasonpoints\":\"30\",\"Powers\":\"tester\"},\"time_wasted\":\"7200\",\"unfinishedMaps\":[{},{}],\"last_tee\":[{\"SkinName\":\"default\",\"SkinColorBody\":\"1\",\"SkinColorFeet\":2}],\"fin_main\":\"8\",\"easy_maps\":98,\"main_maps\":99,\"lastteammates\":[{\"Namee\":\"Alice\",\"finishesnumber\":\"4\"}],\"mapsFinished\":[{\"Map\":\"old\",\"TS\":\"2024-01-01 00:00:00\",\"count\":2,\"T\":\"65.5\"},{\"Map\":\"newest\",\"TS\":\"2024-03-01 12:00:00\",\"count\":1,\"T\":60},{\"Map\":\"middle\",\"TS\":\"2024-02-01 00:00:00\",\"coun\":3,\"T\":61}],\"points_over_time\":[{\"label\":\"p0\",\"y\":0},{\"label\":\"p1\",\"y\":1},{\"label\":\"p2\",\"y\":2},{\"label\":\"p3\",\"y\":3},{\"label\":\"p4\",\"y\":4},{\"label\":\"p5\",\"y\":5},{\"label\":\"p6\",\"y\":6},{\"label\":\"p7\",\"y\":7}]}"})json";
	AmfKogStats::SPlayer Player;
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pResponse, std::char_traits<char>::length(pResponse), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_Name, "fixture-player");
	EXPECT_EQ(Player.m_Rank, 7);
	EXPECT_EQ(Player.m_TotalPoints, 430);
	EXPECT_EQ(Player.m_Points, 400);
	EXPECT_EQ(Player.m_SeasonPoints, 30);
	EXPECT_EQ(Player.m_RankState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_PointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_SeasonPointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_Powers, "tester");
	EXPECT_TRUE(Player.m_HasPowers);
	EXPECT_DOUBLE_EQ(Player.m_HoursPlayed, 2.0);
	EXPECT_EQ(Player.m_HoursPlayedState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_UnfinishedMaps, 2);
	EXPECT_EQ(Player.m_UnfinishedMapsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_Skin, "default");
	EXPECT_TRUE(Player.m_HasTee);
	EXPECT_EQ(Player.m_SkinColorBodyState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_SkinColorFeetState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_SkinColorBody, 1);
	EXPECT_EQ(Player.m_SkinColorFeet, 2);
	EXPECT_EQ(Player.m_aCategories[0].m_Finishes, 8);
	EXPECT_EQ(Player.m_aCategories[0].m_FinishesState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_aCategories[0].m_Total, 98);
	EXPECT_EQ(Player.m_aCategories[0].m_TotalState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_aCategories[1].m_Total, 99);
	ASSERT_EQ(Player.m_vTeammates.size(), 1U);
	EXPECT_EQ(Player.m_vTeammates[0].m_Name, "Alice");
	EXPECT_EQ(Player.m_vTeammates[0].m_Finishes, 4);
	EXPECT_EQ(Player.m_vTeammates[0].m_FinishesState, AmfKogStats::EValueState::VALID);
	ASSERT_EQ(Player.m_vRecentFinishes.size(), 3U);
	EXPECT_EQ(Player.m_vRecentFinishes[0].m_Map, "newest");
	EXPECT_EQ(Player.m_vRecentFinishes[1].m_Map, "middle");
	EXPECT_EQ(Player.m_vRecentFinishes[2].m_Map, "old");
	EXPECT_EQ(Player.m_vRecentFinishes[2].m_Count, 2);
	EXPECT_DOUBLE_EQ(Player.m_vRecentFinishes[2].m_Seconds, 65.5);
	EXPECT_EQ(Player.m_vRecentFinishes[2].m_CountState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_vRecentFinishes[2].m_SecondsState, AmfKogStats::EValueState::VALID);
	ASSERT_EQ(Player.m_vPointsHistory.size(), 6U);
	EXPECT_EQ(Player.m_vPointsHistory.front().m_Label, "p2");
	EXPECT_EQ(Player.m_vPointsHistory.back().m_Points, 7);
	EXPECT_EQ(Player.m_vPointsHistory.back().m_PointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 22);
}

TEST(AmfKogStats, ParsesAllAvailableCategoriesWithoutConfusingFinishRowsWithRepeatCounts)
{
	const char *pResponse = R"json({"data":"{\"points\":{\"Name\":\"category-player\",\"TPoints\":0},\"fin_main\":1,\"fin_mn\":2,\"fin_hrd\":3,\"fin_ins\":4,\"fin_ext\":5,\"fin_sol\":6,\"fin_mod\":7,\"easy_maps\":10,\"main_maps\":20,\"hard_maps\":30,\"ins_maps\":40,\"ext_maps\":50,\"sol_maps\":60,\"mod_maps\":70,\"mapsFinished\":[{\"Map\":\"alpha\",\"count\":8},{\"Map\":\"beta\",\"count\":3}],\"lastteammates\":[],\"points_over_time\":[]}"})json";
	AmfKogStats::SPlayer Player;
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pResponse, std::char_traits<char>::length(pResponse), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	ASSERT_EQ(Player.m_aCategories.size(), 7U);
	for(size_t i = 0; i < Player.m_aCategories.size(); ++i)
	{
		EXPECT_EQ(Player.m_aCategories[i].m_FinishesState, AmfKogStats::EValueState::VALID);
		EXPECT_EQ(Player.m_aCategories[i].m_TotalState, AmfKogStats::EValueState::VALID);
		EXPECT_EQ(Player.m_aCategories[i].m_Finishes, static_cast<int>(i + 1));
		EXPECT_EQ(Player.m_aCategories[i].m_Total, static_cast<int>((i + 1) * 10));
	}
	EXPECT_EQ(Player.m_TotalPointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_TotalPoints, 0); // A real zero remains distinguishable from a missing field.
	EXPECT_EQ(Player.m_MapsFinished, 2); // Count unique map rows; do not sum the per-row `count` field.
	EXPECT_EQ(Player.m_vRecentFinishes.size(), 2U);
	EXPECT_TRUE(Player.m_vTeammates.empty());
	EXPECT_TRUE(Player.m_vPointsHistory.empty());
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 11);
}

TEST(AmfKogStats, StrictNumericParsingDistinguishesZeroMissingAndInvalidValues)
{
	const char *pResponse = R"json({"data":"{\"points\":{\"Name\":\"strict-player\",\"TPoints\":\"0\",\"Points\":\" 0 \",\"Seasonpoints\":\"12junk\",\"Rank\":\"2147483648\"},\"time_wasted\":\"0\",\"unfinishedMaps\":\"999999999999999999999\",\"fin_main\":\"not-a-number\",\"easy_maps\":0,\"last_tee\":[{\"SkinName\":\"default\",\"SkinColorBody\":\"5tail\",\"SkinColorFeet\":0}],\"lastteammates\":[{\"Namee\":\"Alice\",\"finishesnumber\":\"4x\"}],\"mapsFinished\":[{\"Map\":\"bad-time\",\"count\":\"1x\",\"T\":\"7.5sec\"}],\"points_over_time\":[{\"label\":\"bad-point\",\"y\":\"nope\"}]}"})json";
	AmfKogStats::SPlayer Player;
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pResponse, std::char_traits<char>::length(pResponse), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);

	EXPECT_EQ(Player.m_TotalPointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_TotalPoints, 0);
	EXPECT_EQ(Player.m_PointsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_Points, 0);
	EXPECT_EQ(Player.m_RankState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_SeasonPointsState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_HoursPlayedState, AmfKogStats::EValueState::VALID);
	EXPECT_DOUBLE_EQ(Player.m_HoursPlayed, 0.0);
	EXPECT_EQ(Player.m_UnfinishedMapsState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_aCategories[0].m_FinishesState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_aCategories[0].m_TotalState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_aCategories[0].m_Total, 0);
	EXPECT_EQ(Player.m_MapsFinishedState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_MapsFinished, 1);
	EXPECT_EQ(Player.m_SkinColorBodyState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_SkinColorFeetState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_vTeammates[0].m_FinishesState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_vRecentFinishes[0].m_CountState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_vRecentFinishes[0].m_SecondsState, AmfKogStats::EValueState::INVALID);
	ASSERT_EQ(Player.m_vPointsHistory.size(), 1U);
	EXPECT_EQ(Player.m_vPointsHistory[0].m_PointsState, AmfKogStats::EValueState::INVALID);

	EXPECT_EQ(AmfKogStats::ValueText(Player.m_TotalPointsState, Player.m_TotalPoints), "0");
	EXPECT_EQ(AmfKogStats::ValueText(AmfKogStats::EValueState::MISSING, 0), "");
	EXPECT_EQ(AmfKogStats::ValueText(Player.m_RankState, Player.m_Rank), "—");
	EXPECT_EQ(AmfKogStats::ValueText(Player.m_vPointsHistory[0].m_PointsState, Player.m_vPointsHistory[0].m_Points), "—");
}

TEST(AmfKogStats, RejectsMalformedAndOutOfRangeNumericStringsCompletely)
{
	const char *pMalformed = R"json({"data":"{\"points\":{\"Name\":\"strict-player\",\"Rank\":\"17 trailing\",\"TPoints\":\"9223372036854775808\",\"Points\":\"-9223372036854775809\",\"Seasonpoints\":1.25},\"time_wasted\":\"1e999\",\"unfinishedMaps\":[],\"mapsFinished\":\"3oops\"}"})json";
	AmfKogStats::SPlayer Player;
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pMalformed, std::char_traits<char>::length(pMalformed), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_RankState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_TotalPointsState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_PointsState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_SeasonPointsState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_HoursPlayedState, AmfKogStats::EValueState::INVALID);
	EXPECT_EQ(Player.m_UnfinishedMapsState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_UnfinishedMaps, 0);
	EXPECT_EQ(Player.m_MapsFinishedState, AmfKogStats::EValueState::INVALID);

	const char *pZeroFraction = R"json({"data":"{\"points\":{\"Name\":\"strict-player\",\"Rank\":0.0}}"})json";
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pZeroFraction, std::char_traits<char>::length(pZeroFraction), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_RankState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_Rank, 0);

	const char *pHugeTime = R"json({"data":"{\"points\":{\"Name\":\"strict-player\"},\"mapsFinished\":[{\"Map\":\"huge-time\",\"T\":\"1e100\"}]}"})json";
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pHugeTime, std::char_traits<char>::length(pHugeTime), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	ASSERT_EQ(Player.m_vRecentFinishes.size(), 1U);
	EXPECT_EQ(Player.m_vRecentFinishes[0].m_SecondsState, AmfKogStats::EValueState::INVALID);

	const char *pHexTime = R"json({"data":"{\"points\":{\"Name\":\"strict-player\"},\"time_wasted\":\"0x1p2\"}"})json";
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pHexTime, std::char_traits<char>::length(pHexTime), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_HoursPlayedState, AmfKogStats::EValueState::INVALID);
}

TEST(AmfKogStats, HandlesEmptyOptionalCollectionsAndLongNicknames)
{
	const char *pEmptyCollections = R"json({"data":"{\"points\":{\"Name\":\"empty-collections\"},\"mapsFinished\":[],\"lastteammates\":[],\"points_over_time\":[]}"})json";
	AmfKogStats::SPlayer Player;
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pEmptyCollections, std::char_traits<char>::length(pEmptyCollections), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_MapsFinishedState, AmfKogStats::EValueState::VALID);
	EXPECT_EQ(Player.m_MapsFinished, 0);
	EXPECT_TRUE(Player.m_vRecentFinishes.empty());
	EXPECT_TRUE(Player.m_vTeammates.empty());
	EXPECT_TRUE(Player.m_vPointsHistory.empty());
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 3);

	const std::string LongName(100, 'n');
	const std::string Inner = "{\"points\":{\"Name\":" + AmfKogStats::JsonQuote(LongName) + "}}";
	const std::string Response = "{\"data\":" + AmfKogStats::JsonQuote(Inner) + "}";
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(Response.data(), Response.size(), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_Name.size(), 63U);
	EXPECT_EQ(Player.m_Name, std::string(63, 'n'));
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 2);
}

TEST(AmfKogStats, SupportsLegacyProfileAndRejectsMalformedInnerJson)
{
	const char *pLegacy = R"json({"data":"{\"p\":{\"Name\":\"legacy-player\",\"TPoints\":12},\"mapsFinished\":\"3\"}"})json";
	AmfKogStats::SPlayer Player;
	ASSERT_EQ(AmfKogStats::ParsePlayerResponse(pLegacy, std::char_traits<char>::length(pLegacy), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_Name, "legacy-player");
	EXPECT_EQ(Player.m_TotalPoints, 12);
	EXPECT_EQ(Player.m_MapsFinished, 3);

	const char *pInvalidInner = R"json({"data":"not-json"})json";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pInvalidInner, std::char_traits<char>::length(pInvalidInner), &Player), AmfKogStats::EPlayerParseResult::INVALID_JSON);
}

TEST(AmfKogStats, SeparatesEmptyInvalidAndUnknownPlayerResponses)
{
	AmfKogStats::SPlayer Player;
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(nullptr, 0, &Player), AmfKogStats::EPlayerParseResult::EMPTY_BODY);
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse("{bad", 4, &Player), AmfKogStats::EPlayerParseResult::INVALID_JSON);
	const char *pUnknown = R"json({"data":"{}"})json";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pUnknown, std::char_traits<char>::length(pUnknown), &Player), AmfKogStats::EPlayerParseResult::PROFILE_NOT_FOUND);
}

TEST(AmfKogStats, DiagnosesHttp200HtmlAndKoGEmptyResultSets)
{
	using AmfKogStats::ERequestStage;
	using AmfKogStats::EResponseResult;
	const char *pHtml = "  <!doctype html><title>KoG</title>";
	EXPECT_STREQ(AmfKogStats::BodyKind(pHtml, std::char_traits<char>::length(pHtml)), "html");
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::LANDING_PAGE, "text/html", "", pHtml, std::char_traits<char>::length(pHtml)), EResponseResult::SUCCESS);
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::CSRF_TOKEN, "text/html", "", pHtml, std::char_traits<char>::length(pHtml)), EResponseResult::UNEXPECTED_HTML);
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::PLAYER_DATA, "text/html", "", pHtml, std::char_traits<char>::length(pHtml)), EResponseResult::UNEXPECTED_HTML);
	AmfKogStats::SPlayer Player;
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pHtml, std::char_traits<char>::length(pHtml), &Player), AmfKogStats::EPlayerParseResult::HTML_RESPONSE);

	const char *pEmptyArray = R"json({"data":[]})json";
	EXPECT_STREQ(AmfKogStats::BodyKind(pEmptyArray, std::char_traits<char>::length(pEmptyArray)), "json-candidate");
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::PLAYER_DATA, "application/json; charset=utf-8", "", pEmptyArray, std::char_traits<char>::length(pEmptyArray)), EResponseResult::SUCCESS);
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pEmptyArray, std::char_traits<char>::length(pEmptyArray), &Player), AmfKogStats::EPlayerParseResult::EMPTY_RESULT_SET);
	const char *pEmptyString = R"json({"data":""})json";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pEmptyString, std::char_traits<char>::length(pEmptyString), &Player), AmfKogStats::EPlayerParseResult::EMPTY_RESULT_SET);
}

TEST(AmfKogStats, DiagnosesMissingAndUnexpectedKoGDataShapes)
{
	AmfKogStats::SPlayer Player;
	const char *pMissing = R"json({"message":"ok"})json";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pMissing, std::char_traits<char>::length(pMissing), &Player), AmfKogStats::EPlayerParseResult::MISSING_DATA);
	const char *pObjectData = R"json({"data":{}})json";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pObjectData, std::char_traits<char>::length(pObjectData), &Player), AmfKogStats::EPlayerParseResult::UNEXPECTED_DATA_FORMAT);
	const char *pScalarRoot = "[]";
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pScalarRoot, std::char_traits<char>::length(pScalarRoot), &Player), AmfKogStats::EPlayerParseResult::UNEXPECTED_DATA_FORMAT);
	EXPECT_STREQ(AmfKogStats::PlayerParseResultName(AmfKogStats::EPlayerParseResult::EMPTY_RESULT_SET), "empty-result-set");
}

TEST(AmfKogStats, DoesNotBlockAValidJsonProfileContainingCloudflareText)
{
	using AmfKogStats::ERequestStage;
	using AmfKogStats::EResponseResult;
	const char *pResponse = R"json({"data":"{\"points\":{\"Name\":\"REIZI\",\"TPoints\":1},\"note\":\"Cloudflare is mentioned here\"}"})json";
	AmfKogStats::SPlayer Player;
	EXPECT_EQ(AmfKogStats::ClassifyResponse(true, true, 200, ERequestStage::PLAYER_DATA, "application/json; charset=utf-8", "", pResponse, std::char_traits<char>::length(pResponse)), EResponseResult::SUCCESS);
	EXPECT_EQ(AmfKogStats::ParsePlayerResponse(pResponse, std::char_traits<char>::length(pResponse), &Player), AmfKogStats::EPlayerParseResult::SUCCESS);
	EXPECT_EQ(Player.m_Name, "REIZI");
}

TEST(AmfKogStats, SearchTriggerAndProfileDisplayLinesFollowAvailableFields)
{
	EXPECT_FALSE(AmfKogStats::CanStartLookup(false, false));
	EXPECT_TRUE(AmfKogStats::CanStartLookup(true, false));
	EXPECT_FALSE(AmfKogStats::CanStartLookup(true, true));
	EXPECT_FALSE(AmfKogStats::HasNickname(nullptr));
	EXPECT_FALSE(AmfKogStats::HasNickname(""));
	EXPECT_TRUE(AmfKogStats::HasNickname("Player With Spaces"));

	AmfKogStats::SPlayer Player;
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 2);
	Player.m_TotalPointsState = AmfKogStats::EValueState::VALID;
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 3);
	Player.m_MapsFinishedState = AmfKogStats::EValueState::INVALID;
	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 3);
}

TEST(AmfKogStats, CompactProfileRowsAccountForAllAvailableSections)
{
	AmfKogStats::SPlayer Player;
	Player.m_TotalPointsState = AmfKogStats::EValueState::VALID;
	Player.m_MapsFinishedState = AmfKogStats::EValueState::VALID;
	Player.m_RankState = AmfKogStats::EValueState::VALID;
	Player.m_PointsState = AmfKogStats::EValueState::VALID;
	Player.m_SeasonPointsState = AmfKogStats::EValueState::VALID;
	Player.m_HasPowers = true;
	Player.m_HoursPlayedState = AmfKogStats::EValueState::VALID;
	Player.m_UnfinishedMapsState = AmfKogStats::EValueState::VALID;
	Player.m_HasTee = true;
	Player.m_aCategories[0].m_FinishesState = AmfKogStats::EValueState::VALID;
	Player.m_aCategories[1].m_FinishesState = AmfKogStats::EValueState::VALID;
	Player.m_vRecentFinishes.push_back({});
	Player.m_vRecentFinishes.push_back({});
	Player.m_vTeammates.push_back({});
	Player.m_vPointsHistory.push_back({});
	Player.m_vPointsHistory.push_back({});

	EXPECT_EQ(AmfKogStats::ResultContentLineCount(Player), 17);
}

TEST(AmfKogStats, CollapsingProfileHidesRowsWithoutDiscardingStatistics)
{
	AmfKogStats::SPlayer Player;
	Player.m_Name = "REIZI";
	Player.m_TotalPointsState = AmfKogStats::EValueState::VALID;
	Player.m_TotalPoints = 12345;
	Player.m_vRecentFinishes.push_back({});
	const int ExpandedRows = AmfKogStats::VisibleResultContentLineCount(Player, true);

	EXPECT_GT(ExpandedRows, 0);
	EXPECT_EQ(AmfKogStats::VisibleResultContentLineCount(Player, false), 0);
	EXPECT_EQ(AmfKogStats::VisibleResultContentLineCount(Player, true), ExpandedRows);
	EXPECT_EQ(Player.m_Name, "REIZI");
	EXPECT_EQ(Player.m_TotalPoints, 12345);
	ASSERT_EQ(Player.m_vRecentFinishes.size(), 1U);
}

TEST(AmfSettingsTabPolicy, AddsMiscellaneousBeforeInformationWithoutChangingSavedInformationId)
{
	EXPECT_EQ(AmfSettingsTabPolicy::PAGE_INFORMATION, 2);
	EXPECT_EQ(AmfSettingsTabPolicy::PAGE_MISCELLANEOUS, 3);
	EXPECT_EQ(AmfSettingsTabPolicy::PageForDisplayIndex(2), AmfSettingsTabPolicy::PAGE_MISCELLANEOUS);
	EXPECT_EQ(AmfSettingsTabPolicy::PageForDisplayIndex(3), AmfSettingsTabPolicy::PAGE_INFORMATION);
	EXPECT_LT(AmfSettingsTabPolicy::DisplayIndexForPage(AmfSettingsTabPolicy::PAGE_MISCELLANEOUS), AmfSettingsTabPolicy::DisplayIndexForPage(AmfSettingsTabPolicy::PAGE_INFORMATION));
	EXPECT_EQ(AmfSettingsTabPolicy::ResolvePage(0, 2), AmfSettingsTabPolicy::PAGE_INFORMATION);
	EXPECT_EQ(AmfSettingsTabPolicy::ResolvePage(0, 3), AmfSettingsTabPolicy::PAGE_MISCELLANEOUS);
	EXPECT_FALSE(AmfSettingsTabPolicy::IsHidden(0, AmfSettingsTabPolicy::PAGE_MISCELLANEOUS));
	const int HiddenMisc = AmfSettingsTabPolicy::SetHidden(0, AmfSettingsTabPolicy::PAGE_MISCELLANEOUS, true);
	EXPECT_TRUE(AmfSettingsTabPolicy::IsHidden(HiddenMisc, AmfSettingsTabPolicy::PAGE_MISCELLANEOUS));
	EXPECT_EQ(AmfSettingsTabPolicy::ResolvePage(HiddenMisc, AmfSettingsTabPolicy::PAGE_MISCELLANEOUS), AmfSettingsTabPolicy::PAGE_INFORMATION);
	EXPECT_FALSE(AmfSettingsTabPolicy::IsHidden(AmfSettingsTabPolicy::SetHidden(HiddenMisc, AmfSettingsTabPolicy::PAGE_MISCELLANEOUS, false), AmfSettingsTabPolicy::PAGE_MISCELLANEOUS));
}
