#include "updater.h"
#include "updater_archive_policy.h"
#include "updater_launch_policy.h"
#include "updater_release_policy.h"
#include "updater_version_policy.h"

#include <base/hash.h>
#include <base/io.h>
#include <base/log.h>
#include <base/math.h>
#include <base/process.h>
#include <base/fs.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/external/json-parser/json.h>
#include <engine/shared/http.h>
#include <engine/shared/json.h>
#include <engine/storage.h>

#include <game/version.h>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>
#include <vector>

#if !defined(CONF_HEADLESS_CLIENT) && defined(CONF_FAMILY_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace
{
constexpr const char *PRODUCTION_RELEASES_URL = "https://api.github.com/repos/AlyaDDNet/AMF-Client/releases?per_page=10";
#if defined(CONF_FAMILY_WINDOWS)
constexpr const char *UPDATE_ARCHIVE_PATH = "update/amfclient-release.zip";
#elif defined(CONF_PLATFORM_LINUX)
constexpr const char *UPDATE_ARCHIVE_PATH = "update/amfclient-release.tar.gz";
#else
constexpr const char *UPDATE_ARCHIVE_PATH = "update/amfclient-release.unsupported";
#endif
constexpr const char *DISTRIBUTION_MANIFEST_PATH = "amf_distribution_manifest.txt";
constexpr const char *UPDATER_V2_PATH = "amfclient-updater-v2" PLAT_EXT;
constexpr const char *LEGACY_UPDATER_PATH = "amfclient-updater.exe";
constexpr const char *INSTALL_MIGRATOR_PATH = "amfclient-install-helper.exe";
constexpr int64_t CHECK_COOLDOWN_SECONDS = 4;

void BuildReleasesUrl(char *pBuf, int BufSize)
{
	const char *pSource = PRODUCTION_RELEASES_URL;
	str_format(pBuf, BufSize, "%s%ct=%lld", pSource, str_find(pSource, "?") ? '&' : '?', (long long)time_timestamp());
}

#if defined(CONF_FAMILY_WINDOWS)
bool StrEndsWithNoCase(const char *pStr, const char *pSuffix)
{
	if(!pStr || !pSuffix)
		return false;
	const int StrLen = str_length(pStr);
	const int SuffixLen = str_length(pSuffix);
	return SuffixLen <= StrLen && str_comp_nocase(pStr + StrLen - SuffixLen, pSuffix) == 0;
}
#endif

int ScoreArchiveAsset(const char *pAssetName)
{
#if defined(CONF_FAMILY_WINDOWS)
	return pAssetName ? UpdaterArchivePolicy::ScoreReleaseAsset(pAssetName, UpdaterArchivePolicy::EReleasePlatform::WINDOWS_PORTABLE) : -1;
#elif defined(CONF_PLATFORM_LINUX)
	return pAssetName ? UpdaterArchivePolicy::ScoreReleaseAsset(pAssetName, UpdaterArchivePolicy::EReleasePlatform::LINUX_X86_64) : -1;
#else
	(void)pAssetName;
	return -1;
#endif
}

bool ParseReleaseObject(const json_value *pJson, char *pVersion, int VersionSize, char *pArchiveName, int ArchiveNameSize, char *pArchiveUrl, int ArchiveUrlSize, char *pArchiveDigest, int ArchiveDigestSize, bool *pHasPlatformAsset)
{
	*pHasPlatformAsset = false;
	if(!pJson || pJson->type != json_object || json_boolean_get(json_object_get(pJson, "draft")))
		return false;
	const char *pReleaseVersion = json_string_get(json_object_get(pJson, "tag_name"));
	if(!pReleaseVersion)
		pReleaseVersion = json_string_get(json_object_get(pJson, "name"));
	const json_value *pAssets = json_object_get(pJson, "assets");
	if(!pReleaseVersion || !pAssets || pAssets->type != json_array)
		return false;

	int BestScore = -1;
	char aBestName[128] = "";
	char aBestUrl[2048] = "";
	char aBestDigest[65] = "";
	for(int i = 0; i < json_array_length(pAssets); ++i)
	{
		const json_value *pAsset = json_array_get(pAssets, i);
		if(!pAsset || pAsset->type != json_object)
			continue;
		const char *pName = json_string_get(json_object_get(pAsset, "name"));
		const char *pUrl = json_string_get(json_object_get(pAsset, "browser_download_url"));
		const char *pDigest = json_string_get(json_object_get(pAsset, "digest"));
		const int Score = ScoreArchiveAsset(pName);
		if(Score >= 0)
			*pHasPlatformAsset = true;
		char aDigest[65];
		if(!pName || !pUrl || Score < BestScore ||
			!UpdaterArchivePolicy::IsTrustedReleaseAssetUrl(pUrl) ||
			!UpdaterArchivePolicy::CopyGitHubSha256Digest(pDigest ? pDigest : "", aDigest, sizeof(aDigest)))
			continue;
		BestScore = Score;
		str_copy(aBestName, pName, sizeof(aBestName));
		str_copy(aBestUrl, pUrl, sizeof(aBestUrl));
		str_copy(aBestDigest, aDigest, sizeof(aBestDigest));
	}
	if(BestScore < 0)
		return false;
	char aNormalizedVersion[128];
	UpdaterVersionPolicy::NormalizeVersionString(pReleaseVersion, aNormalizedVersion, sizeof(aNormalizedVersion));
	str_copy(pVersion, aNormalizedVersion, VersionSize);
	str_copy(pArchiveName, aBestName, ArchiveNameSize);
	str_copy(pArchiveUrl, aBestUrl, ArchiveUrlSize);
	str_copy(pArchiveDigest, aBestDigest, ArchiveDigestSize);
	return true;
}

bool ParseReleaseVersion(const json_value *pJson, char *pVersion, int VersionSize)
{
	if(!pJson || pJson->type != json_object || json_boolean_get(json_object_get(pJson, "draft")))
		return false;
	const char *pReleaseVersion = json_string_get(json_object_get(pJson, "tag_name"));
	if(!pReleaseVersion)
		pReleaseVersion = json_string_get(json_object_get(pJson, "name"));
	if(!pReleaseVersion)
		return false;
	UpdaterVersionPolicy::NormalizeVersionString(pReleaseVersion, pVersion, VersionSize);
	return pVersion[0] != '\0';
}

bool ParseLatestRelease(json_value *pJson, char *pVersion, int VersionSize, char *pArchiveName, int ArchiveNameSize, char *pArchiveUrl, int ArchiveUrlSize, char *pArchiveDigest, int ArchiveDigestSize, bool *pValidResponse, bool *pHasPlatformAsset)
{
	auto IsReleaseObject = [](const json_value *pRelease) {
		const char *pTagName = pRelease && pRelease->type == json_object ? json_string_get(json_object_get(pRelease, "tag_name")) : nullptr;
		if(!pTagName && pRelease && pRelease->type == json_object)
			pTagName = json_string_get(json_object_get(pRelease, "name"));
		const json_value *pAssets = pRelease && pRelease->type == json_object ? json_object_get(pRelease, "assets") : nullptr;
		return pTagName && pAssets && pAssets->type == json_array;
	};
	*pValidResponse = false;
	*pHasPlatformAsset = false;
	if(pJson && pJson->type == json_object)
		*pValidResponse = IsReleaseObject(pJson);
	else if(pJson && pJson->type == json_array)
	{
		*pValidResponse = true;
		for(int i = 0; i < json_array_length(pJson); ++i)
			if(!IsReleaseObject(json_array_get(pJson, i)))
			{
				*pValidResponse = false;
				break;
			}
	}
	if(!pJson)
		return false;
	if(pJson->type == json_object)
	{
		if(!ParseReleaseVersion(pJson, pVersion, VersionSize))
			return false;
		return ParseReleaseObject(pJson, pVersion, VersionSize, pArchiveName, ArchiveNameSize, pArchiveUrl, ArchiveUrlSize, pArchiveDigest, ArchiveDigestSize, pHasPlatformAsset);
	}
	if(pJson->type != json_array)
		return false;

	bool Found = false;
	char aBestVersion[64] = "";
	char aBestArchiveName[128] = "";
	char aBestArchiveUrl[2048] = "";
	char aBestArchiveDigest[65] = "";
	bool BestHasCompatibleAsset = false;
	bool BestHasPlatformAsset = false;
	for(int i = 0; i < json_array_length(pJson); ++i)
	{
		char aCandidateVersion[64] = "";
		char aCandidateArchiveName[128] = "";
		char aCandidateArchiveUrl[2048] = "";
		char aCandidateArchiveDigest[65] = "";
		const json_value *pRelease = json_array_get(pJson, i);
		if(!ParseReleaseVersion(pRelease, aCandidateVersion, sizeof(aCandidateVersion)))
			continue;
		if(!Found || UpdaterVersionPolicy::CompareVersionStrings(aCandidateVersion, aBestVersion) > 0)
		{
			Found = true;
			str_copy(aBestVersion, aCandidateVersion, sizeof(aBestVersion));
			BestHasCompatibleAsset = ParseReleaseObject(pRelease, aCandidateVersion, sizeof(aCandidateVersion), aCandidateArchiveName, sizeof(aCandidateArchiveName), aCandidateArchiveUrl, sizeof(aCandidateArchiveUrl), aCandidateArchiveDigest, sizeof(aCandidateArchiveDigest), &BestHasPlatformAsset);
			str_copy(aBestArchiveName, aCandidateArchiveName, sizeof(aBestArchiveName));
			str_copy(aBestArchiveUrl, aCandidateArchiveUrl, sizeof(aBestArchiveUrl));
			str_copy(aBestArchiveDigest, aCandidateArchiveDigest, sizeof(aBestArchiveDigest));
		}
	}
	if(!Found)
		return false;
	str_copy(pVersion, aBestVersion, VersionSize);
	*pHasPlatformAsset = BestHasPlatformAsset;
	if(!BestHasCompatibleAsset)
		return false;
	str_copy(pArchiveName, aBestArchiveName, ArchiveNameSize);
	str_copy(pArchiveUrl, aBestArchiveUrl, ArchiveUrlSize);
	str_copy(pArchiveDigest, aBestArchiveDigest, ArchiveDigestSize);
	return true;
}

void StripFilename(char *pPath)
{
	for(int i = str_length(pPath) - 1; i >= 0; --i)
	{
		if(pPath[i] == '/' || pPath[i] == '\\')
		{
			pPath[i] = '\0';
			return;
		}
	}
	pPath[0] = '\0';
}

#if defined(CONF_FAMILY_WINDOWS)
const char *Filename(const char *pPath)
{
	const char *pFilename = pPath;
	for(const char *pCurrent = pPath; pCurrent && *pCurrent; ++pCurrent)
	{
		if(*pCurrent == '/' || *pCurrent == '\\')
			pFilename = pCurrent + 1;
	}
	return pFilename;
}

bool IsLegacyPortableDirectory(const char *pDirectory)
{
	const char *pName = Filename(pDirectory);
	const int NameLength = str_length(pName);
	constexpr const char *pPrefix = "AMFClient-";
	constexpr const char *pSuffix = "-Portable";
	return NameLength > str_length(pPrefix) + str_length(pSuffix) &&
		str_comp_nocase_num(pName, pPrefix, str_length(pPrefix)) == 0 &&
		StrEndsWithNoCase(pName, pSuffix);
}
#endif
} // namespace

