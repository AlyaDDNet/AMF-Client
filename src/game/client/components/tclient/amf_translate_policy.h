#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_TRANSLATE_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_TRANSLATE_POLICY_H

#include <cctype>
#include <string>
#include <string_view>

namespace AmfTranslatePolicy
{
inline std::string NormalizeEndpoint(std::string_view Endpoint)
{
	while(!Endpoint.empty() && std::isspace(static_cast<unsigned char>(Endpoint.front())))
		Endpoint.remove_prefix(1);
	while(!Endpoint.empty() && std::isspace(static_cast<unsigned char>(Endpoint.back())))
		Endpoint.remove_suffix(1);
	if(Endpoint.empty())
		return {};
	if(Endpoint.starts_with("http://") || Endpoint.starts_with("https://"))
		return std::string(Endpoint);
	return std::string("http://") + std::string(Endpoint);
}

inline std::string ResolveEndpoint(
	std::string_view ConfiguredEndpoint,
	std::string_view DefaultEndpoint,
	bool UseConfiguredEndpoint)
{
	if(UseConfiguredEndpoint)
	{
		std::string Configured = NormalizeEndpoint(ConfiguredEndpoint);
		if(!Configured.empty())
			return Configured;
	}
	return NormalizeEndpoint(DefaultEndpoint);
}
} // namespace AmfTranslatePolicy

#endif
