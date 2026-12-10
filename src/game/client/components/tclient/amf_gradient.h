#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_GRADIENT_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_GRADIENT_H

#include <base/color.h>

#include <engine/textrender.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <string_view>

class CGameClient;

// Shared, render-only gradient color calculations. The individual renderers
// remain authoritative for their geometry and only ask this helper for colors.
namespace AmfGradient
{
class CNicknameColorSplitScope
{
	CTextCursor &m_Cursor;
	std::size_t m_SplitCount;

public:
	explicit CNicknameColorSplitScope(CTextCursor &Cursor) :
		m_Cursor(Cursor), m_SplitCount(Cursor.m_vColorSplits.size()) {}
	CNicknameColorSplitScope(const CNicknameColorSplitScope &) = delete;
	CNicknameColorSplitScope &operator=(const CNicknameColorSplitScope &) = delete;
	~CNicknameColorSplitScope()
	{
		if(m_Cursor.m_vColorSplits.size() > m_SplitCount)
			m_Cursor.m_vColorSplits.erase(m_Cursor.m_vColorSplits.begin() + m_SplitCount, m_Cursor.m_vColorSplits.end());
	}
};

struct CNicknameGradientSource
{
	ColorRGBA m_SkinBody;
	ColorRGBA m_SkinFeet;
	ColorRGBA m_TeamOrWarColor;
	bool m_HasSkinColors = false;
	bool m_HasTeamOrWarColor = false;
	bool m_IsLocalPlayer = false;
	bool m_HasPublishedCustomGradient = false;
	ColorRGBA m_PublishedGradientColor1;
	ColorRGBA m_PublishedGradientColor2;
	int m_PublishedGradientPosition = 0;
	int m_PublishedGradientStrength = 100;
};

bool NicknamesEnabled();
std::uint64_t NicknameSettingsSignature();
ColorRGBA NicknameGradientBaseColor(int ClientId, CGameClient *pGameClient, const ColorRGBA &DefaultTextColor);
CNicknameGradientSource CaptureNicknameGradientSource(int ClientId, CGameClient *pGameClient);

struct SSystemMessageNicknameMatch
{
	int m_ClientId = -1;
	int m_ByteOffset = -1;
	int m_ByteLength = 0;
	bool Valid() const { return m_ClientId >= 0 && m_ByteOffset >= 0 && m_ByteLength > 0; }
};

inline bool IsKnownSystemNicknameSuffix(std::string_view Suffix)
{
	const auto HasPrefix = [](std::string_view Text, std::string_view Prefix) {
		return Text.size() >= Prefix.size() && Text.substr(0, Prefix.size()) == Prefix;
	};
	const auto IsSingleLineNonEmpty = [](std::string_view Text) {
		return !Text.empty() && Text.find('\n') == std::string_view::npos && Text.find('\r') == std::string_view::npos;
	};

	if(HasPrefix(Suffix, " entered and joined the "))
		return IsSingleLineNonEmpty(Suffix.substr(sizeof(" entered and joined the ") - 1));
	if(HasPrefix(Suffix, " joined the "))
		return IsSingleLineNonEmpty(Suffix.substr(sizeof(" joined the ") - 1));
	if(HasPrefix(Suffix, " joined team "))
	{
		const std::string_view Team = Suffix.substr(sizeof(" joined team ") - 1);
		return !Team.empty() && std::all_of(Team.begin(), Team.end(), [](char Character) { return Character >= '0' && Character <= '9'; });
	}
	constexpr std::string_view LeftGame = " has left the game";
	if(Suffix == LeftGame)
		return true;
	if(HasPrefix(Suffix, " has left the game ("))
		return Suffix.size() > LeftGame.size() + 2 && Suffix.back() == ')' && Suffix.find('\n') == std::string_view::npos && Suffix.find('\r') == std::string_view::npos;
	return false;
}

inline bool IsKnownSystemNicknameLeaveSuffix(std::string_view Suffix)
{
	constexpr std::string_view LeftGame = " has left the game";
	if(Suffix == LeftGame)
		return true;
	return Suffix.size() > LeftGame.size() + 2 &&
		Suffix.substr(0, LeftGame.size()) == LeftGame &&
		Suffix[LeftGame.size()] == ' ' && Suffix[LeftGame.size() + 1] == '(' &&
		Suffix.back() == ')' && Suffix.find('\n') == std::string_view::npos && Suffix.find('\r') == std::string_view::npos;
}

inline bool IsKnownSystemNicknameJoinSuffix(std::string_view Suffix)
{
	constexpr std::string_view Entered = " entered and joined the ";
	constexpr std::string_view Joined = " joined the ";
	constexpr std::string_view TeamPrefix = " joined team ";
	const auto HasPrefix = [](std::string_view Text, std::string_view Prefix) {
		return Text.size() >= Prefix.size() && Text.substr(0, Prefix.size()) == Prefix;
	};
	if(HasPrefix(Suffix, Entered))
		return Suffix.size() > Entered.size() && Suffix.find('\n') == std::string_view::npos && Suffix.find('\r') == std::string_view::npos;
	if(HasPrefix(Suffix, Joined))
		return Suffix.size() > Joined.size() && Suffix.find('\n') == std::string_view::npos && Suffix.find('\r') == std::string_view::npos;
	if(HasPrefix(Suffix, TeamPrefix))
	{
		const std::string_view Team = Suffix.substr(TeamPrefix.size());
		return !Team.empty() && std::all_of(Team.begin(), Team.end(), [](char Character) { return Character >= '0' && Character <= '9'; });
	}
	return false;
}

inline bool IsPotentialSystemNicknameJoinMessage(std::string_view Message)
{
	if(Message.size() < 3 || Message.front() != '\'')
		return false;
	for(std::size_t Delimiter = 1; Delimiter < Message.size(); ++Delimiter)
	{
		if(Message[Delimiter] == '\'' && IsKnownSystemNicknameJoinSuffix(Message.substr(Delimiter + 1)))
			return true;
	}
	return false;
}

inline bool IsSystemNicknameLeaveMessageForName(std::string_view Message, std::string_view Name)
{
	return !Name.empty() && Message.size() > Name.size() + 2 && Message.front() == '\'' &&
		Message.substr(1, Name.size()) == Name && Message[Name.size() + 1] == '\'' &&
		IsKnownSystemNicknameLeaveSuffix(Message.substr(Name.size() + 2));
}

// System messages are eligible only when they start with a canonical quoted
// participant and their remainder matches a known join/leave message form.
// Exact active-name matching and ambiguity rejection avoid coloring arbitrary
// mentions or guessing between players with duplicate nicknames.
inline SSystemMessageNicknameMatch ResolveSystemMessageNickname(
	std::string_view Message,
	const std::string_view *pClientNames,
	const bool *pClientActive,
	int NumClients)
{
	if(Message.size() < 3 || Message[0] != '\'' || pClientNames == nullptr || pClientActive == nullptr || NumClients <= 0)
		return {};

	const std::string_view QuotedNameAndSuffix = Message.substr(1);
	SSystemMessageNicknameMatch Match;
	for(int ClientId = 0; ClientId < NumClients; ++ClientId)
	{
		const std::string_view Name = pClientNames[ClientId];
		if(!pClientActive[ClientId] || Name.empty() || QuotedNameAndSuffix.size() <= Name.size() ||
			QuotedNameAndSuffix.substr(0, Name.size()) != Name || QuotedNameAndSuffix[Name.size()] != '\'')
			continue;

		if(!IsKnownSystemNicknameSuffix(QuotedNameAndSuffix.substr(Name.size() + 1)))
			continue;
		if(Match.Valid())
			return {};

		Match.m_ClientId = ClientId;
		Match.m_ByteOffset = 1;
		Match.m_ByteLength = (int)Name.size();
	}
	return Match;
}

inline float NicknameAnimationPhase(double GlobalTime, int Speed)
{
	if(Speed <= 0 || !std::isfinite(GlobalTime))
		return 0.0f;
	const double Phase = std::fmod(GlobalTime * (std::clamp(Speed, 0, 100) / 100.0), 1.0);
	return (float)(Phase < 0.0 ? Phase + 1.0 : Phase);
}
inline float AnimatedNicknameGradientAmount(float Position, float Phase)
{
	constexpr float Pi = 3.14159265358979323846f;
	return 0.5f + 0.5f * std::cos(2.0f * Pi * (Position - Phase));
}
inline bool ShouldUpdateNicknameAnimation(bool Animated, bool WasAnimated, float LastPhase, float CurrentPhase)
{
	if(Animated != WasAnimated)
		return true;
	if(!Animated)
		return LastPhase >= 0.0f;
	if(LastPhase < 0.0f)
		return true;
	float PhaseDiff = std::abs(CurrentPhase - LastPhase);
	if(PhaseDiff > 0.5f)
		PhaseDiff = 1.0f - PhaseDiff;
	return PhaseDiff >= 0.015f;
}
inline ColorRGBA ResolveNameplateNicknameBaseColor(
	const ColorRGBA &NameplateColor,
	const ColorRGBA &DefaultTextColor,
	bool GradientEnabled,
	int NicknameSource)
{
	if(GradientEnabled && NicknameSource == 0)
		return DefaultTextColor.WithAlpha(NameplateColor.a);
	return NameplateColor;
}
void GetNicknameColors(const CNicknameGradientSource &Source, const ColorRGBA &BaseColor, ColorRGBA &Left, ColorRGBA &Right);
void GetNicknameColors(int ClientId, CGameClient *pGameClient, const ColorRGBA &BaseColor, ColorRGBA &Left, ColorRGBA &Right);
void AppendNicknameColorSplits(CTextCursor &Cursor, const char *pText, const CNicknameGradientSource &Source, const ColorRGBA &BaseColor, float AnimationPhase = -1.0f);
void AppendNicknameColorSplits(std::vector<STextColorSplit> &vSplits, const char *pText, int ByteOffset, const CNicknameGradientSource &Source, const ColorRGBA &BaseColor, float AnimationPhase = -1.0f);
void AppendNicknameColorSplits(CTextCursor &Cursor, const char *pText, int ClientId, CGameClient *pGameClient, const ColorRGBA &BaseColor, float AnimationPhase = -1.0f);
void GetBackgroundGradient(const ColorRGBA &BaseColor, ColorRGBA &TopLeft, ColorRGBA &TopRight, ColorRGBA &BottomLeft, ColorRGBA &BottomRight);
}

#endif