CUpdater::CUpdater()
{
	m_pClient = nullptr;
	m_pStorage = nullptr;
	m_pHttp = nullptr;
	m_State = CLEAN;
	m_aStatus[0] = '\0';
	m_Percent = 0;
	m_aLatestVersion[0] = '\0';
	m_aArchiveName[0] = '\0';
	m_aArchiveUrl[0] = '\0';
	m_aArchiveDigest[0] = '\0';
	str_copy(m_aArchivePath, UPDATE_ARCHIVE_PATH, sizeof(m_aArchivePath));
}

void CUpdater::Init()
{
	m_pClient = Kernel()->RequestInterface<IClient>();
	m_pStorage = Kernel()->RequestInterface<IStorage>();
	m_pHttp = Kernel()->RequestInterface<IHttp>();
#if !defined(CONF_HEADLESS_CLIENT) && !defined(CONF_PLATFORM_ANDROID)
#if defined(CONF_FAMILY_WINDOWS)
	CleanupLegacyUpdater();
	if(LaunchPortableInstallMigration())
		return;
#endif
	m_bAutoCheckPending = true;
#endif
}

void CUpdater::CleanupLegacyUpdater()
{
#if defined(CONF_FAMILY_WINDOWS)
	if(!m_pStorage)
		return;
	char aUpdaterV2Path[IO_MAX_PATH_LENGTH];
	char aLegacyUpdaterPath[IO_MAX_PATH_LENGTH];
	m_pStorage->GetBinaryPathAbsolute(UPDATER_V2_PATH, aUpdaterV2Path, sizeof(aUpdaterV2Path));
	m_pStorage->GetBinaryPathAbsolute(LEGACY_UPDATER_PATH, aLegacyUpdaterPath, sizeof(aLegacyUpdaterPath));
	const bool HasUpdaterV2 = m_pStorage->FileExists(aUpdaterV2Path, IStorage::TYPE_ABSOLUTE);
	const bool HasLegacyUpdater = m_pStorage->FileExists(aLegacyUpdaterPath, IStorage::TYPE_ABSOLUTE);
	if(UpdaterArchivePolicy::ShouldAttemptLegacyUpdaterCleanup(HasUpdaterV2, HasLegacyUpdater))
		m_pStorage->RemoveFile(aLegacyUpdaterPath, IStorage::TYPE_ABSOLUTE); // One quiet attempt per startup; retry naturally next time if locked.
#endif
}

