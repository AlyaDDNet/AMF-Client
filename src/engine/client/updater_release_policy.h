#ifndef ENGINE_CLIENT_UPDATER_RELEASE_POLICY_H
#define ENGINE_CLIENT_UPDATER_RELEASE_POLICY_H

#include <engine/updater.h>

namespace UpdaterReleasePolicy
{
inline IUpdater::EUpdaterState StateForUnavailableManifest(bool ValidResponse, bool HasReleaseVersion, bool ReleaseIsNewer, bool HasUntrustedPlatformAsset)
{
	if(!ValidResponse)
		return IUpdater::FAIL;
	if(HasReleaseVersion && !ReleaseIsNewer)
		return IUpdater::CLEAN;
	if(HasUntrustedPlatformAsset)
		return IUpdater::FAIL;
	return IUpdater::NO_COMPATIBLE_RELEASE;
}
} // namespace UpdaterReleasePolicy

#endif
