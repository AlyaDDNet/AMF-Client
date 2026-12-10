#ifndef ENGINE_CLIENT_UPDATER_LAUNCH_POLICY_H
#define ENGINE_CLIENT_UPDATER_LAUNCH_POLICY_H

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace UpdaterLaunchPolicy
{
struct SArchiveTopLevelEntry
{
	std::wstring m_Name;
	bool m_IsDirectory;
};

inline std::wstring JoinPath(const std::wstring &Base, const std::wstring &Child)
{
	if(Base.empty())
		return Child;
	if(Child.empty())
		return Base;
	if(Base.back() == L'\\' || Base.back() == L'/')
		return Base + Child;
	return Base + L"\\" + Child;
}

inline std::wstring ResolveArchiveCopyRoot(const std::wstring &ExtractDirectory, const std::vector<SArchiveTopLevelEntry> &Entries)
{
	if(Entries.size() == 1 && Entries.front().m_IsDirectory)
		return JoinPath(ExtractDirectory, Entries.front().m_Name);
	return ExtractDirectory;
}

inline std::wstring InstalledClientPath(const std::wstring &InstallDirectory)
{
	return JoinPath(InstallDirectory, L"DDNet.exe");
}

inline std::wstring QuoteWindowsArgument(const std::wstring &Argument)
{
	std::wstring Result = L"\"";
	size_t Backslashes = 0;
	for(const wchar_t Character : Argument)
	{
		if(Character == L'\\')
		{
			++Backslashes;
			continue;
		}
		if(Character == L'\"')
		{
			Result.append(Backslashes * 2 + 1, L'\\');
			Result.push_back(Character);
		}
		else
		{
			Result.append(Backslashes, L'\\');
			Result.push_back(Character);
		}
		Backslashes = 0;
	}
	Result.append(Backslashes * 2, L'\\');
	Result.push_back(L'\"');
	return Result;
}

enum class EClientLaunchResult
{
	STARTED,
	EXECUTABLE_MISSING,
	LAUNCH_FAILED,
};

template<typename TFileExists, typename TStartProcess>
EClientLaunchResult TryLaunchClient(TFileExists &&FileExists, TStartProcess &&StartProcess)
{
	if(!FileExists())
		return EClientLaunchResult::EXECUTABLE_MISSING;
	return StartProcess() ? EClientLaunchResult::STARTED : EClientLaunchResult::LAUNCH_FAILED;
}

inline bool ShouldLaunchUpdateTransaction(bool UpdateReady, bool AlreadyLaunched)
{
	return UpdateReady && !AlreadyLaunched;
}

inline std::array<const char *, 4> MakeUpdateTransactionArguments(const char *pPid, const char *pArchive, const char *pInstallDirectory, const char *pClientExecutable)
{
	return {pPid, pArchive, pInstallDirectory, pClientExecutable};
}
}

#endif