bool CUpdater::LaunchPortableInstallMigration()
{
#if !defined(CONF_FAMILY_WINDOWS)
	return false;
#else
	if(m_bInstallMigrationLaunched || !m_pClient || !m_pStorage)
		return false;

	char aManifestPath[IO_MAX_PATH_LENGTH];
	char aMigratorPath[IO_MAX_PATH_LENGTH];
	char aClientPath[IO_MAX_PATH_LENGTH];
	m_pStorage->GetBinaryPathAbsolute(DISTRIBUTION_MANIFEST_PATH, aManifestPath, sizeof(aManifestPath));
	m_pStorage->GetBinaryPathAbsolute(INSTALL_MIGRATOR_PATH, aMigratorPath, sizeof(aMigratorPath));
	m_pStorage->GetBinaryPathAbsolute(PLAT_CLIENT_EXEC, aClientPath, sizeof(aClientPath));
	if(!m_pStorage->FileExists(aManifestPath, IStorage::TYPE_ABSOLUTE) || !m_pStorage->FileExists(aMigratorPath, IStorage::TYPE_ABSOLUTE) || !m_pStorage->FileExists(aClientPath, IStorage::TYPE_ABSOLUTE))
		return false;

	char aInstallDirectory[IO_MAX_PATH_LENGTH];
	str_copy(aInstallDirectory, aClientPath, sizeof(aInstallDirectory));
	StripFilename(aInstallDirectory);
	if(!IsLegacyPortableDirectory(aInstallDirectory))
		return false;

	char aParentDirectory[IO_MAX_PATH_LENGTH];
	str_copy(aParentDirectory, aInstallDirectory, sizeof(aParentDirectory));
	StripFilename(aParentDirectory);
	char aTargetDirectory[IO_MAX_PATH_LENGTH];
	str_format(aTargetDirectory, sizeof(aTargetDirectory), "%s/%s", aParentDirectory, "AMFClient-" AMF_CLIENT_VERSION "-Nova-Portable");
	if(str_comp_nocase(aInstallDirectory, aTargetDirectory) == 0 || m_pStorage->FolderExists(aTargetDirectory, IStorage::TYPE_ABSOLUTE))
		return false;

	char aTargetClientPath[IO_MAX_PATH_LENGTH];
	str_format(aTargetClientPath, sizeof(aTargetClientPath), "%s/%s", aTargetDirectory, PLAT_CLIENT_EXEC);
	char aPid[32];
	str_format(aPid, sizeof(aPid), "%d", process_id());
	const char *apArguments[] = {"--migrate-install", aPid, aInstallDirectory, aTargetDirectory, aTargetClientPath};
	const PROCESS MigratorProcess = process_execute(aMigratorPath, EShellExecuteWindowState::FOREGROUND, apArguments, std::size(apArguments));
	if(MigratorProcess == INVALID_PROCESS)
		return false;
	CloseHandle(static_cast<HANDLE>(MigratorProcess));

	m_bInstallMigrationLaunched = true;
	m_pClient->Quit();
	return true;
#endif
}

