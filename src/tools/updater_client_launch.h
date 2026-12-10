#ifndef TOOLS_UPDATER_CLIENT_LAUNCH_H
#define TOOLS_UPDATER_CLIENT_LAUNCH_H

#include <engine/client/updater_launch_policy.h>

#include <windows.h>

#include <string>
#include <vector>

namespace UpdaterClientLaunch
{
inline bool Start(const std::wstring &Executable, const std::wstring &WorkingDirectory, PROCESS_INFORMATION &ProcessInfo, DWORD &ErrorCode)
{
	ProcessInfo = {};
	STARTUPINFOW StartupInfo{};
	StartupInfo.cb = sizeof(StartupInfo);
	StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
	StartupInfo.wShowWindow = SW_SHOWNORMAL;
	std::wstring CommandLine = UpdaterLaunchPolicy::QuoteWindowsArgument(Executable);
	std::vector<wchar_t> vMutableCommandLine(CommandLine.begin(), CommandLine.end());
	vMutableCommandLine.push_back(L'\0');
	if(!CreateProcessW(Executable.c_str(), vMutableCommandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, WorkingDirectory.c_str(), &StartupInfo, &ProcessInfo))
	{
		ErrorCode = GetLastError();
		return false;
	}
	ErrorCode = ERROR_SUCCESS;
	return true;
}
}

#endif
