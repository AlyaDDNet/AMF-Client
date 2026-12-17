#include <engine/client/updater_archive_policy.h>
#include <engine/client/updater_launch_policy.h>
#include <engine/client/updater_release_policy.h>
#include <engine/client/updater_version_policy.h>

#if defined(_WIN32)
#include <windows.h>
#ifdef ERROR
#undef ERROR
#endif
#include <tools/updater_client_launch.h>
#endif

#include <gtest/gtest.h>

#include <string>
#include <iterator>
#include <vector>

TEST(UpdaterLaunchPolicy, NormalStartupAndNoUpdateNeverLaunchAnUpdateJob)
{
	EXPECT_FALSE(UpdaterLaunchPolicy::ShouldLaunchUpdateTransaction(false, false));
	EXPECT_FALSE(UpdaterLaunchPolicy::ShouldLaunchUpdateTransaction(false, true));
	EXPECT_FALSE(UpdaterLaunchPolicy::ShouldLaunchUpdateTransaction(true, true));
}

TEST(UpdaterLaunchPolicy, RealUpdateUsesTheCompleteTransactionArguments)
{
	EXPECT_TRUE(UpdaterLaunchPolicy::ShouldLaunchUpdateTransaction(true, false));
	const auto Arguments = UpdaterLaunchPolicy::MakeUpdateTransactionArguments(
		"1234", "C:/client/update/release.zip", "C:/client", "C:/client/DDNet.exe");
	ASSERT_EQ(Arguments.size(), 4U);
	EXPECT_STREQ(Arguments[0], "1234");
	EXPECT_STREQ(Arguments[1], "C:/client/update/release.zip");
	EXPECT_STREQ(Arguments[2], "C:/client");
	EXPECT_STREQ(Arguments[3], "C:/client/DDNet.exe");
}

TEST(UpdaterLaunchPolicy, ArchiveCopyRootSupportsFlatAndSingleFolderZips)
{
	using UpdaterLaunchPolicy::SArchiveTopLevelEntry;
	const std::wstring Extract = L"C:\\AMF staging\\extract";
	EXPECT_EQ(UpdaterLaunchPolicy::ResolveArchiveCopyRoot(Extract, {{L"DDNet.exe", false}, {L"data", true}}), Extract);
	EXPECT_EQ(UpdaterLaunchPolicy::ResolveArchiveCopyRoot(Extract, {{L"AMFClient-2.1.0-Nova-Portable", true}}),
		L"C:\\AMF staging\\extract\\AMFClient-2.1.0-Nova-Portable");
	EXPECT_EQ(UpdaterLaunchPolicy::ResolveArchiveCopyRoot(Extract, std::vector<SArchiveTopLevelEntry>{{L"AMFClient-2.1.0-Nova-Portable", true}, {L"README.txt", false}}), Extract);
}

TEST(UpdaterVersionPolicy, ReleaseTwoOneIsNewerThanTwoZeroOne)
{
	EXPECT_GT(UpdaterVersionPolicy::CompareVersionStrings("2.1.0", "2.0.1"), 0);
	EXPECT_LT(UpdaterVersionPolicy::CompareVersionStrings("2.0.1", "2.1.0"), 0);
	EXPECT_EQ(UpdaterVersionPolicy::CompareVersionStrings("v2.1.0", "2.1.0"), 0);
}

TEST(UpdaterReleasePolicy, SeparatesCurrentVersionMissingPackageAndInvalidManifest)
{
	EXPECT_EQ(UpdaterReleasePolicy::StateForUnavailableManifest(false, false, false, false), IUpdater::FAIL);
	EXPECT_EQ(UpdaterReleasePolicy::StateForUnavailableManifest(true, true, false, false), IUpdater::CLEAN);
	EXPECT_EQ(UpdaterReleasePolicy::StateForUnavailableManifest(true, true, true, false), IUpdater::NO_COMPATIBLE_RELEASE);
	EXPECT_EQ(UpdaterReleasePolicy::StateForUnavailableManifest(true, false, false, false), IUpdater::NO_COMPATIBLE_RELEASE);
	EXPECT_EQ(UpdaterReleasePolicy::StateForUnavailableManifest(true, true, true, true), IUpdater::FAIL);
}