void CUpdater::SetCurrentState(EUpdaterState NewState)
{
	const CLockScope LockScope(m_Lock);
	m_State = NewState;
}

void CUpdater::SetStatus(const char *pStatus)
{
	const CLockScope LockScope(m_Lock);
	str_copy(m_aStatus, pStatus ? pStatus : "", sizeof(m_aStatus));
}

void CUpdater::SetPercent(int Percent)
{
	const CLockScope LockScope(m_Lock);
	m_Percent = std::clamp(Percent, 0, 100);
}

IUpdater::EUpdaterState CUpdater::GetCurrentState()
{
	const CLockScope LockScope(m_Lock);
	return m_State;
}

void CUpdater::GetCurrentFile(char *pBuf, int BufSize)
{
	const CLockScope LockScope(m_Lock);
	str_copy(pBuf, m_aStatus, BufSize);
}

int CUpdater::GetCurrentPercent()
{
	const CLockScope LockScope(m_Lock);
	return m_Percent;
}

const char *CUpdater::GetLatestVersionString()
{
	return m_aLatestVersion;
}

bool CUpdater::HasCheckedForUpdate()
{
	return m_bHasCheckedForUpdate;
}

void CUpdater::ResetTask()
{
	if(m_pCurrentTask)
	{
		m_pCurrentTask->Abort();
		m_pCurrentTask = nullptr;
	}
	m_TaskKind = ETaskKind::NONE;
}

