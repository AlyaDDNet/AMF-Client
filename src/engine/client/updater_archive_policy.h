#ifndef ENGINE_CLIENT_UPDATER_ARCHIVE_POLICY_H
#define ENGINE_CLIENT_UPDATER_ARCHIVE_POLICY_H

#include <cstddef>
#include <string>
#include <string_view>

namespace UpdaterArchivePolicy
{
enum class EReleasePlatform
{
	WINDOWS_PORTABLE,
	LINUX_X86_64,
	ANDROID_APK,
};

inline int ScoreReleaseAsset(std::string_view AssetName, EReleasePlatform Platform)
{
	std::string Lower(AssetName);
	for(char &Character : Lower)
		if(Character >= 'A' && Character <= 'Z')
			Character = static_cast<char>(Character - 'A' + 'a');
	if(Lower.find("amfclient") == std::string::npos || Lower.find("debug") != std::string::npos ||
		Lower.find("symbols") != std::string::npos || Lower.find("source") != std::string::npos)
		return -1;

	switch(Platform)
	{
	case EReleasePlatform::WINDOWS_PORTABLE:
		if(Lower.find("portable") == std::string::npos || Lower.size() < 4 || Lower.substr(Lower.size() - 4) != ".zip")
			return -1;
		return 100 + ((Lower.find("x64") != std::string::npos || Lower.find("amd64") != std::string::npos || Lower.find("win64") != std::string::npos) ? 20 : 0);
	case EReleasePlatform::LINUX_X86_64:
		if(Lower.find("linux") == std::string::npos || Lower.find("x86_64") == std::string::npos ||
			Lower.size() < 7 || Lower.substr(Lower.size() - 7) != ".tar.gz")
			return -1;
		return 120;
	case EReleasePlatform::ANDROID_APK:
		if(Lower.find("android") == std::string::npos)
			return -1;
		if(Lower.size() >= 4 && Lower.substr(Lower.size() - 4) == ".apk")
			return 120;
		if(Lower.size() >= 4 && Lower.substr(Lower.size() - 4) == ".zip")
			return 110;
		return -1;
	}
	return -1;
}

inline bool IsLegacyUpdaterCompatibilityRelease(unsigned Major, unsigned Minor, unsigned Patch)
{
	// The 2.0.1 updater hard-codes these two filenames in its archive validator.
	return Major == 2 && Minor == 1 && Patch == 0;
}

inline bool HasRequiredUpdaterFiles(bool HasClient, bool HasUpdaterV2, bool HasInstallHelper)
{
	return HasClient && HasUpdaterV2 && HasInstallHelper;
}

inline bool CanLaunchProtectedUpdater(bool HasUpdaterV2)
{
	return HasUpdaterV2;
}

inline bool ShouldAttemptLegacyUpdaterCleanup(bool HasUpdaterV2, bool HasLegacyUpdater)
{
	return HasUpdaterV2 && HasLegacyUpdater;
}

inline bool IsLegacyUpdaterAlias(std::wstring_view RelativePath)
{
	return RelativePath == L"amfclient-updater.exe";
}

inline bool IsWindowsDeviceName(const std::string &Component)
{
	const size_t Extension = Component.find('.');
	std::string Base = Component.substr(0, Extension);
	for(char &Character : Base)
		if(Character >= 'a' && Character <= 'z')
			Character = static_cast<char>(Character - 'a' + 'A');

	if(Base == "CON" || Base == "PRN" || Base == "AUX" || Base == "NUL" || Base == "CONIN$" || Base == "CONOUT$")
		return true;
	return Base.size() == 4 && (Base.compare(0, 3, "COM") == 0 || Base.compare(0, 3, "LPT") == 0) &&
		Base[3] >= '1' && Base[3] <= '9';
}

inline bool IsSafeRelativeEntryName(std::string &Name)
{
	if(Name.empty() || Name.size() > 512)
		return false;
	for(char &Character : Name)
		if(Character == '\\')
			Character = '/';
	if(Name.front() == '/' || (Name.size() >= 2 && Name[1] == ':'))
		return false;

	size_t Begin = 0;
	while(Begin < Name.size())
	{
		size_t End = Name.find('/', Begin);
		if(End == std::string::npos)
			End = Name.size();
		const std::string Component = Name.substr(Begin, End - Begin);
		if(Component.empty() || Component == "." || Component == ".." ||
			Component.back() == '.' || Component.back() == ' ' || IsWindowsDeviceName(Component))
			return false;
		for(const unsigned char Character : Component)
		{
			if(Character < 32 || Character == ':' || Character == '<' || Character == '>' ||
				Character == '"' || Character == '|' || Character == '?' || Character == '*')
				return false;
		}
		Begin = End + 1;
	}
	return true;
}

inline bool CopyGitHubSha256Digest(std::string_view Digest, char *pOutput, size_t OutputSize)
{
	constexpr std::string_view Prefix = "sha256:";
	if(!pOutput || OutputSize < 65 || Digest.size() != Prefix.size() + 64)
		return false;
	for(size_t i = 0; i < Prefix.size(); ++i)
	{
		char Character = Digest[i];
		if(Character >= 'A' && Character <= 'Z')
			Character = static_cast<char>(Character - 'A' + 'a');
		if(Character != Prefix[i])
			return false;
	}
	for(size_t i = Prefix.size(); i < Digest.size(); ++i)
	{
		char Character = Digest[i];
		if(!((Character >= '0' && Character <= '9') || (Character >= 'a' && Character <= 'f') ||
			 (Character >= 'A' && Character <= 'F')))
			return false;
		if(Character >= 'A' && Character <= 'F')
			Character = static_cast<char>(Character - 'A' + 'a');
		pOutput[i - Prefix.size()] = Character;
	}
	pOutput[64] = '\0';
	return true;
}

inline bool MatchesSha256Hex(std::string_view Expected, std::string_view Actual)
{
	if(Expected.size() != 64 || Actual.size() != Expected.size())
		return false;
	for(size_t i = 0; i < Expected.size(); ++i)
	{
		char Left = Expected[i];
		char Right = Actual[i];
		if(Left >= 'A' && Left <= 'F')
			Left = static_cast<char>(Left - 'A' + 'a');
		if(Right >= 'A' && Right <= 'F')
			Right = static_cast<char>(Right - 'A' + 'a');
		if(Left != Right)
			return false;
	}
	return true;
}

inline bool ShouldDeleteLegacySteamApiLibrary(bool HasValidDistributionManifest, bool ListedInDistribution)
{
	return HasValidDistributionManifest && !ListedInDistribution;
}

inline bool IsTrustedReleaseAssetUrl(std::string_view Url)
{
	constexpr std::string_view Prefix = "https://github.com/AlyaDDNet/AMF-Client/releases/download/";
	if(Url.size() <= Prefix.size())
		return false;
	for(size_t i = 0; i < Prefix.size(); ++i)
	{
		char Character = Url[i];
		if(Character >= 'A' && Character <= 'Z')
			Character = static_cast<char>(Character - 'A' + 'a');
		char Expected = Prefix[i];
		if(Expected >= 'A' && Expected <= 'Z')
			Expected = static_cast<char>(Expected - 'A' + 'a');
		if(Character != Expected)
			return false;
	}
	for(const unsigned char Character : Url)
		if(Character <= 32 || Character == '\\' || Character == '"')
			return false;
	return true;
}
} // namespace UpdaterArchivePolicy

#endif
