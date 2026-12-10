#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_LYRICS_SEARCH_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_LYRICS_SEARCH_H
#include <string>
#include <string_view>
#include <cctype>

namespace AmfLyricsSearch
{
inline std::string RemoveOfficialSuffix(std::string Title)
{
	while(!Title.empty() && std::isspace((unsigned char)Title.back())) Title.pop_back();
	std::string Lower = Title;
	for(char &c : Lower) if(c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	for(const std::string_view Suffix : {" (official music video)", " [official music video]", " (official video)", " [official video]", " (official audio)", " [official audio]", " (lyrics video)", " [lyrics video]"})
	{
		if(Lower.size() > Suffix.size() && Lower.compare(Lower.size() - Suffix.size(), Suffix.size(), Suffix) == 0)
			return Title.substr(0, Title.size() - Suffix.size());
	}
	return Title;
}
}
#endif