void CUpdater::StartReleaseFetch()
{
	ResetTask();
	SetStatus("Checking latest AMF Client release");
	SetPercent(0);
	SetCurrentState(IUpdater::GETTING_MANIFEST);

	char aUrl[2304];
	BuildReleasesUrl(aUrl, sizeof(aUrl));
	m_TaskKind = ETaskKind::FETCH_RELEASE;
	m_pCurrentTask = HttpGet(aUrl);
	m_pCurrentTask->HeaderString("Accept", "application/vnd.github+json");
	m_pCurrentTask->HeaderString("User-Agent", CLIENT_NAME);
	m_pCurrentTask->HeaderString("X-GitHub-Api-Version", "2022-11-28");
	m_pCurrentTask->HeaderString("Cache-Control", "no-cache");
	m_pCurrentTask->MaxResponseSize(1024 * 1024);
	m_pCurrentTask->Timeout(CTimeout{10000, 0, 500, 10});
	m_pCurrentTask->IpResolve(IPRESOLVE::V4);
	m_pHttp->Run(m_pCurrentTask);
}

void CUpdater::ParseReleaseTask()
{
	json_value *pJson = m_pCurrentTask ? m_pCurrentTask->ResultJson() : nullptr;
	char aVersion[64] = "";
	char aArchiveName[128] = "";
	char aArchiveUrl[2048] = "";
	char aArchiveDigest[65] = "";
	bool ValidResponse = false;
	bool HasPlatformAsset = false;
	const bool Parsed = ParseLatestRelease(pJson, aVersion, sizeof(aVersion), aArchiveName, sizeof(aArchiveName), aArchiveUrl, sizeof(aArchiveUrl), aArchiveDigest, sizeof(aArchiveDigest), &ValidResponse, &HasPlatformAsset);
	if(pJson)
		json_value_free(pJson);

	m_bHasCheckedForUpdate = true;
	if(!Parsed)
	{
		const bool HasReleaseVersion = aVersion[0] != '\0';
		const bool ReleaseIsNewer = HasReleaseVersion && UpdaterVersionPolicy::CompareVersionStrings(aVersion, CLIENT_RELEASE_VERSION) > 0;
		const IUpdater::EUpdaterState State = UpdaterReleasePolicy::StateForUnavailableManifest(ValidResponse, HasReleaseVersion, ReleaseIsNewer, HasPlatformAsset);
		if(State == IUpdater::CLEAN)
		{
			m_aLatestVersion[0] = '\0';
			m_aArchiveName[0] = '\0';
			m_aArchiveUrl[0] = '\0';
			m_aArchiveDigest[0] = '\0';
			SetStatus("AMF Client is up to date");
			SetCurrentState(State);
			return;
		}
		SetStatus(State == IUpdater::NO_COMPATIBLE_RELEASE ? "No compatible update is published for this platform" : State == IUpdater::FAIL ? "Update check failed" : "AMF Client is up to date");
		SetCurrentState(State);
		return;
	}
	if(UpdaterVersionPolicy::CompareVersionStrings(aVersion, CLIENT_RELEASE_VERSION) <= 0)
	{
		m_aLatestVersion[0] = '\0';
		m_aArchiveName[0] = '\0';
		m_aArchiveUrl[0] = '\0';
		m_aArchiveDigest[0] = '\0';
		SetStatus("AMF Client is up to date");
		SetCurrentState(IUpdater::CLEAN);
		return;
	}
	str_copy(m_aLatestVersion, aVersion, sizeof(m_aLatestVersion));
	str_copy(m_aArchiveName, aArchiveName, sizeof(m_aArchiveName));
	str_copy(m_aArchiveUrl, aArchiveUrl, sizeof(m_aArchiveUrl));
	str_copy(m_aArchiveDigest, aArchiveDigest, sizeof(m_aArchiveDigest));
	SetStatus("AMF Client update available");
	SetCurrentState(IUpdater::VERSION_AVAILABLE);
}