TEST(UpdaterArchivePolicy, RejectsWin32NormalizedPathTraversalAndDeviceNames)
{
	auto IsSafe = [](std::string Name) { return UpdaterArchivePolicy::IsSafeRelativeEntryName(Name); };
	EXPECT_TRUE(IsSafe("AMFClient-2.1.0-Nova-Portable/DDNet.exe"));
	EXPECT_TRUE(IsSafe("data/assets/cat_logo.png"));
	EXPECT_TRUE(IsSafe("data/assets/"));
	EXPECT_FALSE(IsSafe("../outside.exe"));
	EXPECT_FALSE(IsSafe(".. /outside.exe"));
	EXPECT_FALSE(IsSafe("nested/.. /.. /outside.exe"));
	EXPECT_FALSE(IsSafe("nested\\.. \\.. \\outside.exe"));
	EXPECT_FALSE(IsSafe("C:\\outside.exe"));
	EXPECT_FALSE(IsSafe("\\\\server\\share\\outside.exe"));
	EXPECT_FALSE(IsSafe("folder./outside.exe"));
	EXPECT_FALSE(IsSafe("NUL.txt"));
	EXPECT_FALSE(IsSafe("COM1.dll"));
	EXPECT_FALSE(IsSafe("folder/../outside.exe"));
}

