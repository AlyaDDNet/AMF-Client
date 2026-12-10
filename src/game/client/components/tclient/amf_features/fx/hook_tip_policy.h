#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_HOOK_TIP_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_HOOK_TIP_POLICY_H

namespace AmfHookTipPolicy
{
constexpr bool IsTipEnabled(int ConfigValue)
{
	return ConfigValue != 0;
}
} // namespace AmfHookTipPolicy

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_AMF_FEATURES_FX_HOOK_TIP_POLICY_H