void CUpdater::StartArchiveDownload()
{
#if defined(CONF_PLATFORM_ANDROID)
	// Android updates are distributed as manually installed, signed APKs.
	// Keep the interface implementation inert and do not fetch APKs here.
	return;
#else
	ResetTask();
	m_bApplyLaunched = false;
	str_copy(m_aArchivePath, UPDATE_ARCHIVE_PATH, sizeof(m_aArchivePath));
	m_pStorage->RemoveBinaryFile(m_aArchivePath);
	SetStatus(m_aArchiveName);
	SetPercent(0);
	SetCurrentState(IUpdater::DOWNLOADING);
	m_TaskKind = ETaskKind::DOWNLOAD_ARCHIVE;
	m_pCurrentTask = HttpGetFile(m_aArchiveUrl, m_pStorage, m_aArchivePath, IStorage::TYPE_ABSOLUTE);
	m_pCurrentTask->HeaderString("User-Agent", CLIENT_NAME);
	m_pCurrentTask->MaxResponseSize(512ll * 1024ll * 1024ll);
	m_pCurrentTask->Timeout(CTimeout{10000, 0, 500, 10});
	m_pCurrentTask->IpResolve(IPRESOLVE::V4);
	m_pHttp->Run(m_pCurrentTask);
#endif
}