TEST(UpdaterArchivePolicy, RequiresTrustedHttpsReleaseUrlAndValidSha256Digest)
{
	EXPECT_TRUE(UpdaterArchivePolicy::IsTrustedReleaseAssetUrl("https://github.com/AlyaDDNet/AMF-Client/releases/download/v2.0.1/AMFClient-2.0.1-Nova-Portable.zip"));
	EXPECT_FALSE(UpdaterArchivePolicy::IsTrustedReleaseAssetUrl("http://github.com/AlyaDDNet/AMF-Client/releases/download/v2.0.1/client.zip"));
	EXPECT_FALSE(UpdaterArchivePolicy::IsTrustedReleaseAssetUrl("https://github.com.attacker.invalid/AlyaDDNet/AMF-Client/releases/download/client.zip"));

	char aDigest[65];
	EXPECT_TRUE(UpdaterArchivePolicy::CopyGitHubSha256Digest("sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", aDigest, sizeof(aDigest)));
	EXPECT_STREQ(aDigest, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	const std::string UpperDigest = "SHA256:" + std::string(64, 'A');
	EXPECT_TRUE(UpdaterArchivePolicy::CopyGitHubSha256Digest(UpperDigest, aDigest, sizeof(aDigest)));
	EXPECT_STREQ(aDigest, std::string(64, 'a').c_str());
	EXPECT_FALSE(UpdaterArchivePolicy::CopyGitHubSha256Digest("md5:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", aDigest, sizeof(aDigest)));
	EXPECT_FALSE(UpdaterArchivePolicy::CopyGitHubSha256Digest("sha256:xyz", aDigest, sizeof(aDigest)));
	EXPECT_FALSE(UpdaterArchivePolicy::CopyGitHubSha256Digest("sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", aDigest, sizeof(aDigest)));
	EXPECT_TRUE(UpdaterArchivePolicy::MatchesSha256Hex(aDigest, std::string(64, 'A')));
	EXPECT_FALSE(UpdaterArchivePolicy::MatchesSha256Hex(aDigest, std::string(64, 'b')));
	EXPECT_FALSE(UpdaterArchivePolicy::MatchesSha256Hex(aDigest, "short"));
}

TEST(UpdaterArchivePolicy, SelectsOnlyTheMatchingPlatformReleasePackage)
{
	using UpdaterArchivePolicy::EReleasePlatform;
	EXPECT_GT(UpdaterArchivePolicy::ScoreReleaseAsset("AMFClient-2.1.1-Nova-Portable.zip", EReleasePlatform::WINDOWS_PORTABLE), 0);
	EXPECT_GT(UpdaterArchivePolicy::ScoreReleaseAsset("AMFClient-2.1.1-Nova-Linux-x86_64.tar.gz", EReleasePlatform::LINUX_X86_64), 0);
	EXPECT_LT(UpdaterArchivePolicy::ScoreReleaseAsset("AMFClient-2.1.1-Nova-Linux-aarch64.tar.gz", EReleasePlatform::LINUX_X86_64), 0);
	EXPECT_LT(UpdaterArchivePolicy::ScoreReleaseAsset("AMFClient-2.1.1-Nova-Portable.zip", EReleasePlatform::LINUX_X86_64), 0);
}

TEST(UpdaterArchivePolicy, MigrationDeletesSteamImportLibraryOnlyWhenNotInValidManifest)
{
	EXPECT_FALSE(UpdaterArchivePolicy::ShouldDeleteLegacySteamApiLibrary(true, true));
	EXPECT_TRUE(UpdaterArchivePolicy::ShouldDeleteLegacySteamApiLibrary(true, false));
	EXPECT_FALSE(UpdaterArchivePolicy::ShouldDeleteLegacySteamApiLibrary(false, false));
}

TEST(UpdaterArchivePolicy, TwoOnePackageBridgesTheLegacyManifestWithoutChangingTheUpdaterLaunchTarget)
{
	EXPECT_TRUE(UpdaterArchivePolicy::IsLegacyUpdaterCompatibilityRelease(2, 1, 0));
	EXPECT_FALSE(UpdaterArchivePolicy::IsLegacyUpdaterCompatibilityRelease(2, 1, 1));
	EXPECT_FALSE(UpdaterArchivePolicy::IsLegacyUpdaterCompatibilityRelease(2, 2, 0));
	EXPECT_TRUE(UpdaterArchivePolicy::HasRequiredUpdaterFiles(true, true, true));
	EXPECT_FALSE(UpdaterArchivePolicy::HasRequiredUpdaterFiles(true, false, true));
	EXPECT_FALSE(UpdaterArchivePolicy::HasRequiredUpdaterFiles(true, true, false));
	EXPECT_TRUE(UpdaterArchivePolicy::CanLaunchProtectedUpdater(true));
	EXPECT_FALSE(UpdaterArchivePolicy::CanLaunchProtectedUpdater(false));
}

TEST(UpdaterArchivePolicy, LegacyUpdaterCleanupRequiresTheProtectedUpdaterAndIsSafeToRetry)
{
	EXPECT_FALSE(UpdaterArchivePolicy::ShouldAttemptLegacyUpdaterCleanup(false, true));
	EXPECT_FALSE(UpdaterArchivePolicy::ShouldAttemptLegacyUpdaterCleanup(true, false));
	EXPECT_TRUE(UpdaterArchivePolicy::ShouldAttemptLegacyUpdaterCleanup(true, true));
	EXPECT_TRUE(UpdaterArchivePolicy::IsLegacyUpdaterAlias(L"amfclient-updater.exe"));
	EXPECT_FALSE(UpdaterArchivePolicy::IsLegacyUpdaterAlias(L"amfclient-updater-v2.exe"));
	EXPECT_FALSE(UpdaterArchivePolicy::IsLegacyUpdaterAlias(L"amfclient-install-helper.exe"));
}

TEST(UpdaterLaunchPolicy, InstalledClientPathAndCommandLineKeepSpaces)
{
	const std::wstring Install = L"D:\\Games\\AMF Client\\Nova Edition";
	const std::wstring Executable = UpdaterLaunchPolicy::InstalledClientPath(Install);
	EXPECT_EQ(Executable, L"D:\\Games\\AMF Client\\Nova Edition\\DDNet.exe");
	EXPECT_EQ(UpdaterLaunchPolicy::QuoteWindowsArgument(Executable), L"\"D:\\Games\\AMF Client\\Nova Edition\\DDNet.exe\"");
}

TEST(UpdaterLaunchPolicy, MissingExecutableAndProcessCreationFailureAreDistinct)
{
	bool StartCalled = false;
	const auto Missing = UpdaterLaunchPolicy::TryLaunchClient([] { return false; }, [&] {
		StartCalled = true;
		return true;
	});
	EXPECT_EQ(Missing, UpdaterLaunchPolicy::EClientLaunchResult::EXECUTABLE_MISSING);
	EXPECT_FALSE(StartCalled);

	const auto Failed = UpdaterLaunchPolicy::TryLaunchClient([] { return true; }, [] { return false; });
	EXPECT_EQ(Failed, UpdaterLaunchPolicy::EClientLaunchResult::LAUNCH_FAILED);
	const auto Started = UpdaterLaunchPolicy::TryLaunchClient([] { return true; }, [] { return true; });
	EXPECT_EQ(Started, UpdaterLaunchPolicy::EClientLaunchResult::STARTED);
}

#if defined(_WIN32)
namespace
{
class CTemporaryLaunchDirectory
{
	std::wstring m_Path;
	std::vector<std::wstring> m_vFiles;

public:
	CTemporaryLaunchDirectory()
	{
	wchar_t aTempPath[MAX_PATH];
	if(GetTempPathW(std::size(aTempPath), aTempPath) == 0)
		return;
	wchar_t aUniquePath[MAX_PATH];
	if(GetTempFileNameW(aTempPath, L"amf", 0, aUniquePath) == 0)
		return;
	DeleteFileW(aUniquePath);
	m_Path = std::wstring(aUniquePath) + L" with spaces";
	if(!CreateDirectoryW(m_Path.c_str(), nullptr))
		m_Path.clear();
	}

	~CTemporaryLaunchDirectory()
	{
		for(const std::wstring &File : m_vFiles)
			DeleteFileW(File.c_str());
		if(!m_Path.empty())
			RemoveDirectoryW(m_Path.c_str());
	}

	const std::wstring &Path() const { return m_Path; }

	void TrackFile(const std::wstring &File) { m_vFiles.push_back(File); }

	bool WriteFile(const std::wstring &File, const char *pData, DWORD Size)
	{
		HANDLE Handle = CreateFileW(File.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if(Handle == INVALID_HANDLE_VALUE)
			return false;
		DWORD Written = 0;
		const bool Success = ::WriteFile(Handle, pData, Size, &Written, nullptr) && Written == Size;
		CloseHandle(Handle);
		if(Success)
			TrackFile(File);
		return Success;
	}
};
}

TEST(UpdaterLaunchPolicy, CreateProcessLaunchesTheSelectedInstalledClientFromAPathWithSpaces)
{
	CTemporaryLaunchDirectory Temporary;
	ASSERT_FALSE(Temporary.Path().empty());
	EXPECT_NE(Temporary.Path().find(L' '), std::wstring::npos);

	wchar_t aSystemDirectory[MAX_PATH];
	ASSERT_NE(GetSystemDirectoryW(aSystemDirectory, std::size(aSystemDirectory)), 0u);
	const std::wstring TestExecutable = UpdaterLaunchPolicy::JoinPath(aSystemDirectory, L"whoami.exe");
	ASSERT_NE(GetFileAttributesW(TestExecutable.c_str()), INVALID_FILE_ATTRIBUTES);
	const std::wstring InstalledExecutable = UpdaterLaunchPolicy::InstalledClientPath(Temporary.Path());
	ASSERT_TRUE(CopyFileW(TestExecutable.c_str(), InstalledExecutable.c_str(), FALSE));
	Temporary.TrackFile(InstalledExecutable);

	PROCESS_INFORMATION ProcessInfo{};
	DWORD ErrorCode = ERROR_SUCCESS;
	ASSERT_TRUE(UpdaterClientLaunch::Start(InstalledExecutable, Temporary.Path(), ProcessInfo, ErrorCode)) << ErrorCode;
	const DWORD WaitResult = WaitForSingleObject(ProcessInfo.hProcess, 10000);
	if(WaitResult == WAIT_TIMEOUT)
	{
		TerminateProcess(ProcessInfo.hProcess, 1);
		WaitForSingleObject(ProcessInfo.hProcess, 1000);
	}
	DWORD ExitCode = STILL_ACTIVE;
	const bool GotExitCode = GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode) != FALSE;
	CloseHandle(ProcessInfo.hThread);
	CloseHandle(ProcessInfo.hProcess);
	EXPECT_EQ(WaitResult, WAIT_OBJECT_0);
	EXPECT_TRUE(GotExitCode);
	EXPECT_EQ(ExitCode, 0u);
}

TEST(UpdaterLaunchPolicy, ExistingButInvalidExecutableReturnsCreateProcessError)
{
	CTemporaryLaunchDirectory Temporary;
	ASSERT_FALSE(Temporary.Path().empty());
	const std::wstring InvalidExecutable = UpdaterLaunchPolicy::InstalledClientPath(Temporary.Path());
	ASSERT_TRUE(Temporary.WriteFile(InvalidExecutable, "not an executable", 17));

	PROCESS_INFORMATION ProcessInfo{};
	DWORD ErrorCode = ERROR_SUCCESS;
	EXPECT_FALSE(UpdaterClientLaunch::Start(InvalidExecutable, Temporary.Path(), ProcessInfo, ErrorCode));
	EXPECT_NE(ErrorCode, ERROR_SUCCESS);
}
#endif
