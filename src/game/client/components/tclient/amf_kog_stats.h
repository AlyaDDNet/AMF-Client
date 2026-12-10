#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_KOG_STATS_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_KOG_STATS_H

#include <engine/shared/json.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AmfKogStats
{
enum class EResponseResult
{
	SUCCESS,
	NETWORK_ERROR,
	HTTP_ERROR,
	CLOUDFLARE_CHALLENGE,
	EMPTY_BODY,
	UNEXPECTED_HTML,
};

enum class ERequestStage
{
	LANDING_PAGE,
	CSRF_TOKEN,
	PLAYER_DATA,
};

enum class EPlayerParseResult
{
	SUCCESS,
	EMPTY_BODY,
	HTML_RESPONSE,
	INVALID_JSON,
	MISSING_DATA,
	EMPTY_RESULT_SET,
	UNEXPECTED_DATA_FORMAT,
	PROFILE_NOT_FOUND,
};

enum class EValueState
{
	MISSING,
	VALID,
	INVALID,
};

inline bool HasValue(EValueState State)
{
	return State != EValueState::MISSING;
}

template<typename T>
inline std::string ValueText(EValueState State, T Value)
{
	if(State == EValueState::INVALID)
		return "—";
	return State == EValueState::VALID ? std::to_string(Value) : std::string{};
}

struct SCategory
{
	const char *m_pName = "";
	int m_Finishes = 0;
	int m_Total = 0;
	EValueState m_FinishesState = EValueState::MISSING;
	EValueState m_TotalState = EValueState::MISSING;
};

struct STeammate
{
	std::string m_Name;
	int m_Finishes = 0;
	EValueState m_FinishesState = EValueState::MISSING;
};

struct SFinish
{
	std::string m_Map;
	std::string m_Timestamp;
	int m_Count = 0;
	double m_Seconds = 0.0;
	EValueState m_CountState = EValueState::MISSING;
	EValueState m_SecondsState = EValueState::MISSING;
};

struct SPointHistory
{
	std::string m_Label;
	int m_Points = 0;
	EValueState m_PointsState = EValueState::MISSING;
};

struct SPlayer
{
	std::string m_Name;
	std::string m_Skin;
	std::string m_Powers;
	int m_Rank = 0;
	int64_t m_TotalPoints = 0;
	int64_t m_Points = 0;
	int64_t m_SeasonPoints = 0;
	int64_t m_MapsFinished = 0;
	int m_UnfinishedMaps = 0;
	double m_HoursPlayed = 0.0;
	int m_SkinColorBody = 0;
	int m_SkinColorFeet = 0;
	EValueState m_RankState = EValueState::MISSING;
	EValueState m_TotalPointsState = EValueState::MISSING;
	EValueState m_PointsState = EValueState::MISSING;
	EValueState m_SeasonPointsState = EValueState::MISSING;
	EValueState m_MapsFinishedState = EValueState::MISSING;
	EValueState m_UnfinishedMapsState = EValueState::MISSING;
	EValueState m_HoursPlayedState = EValueState::MISSING;
	EValueState m_SkinColorBodyState = EValueState::MISSING;
	EValueState m_SkinColorFeetState = EValueState::MISSING;
	bool m_HasPowers = false;
	bool m_HasTee = false;
	std::array<SCategory, 7> m_aCategories{{
		{"Easy"}, {"Main"}, {"Hard"}, {"Insane"}, {"Extreme"}, {"Solo"}, {"Moderate"}}};
	std::vector<STeammate> m_vTeammates;
	std::vector<SFinish> m_vRecentFinishes;
	std::vector<SPointHistory> m_vPointsHistory;
};

inline const char *BodyKind(const char *pBody, size_t BodyLength)
{
	if(!pBody || BodyLength == 0)
		return "empty";
	size_t Position = 0;
	if(BodyLength >= 3 && static_cast<unsigned char>(pBody[0]) == 0xef && static_cast<unsigned char>(pBody[1]) == 0xbb && static_cast<unsigned char>(pBody[2]) == 0xbf)
		Position = 3;
	while(Position < BodyLength && (pBody[Position] == ' ' || pBody[Position] == '\t' || pBody[Position] == '\r' || pBody[Position] == '\n'))
		++Position;
	if(Position >= BodyLength)
		return "empty";
	if(pBody[Position] == '<')
		return "html";
	if(pBody[Position] == '{' || pBody[Position] == '[')
		return "json-candidate";
	return "text-or-binary";
}

inline const char *PlayerParseResultName(EPlayerParseResult Result)
{
	switch(Result)
	{
	case EPlayerParseResult::SUCCESS: return "success";
	case EPlayerParseResult::EMPTY_BODY: return "empty-body";
	case EPlayerParseResult::HTML_RESPONSE: return "html-response";
	case EPlayerParseResult::INVALID_JSON: return "invalid-json";
	case EPlayerParseResult::MISSING_DATA: return "missing-data";
	case EPlayerParseResult::EMPTY_RESULT_SET: return "empty-result-set";
	case EPlayerParseResult::UNEXPECTED_DATA_FORMAT: return "unexpected-data-format";
	case EPlayerParseResult::PROFILE_NOT_FOUND: return "profile-not-found";
	}
	return "unknown";
}

inline bool CanStartLookup(bool SearchTriggered, bool IsLoading)
{
	return SearchTriggered && !IsLoading;
}

inline bool HasNickname(const char *pNickname)
{
	return pNickname != nullptr && pNickname[0] != '\0';
}

inline int ResultContentLineCount(const SPlayer &Player)
{
	int Lines = 2; // Profile heading and player name.
	const int OverviewMetrics = HasValue(Player.m_TotalPointsState) + HasValue(Player.m_MapsFinishedState) + HasValue(Player.m_RankState) + HasValue(Player.m_PointsState) +
		HasValue(Player.m_SeasonPointsState) + Player.m_HasPowers + HasValue(Player.m_HoursPlayedState) + HasValue(Player.m_UnfinishedMapsState);
	Lines += (OverviewMetrics + 1) / 2; // Two compact label/value metrics per row.
	Lines += Player.m_HasTee || HasValue(Player.m_SkinColorBodyState) || HasValue(Player.m_SkinColorFeetState);

	int Categories = 0;
	for(const SCategory &Category : Player.m_aCategories)
		Categories += HasValue(Category.m_FinishesState);
	if(Categories > 0)
		Lines += 1 + (Categories + 1) / 2; // Section heading and two-column category rows.

	if(!Player.m_vRecentFinishes.empty())
		Lines += 1 + static_cast<int>(Player.m_vRecentFinishes.size()); // Heading and one compact row per finish.
	if(!Player.m_vTeammates.empty())
		Lines += 1 + static_cast<int>(Player.m_vTeammates.size()); // Heading and one compact row per teammate.
	if(!Player.m_vPointsHistory.empty())
		Lines += 1 + static_cast<int>(Player.m_vPointsHistory.size());
	return Lines;
}

inline int VisibleResultContentLineCount(const SPlayer &Player, bool Expanded)
{
	return Expanded ? ResultContentLineCount(Player) : 0;
}

inline bool ContainsCaseInsensitive(const char *pText, size_t Length, std::string_view Needle)
{
	if(!pText || Needle.empty() || Length < Needle.size())
		return false;
	for(size_t Start = 0; Start + Needle.size() <= Length; ++Start)
	{
		bool Match = true;
		for(size_t i = 0; i < Needle.size(); ++i)
		{
			unsigned char A = static_cast<unsigned char>(pText[Start + i]);
			unsigned char B = static_cast<unsigned char>(Needle[i]);
			if(A >= 'A' && A <= 'Z')
				A = static_cast<unsigned char>(A - 'A' + 'a');
			if(B >= 'A' && B <= 'Z')
				B = static_cast<unsigned char>(B - 'A' + 'a');
			if(A != B)
			{
				Match = false;
				break;
			}
		}
		if(Match)
			return true;
	}
	return false;
}

inline bool StartsWithCaseInsensitive(std::string_view Text, std::string_view Prefix)
{
	if(Text.size() < Prefix.size())
		return false;
	for(size_t i = 0; i < Prefix.size(); ++i)
	{
		unsigned char A = static_cast<unsigned char>(Text[i]);
		unsigned char B = static_cast<unsigned char>(Prefix[i]);
		if(A >= 'A' && A <= 'Z')
			A = static_cast<unsigned char>(A - 'A' + 'a');
		if(B >= 'A' && B <= 'Z')
			B = static_cast<unsigned char>(B - 'A' + 'a');
		if(A != B)
			return false;
	}
	return true;
}

inline bool IsHtmlContentType(std::string_view ContentType)
{
	return StartsWithCaseInsensitive(ContentType, "text/html") || StartsWithCaseInsensitive(ContentType, "application/xhtml+xml");
}

inline const char *ContentTypeKind(std::string_view ContentType)
{
	if(ContentType.empty())
		return "missing";
	if(IsHtmlContentType(ContentType))
		return "text/html";
	if(StartsWithCaseInsensitive(ContentType, "application/json") || StartsWithCaseInsensitive(ContentType, "text/json") ||
		StartsWithCaseInsensitive(ContentType, "application/problem+json"))
		return "application/json";
	return "other";
}

inline bool IsCfMitigatedChallenge(std::string_view Value)
{
	while(!Value.empty() && (Value.front() == ' ' || Value.front() == '\t'))
		Value.remove_prefix(1);
	while(!Value.empty() && (Value.back() == ' ' || Value.back() == '\t' || Value.back() == '\r' || Value.back() == '\n'))
		Value.remove_suffix(1);
	return StartsWithCaseInsensitive(Value, "challenge") && Value.size() == sizeof("challenge") - 1;
}

inline bool HasCloudflareChallengeSignature(std::string_view ContentType, const char *pBody, size_t BodyLength)
{
	const bool IsHtml = IsHtmlContentType(ContentType) || std::string_view(BodyKind(pBody, BodyLength)) == "html";
	if(!IsHtml)
		return false;
	return ContainsCaseInsensitive(pBody, BodyLength, "cf-chl-") ||
		ContainsCaseInsensitive(pBody, BodyLength, "cf-challenge") ||
		ContainsCaseInsensitive(pBody, BodyLength, "__cf_chl") ||
		ContainsCaseInsensitive(pBody, BodyLength, "cf_chl_opt") ||
		ContainsCaseInsensitive(pBody, BodyLength, "cf-browser-verification");
}

inline EResponseResult ClassifyResponse(bool Finished, bool TransportSucceeded, int StatusCode, ERequestStage Stage, std::string_view ContentType, std::string_view CfMitigated, const char *pBody, size_t BodyLength)
{
	if(!Finished)
		return EResponseResult::NETWORK_ERROR;
	const bool IsChallenge = IsCfMitigatedChallenge(CfMitigated) || HasCloudflareChallengeSignature(ContentType, pBody, BodyLength);
	if(StatusCode != 0 && StatusCode != 200)
		return IsChallenge ? EResponseResult::CLOUDFLARE_CHALLENGE : EResponseResult::HTTP_ERROR;
	if(StatusCode == 0 || !TransportSucceeded)
		return EResponseResult::NETWORK_ERROR;
	if(IsChallenge)
		return EResponseResult::CLOUDFLARE_CHALLENGE;
	if(BodyLength == 0)
		return EResponseResult::EMPTY_BODY;
	const bool IsHtml = IsHtmlContentType(ContentType) || std::string_view(BodyKind(pBody, BodyLength)) == "html";
	if(Stage != ERequestStage::LANDING_PAGE && IsHtml)
		return EResponseResult::UNEXPECTED_HTML;
	return EResponseResult::SUCCESS;
}

inline const char *ResponseResultName(EResponseResult Result)
{
	switch(Result)
	{
	case EResponseResult::SUCCESS: return "success";
	case EResponseResult::NETWORK_ERROR: return "network-error";
	case EResponseResult::HTTP_ERROR: return "http-error";
	case EResponseResult::CLOUDFLARE_CHALLENGE: return "cloudflare-challenge";
	case EResponseResult::EMPTY_BODY: return "empty-body";
	case EResponseResult::UNEXPECTED_HTML: return "unexpected-html";
	}
	return "unknown";
}

inline std::string JsonQuote(std::string_view Text)
{
	static constexpr char HEX[] = "0123456789abcdef";
	std::string Result;
	Result.reserve(Text.size() + 2);
	Result.push_back('"');
	for(const unsigned char Ch : Text)
	{
		switch(Ch)
		{
		case '"': Result += "\\\""; break;
		case '\\': Result += "\\\\"; break;
		case '\b': Result += "\\b"; break;
		case '\f': Result += "\\f"; break;
		case '\n': Result += "\\n"; break;
		case '\r': Result += "\\r"; break;
		case '\t': Result += "\\t"; break;
		default:
			if(Ch < 0x20)
			{
				Result += "\\u00";
				Result.push_back(HEX[Ch >> 4]);
				Result.push_back(HEX[Ch & 0x0f]);
			}
			else
				Result.push_back(static_cast<char>(Ch));
		}
	}
	Result.push_back('"');
	return Result;
}

inline std::string BuildPlayerRequestBody(std::string_view Nonce, std::string_view PlayerName)
{
	return "{\"nonce\":" + JsonQuote(Nonce) + ",\"type\":\"players\",\"player\":" + JsonQuote(PlayerName) + ",\"tz\":\"Europe/Moscow\"}";
}

inline const json_value &Field(const json_value *pObject, const char *pName)
{
	return pObject && pObject->type == json_object ? (*pObject)[pName] : json_value_none;
}

inline const json_value &Element(const json_value *pArray, unsigned Index)
{
	return pArray && pArray->type == json_array ? (*pArray)[static_cast<int>(Index)] : json_value_none;
}

inline const json_value &FieldWithLegacyName(const json_value *pObject, const char *pName, const char *pLegacyName)
{
	const json_value &Value = Field(pObject, pName);
	return Value.type == json_none ? Field(pObject, pLegacyName) : Value;
}

inline const char *String(const json_value &Value)
{
	return Value.type == json_string && Value.u.string.ptr ? Value.u.string.ptr : "";
}

inline bool IsAsciiWhitespace(char Ch)
{
	return Ch == ' ' || Ch == '\t' || Ch == '\r' || Ch == '\n' || Ch == '\f' || Ch == '\v';
}

inline bool IsDecimalNumberString(const json_value &Value)
{
	if(Value.type != json_string || !Value.u.string.ptr)
		return false;
	const char *pPosition = Value.u.string.ptr;
	const char *pLimit = pPosition + Value.u.string.length;
	while(pPosition < pLimit && IsAsciiWhitespace(*pPosition))
		++pPosition;
	if(pPosition < pLimit && (*pPosition == '+' || *pPosition == '-'))
		++pPosition;
	bool HasDigits = false;
	while(pPosition < pLimit && *pPosition >= '0' && *pPosition <= '9')
	{
		HasDigits = true;
		++pPosition;
	}
	if(pPosition < pLimit && *pPosition == '.')
	{
		++pPosition;
		while(pPosition < pLimit && *pPosition >= '0' && *pPosition <= '9')
		{
			HasDigits = true;
			++pPosition;
		}
	}
	if(!HasDigits)
		return false;
	if(pPosition < pLimit && (*pPosition == 'e' || *pPosition == 'E'))
	{
		++pPosition;
		if(pPosition < pLimit && (*pPosition == '+' || *pPosition == '-'))
			++pPosition;
		const char *pExponentStart = pPosition;
		while(pPosition < pLimit && *pPosition >= '0' && *pPosition <= '9')
			++pPosition;
		if(pPosition == pExponentStart)
			return false;
	}
	while(pPosition < pLimit && IsAsciiWhitespace(*pPosition))
		++pPosition;
	return pPosition == pLimit;
}

inline EValueState ParseInteger64(const json_value &Value, int64_t &Result)
{
	if(Value.type == json_none)
		return EValueState::MISSING;
	if(Value.type == json_integer)
	{
		Result = static_cast<int64_t>(Value.u.integer);
		return EValueState::VALID;
	}
	if(Value.type == json_double)
	{
		constexpr double Int64Limit = 9223372036854775808.0;
		if(!std::isfinite(Value.u.dbl) || std::trunc(Value.u.dbl) != Value.u.dbl || Value.u.dbl < -Int64Limit || Value.u.dbl >= Int64Limit)
			return EValueState::INVALID;
		Result = static_cast<int64_t>(Value.u.dbl);
		return EValueState::VALID;
	}
	if(Value.type != json_string || !Value.u.string.ptr)
		return EValueState::INVALID;

	errno = 0;
	char *pEnd = nullptr;
	const long long Parsed = std::strtoll(Value.u.string.ptr, &pEnd, 10);
	if(errno == ERANGE || pEnd == Value.u.string.ptr)
		return EValueState::INVALID;
	const char *pLimit = Value.u.string.ptr + Value.u.string.length;
	while(pEnd < pLimit && IsAsciiWhitespace(*pEnd))
		++pEnd;
	if(pEnd != pLimit || Parsed < std::numeric_limits<int64_t>::min() || Parsed > std::numeric_limits<int64_t>::max())
		return EValueState::INVALID;
	Result = static_cast<int64_t>(Parsed);
	return EValueState::VALID;
}

inline EValueState ParseInteger(const json_value &Value, int &Result)
{
	int64_t Parsed = 0;
	const EValueState State = ParseInteger64(Value, Parsed);
	if(State != EValueState::VALID)
		return State;
	if(Parsed < std::numeric_limits<int>::min() || Parsed > std::numeric_limits<int>::max())
		return EValueState::INVALID;
	Result = static_cast<int>(Parsed);
	return EValueState::VALID;
}

inline EValueState ParseNumber(const json_value &Value, double &Result)
{
	if(Value.type == json_none)
		return EValueState::MISSING;
	if(Value.type == json_integer)
	{
		Result = static_cast<double>(Value.u.integer);
		return std::isfinite(Result) ? EValueState::VALID : EValueState::INVALID;
	}
	if(Value.type == json_double)
	{
		if(!std::isfinite(Value.u.dbl))
			return EValueState::INVALID;
		Result = Value.u.dbl;
		return EValueState::VALID;
	}
	if(Value.type != json_string || !Value.u.string.ptr)
		return EValueState::INVALID;
	if(!IsDecimalNumberString(Value))
		return EValueState::INVALID;

	errno = 0;
	char *pEnd = nullptr;
	const double Parsed = std::strtod(Value.u.string.ptr, &pEnd);
	if(errno == ERANGE || pEnd == Value.u.string.ptr || !std::isfinite(Parsed))
		return EValueState::INVALID;
	const char *pLimit = Value.u.string.ptr + Value.u.string.length;
	while(pEnd < pLimit && IsAsciiWhitespace(*pEnd))
		++pEnd;
	if(pEnd != pLimit)
		return EValueState::INVALID;
	Result = Parsed;
	return EValueState::VALID;
}

inline EValueState ParseNonnegativeNumber(const json_value &Value, double &Result)
{
	const EValueState State = ParseNumber(Value, Result);
	if(State == EValueState::VALID && Result < 0.0)
		return EValueState::INVALID;
	return State;
}

inline EValueState ParseFinishTime(const json_value &Value, double &Result)
{
	const EValueState State = ParseNonnegativeNumber(Value, Result);
	if(State == EValueState::VALID && Result / 60.0 > std::numeric_limits<int>::max())
		return EValueState::INVALID;
	return State;
}

inline EValueState ParseArrayCount(const json_value &Value, int &Result)
{
	if(Value.type != json_array)
		return EValueState::INVALID;
	if(Value.u.array.length > static_cast<unsigned>(std::numeric_limits<int>::max()))
		return EValueState::INVALID;
	Result = static_cast<int>(Value.u.array.length);
	return EValueState::VALID;
}

inline void CopyFixedString(std::string &Destination, const json_value &Value, size_t Capacity)
{
	const char *pValue = String(Value);
	const size_t Length = std::char_traits<char>::length(pValue);
	Destination.assign(pValue, std::min(Length, Capacity > 0 ? Capacity - 1 : size_t{0}));
}

inline bool ReadDigits(std::string_view Text, size_t &Position, size_t Count, int &Value)
{
	if(Position + Count > Text.size())
		return false;
	Value = 0;
	for(size_t i = 0; i < Count; ++i)
	{
		const char Digit = Text[Position++];
		if(Digit < '0' || Digit > '9')
			return false;
		Value = Value * 10 + Digit - '0';
	}
	return true;
}

inline bool ParseCompletionTimestamp(std::string_view Text, int64_t &Timestamp)
{
	size_t Position = 0;
	int Year, Month, Day, Hour = 0, Minute = 0, Second = 0;
	if(!ReadDigits(Text, Position, 4, Year) || Position >= Text.size() || Text[Position++] != '-' ||
		!ReadDigits(Text, Position, 2, Month) || Position >= Text.size() || Text[Position++] != '-' ||
		!ReadDigits(Text, Position, 2, Day))
		return false;

	int FractionalMicroseconds = 0;
	if(Position < Text.size())
	{
		if(Text[Position] != ' ' && Text[Position] != 'T')
			return false;
		++Position;
		if(!ReadDigits(Text, Position, 2, Hour) || Position >= Text.size() || Text[Position++] != ':' ||
			!ReadDigits(Text, Position, 2, Minute) || Position >= Text.size() || Text[Position++] != ':' ||
			!ReadDigits(Text, Position, 2, Second))
			return false;
		if(Position < Text.size() && Text[Position] == '.')
		{
			++Position;
			int FractionDigits = 0;
			while(Position < Text.size() && Text[Position] >= '0' && Text[Position] <= '9')
			{
				if(FractionDigits < 6)
					FractionalMicroseconds = FractionalMicroseconds * 10 + Text[Position] - '0';
				++FractionDigits;
				++Position;
			}
			if(FractionDigits == 0)
				return false;
			while(FractionDigits < 6)
			{
				FractionalMicroseconds *= 10;
				++FractionDigits;
			}
		}
	}

	if(Year < 1 || Month < 1 || Month > 12 || Hour > 23 || Minute > 59 || Second > 59)
		return false;
	static constexpr int s_aDaysPerMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const bool LeapYear = Year % 4 == 0 && (Year % 100 != 0 || Year % 400 == 0);
	const int DaysInMonth = s_aDaysPerMonth[Month - 1] + (Month == 2 && LeapYear ? 1 : 0);
	if(Day < 1 || Day > DaysInMonth)
		return false;

	int OffsetMinutes = 0;
	if(Position < Text.size() && (Text[Position] == 'Z' || Text[Position] == 'z'))
		++Position;
	else if(Position < Text.size() && (Text[Position] == '+' || Text[Position] == '-'))
	{
		const int Sign = Text[Position++] == '+' ? 1 : -1;
		int OffsetHours, OffsetMinutePart;
		if(!ReadDigits(Text, Position, 2, OffsetHours))
			return false;
		if(Position < Text.size() && Text[Position] == ':')
			++Position;
		if(!ReadDigits(Text, Position, 2, OffsetMinutePart) || OffsetHours > 23 || OffsetMinutePart > 59)
			return false;
		OffsetMinutes = Sign * (OffsetHours * 60 + OffsetMinutePart);
	}
	if(Position != Text.size())
		return false;

	int AdjustedYear = Year - (Month <= 2);
	const int Era = AdjustedYear / 400;
	const unsigned YearOfEra = static_cast<unsigned>(AdjustedYear - Era * 400);
	const unsigned AdjustedMonth = static_cast<unsigned>(Month + (Month > 2 ? -3 : 9));
	const unsigned DayOfYear = (153 * AdjustedMonth + 2) / 5 + static_cast<unsigned>(Day) - 1;
	const unsigned DayOfEra = YearOfEra * 365 + YearOfEra / 4 - YearOfEra / 100 + DayOfYear;
	const int64_t DaysSinceEpoch = static_cast<int64_t>(Era) * 146097 + static_cast<int64_t>(DayOfEra) - 719468;
	const int64_t SecondsSinceEpoch = DaysSinceEpoch * 86400 + Hour * 3600 + Minute * 60 + Second - OffsetMinutes * 60;
	Timestamp = SecondsSinceEpoch * 1000000 + FractionalMicroseconds;
	return true;
}

inline bool ParseCsrfTokenResponse(const char *pResponse, size_t ResponseLength, std::string *pNonce)
{
	if(!pNonce)
		return false;
	pNonce->clear();
	if(!pResponse || ResponseLength == 0)
		return false;
	json_value *pJson = JsonParse(pResponse, ResponseLength);
	if(!pJson)
		return false;
	const json_value &Nonce = Field(pJson, "nonce");
	const size_t NonceLength = Nonce.type == json_string && Nonce.u.string.ptr ? std::char_traits<char>::length(Nonce.u.string.ptr) : 0;
	const bool Valid = pJson->type == json_object && Nonce.type == json_string && Nonce.u.string.ptr &&
		NonceLength > 0 && NonceLength < 256 && Nonce.u.string.length == NonceLength;
	if(Valid)
		pNonce->assign(Nonce.u.string.ptr, NonceLength);
	json_value_free(pJson);
	return Valid;
}

inline bool ParsePlayerData(const json_value *pData, SPlayer *pPlayer)
{
	if(!pData || pData->type != json_object || !pPlayer)
		return false;

	const json_value &CurrentProfile = Field(pData, "points");
	const json_value &LegacyProfile = Field(pData, "p");
	const json_value *pProfile = CurrentProfile.type == json_object ? &CurrentProfile : LegacyProfile.type == json_object ? &LegacyProfile : nullptr;
	if(!pProfile)
		return false;

	const json_value &Name = Field(pProfile, "Name");
	if(Name.type != json_string || !Name.u.string.ptr || Name.u.string.ptr[0] == '\0')
		return false;

	SPlayer Parsed;
	CopyFixedString(Parsed.m_Name, Name, 64);
	Parsed.m_RankState = ParseInteger(Field(pProfile, "Rank"), Parsed.m_Rank);
	const json_value &TotalPoints = Field(pProfile, "TPoints");
	Parsed.m_TotalPointsState = ParseInteger64(TotalPoints, Parsed.m_TotalPoints);
	const json_value &Points = Field(pProfile, "Points");
	Parsed.m_PointsState = ParseInteger64(Points, Parsed.m_Points);
	const json_value &SeasonPoints = Field(pProfile, "Seasonpoints");
	Parsed.m_SeasonPointsState = ParseInteger64(SeasonPoints, Parsed.m_SeasonPoints);
	const json_value &Powers = Field(pProfile, "Powers");
	CopyFixedString(Parsed.m_Powers, Powers, 128);
	Parsed.m_HasPowers = Powers.type == json_string && Powers.u.string.ptr && Powers.u.string.ptr[0] != '\0';

	const json_value &TimeWasted = Field(pData, "time_wasted");
	double TimeWastedSeconds = 0.0;
	Parsed.m_HoursPlayedState = ParseNonnegativeNumber(TimeWasted, TimeWastedSeconds);
	if(Parsed.m_HoursPlayedState == EValueState::VALID)
		Parsed.m_HoursPlayed = TimeWastedSeconds / 3600.0;
	const json_value &UnfinishedMaps = Field(pData, "unfinishedMaps");
	Parsed.m_UnfinishedMapsState = UnfinishedMaps.type == json_array ? ParseArrayCount(UnfinishedMaps, Parsed.m_UnfinishedMaps) : ParseInteger(UnfinishedMaps, Parsed.m_UnfinishedMaps);

	const json_value &LastTee = Field(pData, "last_tee");
	if(LastTee.type == json_array && LastTee.u.array.length > 0)
	{
		const json_value &Tee = Element(&LastTee, 0);
		CopyFixedString(Parsed.m_Skin, Field(&Tee, "SkinName"), 64);
		const json_value &BodyColor = Field(&Tee, "SkinColorBody");
		const json_value &FeetColor = FieldWithLegacyName(&Tee, "SkinColorFeet", "SkinColor");
		Parsed.m_SkinColorBodyState = ParseInteger(BodyColor, Parsed.m_SkinColorBody);
		Parsed.m_SkinColorFeetState = ParseInteger(FeetColor, Parsed.m_SkinColorFeet);
		Parsed.m_HasTee = !Parsed.m_Skin.empty() || HasValue(Parsed.m_SkinColorBodyState) || HasValue(Parsed.m_SkinColorFeetState);
	}

	static constexpr const char *s_apFinishKeys[7] = {"fin_main", "fin_mn", "fin_hrd", "fin_ins", "fin_ext", "fin_sol", "fin_mod"};
	static constexpr const char *s_apTotalKeys[7] = {"easy_maps", "main_maps", "hard_maps", "ins_maps", "ext_maps", "sol_maps", "mod_maps"};
	for(size_t i = 0; i < Parsed.m_aCategories.size(); ++i)
	{
		const json_value &Finishes = Field(pData, s_apFinishKeys[i]);
		const json_value &Total = Field(pData, s_apTotalKeys[i]);
		Parsed.m_aCategories[i].m_FinishesState = ParseInteger(Finishes, Parsed.m_aCategories[i].m_Finishes);
		Parsed.m_aCategories[i].m_TotalState = ParseInteger(Total, Parsed.m_aCategories[i].m_Total);
	}

	const json_value &Teammates = Field(pData, "lastteammates");
	if(Teammates.type == json_array)
	{
		for(unsigned i = 0; i < Teammates.u.array.length; ++i)
		{
			const json_value &Item = Element(&Teammates, i);
			STeammate Teammate;
			CopyFixedString(Teammate.m_Name, Field(&Item, "Namee"), 64);
			const json_value &FinishesNumber = Field(&Item, "finishesnumber");
			Teammate.m_FinishesState = ParseInteger(FinishesNumber, Teammate.m_Finishes);
			if(!Teammate.m_Name.empty())
				Parsed.m_vTeammates.push_back(std::move(Teammate));
		}
	}

	const json_value &Finishes = Field(pData, "mapsFinished");
	if(Finishes.type == json_array)
	{
		Parsed.m_MapsFinished = Finishes.u.array.length;
		Parsed.m_MapsFinishedState = EValueState::VALID;
		struct SFinishCandidate
		{
			SFinish m_Finish;
			int64_t m_Timestamp = 0;
			bool m_HasTimestamp = false;
		};
		std::vector<SFinishCandidate> RecentFinishes;
		RecentFinishes.reserve(Finishes.u.array.length);
		for(unsigned i = 0; i < Finishes.u.array.length; ++i)
		{
			const json_value &Item = Element(&Finishes, i);
			SFinishCandidate Candidate;
			SFinish &Finish = Candidate.m_Finish;
			CopyFixedString(Finish.m_Map, Field(&Item, "Map"), 64);
			Finish.m_CountState = ParseInteger(FieldWithLegacyName(&Item, "count", "coun"), Finish.m_Count);
			Finish.m_SecondsState = ParseFinishTime(Field(&Item, "T"), Finish.m_Seconds);
			CopyFixedString(Finish.m_Timestamp, Field(&Item, "TS"), 32);
			if(!Finish.m_Map.empty())
			{
				Candidate.m_HasTimestamp = ParseCompletionTimestamp(Finish.m_Timestamp, Candidate.m_Timestamp);
				RecentFinishes.push_back(std::move(Candidate));
			}
		}
		std::stable_sort(RecentFinishes.begin(), RecentFinishes.end(), [](const SFinishCandidate &Left, const SFinishCandidate &Right) {
			if(Left.m_HasTimestamp != Right.m_HasTimestamp)
				return Left.m_HasTimestamp;
			if(Left.m_HasTimestamp && Left.m_Timestamp != Right.m_Timestamp)
				return Left.m_Timestamp > Right.m_Timestamp;
			return false;
		});
		if(RecentFinishes.size() > 30)
			RecentFinishes.resize(30);
		for(SFinishCandidate &Candidate : RecentFinishes)
			Parsed.m_vRecentFinishes.push_back(std::move(Candidate.m_Finish));
	}
	else
		Parsed.m_MapsFinishedState = ParseInteger64(Finishes, Parsed.m_MapsFinished);

	const json_value &PointsHistory = Field(pData, "points_over_time");
	if(PointsHistory.type == json_array)
	{
		const unsigned Start = PointsHistory.u.array.length > 6 ? PointsHistory.u.array.length - 6 : 0;
		for(unsigned i = Start; i < PointsHistory.u.array.length; ++i)
		{
			const json_value &Item = Element(&PointsHistory, i);
			SPointHistory Point;
			CopyFixedString(Point.m_Label, FieldWithLegacyName(&Item, "label", "l"), 32);
			Point.m_PointsState = ParseInteger(Field(&Item, "y"), Point.m_Points);
			if(!Point.m_Label.empty() || HasValue(Point.m_PointsState))
				Parsed.m_vPointsHistory.push_back(std::move(Point));
		}
	}

	*pPlayer = std::move(Parsed);
	return true;
}

inline EPlayerParseResult ParsePlayerResponse(const char *pResponse, size_t ResponseLength, SPlayer *pPlayer)
{
	if(!pResponse || ResponseLength == 0)
		return EPlayerParseResult::EMPTY_BODY;
	if(!pPlayer)
		return EPlayerParseResult::UNEXPECTED_DATA_FORMAT;
	if(std::string_view(BodyKind(pResponse, ResponseLength)) == "html")
		return EPlayerParseResult::HTML_RESPONSE;
	json_value *pOuter = JsonParse(pResponse, ResponseLength);
	if(!pOuter)
		return EPlayerParseResult::INVALID_JSON;
	if(pOuter->type != json_object)
	{
		json_value_free(pOuter);
		return EPlayerParseResult::UNEXPECTED_DATA_FORMAT;
	}
	const json_value &Data = Field(pOuter, "data");
	if(Data.type == json_none)
	{
		json_value_free(pOuter);
		return EPlayerParseResult::MISSING_DATA;
	}
	if(Data.type == json_array && Data.u.array.length == 0)
	{
		json_value_free(pOuter);
		return EPlayerParseResult::EMPTY_RESULT_SET;
	}
	if(Data.type != json_string || !Data.u.string.ptr)
	{
		json_value_free(pOuter);
		return EPlayerParseResult::UNEXPECTED_DATA_FORMAT;
	}
	if(Data.u.string.length == 0)
	{
		json_value_free(pOuter);
		return EPlayerParseResult::EMPTY_RESULT_SET;
	}
	json_value *pData = JsonParse(Data.u.string.ptr, Data.u.string.length);
	json_value_free(pOuter);
	if(!pData)
		return EPlayerParseResult::INVALID_JSON;
	const bool Parsed = ParsePlayerData(pData, pPlayer);
	json_value_free(pData);
	return Parsed ? EPlayerParseResult::SUCCESS : EPlayerParseResult::PROFILE_NOT_FOUND;
}
} // namespace AmfKogStats

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_AMF_KOG_STATS_H