bool CUpdater::LaunchUpdaterAndQuit()
{
#if defined(CONF_FAMILY_WINDOWS)
	char aArchivePath[IO_MAX_PATH_LENGTH];
	char aUpdaterPath[IO_MAX_PATH_LENGTH];
	char aInstallDir[IO_MAX_PATH_LENGTH];
	char aExePath[IO_MAX_PATH_LENGTH];
	char aPid[32];
	m_pStorage->GetBinaryPath(m_aArchivePath, aArchivePath, sizeof(aArchivePath));
	if(!m_pStorage->FileExists(aArchivePath, IStorage::TYPE_ABSOLUTE))
	{
		SetStatus("Downloaded update archive is missing");
		return false;
	}
	m_pStorage->GetBinaryPathAbsolute(UPDATER_V2_PATH, aUpdaterPath, sizeof(aUpdaterPath));
	m_pStorage->GetBinaryPathAbsolute(PLAT_CLIENT_EXEC, aExePath, sizeof(aExePath));
	if(!UpdaterArchivePolicy::CanLaunchProtectedUpdater(m_pStorage->FileExists(aUpdaterPath, IStorage::TYPE_ABSOLUTE)) || !m_pStorage->FileExists(aExePath, IStorage::TYPE_ABSOLUTE))
	{
		SetStatus("Protected updater v2 or client executable is missing; no legacy updater fallback is allowed");
		return false;
	}
	str_copy(aInstallDir, aExePath, sizeof(aInstallDir));
	StripFilename(aInstallDir);
	str_format(aPid, sizeof(aPid), "%d", process_id());
	auto Arguments = UpdaterLaunchPolicy::MakeUpdateTransactionArguments(aPid, aArchivePath, aInstallDir, aExePath);
	const PROCESS UpdaterProcess = process_execute(aUpdaterPath, EShellExecuteWindowState::FOREGROUND, Arguments.data(), Arguments.size());
	if(UpdaterProcess == INVALID_PROCESS)
	{
		SetStatus("Failed to launch AMF Client updater");
		return false;
	}
	CloseHandle(static_cast<HANDLE>(UpdaterProcess));
	m_pClient->Quit();
	return true;
#elif defined(CONF_PLATFORM_LINUX)
	char aArchivePath[IO_MAX_PATH_LENGTH];
	char aUpdaterPath[IO_MAX_PATH_LENGTH];
	char aInstallDir[IO_MAX_PATH_LENGTH];
	char aExePath[IO_MAX_PATH_LENGTH];
	char aPid[32];
	m_pStorage->GetBinaryPath(m_aArchivePath, aArchivePath, sizeof(aArchivePath));
	m_pStorage->GetBinaryPathAbsolute(UPDATER_V2_PATH, aUpdaterPath, sizeof(aUpdaterPath));
	m_pStorage->GetBinaryPathAbsolute(PLAT_CLIENT_EXEC, aExePath, sizeof(aExePath));
	if(!m_pStorage->FileExists(aArchivePath, IStorage::TYPE_ABSOLUTE) ||
		!m_pStorage->FileExists(aUpdaterPath, IStorage::TYPE_ABSOLUTE) ||
		!m_pStorage->FileExists(aExePath, IStorage::TYPE_ABSOLUTE))
	{
		SetStatus("Downloaded update, protected updater v2, or client executable is missing");
		return false;
	}
	str_copy(aInstallDir, aExePath, sizeof(aInstallDir));
	StripFilename(aInstallDir);
	str_format(aPid, sizeof(aPid), "%d", process_id());
	const char *apArguments[] = {"--apply", aPid, aArchivePath, aInstallDir, aExePath, m_aArchiveDigest};
	const PROCESS UpdaterProcess = process_execute(aUpdaterPath, EShellExecuteWindowState::BACKGROUND, apArguments, std::size(apArguments));
	if(UpdaterProcess == INVALID_PROCESS)
	{
		SetStatus("Failed to launch AMF Client updater");
		return false;
	}
	m_pClient->Quit();
	return true;
#else
	SetStatus("Archive updater is unavailable on this platform");
	return false;
#endif
}

void CUpdater::CheckForUpdate()
{
#if defined(CONF_PLATFORM_ANDROID)
	// Android updates are installed manually from a signed APK. Do not fetch or
	// offer an update through the desktop release flow on this platform.
	return;
#else
	const EUpdaterState State = GetCurrentState();
	if(!m_pHttp || State == IUpdater::GETTING_MANIFEST || State == IUpdater::DOWNLOADING || m_bApplyLaunched)
		return;
	const int64_t Now = time_get();
	if(m_LastCheckTime != 0 && Now - m_LastCheckTime < CHECK_COOLDOWN_SECONDS * time_freq())
		return;
	m_LastCheckTime = Now;
	m_bHasCheckedForUpdate = false;
	m_aLatestVersion[0] = '\0';
	m_aArchiveName[0] = '\0';
	m_aArchiveUrl[0] = '\0';
	StartReleaseFetch();
#endif
}

void CUpdater::InitiateUpdate()
{
#if defined(CONF_PLATFORM_ANDROID)
	return;
#else
	const EUpdaterState State = GetCurrentState();
	if(State == IUpdater::GETTING_MANIFEST || State == IUpdater::DOWNLOADING || m_bApplyLaunched)
		return;
	if((State == IUpdater::VERSION_AVAILABLE || State == IUpdater::FAIL) && m_aArchiveUrl[0] != '\0')
	{
		StartArchiveDownload();
		return;
	}
	CheckForUpdate();
#endif
}

void CUpdater::ApplyUpdateAndRestart()
{
#if defined(CONF_PLATFORM_ANDROID)
	return;
#else
	if(!UpdaterLaunchPolicy::ShouldLaunchUpdateTransaction(GetCurrentState() == IUpdater::NEED_RESTART, m_bApplyLaunched))
		return;
	m_bApplyLaunched = true;
	if(!LaunchUpdaterAndQuit())
	{
		m_bApplyLaunched = false;
		SetCurrentState(IUpdater::FAIL);
	}
#endif
}

void CUpdater::Update()
{
#if defined(CONF_PLATFORM_ANDROID)
	// No automatic check, download, or installation is performed on Android.
	return;
#else
	if(m_bAutoCheckPending && m_pHttp && GetCurrentState() == CLEAN)
	{
		m_bAutoCheckPending = false;
		CheckForUpdate();
	}
	if(!m_pCurrentTask || !m_pCurrentTask->Done())
	{
		if(m_pCurrentTask && GetCurrentState() == IUpdater::DOWNLOADING)
			SetPercent(m_pCurrentTask->Progress());
		return;
	}
	if(m_pCurrentTask->State() != EHttpState::DONE || m_pCurrentTask->StatusCode() >= 400)
	{
		const ETaskKind FailedTask = m_TaskKind;
		ResetTask();
		m_bHasCheckedForUpdate |= FailedTask == ETaskKind::FETCH_RELEASE;
		SetStatus(FailedTask == ETaskKind::FETCH_RELEASE ? "Update check failed" : "Update download failed");
		SetCurrentState(IUpdater::FAIL);
		return;
	}
	if(m_TaskKind == ETaskKind::FETCH_RELEASE)
	{
		ParseReleaseTask();
		ResetTask();
	}
	else if(m_TaskKind == ETaskKind::DOWNLOAD_ARCHIVE)
	{
		char aArchivePath[IO_MAX_PATH_LENGTH];
		m_pStorage->GetBinaryPath(m_aArchivePath, aArchivePath, sizeof(aArchivePath));
		SHA256_DIGEST ActualDigest{};
		char aActualDigest[SHA256_MAXSTRSIZE];
		const char *pArchiveHashPath = aArchivePath;
		const bool DigestMatches = m_aArchiveDigest[0] != '\0' &&
			m_pStorage->CalculateHashes(pArchiveHashPath, IStorage::TYPE_ABSOLUTE, &ActualDigest);
		if(DigestMatches)
			sha256_str(ActualDigest, aActualDigest, sizeof(aActualDigest));
		ResetTask();
		if(!DigestMatches || !UpdaterArchivePolicy::MatchesSha256Hex(m_aArchiveDigest, aActualDigest))
		{
			m_pStorage->RemoveBinaryFile(m_aArchivePath);
			SetStatus("Downloaded update failed SHA-256 verification");
			SetCurrentState(IUpdater::FAIL);
			return;
		}
		SetPercent(100);
		SetStatus(m_aArchiveName[0] != '\0' ? m_aArchiveName : "AMF Client update");
		SetCurrentState(IUpdater::NEED_RESTART);
	}
#endif
}
