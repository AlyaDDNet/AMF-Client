#include "music_player_uia.h"

#include <base/detect.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(CONF_FAMILY_WINDOWS)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>
#include <sddl.h>
#include <uiautomation.h>
#include <wrl/client.h>
#endif

namespace AmfMusicPlayerUia
{
bool IsPositionDiscontinuity(int64_t PreviousMs, int64_t CurrentMs, int64_t ElapsedMs)
{
	if(PreviousMs < 0 || CurrentMs < 0 || ElapsedMs < 0)
		return false;
	const int64_t Difference = CurrentMs - PreviousMs;
	return Difference < -1500 || (Difference > 2000 &&
		(Difference > ElapsedMs + 2000 || Difference + 2000 < ElapsedMs));
}
namespace
{
	constexpr std::string_view SOUND_CLOUD_PREFIX = "SoundcloudLtd.SoundCloud-MusicAudio_";
	constexpr uint32_t WIRE_MAGIC = 0x414D4655; // "AMFU"
	constexpr uint32_t PIPE_CONNECT_TIMEOUT_MS = 1500;
	constexpr uint32_t REQUEST_TIMEOUT_MS = 3500;
	constexpr uint32_t UIA_CONNECTION_TIMEOUT_MS = 1000;
	constexpr uint32_t UIA_TRANSACTION_TIMEOUT_MS = 1500;
	constexpr size_t MAX_CACHED_ELEMENTS = 4096;
	constexpr size_t MAX_RAW_VIEW_ELEMENTS = 512;
	constexpr wchar_t WORKER_SWITCH[] = L"--amf-music-player-uia-worker";

	bool EqualAsciiInsensitive(std::string_view A, std::string_view B)
	{
		if(A.size() != B.size())
			return false;
		for(size_t i = 0; i < A.size(); ++i)
		{
			const auto Lower = [](unsigned char C) { return (C >= 'A' && C <= 'Z') ? (unsigned char)(C + ('a' - 'A')) : C; };
			if(Lower((unsigned char)A[i]) != Lower((unsigned char)B[i]))
				return false;
		}
		return true;
	}

	bool EqualUtf8Insensitive(const std::string &A, const std::string &B)
	{
#if defined(CONF_FAMILY_WINDOWS)
		if(A.empty() || B.empty())
			return A.empty() == B.empty();
		const int ALength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, A.data(), (int)A.size(), nullptr, 0);
		const int BLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, B.data(), (int)B.size(), nullptr, 0);
		if(ALength <= 0 || BLength <= 0)
			return A == B;
		std::wstring WideA((size_t)ALength, L'\0');
		std::wstring WideB((size_t)BLength, L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, A.data(), (int)A.size(), WideA.data(), ALength);
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, B.data(), (int)B.size(), WideB.data(), BLength);
		return CompareStringOrdinal(WideA.data(), ALength, WideB.data(), BLength, TRUE) == CSTR_EQUAL;
#else
		return EqualAsciiInsensitive(A, B);
#endif
	}

	bool ToWide(const std::string &Input, std::wstring &Output)
	{
#if defined(CONF_FAMILY_WINDOWS)
		if(Input.empty())
		{
			Output.clear();
			return true;
		}
		const int Length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Input.data(), (int)Input.size(), nullptr, 0);
		if(Length <= 0)
			return false;
		Output.resize((size_t)Length);
		return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Input.data(), (int)Input.size(), Output.data(), Length) == Length;
#else
		Output.assign(Input.begin(), Input.end());
		return true;
#endif
	}

	std::string ToUtf8(const std::wstring &Input)
	{
#if defined(CONF_FAMILY_WINDOWS)
		if(Input.empty())
			return {};
		const int Length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Input.data(), (int)Input.size(), nullptr, 0, nullptr, nullptr);
		if(Length <= 0)
			return {};
		std::string Output((size_t)Length, '\0');
		if(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Input.data(), (int)Input.size(), Output.data(), Length, nullptr, nullptr) != Length)
			return {};
		return Output;
#else
		return {Input.begin(), Input.end()};
#endif
	}

	bool SameRequest(const SRequest &A, const SRequest &B)
	{
		return A.m_SessionGeneration == B.m_SessionGeneration &&
			A.m_SyncEpoch == B.m_SyncEpoch &&
			A.m_SessionIdentity == B.m_SessionIdentity &&
			A.m_TrackIdentity == B.m_TrackIdentity &&
			A.m_SourceAppId == B.m_SourceAppId &&
			A.m_Title == B.m_Title && A.m_Artist == B.m_Artist;
	}

#if defined(CONF_FAMILY_WINDOWS)
	using Microsoft::WRL::ComPtr;

#pragma pack(push, 1)
	struct SWireRequest
	{
		uint32_t m_Magic = WIRE_MAGIC;
		uint32_t m_Command = 1;
		uint64_t m_RequestId = 0;
		uint64_t m_SessionGeneration = 0;
		uint64_t m_SessionIdentity = 0;
		wchar_t m_aSourceAppId[256]{};
		wchar_t m_aTrackIdentity[1024]{};
		wchar_t m_aTitle[512]{};
		wchar_t m_aArtist[512]{};
	};

	struct SWireResponse
	{
		uint32_t m_Magic = WIRE_MAGIC;
		uint32_t m_Status = 0;
		uint64_t m_RequestId = 0;
		uint64_t m_SessionGeneration = 0;
		uint64_t m_SessionIdentity = 0;
		int64_t m_PositionMs = 0;
		int64_t m_DurationMs = 0;
		wchar_t m_aTrackIdentity[1024]{};
		wchar_t m_aTitle[512]{};
		wchar_t m_aArtist[512]{};
		wchar_t m_aError[128]{};
	};
#pragma pack(pop)

	static_assert(std::is_trivially_copyable_v<SWireRequest>);
	static_assert(std::is_trivially_copyable_v<SWireResponse>);

	enum : uint32_t
	{
		WIRE_OK = 0,
		WIRE_BAD_REQUEST = 1,
		WIRE_WINDOW_NOT_FOUND = 2,
		WIRE_UIA_UNAVAILABLE = 3,
		WIRE_TRACK_MISMATCH = 4,
		WIRE_TIMELINE_NOT_FOUND = 5,
		WIRE_INTERNAL_ERROR = 6,
		WIRE_PROGRESS = 7,
	};

	using TWorkerProgress = std::function<void(std::wstring_view)>;

	std::wstring Trim(std::wstring Value)
	{
		while(!Value.empty() && iswspace(Value.front()))
			Value.erase(Value.begin());
		while(!Value.empty() && iswspace(Value.back()))
			Value.pop_back();
		return Value;
	}

	bool EqualWideInsensitive(const std::wstring &A, const std::wstring &B)
	{
		return A.size() == B.size() && CompareStringOrdinal(A.data(), (int)A.size(), B.data(), (int)B.size(), TRUE) == CSTR_EQUAL;
	}

	bool CopyToFixed(std::wstring_view Value, wchar_t *pOut, size_t Capacity)
	{
		if(Value.size() >= Capacity)
			return false;
		std::copy(Value.begin(), Value.end(), pOut);
		pOut[Value.size()] = L'\0';
		return true;
	}

	std::wstring FromFixed(const wchar_t *pValue, size_t Capacity)
	{
		size_t Length = 0;
		while(Length < Capacity && pValue[Length] != L'\0')
			++Length;
		return {pValue, Length};
	}

	bool ReadPipeExact(HANDLE Pipe, void *pData, DWORD Size)
	{
		DWORD Total = 0;
		auto *pBytes = static_cast<unsigned char *>(pData);
		while(Total < Size)
		{
			DWORD Read = 0;
			if(!ReadFile(Pipe, pBytes + Total, Size - Total, &Read, nullptr) || Read == 0)
				return false;
			Total += Read;
		}
		return true;
	}

	bool WritePipeExact(HANDLE Pipe, const void *pData, DWORD Size)
	{
		DWORD Total = 0;
		const auto *pBytes = static_cast<const unsigned char *>(pData);
		while(Total < Size)
		{
			DWORD Written = 0;
			if(!WriteFile(Pipe, pBytes + Total, Size - Total, &Written, nullptr) || Written == 0)
				return false;
			Total += Written;
		}
		return true;
	}

	struct STimeElement
	{
		ComPtr<IUIAutomationElement> m_pElement;
		std::wstring m_Label;
		RECT m_Rect{};
		int64_t m_Milliseconds = 0;
	};

	struct SWindowCandidate
	{
		HWND m_Window = nullptr;
		bool m_TitleMatches = false;
		bool m_ProcessMatches = false;
	};

	bool ProcessIsSoundCloud(DWORD ProcessId)
	{
		HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
		if(!Process)
			return false;
		std::array<wchar_t, 32768> aPath{};
		DWORD Length = (DWORD)aPath.size();
		const bool Read = QueryFullProcessImageNameW(Process, 0, aPath.data(), &Length) != FALSE;
		CloseHandle(Process);
		if(!Read)
			return false;
		const wchar_t *pName = wcsrchr(aPath.data(), L'\\');
		pName = pName ? pName + 1 : aPath.data();
		return CompareStringOrdinal(pName, -1, L"soundcouch.exe", -1, TRUE) == CSTR_EQUAL;
	}

	bool ContainsSoundCloud(const wchar_t *pText)
	{
		if(!pText)
			return false;
		constexpr wchar_t NEEDLE[] = L"SoundCloud";
		const size_t NeedleLength = std::size(NEEDLE) - 1;
		for(const wchar_t *p = pText; *p; ++p)
		{
			if(CompareStringOrdinal(p, (int)NeedleLength, NEEDLE, (int)NeedleLength, TRUE) == CSTR_EQUAL)
				return true;
		}
		return false;
	}

	void AddSoundCloudWindow(HWND Window, std::vector<SWindowCandidate> &Windows)
	{
		if(!IsWindow(Window))
			return;
		std::array<wchar_t, 512> aTitle{};
		GetWindowTextW(Window, aTitle.data(), (int)aTitle.size());
		DWORD ProcessId = 0;
		GetWindowThreadProcessId(Window, &ProcessId);
		const bool ProcessMatches = ProcessIsSoundCloud(ProcessId);
		const bool TitleMatches = ContainsSoundCloud(aTitle.data());
		if(ProcessMatches || TitleMatches)
		{
			const auto It = std::find_if(Windows.begin(), Windows.end(), [Window](const auto &Item) { return Item.m_Window == Window; });
			if(It == Windows.end())
				Windows.push_back({Window, TitleMatches, ProcessMatches});
		}
	}

	BOOL CALLBACK EnumSoundCloudWindow(HWND Window, LPARAM UserData)
	{
		auto *pWindows = reinterpret_cast<std::vector<SWindowCandidate> *>(UserData);
		std::array<wchar_t, 512> aTitle{};
		GetWindowTextW(Window, aTitle.data(), (int)aTitle.size());
		DWORD ProcessId = 0;
		GetWindowThreadProcessId(Window, &ProcessId);
		const bool ProcessMatches = ProcessIsSoundCloud(ProcessId);
		const bool TitleMatches = ContainsSoundCloud(aTitle.data());
		if(ProcessMatches || TitleMatches)
		{
			AddSoundCloudWindow(Window, *pWindows);
		}
		return TRUE;
	}

	std::vector<SWindowCandidate> FindSoundCloudWindows()
	{
		std::vector<SWindowCandidate> Windows;
		EnumWindows(EnumSoundCloudWindow, reinterpret_cast<LPARAM>(&Windows));
		std::stable_sort(Windows.begin(), Windows.end(), [](const auto &A, const auto &B) {
			if(A.m_ProcessMatches != B.m_ProcessMatches)
				return A.m_ProcessMatches;
			return (int)A.m_ProcessMatches + (int)A.m_TitleMatches > (int)B.m_ProcessMatches + (int)B.m_TitleMatches;
		});
		return Windows;
	}

	bool GetElementName(IUIAutomationElement *pElement, std::wstring &Out, bool Cached)
	{
		if(!pElement)
			return false;
		BSTR Name = nullptr;
		const HRESULT Hr = Cached ? pElement->get_CachedName(&Name) : pElement->get_CurrentName(&Name);
		if(FAILED(Hr))
		{
			SysFreeString(Name);
			return false;
		}
		Out.assign(Name ? Name : L"");
		SysFreeString(Name);
		return true;
	}

	bool GetElementRect(IUIAutomationElement *pElement, RECT &Out, bool Cached)
	{
		if(!pElement)
			return false;
		return SUCCEEDED(Cached ? pElement->get_CachedBoundingRectangle(&Out) : pElement->get_CurrentBoundingRectangle(&Out));
	}

	class CPositionEventHandler final : public IUIAutomationPropertyChangedEventHandler
	{
		std::atomic<ULONG> m_References{1};
		std::mutex m_Mutex;
		HANDLE m_Event;
		int64_t m_PositionMs;
		ULONGLONG m_AtMs;
	public:
		CPositionEventHandler(HANDLE Event, int64_t PositionMs) : m_Event(Event), m_PositionMs(PositionMs), m_AtMs(GetTickCount64()) {}
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Id, void **ppObject) override
		{
			if(!ppObject) return E_POINTER;
			if(Id == IID_IUnknown || Id == __uuidof(IUIAutomationPropertyChangedEventHandler))
			{
				*ppObject = static_cast<IUIAutomationPropertyChangedEventHandler *>(this);
				AddRef();
				return S_OK;
			}
			*ppObject = nullptr;
			return E_NOINTERFACE;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return ++m_References; }
		ULONG STDMETHODCALLTYPE Release() override { const ULONG Count = --m_References; if(!Count) delete this; return Count; }
		HRESULT STDMETHODCALLTYPE HandlePropertyChangedEvent(IUIAutomationElement *, PROPERTYID Property, VARIANT Value) override
		{
			if(Property != UIA_NamePropertyId || Value.vt != VT_BSTR || !Value.bstrVal) return S_OK;
			int64_t PositionMs = 0;
			if(!ParseTimeLabel(ToUtf8(Value.bstrVal), PositionMs)) return S_OK;
			std::lock_guard<std::mutex> Lock(m_Mutex);
			const ULONGLONG Now = GetTickCount64();
			if(IsPositionDiscontinuity(m_PositionMs, PositionMs, (int64_t)(Now - m_AtMs)) && m_Event)
				SetEvent(m_Event);
			m_PositionMs = PositionMs;
			m_AtMs = Now;
			return S_OK;
		}
	};

	class CStructureEventHandler final : public IUIAutomationStructureChangedEventHandler
	{
		std::atomic<ULONG> m_References{1};
		HANDLE m_Event;
	public:
		explicit CStructureEventHandler(HANDLE Event) : m_Event(Event) {}
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Id, void **ppObject) override
		{
			if(!ppObject) return E_POINTER;
			if(Id == IID_IUnknown || Id == __uuidof(IUIAutomationStructureChangedEventHandler))
			{
				*ppObject = static_cast<IUIAutomationStructureChangedEventHandler *>(this);
				AddRef();
				return S_OK;
			}
			*ppObject = nullptr;
			return E_NOINTERFACE;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return ++m_References; }
		ULONG STDMETHODCALLTYPE Release() override { const ULONG Count = --m_References; if(!Count) delete this; return Count; }
		HRESULT STDMETHODCALLTYPE HandleStructureChangedEvent(IUIAutomationElement *, StructureChangeType, SAFEARRAY *) override
		{
			if(m_Event) SetEvent(m_Event);
			return S_OK;
		}
	};

	class CSoundCloudUiaReader
	{
		ComPtr<IUIAutomation2> m_pAutomation;
		ComPtr<IUIAutomationElement> m_pRoot;
		ComPtr<IUIAutomationElement> m_pTitle;
		ComPtr<IUIAutomationElement> m_pArtist;
		ComPtr<IUIAutomationElement> m_pLeftTime;
		ComPtr<IUIAutomationElement> m_pRightTime;
		HWND m_CachedWindow = nullptr;
		std::wstring m_CachedTitle;
		std::wstring m_CachedArtist;
		HANDLE m_ChangeEvent = nullptr;
		HANDLE m_StructureEvent = nullptr;
		ComPtr<IUIAutomationPropertyChangedEventHandler> m_pPositionHandler;
		ComPtr<IUIAutomationElement> m_pStructureRoot;
		ComPtr<IUIAutomationStructureChangedEventHandler> m_pStructureHandler;
		HWND m_StructureWindow = nullptr;

		void ClearStructureObserver()
		{
			if(m_pAutomation && m_pStructureRoot && m_pStructureHandler)
				m_pAutomation->RemoveStructureChangedEventHandler(m_pStructureRoot.Get(), m_pStructureHandler.Get());
			m_pStructureHandler.Reset();
			m_pStructureRoot.Reset();
			m_StructureWindow = nullptr;
		}

		void WatchStructure(HWND Window, IUIAutomationElement *pRoot)
		{
			if(!m_StructureEvent || !m_pAutomation || !pRoot)
				return;
			BOOL SameRoot = FALSE;
			if(m_StructureWindow == Window && m_pStructureRoot && m_pStructureHandler &&
				SUCCEEDED(m_pAutomation->CompareElements(m_pStructureRoot.Get(), pRoot, &SameRoot)) && SameRoot)
				return;
			ClearStructureObserver();
			ComPtr<IUIAutomationStructureChangedEventHandler> Handler;
			Handler.Attach(new CStructureEventHandler(m_StructureEvent));
			if(SUCCEEDED(m_pAutomation->AddStructureChangedEventHandler(pRoot, TreeScope_Subtree, nullptr, Handler.Get())))
			{
				m_pStructureRoot = pRoot;
				m_pStructureHandler = std::move(Handler);
				m_StructureWindow = Window;
			}
		}

		void ClearElements()
		{
			if(m_pAutomation && m_pLeftTime && m_pPositionHandler)
				m_pAutomation->RemovePropertyChangedEventHandler(m_pLeftTime.Get(), m_pPositionHandler.Get());
			m_pPositionHandler.Reset();
			m_pRoot.Reset();
			m_pTitle.Reset();
			m_pArtist.Reset();
			m_pLeftTime.Reset();
			m_pRightTime.Reset();
			m_CachedWindow = nullptr;
			m_CachedTitle.clear();
			m_CachedArtist.clear();
		}

		bool InitializeAutomation()
		{
			if(m_pAutomation)
				return true;
			HRESULT Hr = CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_pAutomation));
			if(FAILED(Hr))
				Hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_pAutomation));
			if(FAILED(Hr) || !m_pAutomation)
				return false;
			if(FAILED(m_pAutomation->put_AutoSetFocus(FALSE)) ||
				FAILED(m_pAutomation->put_ConnectionTimeout(UIA_CONNECTION_TIMEOUT_MS)) ||
				FAILED(m_pAutomation->put_TransactionTimeout(UIA_TRANSACTION_TIMEOUT_MS)))
			{
				m_pAutomation.Reset();
				return false;
			}
			return true;
		}

		bool ReadCached(const std::wstring &ExpectedTitle, const std::wstring &ExpectedArtist, SResult &Out, const TWorkerProgress &Progress)
		{
			Progress(L"uia-read-current-properties");
			std::wstring Title;
			std::wstring Artist;
			std::wstring LeftLabel;
			std::wstring RightLabel;
			RECT LeftRect{}, RightRect{};
			int64_t LeftMs = 0;
			int64_t RightMs = 0;
			if(!GetElementName(m_pTitle.Get(), Title, false) ||
				!GetElementName(m_pLeftTime.Get(), LeftLabel, false) ||
				!GetElementName(m_pRightTime.Get(), RightLabel, false) ||
				!GetElementRect(m_pLeftTime.Get(), LeftRect, false) ||
				!GetElementRect(m_pRightTime.Get(), RightRect, false) ||
				!ParseTimeLabel(ToUtf8(LeftLabel), LeftMs) || !ParseTimeLabel(ToUtf8(RightLabel), RightMs))
				return false;

			Title = Trim(std::move(Title));
			if(!EqualWideInsensitive(Title, ExpectedTitle) || LeftMs > RightMs || RightMs <= 0)
				return false;
			if(m_pArtist && GetElementName(m_pArtist.Get(), Artist, false))
			{
				Artist = Trim(std::move(Artist));
				if(!ExpectedArtist.empty() && !Artist.empty() && !EqualWideInsensitive(Artist, ExpectedArtist))
					return false;
			}
			else
				Artist.clear();

			Out.m_Title = ToUtf8(Title);
			Out.m_Artist = ToUtf8(Artist);
			Out.m_PositionMs = LeftMs;
			Out.m_DurationMs = RightMs;
			return true;
		}

		bool FindElements(const std::wstring &ExpectedTitle, const std::wstring &ExpectedArtist, SResult &Out, const TWorkerProgress &Progress)
		{
			ClearElements();
			if(!InitializeAutomation())
			{
				Out.m_Error = "uia-unavailable";
				return false;
			}

			ComPtr<IUIAutomationCondition> pTrueCondition;
			ComPtr<IUIAutomationCacheRequest> pCache;
			if(FAILED(m_pAutomation->CreateTrueCondition(&pTrueCondition)) ||
				FAILED(m_pAutomation->CreateCacheRequest(&pCache)) ||
				FAILED(pCache->AddProperty(UIA_NamePropertyId)) ||
				FAILED(pCache->AddProperty(UIA_BoundingRectanglePropertyId)))
			{
				Out.m_Error = "uia-cache-setup-failed";
				return false;
			}

			const auto Windows = FindSoundCloudWindows();
			if(Windows.empty())
			{
				Out.m_Error = "soundcloud-window-not-found";
				return false;
			}

			bool TitleFoundInAnyWindow = false;
#if defined(CONF_TESTS)
			std::wstring TestVisibleNames;
			int TestWindowCount = 0;
			int TestRootCount = 0;
			int TestElementCount = 0;
#endif
			for(const auto &Window : Windows)
			{
#if defined(CONF_TESTS)
				++TestWindowCount;
#endif
				ComPtr<IUIAutomationElement> pRoot;
				if(FAILED(m_pAutomation->ElementFromHandleBuildCache(Window.m_Window, pCache.Get(), &pRoot)) || !pRoot)
					continue;
				WatchStructure(Window.m_Window, pRoot.Get());
#if defined(CONF_TESTS)
				++TestRootCount;
#endif
				ComPtr<IUIAutomationElementArray> pElements;
				if(FAILED(pRoot->FindAllBuildCache(TreeScope_Descendants, pTrueCondition.Get(), pCache.Get(), &pElements)) || !pElements)
					continue;

				int Length = 0;
				if(FAILED(pElements->get_Length(&Length)))
					continue;
#if defined(CONF_TESTS)
				TestElementCount += Length;
#endif
				if(Length <= 0)
					continue;
				Length = std::min<int>(Length, (int)MAX_CACHED_ELEMENTS);
				std::vector<STimeElement> WindowTimes;
				std::wstring WindowTitle;
				std::wstring WindowArtist;
				ComPtr<IUIAutomationElement> pTitle;
				ComPtr<IUIAutomationElement> pArtist;
				for(int Index = 0; Index < Length; ++Index)
				{
					ComPtr<IUIAutomationElement> pElement;
					if(FAILED(pElements->GetElement(Index, &pElement)) || !pElement)
						continue;
					std::wstring Name;
					if(!GetElementName(pElement.Get(), Name, true) || Name.empty())
						continue;
					Name = Trim(std::move(Name));
#if defined(CONF_TESTS)
					if(TestVisibleNames.size() < 96)
					{
						if(!TestVisibleNames.empty())
							TestVisibleNames += L" | ";
						TestVisibleNames += Name.substr(0, std::min<size_t>(Name.size(), 96 - TestVisibleNames.size()));
					}
#endif
					if(EqualWideInsensitive(Name, ExpectedTitle))
					{
						WindowTitle = Name;
						pTitle = pElement;
					}
					if(!ExpectedArtist.empty() && EqualWideInsensitive(Name, ExpectedArtist))
					{
						WindowArtist = Name;
						pArtist = pElement;
					}
					int64_t TimeMs = 0;
					if(ParseTimeLabel(ToUtf8(Name), TimeMs))
					{
						STimeElement Candidate;
						Candidate.m_pElement = pElement;
						Candidate.m_Label = Name;
						Candidate.m_Milliseconds = TimeMs;
						if(GetElementRect(pElement.Get(), Candidate.m_Rect, true))
							WindowTimes.push_back(std::move(Candidate));
					}
				}

				if(!pTitle || WindowTimes.size() < 2)
				{
					TitleFoundInAnyWindow = TitleFoundInAnyWindow || pTitle != nullptr;
					continue;
				}
				TitleFoundInAnyWindow = true;
				if(!ExpectedArtist.empty() && pArtist && !EqualWideInsensitive(WindowArtist, ExpectedArtist))
					continue;

				double BestScore = -1.0;
				int BestLeft = -1;
				int BestRight = -1;
				for(size_t Left = 0; Left < WindowTimes.size(); ++Left)
				{
					for(size_t Right = 0; Right < WindowTimes.size(); ++Right)
					{
						if(Left == Right || WindowTimes[Left].m_Milliseconds > WindowTimes[Right].m_Milliseconds || WindowTimes[Right].m_Milliseconds <= 0)
							continue;
						const int LeftCenterY = (WindowTimes[Left].m_Rect.top + WindowTimes[Left].m_Rect.bottom) / 2;
						const int RightCenterY = (WindowTimes[Right].m_Rect.top + WindowTimes[Right].m_Rect.bottom) / 2;
						const int VerticalDistance = abs(LeftCenterY - RightCenterY);
						const int HorizontalGap = WindowTimes[Right].m_Rect.left - WindowTimes[Left].m_Rect.right;
						if(VerticalDistance > 12 || HorizontalGap < 12)
							continue;
						const int CenterY = (LeftCenterY + RightCenterY) / 2;
						// The SoundCloud player timeline is a single row with its
						// elapsed value on the left and duration on the right.
						const double Score = 100000.0 - VerticalDistance * 1000.0 + HorizontalGap + CenterY * 0.001;
						if(Score > BestScore)
						{
							BestScore = Score;
							BestLeft = (int)Left;
							BestRight = (int)Right;
						}
					}
				}
				if(BestLeft < 0)
					continue;

				m_pRoot = pRoot;
				m_pTitle = pTitle;
				m_pArtist = pArtist;
				m_pLeftTime = WindowTimes[BestLeft].m_pElement;
				m_pRightTime = WindowTimes[BestRight].m_pElement;
				m_CachedWindow = Window.m_Window;
				m_CachedTitle = WindowTitle;
				m_CachedArtist = WindowArtist;
				if(ReadCached(ExpectedTitle, ExpectedArtist, Out, Progress))
					return true;
				ClearElements();
			}

			Out.m_Error = TitleFoundInAnyWindow ? "soundcloud-timeline-labels-not-found" : "soundcloud-track-title-not-found";
#if defined(CONF_TESTS)
			if(!TitleFoundInAnyWindow)
			{
				Out.m_Error += " (windows=" + std::to_string(TestWindowCount) +
					" roots=" + std::to_string(TestRootCount) + " nodes=" + std::to_string(TestElementCount) + ")";
				if(!TestVisibleNames.empty())
					Out.m_Error += ": " + ToUtf8(TestVisibleNames);
			}
#endif
			return false;
		}

	public:
		explicit CSoundCloudUiaReader(HANDLE ChangeEvent, HANDLE StructureEvent) : m_ChangeEvent(ChangeEvent), m_StructureEvent(StructureEvent) {}
		~CSoundCloudUiaReader() { ClearElements(); ClearStructureObserver(); }
		bool Query(const SWireRequest &Request, SWireResponse &Response, const TWorkerProgress &Progress)
		{
			Response.m_RequestId = Request.m_RequestId;
			Response.m_SessionGeneration = Request.m_SessionGeneration;
			Response.m_SessionIdentity = Request.m_SessionIdentity;
			const std::wstring ExpectedSource = FromFixed(Request.m_aSourceAppId, std::size(Request.m_aSourceAppId));
			const std::wstring ExpectedTrackIdentity = FromFixed(Request.m_aTrackIdentity, std::size(Request.m_aTrackIdentity));
			const std::wstring ExpectedTitle = Trim(FromFixed(Request.m_aTitle, std::size(Request.m_aTitle)));
			const std::wstring ExpectedArtist = Trim(FromFixed(Request.m_aArtist, std::size(Request.m_aArtist)));
			if(Request.m_Magic != WIRE_MAGIC || Request.m_Command != 1 || ExpectedTitle.empty() ||
				!IsSoundCloudSource(ToUtf8(ExpectedSource)) || ExpectedTrackIdentity.empty())
			{
				Response.m_Status = WIRE_BAD_REQUEST;
				CopyToFixed(L"invalid-soundcloud-request", Response.m_aError, std::size(Response.m_aError));
				return false;
			}
			if(!CopyToFixed(ExpectedTrackIdentity, Response.m_aTrackIdentity, std::size(Response.m_aTrackIdentity)))
			{
				Response.m_Status = WIRE_BAD_REQUEST;
				CopyToFixed(L"track-identity-too-long", Response.m_aError, std::size(Response.m_aError));
				return false;
			}

			Progress(L"uia-query-start");
			SResult Metadata;
			const bool Cached = m_pTitle && m_pLeftTime && m_pRightTime && m_CachedWindow && IsWindow(m_CachedWindow) &&
				EqualWideInsensitive(m_CachedTitle, ExpectedTitle) &&
				(ExpectedArtist.empty() || m_CachedArtist.empty() || EqualWideInsensitive(m_CachedArtist, ExpectedArtist));
			bool Found = Cached && ReadCached(ExpectedTitle, ExpectedArtist, Metadata, Progress);
			if(!Found)
			{
				Metadata = SResult{};
				Found = FindElements(ExpectedTitle, ExpectedArtist, Metadata, Progress);
			}
			if(!Found)
			{
				Response.m_Status = Metadata.m_Error == "soundcloud-window-not-found" ? WIRE_WINDOW_NOT_FOUND :
					Metadata.m_Error == "uia-unavailable" || Metadata.m_Error == "uia-cache-setup-failed" ? WIRE_UIA_UNAVAILABLE :
					Metadata.m_Error == "soundcloud-track-title-not-found" ? WIRE_TRACK_MISMATCH : WIRE_TIMELINE_NOT_FOUND;
				std::wstring Error;
				ToWide(Metadata.m_Error.empty() ? "soundcloud-ui-automation-query-failed" : Metadata.m_Error, Error);
				CopyToFixed(Error, Response.m_aError, std::size(Response.m_aError));
				return false;
			}
			if(m_ChangeEvent && m_pAutomation && m_pLeftTime && !m_pPositionHandler)
			{
				Progress(L"uia-subscribe-position-events");
				ComPtr<IUIAutomationPropertyChangedEventHandler> Handler;
				Handler.Attach(new CPositionEventHandler(m_ChangeEvent, Metadata.m_PositionMs));
				PROPERTYID Property = UIA_NamePropertyId;
				if(SUCCEEDED(m_pAutomation->AddPropertyChangedEventHandlerNativeArray(m_pLeftTime.Get(), TreeScope_Element, nullptr, Handler.Get(), &Property, 1)))
					m_pPositionHandler = std::move(Handler);
			}

			if(Metadata.m_DurationMs <= 0 || Metadata.m_PositionMs < 0 || Metadata.m_PositionMs > Metadata.m_DurationMs)
			{
				Response.m_Status = WIRE_TIMELINE_NOT_FOUND;
				CopyToFixed(L"invalid-soundcloud-time-values", Response.m_aError, std::size(Response.m_aError));
				return false;
			}
			std::wstring ActualTitle, ActualArtist;
			if(!ToWide(Metadata.m_Title, ActualTitle) || !ToWide(Metadata.m_Artist, ActualArtist) ||
				!CopyToFixed(ActualTitle, Response.m_aTitle, std::size(Response.m_aTitle)) ||
				!CopyToFixed(ActualArtist, Response.m_aArtist, std::size(Response.m_aArtist)))
			{
				Response.m_Status = WIRE_INTERNAL_ERROR;
				CopyToFixed(L"metadata-text-conversion-failed", Response.m_aError, std::size(Response.m_aError));
				return false;
			}
			Response.m_Status = WIRE_OK;
			Response.m_PositionMs = Metadata.m_PositionMs;
			Response.m_DurationMs = Metadata.m_DurationMs;
			return true;
		}
	};

	bool MakeCurrentUserPipeSecurity(SECURITY_ATTRIBUTES &Attributes, PSECURITY_DESCRIPTOR &pDescriptor)
	{
		HANDLE Token = nullptr;
		if(!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
			return false;
		DWORD Needed = 0;
		GetTokenInformation(Token, TokenUser, nullptr, 0, &Needed);
		std::vector<unsigned char> Buffer(Needed);
		const bool ReadToken = Needed && GetTokenInformation(Token, TokenUser, Buffer.data(), Needed, &Needed);
		CloseHandle(Token);
		if(!ReadToken)
			return false;
		LPWSTR pSid = nullptr;
		if(!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(Buffer.data())->User.Sid, &pSid))
			return false;
		std::wstring Sddl = L"D:P(A;;GA;;;";
		Sddl += pSid;
		Sddl += L")";
		LocalFree(pSid);
		if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(Sddl.c_str(), SDDL_REVISION_1, &pDescriptor, nullptr))
			return false;
		Attributes.nLength = sizeof(Attributes);
		Attributes.lpSecurityDescriptor = pDescriptor;
		Attributes.bInheritHandle = FALSE;
		return true;
	}

	bool WaitForPipeIo(HANDLE &Pipe, HANDLE StopEvent, HANDLE InterruptEvent, OVERLAPPED &Overlapped, DWORD DeadlineTick, DWORD &Transferred, std::string *pError = nullptr)
	{
		HANDLE Handles[] = {StopEvent, InterruptEvent, Overlapped.hEvent};
		const DWORD Now = GetTickCount();
		const DWORD Remaining = (LONG)(DeadlineTick - Now) > 0 ? DeadlineTick - Now : 0;
		const DWORD Wait = WaitForMultipleObjects((DWORD)std::size(Handles), Handles, FALSE, Remaining);
		if(Wait == WAIT_OBJECT_0 + 2)
		{
			if(GetOverlappedResult(Pipe, &Overlapped, &Transferred, FALSE))
				return true;
			if(pError)
				*pError = "io-error-" + std::to_string(GetLastError());
			return false;
		}

		CancelIoEx(Pipe, &Overlapped);
		// This is a local overlapped named-pipe operation, not a COM call. The
		// kernel completes it with ERROR_OPERATION_ABORTED after cancellation.
		WaitForSingleObject(Overlapped.hEvent, INFINITE);
		if(pError)
		{
			if(Wait == WAIT_TIMEOUT)
				*pError = "timeout";
			else if(Wait == WAIT_OBJECT_0)
				*pError = "stopping";
			else if(Wait == WAIT_OBJECT_0 + 1)
				*pError = "superseded";
			else
				*pError = "wait-failed-" + std::to_string(Wait);
		}
		return false;
	}

	bool PipeTransfer(HANDLE &Pipe, HANDLE StopEvent, HANDLE InterruptEvent, void *pData, DWORD Size, bool Write, DWORD DeadlineTick, std::string &Error)
	{
		Error.clear();
		DWORD Total = 0;
		auto *pBytes = static_cast<unsigned char *>(pData);
		while(Total < Size)
		{
			OVERLAPPED Overlapped{};
			Overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if(!Overlapped.hEvent)
			{
				Error = "overlapped-event-create-failed-" + std::to_string(GetLastError());
				return false;
			}
			DWORD Transferred = 0;
			const BOOL Started = Write ? WriteFile(Pipe, pBytes + Total, Size - Total, &Transferred, &Overlapped) :
				ReadFile(Pipe, pBytes + Total, Size - Total, &Transferred, &Overlapped);
			if(!Started)
			{
				const DWORD SystemError = GetLastError();
				if(SystemError != ERROR_IO_PENDING)
				{
					Error = std::string(Write ? "write-error-" : "read-error-") + std::to_string(SystemError);
					CloseHandle(Overlapped.hEvent);
					return false;
				}
				std::string WaitError;
				if(!WaitForPipeIo(Pipe, StopEvent, InterruptEvent, Overlapped, DeadlineTick, Transferred, &WaitError))
				{
					Error = std::string(Write ? "write-" : "read-") + WaitError;
					CloseHandle(Overlapped.hEvent);
					return false;
				}
			}
			if(Transferred == 0)
			{
				Error = Write ? "write-zero-bytes" : "read-zero-bytes";
				CloseHandle(Overlapped.hEvent);
				return false;
			}
			Total += Transferred;
			CloseHandle(Overlapped.hEvent);
		}
		return true;
	}

	bool ConnectPipe(HANDLE &Pipe, HANDLE StopEvent, HANDLE InterruptEvent, DWORD TimeoutMs)
	{
		OVERLAPPED Overlapped{};
		Overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if(!Overlapped.hEvent)
			return false;
		BOOL Connected = ConnectNamedPipe(Pipe, &Overlapped);
		if(!Connected)
		{
			const DWORD Error = GetLastError();
			if(Error == ERROR_PIPE_CONNECTED)
				Connected = TRUE;
			else if(Error == ERROR_IO_PENDING)
			{
				DWORD Transferred = 0;
				Connected = WaitForPipeIo(Pipe, StopEvent, InterruptEvent, Overlapped, GetTickCount() + TimeoutMs, Transferred) ? TRUE : FALSE;
			}
		}
		CloseHandle(Overlapped.hEvent);
		return Connected != FALSE;
	}

	std::wstring MakePipeName()
	{
		static std::atomic<uint64_t> s_NextId{1};
		wchar_t aName[160];
		const uint64_t Id = s_NextId.fetch_add(1, std::memory_order_relaxed);
		std::swprintf(aName, std::size(aName), L"\\\\.\\pipe\\AMF.MusicPlayer.UIA.%lu.%llu.%llu",
			(unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64(), (unsigned long long)Id);
		return aName;
	}

	std::wstring ChangeEventName(const std::wstring &PipeName)
	{
		const size_t Slash = PipeName.find_last_of(L'\\');
		return L"Local\\" + PipeName.substr(Slash == std::wstring::npos ? 0 : Slash + 1) + L".position";
	}

	std::wstring StructureEventName(const std::wstring &PipeName)
	{
		const size_t Slash = PipeName.find_last_of(L'\\');
		return L"Local\\" + PipeName.substr(Slash == std::wstring::npos ? 0 : Slash + 1) + L".structure";
	}

	bool CreateWorkerProcess(const std::wstring &PipeName, CWorker::ETestMode TestMode, HANDLE StopEvent, HANDLE InterruptEvent, HANDLE &Pipe, HANDLE &Process, HANDLE &Job, HANDLE &ChangeEvent, HANDLE &StructureEvent, std::string &Error)
	{
		SECURITY_ATTRIBUTES SecurityAttributes{};
		PSECURITY_DESCRIPTOR pSecurityDescriptor = nullptr;
		if(!MakeCurrentUserPipeSecurity(SecurityAttributes, pSecurityDescriptor))
		{
			Error = "pipe-security-setup-failed-" + std::to_string(GetLastError());
			return false;
		}
		// PIPE_REJECT_REMOTE_CLIENTS is a pipe-mode flag, not an open-mode flag.
		// Passing it in dwOpenMode makes CreateNamedPipeW fail with
		// ERROR_INVALID_PARAMETER, so the SoundCloud worker never starts.
		Pipe = CreateNamedPipeW(PipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
			1, sizeof(SWireResponse), sizeof(SWireRequest), 0, &SecurityAttributes);
		ChangeEvent = CreateEventW(&SecurityAttributes, FALSE, FALSE, ChangeEventName(PipeName).c_str());
		StructureEvent = CreateEventW(&SecurityAttributes, FALSE, FALSE, StructureEventName(PipeName).c_str());
		LocalFree(pSecurityDescriptor);
		if(!ChangeEvent || !StructureEvent)
		{
			Error = "uia-event-create-failed-" + std::to_string(GetLastError());
			return false;
		}
		if(Pipe == INVALID_HANDLE_VALUE)
		{
			Error = "named-pipe-create-failed-" + std::to_string(GetLastError());
			return false;
		}

		std::array<wchar_t, 32768> aExecutable{};
		const DWORD PathLength = GetModuleFileNameW(nullptr, aExecutable.data(), (DWORD)aExecutable.size());
		if(PathLength == 0 || PathLength >= aExecutable.size())
		{
			Error = "client-executable-path-unavailable-" + std::to_string(GetLastError());
			return false;
		}
		std::wstring CommandLine = L"\"" + std::wstring(aExecutable.data(), PathLength) + L"\" ";
		CommandLine += WORKER_SWITCH;
		CommandLine += L" \"" + PipeName + L"\"";
#if defined(CONF_TESTS)
		if(TestMode == CWorker::ETestMode::FIXTURE || TestMode == CWorker::ETestMode::FIXTURE_TRANSIENT_FAILURE ||
			TestMode == CWorker::ETestMode::FIXTURE_INITIAL_REQUEST_FAILURE || TestMode == CWorker::ETestMode::FIXTURE_INITIAL_START_FAILURE ||
			TestMode == CWorker::ETestMode::FIXTURE_POSITION_EVENT || TestMode == CWorker::ETestMode::FIXTURE_STRUCTURE_EVENT)
			CommandLine += L" --amf-uia-test-fixture";
		else if(TestMode == CWorker::ETestMode::HANG)
			CommandLine += L" --amf-uia-test-hang";
		if(TestMode == CWorker::ETestMode::FIXTURE_POSITION_EVENT)
			CommandLine += L" --amf-uia-test-position-event";
		else if(TestMode == CWorker::ETestMode::FIXTURE_STRUCTURE_EVENT)
			CommandLine += L" --amf-uia-test-structure-event";
#else
		(void)TestMode;
#endif

		HANDLE NewJob = CreateJobObjectW(nullptr, nullptr);
		if(!NewJob)
		{
			Error = "job-create-failed-" + std::to_string(GetLastError());
			return false;
		}
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION JobInfo{};
		JobInfo.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if(!SetInformationJobObject(NewJob, JobObjectExtendedLimitInformation, &JobInfo, sizeof(JobInfo)))
		{
			Error = "job-policy-failed-" + std::to_string(GetLastError());
			CloseHandle(NewJob);
			return false;
		}

		STARTUPINFOW Startup{};
		Startup.cb = sizeof(Startup);
		PROCESS_INFORMATION ProcessInfo{};
		if(!CreateProcessW(aExecutable.data(), CommandLine.data(), nullptr, nullptr, FALSE,
			CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &Startup, &ProcessInfo))
		{
			Error = "worker-process-create-failed-" + std::to_string(GetLastError());
			CloseHandle(NewJob);
			return false;
		}
		if(!AssignProcessToJobObject(NewJob, ProcessInfo.hProcess))
		{
			Error = "worker-job-assign-failed-" + std::to_string(GetLastError());
			CloseHandle(ProcessInfo.hThread);
			TerminateProcess(ProcessInfo.hProcess, ERROR_ACCESS_DENIED);
			WaitForSingleObject(ProcessInfo.hProcess, 500);
			CloseHandle(ProcessInfo.hProcess);
			CloseHandle(NewJob);
			return false;
		}
		ResumeThread(ProcessInfo.hThread);
		CloseHandle(ProcessInfo.hThread);
		Process = ProcessInfo.hProcess;
		Job = NewJob;
		if(!ConnectPipe(Pipe, StopEvent, InterruptEvent, PIPE_CONNECT_TIMEOUT_MS))
		{
			Error = "worker-pipe-connect-failed-" + std::to_string(GetLastError());
			return false;
		}
		return true;
	}

	void CloseChild(HANDLE &Pipe, HANDLE &Process, HANDLE &Job)
	{
		if(Pipe && Pipe != INVALID_HANDLE_VALUE)
		{
			DisconnectNamedPipe(Pipe);
			CloseHandle(Pipe);
		}
		Pipe = INVALID_HANDLE_VALUE;
		if(Job)
		{
			TerminateJobObject(Job, ERROR_CANCELLED);
			CloseHandle(Job);
		}
		Job = nullptr;
		if(Process)
		{
			WaitForSingleObject(Process, 500);
			CloseHandle(Process);
		}
		Process = nullptr;
	}

	bool StoreWireRequest(const SRequest &Request, SWireRequest &Wire)
	{
		Wire.m_RequestId = Request.m_Id;
		Wire.m_SessionGeneration = Request.m_SessionGeneration;
		Wire.m_SessionIdentity = Request.m_SessionIdentity;
		std::wstring Source, TrackIdentity, Title, Artist;
		return ToWide(Request.m_SourceAppId, Source) && ToWide(Request.m_TrackIdentity, TrackIdentity) &&
			ToWide(Request.m_Title, Title) && ToWide(Request.m_Artist, Artist) &&
			CopyToFixed(Source, Wire.m_aSourceAppId, std::size(Wire.m_aSourceAppId)) &&
			CopyToFixed(TrackIdentity, Wire.m_aTrackIdentity, std::size(Wire.m_aTrackIdentity)) &&
			CopyToFixed(Title, Wire.m_aTitle, std::size(Wire.m_aTitle)) &&
			CopyToFixed(Artist, Wire.m_aArtist, std::size(Wire.m_aArtist));
	}

	SResult ReadWireResponse(const SRequest &Request, const SWireResponse &Wire)
	{
		SResult Result;
		Result.m_Id = Wire.m_RequestId;
		Result.m_SessionGeneration = Wire.m_SessionGeneration;
		Result.m_SessionIdentity = (uintptr_t)Wire.m_SessionIdentity;
		Result.m_TrackIdentity = ToUtf8(FromFixed(Wire.m_aTrackIdentity, std::size(Wire.m_aTrackIdentity)));
		Result.m_SourceAppId = Request.m_SourceAppId;
		Result.m_PositionMs = Wire.m_PositionMs;
		Result.m_DurationMs = Wire.m_DurationMs;
		Result.m_Title = ToUtf8(FromFixed(Wire.m_aTitle, std::size(Wire.m_aTitle)));
		Result.m_Artist = ToUtf8(FromFixed(Wire.m_aArtist, std::size(Wire.m_aArtist)));
		Result.m_Error = ToUtf8(FromFixed(Wire.m_aError, std::size(Wire.m_aError)));
		Result.m_Valid = Wire.m_Magic == WIRE_MAGIC && Wire.m_RequestId == Request.m_Id &&
			Wire.m_SessionGeneration == Request.m_SessionGeneration && Wire.m_SessionIdentity == Request.m_SessionIdentity &&
			Wire.m_Status == WIRE_OK;
		if(Result.m_Valid)
			Result.m_Valid = IsValidResult(Result, Request);
		if(!Result.m_Valid && Result.m_Error.empty())
		{
#if defined(CONF_TESTS)
			Result.m_Error = "invalid-or-stale-uia-response wire_status=" + std::to_string(Wire.m_Status) +
				" wire_magic=" + std::to_string(Wire.m_Magic) + " expected_magic=" + std::to_string(WIRE_MAGIC);
#else
			Result.m_Error = "invalid-or-stale-uia-response";
#endif
		}
		return Result;
	}

#endif // CONF_FAMILY_WINDOWS
} // namespace

bool IsSoundCloudSource(const std::string &SourceAppId)
{
	return SourceAppId.size() >= SOUND_CLOUD_PREFIX.size() &&
		EqualAsciiInsensitive(std::string_view(SourceAppId).substr(0, SOUND_CLOUD_PREFIX.size()), SOUND_CLOUD_PREFIX);
}

bool ParseTimeLabel(const std::string &Label, int64_t &OutMilliseconds)
{
	OutMilliseconds = 0;
	if(Label.empty() || Label.size() > 24)
		return false;
	std::array<int64_t, 3> aParts{};
	size_t PartCount = 0;
	size_t Start = 0;
	while(Start <= Label.size())
	{
		if(PartCount >= aParts.size())
			return false;
		const size_t End = Label.find(':', Start);
		const size_t PartEnd = End == std::string::npos ? Label.size() : End;
		if(PartEnd == Start)
			return false;
		const auto [pEnd, Error] = std::from_chars(Label.data() + Start, Label.data() + PartEnd, aParts[PartCount]);
		if(Error != std::errc{} || pEnd != Label.data() + PartEnd || aParts[PartCount] < 0)
			return false;
		++PartCount;
		if(End == std::string::npos)
			break;
		Start = End + 1;
	}
	if(PartCount < 2 || (PartCount == 3 && (aParts[1] >= 60 || aParts[2] >= 60)) || (PartCount == 2 && aParts[1] >= 60))
		return false;
	int64_t Seconds = 0;
	if(PartCount == 2)
	{
		if(aParts[0] > (INT64_MAX - aParts[1]) / 60)
			return false;
		Seconds = aParts[0] * 60 + aParts[1];
	}
	else
	{
		if(aParts[0] > INT64_MAX / 3600 || aParts[1] > (INT64_MAX - aParts[2]) / 60)
			return false;
		const int64_t Hrs = aParts[0] * 3600;
		const int64_t MinsSeconds = aParts[1] * 60 + aParts[2];
		if(Hrs > INT64_MAX - MinsSeconds)
			return false;
		Seconds = Hrs + MinsSeconds;
	}
	if(Seconds > (INT64_MAX / 1000))
		return false;
	OutMilliseconds = Seconds * 1000;
	return true;
}

bool IsValidResult(const SResult &Result, const SRequest &Request)
{
	return Result.m_Valid && Request.m_Id != 0 && Result.m_Id == Request.m_Id &&
		Result.m_SessionGeneration == Request.m_SessionGeneration &&
		Result.m_SessionIdentity == Request.m_SessionIdentity &&
		Result.m_TrackIdentity == Request.m_TrackIdentity &&
		Result.m_SourceAppId == Request.m_SourceAppId && IsSoundCloudSource(Result.m_SourceAppId) &&
		!Request.m_Title.empty() && EqualUtf8Insensitive(Result.m_Title, Request.m_Title) &&
		(Request.m_Artist.empty() || Result.m_Artist.empty() || EqualUtf8Insensitive(Result.m_Artist, Request.m_Artist)) &&
		Result.m_DurationMs > 0 && Result.m_PositionMs >= 0 && Result.m_PositionMs <= Result.m_DurationMs;
}

class CWorker::CImpl
{
	mutable std::mutex m_Mutex;
	std::condition_variable m_Cv;
	std::mutex m_ChildMutex;
	std::thread m_Thread;
	bool m_Started = false;
	bool m_Stopping = false;
	bool m_HasRequest = false;
	bool m_Pending = false;
	uint64_t m_NextRequestId = 1;
	SRequest m_Request;
	SResult m_Result;
	bool m_HasResult = false;
	TCompletion m_Completion;
#if defined(CONF_FAMILY_WINDOWS)
	HANDLE m_StopEvent = nullptr;
	HANDLE m_InterruptEvent = nullptr;
	HANDLE m_ChildPipe = INVALID_HANDLE_VALUE;
	HANDLE m_ChildProcess = nullptr;
	HANDLE m_ChildJob = nullptr;
	HANDLE m_ChildChangeEvent = nullptr;
	HANDLE m_ChildStructureEvent = nullptr;
#endif
	ETestMode m_TestMode = ETestMode::NONE;

	void CloseCurrentChild()
	{
#if defined(CONF_FAMILY_WINDOWS)
		std::lock_guard<std::mutex> Lock(m_ChildMutex);
		CloseChild(m_ChildPipe, m_ChildProcess, m_ChildJob);
		if(m_ChildChangeEvent) CloseHandle(m_ChildChangeEvent);
		if(m_ChildStructureEvent) CloseHandle(m_ChildStructureEvent);
		m_ChildChangeEvent = nullptr;
		m_ChildStructureEvent = nullptr;
#endif
	}

	SResult Execute(const SRequest &Request)
	{
		SResult Failure;
		Failure.m_Id = Request.m_Id;
		Failure.m_SessionGeneration = Request.m_SessionGeneration;
		Failure.m_SessionIdentity = Request.m_SessionIdentity;
		Failure.m_TrackIdentity = Request.m_TrackIdentity;
		Failure.m_SourceAppId = Request.m_SourceAppId;
#if !defined(CONF_FAMILY_WINDOWS)
		Failure.m_Error = "soundcloud-uia-worker-unavailable";
		return Failure;
#else
		if(!IsSoundCloudSource(Request.m_SourceAppId) || Request.m_Title.empty() || Request.m_TrackIdentity.empty())
		{
			Failure.m_Error = "request-not-soundcloud-or-track-identity-missing";
			return Failure;
		}
		SWireRequest WireRequest;
		if(!StoreWireRequest(Request, WireRequest) || WireRequest.m_aTitle[0] == L'\0' || WireRequest.m_aTrackIdentity[0] == L'\0')
		{
			Failure.m_Error = "request-text-invalid-or-too-long";
			return Failure;
		}

		HANDLE Pipe = INVALID_HANDLE_VALUE;
		ETestMode ProcessTestMode = m_TestMode;
#if defined(CONF_TESTS)
		if(m_TestMode == ETestMode::HANG_FIRST_REQUEST_THEN_FIXTURE)
			ProcessTestMode = Request.m_Id == 1 ? ETestMode::HANG : ETestMode::FIXTURE;
#endif
		{
			std::lock_guard<std::mutex> Lock(m_ChildMutex);
			if(!m_ChildProcess)
			{
				const std::wstring PipeName = MakePipeName();
				HANDLE NewPipe = INVALID_HANDLE_VALUE;
				HANDLE NewProcess = nullptr;
				HANDLE NewJob = nullptr;
				HANDLE NewChangeEvent = nullptr;
				HANDLE NewStructureEvent = nullptr;
				std::string WorkerStartError;
				if(!CreateWorkerProcess(PipeName, ProcessTestMode, m_StopEvent, m_InterruptEvent, NewPipe, NewProcess, NewJob, NewChangeEvent, NewStructureEvent, WorkerStartError))
				{
					if(NewChangeEvent) CloseHandle(NewChangeEvent);
					if(NewStructureEvent) CloseHandle(NewStructureEvent);
					if(NewPipe != INVALID_HANDLE_VALUE && NewPipe)
						CloseHandle(NewPipe);
					if(NewJob)
					{
						TerminateJobObject(NewJob, ERROR_CANCELLED);
						CloseHandle(NewJob);
					}
					if(NewProcess)
					{
						WaitForSingleObject(NewProcess, 500);
						CloseHandle(NewProcess);
					}
					Failure.m_Error = WorkerStartError.empty() ? "uia-worker-process-start-failed" : WorkerStartError;
					return Failure;
				}
				m_ChildPipe = NewPipe;
				m_ChildProcess = NewProcess;
				m_ChildJob = NewJob;
				m_ChildChangeEvent = NewChangeEvent;
				m_ChildStructureEvent = NewStructureEvent;
			}
			Pipe = m_ChildPipe;
		}

		const DWORD Deadline = GetTickCount() + REQUEST_TIMEOUT_MS;
		SWireResponse WireResponse;
		std::string TransferError;
		const bool Sent = PipeTransfer(Pipe, m_StopEvent, m_InterruptEvent, &WireRequest, sizeof(WireRequest), true, Deadline, TransferError);
		bool Received = Sent;
		std::string LastWorkerStage;
		while(Received)
		{
			Received = PipeTransfer(Pipe, m_StopEvent, m_InterruptEvent, &WireResponse, sizeof(WireResponse), false, Deadline, TransferError);
			if(!Received || WireResponse.m_Status != WIRE_PROGRESS)
				break;
			LastWorkerStage = ToUtf8(FromFixed(WireResponse.m_aError, std::size(WireResponse.m_aError)));
			WireResponse = SWireResponse{};
		}
		if(!Received)
		{
			DWORD WorkerExitCode = STILL_ACTIVE;
			{
				std::lock_guard<std::mutex> Lock(m_ChildMutex);
				if(m_ChildProcess)
					GetExitCodeProcess(m_ChildProcess, &WorkerExitCode);
			}
			CloseCurrentChild();
			Failure.m_Error = WaitForSingleObject(m_StopEvent, 0) == WAIT_OBJECT_0 ? "worker-stopping" :
				WaitForSingleObject(m_InterruptEvent, 0) == WAIT_OBJECT_0 ? "request-superseded" :
				std::string(Sent ? "worker-response-" : "worker-request-") + TransferError +
				(LastWorkerStage.empty() ? std::string() : "-last-stage-" + LastWorkerStage) +
				"-worker-exit-" + std::to_string(WorkerExitCode);
			return Failure;
		}
		return ReadWireResponse(Request, WireResponse);
#endif
	}

	void Run()
	{
#if defined(CONF_FAMILY_WINDOWS)
		while(true)
		{
			SRequest Request;
			{
				std::unique_lock<std::mutex> Lock(m_Mutex);
				while(!m_Stopping && !m_Pending)
				{
					if(!m_ChildChangeEvent || !m_ChildStructureEvent)
					{
						m_Cv.wait(Lock);
						continue;
					}
					HANDLE Events[] = {m_StopEvent, m_InterruptEvent, m_ChildChangeEvent, m_ChildStructureEvent};
					Lock.unlock();
					const DWORD Result = WaitForMultipleObjects((DWORD)std::size(Events), Events, FALSE, INFINITE);
					Lock.lock();
					if(Result == WAIT_OBJECT_0 + 2 && !m_Stopping && !m_Pending && m_HasRequest && m_Completion)
					{
						TCompletion Completion = m_Completion;
						SResult Event;
						Event.m_PositionDiscontinuity = true;
						Lock.unlock();
						Completion(Event);
						Lock.lock();
					}
					else if(Result == WAIT_OBJECT_0 + 3 && !m_Stopping && !m_Pending && m_HasRequest && m_Completion)
					{
						TCompletion Completion = m_Completion;
						SResult Event;
						Event.m_StructureChanged = true;
						Lock.unlock();
						Completion(Event);
						Lock.lock();
					}
				}
				if(m_Stopping)
					break;
				Request = m_Request;
				m_Pending = false;
				ResetEvent(m_InterruptEvent);
			}

			SResult Result;
			ETestMode RequestTestMode = m_TestMode;
#if defined(CONF_TESTS)
			if(m_TestMode == ETestMode::HANG_FIRST_REQUEST_THEN_FIXTURE)
				RequestTestMode = Request.m_Id == 1 ? ETestMode::HANG : ETestMode::FIXTURE;
#endif
			for(int Attempt = 0; Attempt < 3; ++Attempt)
			{
				if(RequestTestMode == ETestMode::FIXTURE_TRANSIENT_FAILURE && Attempt == 0)
					Result.m_Error = "fixture-transient-failure";
				else if(RequestTestMode == ETestMode::FIXTURE_INITIAL_REQUEST_FAILURE && Request.m_SyncEpoch == 0)
				{
					Result = SResult{};
					Result.m_Id = Request.m_Id;
					Result.m_SessionGeneration = Request.m_SessionGeneration;
					Result.m_SessionIdentity = Request.m_SessionIdentity;
					Result.m_TrackIdentity = Request.m_TrackIdentity;
					Result.m_SourceAppId = Request.m_SourceAppId;
					Result.m_Error = "fixture-initial-uia-unavailable";
				}
				else
					Result = Execute(Request);
				if(Result.m_Valid || RequestTestMode == ETestMode::HANG || Attempt == 2)
					break;
				std::unique_lock<std::mutex> Lock(m_Mutex);
				if(m_Cv.wait_for(Lock, std::chrono::milliseconds(500 * (Attempt + 1)), [this, &Request]() {
					return m_Stopping || !m_HasRequest || m_Request.m_Id != Request.m_Id;
				}))
					break;
			}
			TCompletion Completion;
			bool Publish = false;
			{
				std::lock_guard<std::mutex> Lock(m_Mutex);
				Publish = !m_Stopping && m_HasRequest && m_Request.m_Id == Request.m_Id;
				if(Publish)
				{
					m_Result = Result;
					m_HasResult = true;
					Completion = m_Completion;
				}
			}
			if(Publish && Completion)
				Completion(Result);
		}
		CloseCurrentChild();
#endif
	}

public:
	explicit CImpl(ETestMode TestMode) : m_TestMode(TestMode) {}

	~CImpl()
	{
		Stop();
	}

	uint64_t Request(const SRequest &Input, TCompletion Completion)
	{
#if !defined(CONF_FAMILY_WINDOWS)
		(void)Input;
		(void)Completion;
		return 0;
#else
		if(!IsSoundCloudSource(Input.m_SourceAppId) || Input.m_Title.empty() || Input.m_TrackIdentity.empty())
			return 0;
		std::unique_lock<std::mutex> Lock(m_Mutex);
		if(m_HasRequest && SameRequest(m_Request, Input))
		{
			return m_Request.m_Id;
		}

		SRequest Request = Input;
		Request.m_Id = m_NextRequestId++;
		if(Request.m_Id == 0)
			Request.m_Id = m_NextRequestId++;
		m_Request = Request;
		m_HasRequest = true;
		m_HasResult = false;
		m_Result = SResult{};
		m_Completion = std::move(Completion);
		m_Pending = true;
		auto CompleteImmediateFailure = [this, &Lock]() {
			TCompletion FailureCompletion = std::move(m_Completion);
			const SResult FailureResult = m_Result;
			Lock.unlock();
			if(FailureCompletion)
				FailureCompletion(FailureResult);
		};
#if defined(CONF_TESTS)
		if(m_TestMode == ETestMode::FIXTURE_INITIAL_START_FAILURE && Input.m_SyncEpoch == 0)
		{
			m_Pending = false;
			m_Result.m_Id = Request.m_Id;
			m_Result.m_SessionGeneration = Request.m_SessionGeneration;
			m_Result.m_SessionIdentity = Request.m_SessionIdentity;
			m_Result.m_TrackIdentity = Request.m_TrackIdentity;
			m_Result.m_SourceAppId = Request.m_SourceAppId;
			m_Result.m_Error = "fixture-worker-start-failure";
			m_HasResult = true;
			CompleteImmediateFailure();
			return Request.m_Id;
		}
#endif
		if(!m_Started)
		{
			m_StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			m_InterruptEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if(!m_StopEvent || !m_InterruptEvent)
			{
				if(m_StopEvent)
					CloseHandle(m_StopEvent);
				if(m_InterruptEvent)
					CloseHandle(m_InterruptEvent);
				m_StopEvent = nullptr;
				m_InterruptEvent = nullptr;
				m_Pending = false;
				m_Result.m_Id = Request.m_Id;
				m_Result.m_SessionGeneration = Request.m_SessionGeneration;
				m_Result.m_SessionIdentity = Request.m_SessionIdentity;
				m_Result.m_TrackIdentity = Request.m_TrackIdentity;
				m_Result.m_SourceAppId = Request.m_SourceAppId;
				m_Result.m_Error = "worker-event-create-failed";
				m_HasResult = true;
				CompleteImmediateFailure();
				return Request.m_Id;
			}
			m_Stopping = false;
			try
			{
				m_Thread = std::thread([this]() { Run(); });
				m_Started = true;
			}
			catch(...)
			{
				CloseHandle(m_StopEvent);
				CloseHandle(m_InterruptEvent);
				m_StopEvent = nullptr;
				m_InterruptEvent = nullptr;
				m_Pending = false;
				m_Result.m_Id = Request.m_Id;
				m_Result.m_SessionGeneration = Request.m_SessionGeneration;
				m_Result.m_SessionIdentity = Request.m_SessionIdentity;
				m_Result.m_TrackIdentity = Request.m_TrackIdentity;
				m_Result.m_SourceAppId = Request.m_SourceAppId;
				m_Result.m_Error = "worker-thread-create-failed";
				m_HasResult = true;
				CompleteImmediateFailure();
				return Request.m_Id;
			}
		}
		else
			SetEvent(m_InterruptEvent);
		Lock.unlock();
		m_Cv.notify_one();
		return Request.m_Id;
#endif
	}

	std::optional<SResult> TryGetResult(uint64_t RequestId) const
	{
		std::lock_guard<std::mutex> Lock(m_Mutex);
		if(!m_HasResult || m_Result.m_Id != RequestId)
			return std::nullopt;
		return m_Result;
	}

	void Stop()
	{
#if defined(CONF_FAMILY_WINDOWS)
		{
			std::lock_guard<std::mutex> Lock(m_Mutex);
			if(!m_Started && !m_StopEvent && !m_InterruptEvent)
				return;
			m_Stopping = true;
			m_Pending = false;
			if(m_StopEvent)
				SetEvent(m_StopEvent);
		}
		m_Cv.notify_all();
		{
			std::lock_guard<std::mutex> ChildLock(m_ChildMutex);
			if(m_ChildJob)
				TerminateJobObject(m_ChildJob, ERROR_CANCELLED);
		}
		if(m_Thread.joinable())
			m_Thread.join();
		{
			std::lock_guard<std::mutex> Lock(m_Mutex);
			if(m_StopEvent)
				CloseHandle(m_StopEvent);
			if(m_InterruptEvent)
				CloseHandle(m_InterruptEvent);
			m_StopEvent = nullptr;
			m_InterruptEvent = nullptr;
			m_Started = false;
			m_Stopping = false;
			m_HasRequest = false;
			m_HasResult = false;
			m_Request = SRequest{};
			m_Result = SResult{};
			m_Completion = {};
		}
#endif
	}

	bool IsStarted() const
	{
		std::lock_guard<std::mutex> Lock(m_Mutex);
		return m_Started;
	}
};

CWorker::CWorker(ETestMode TestMode) : m_pImpl(std::make_unique<CImpl>(TestMode)) {}
CWorker::~CWorker() = default;
uint64_t CWorker::Request(const SRequest &Request, TCompletion Completion) { return m_pImpl->Request(Request, std::move(Completion)); }
std::optional<SResult> CWorker::TryGetResult(uint64_t RequestId) const { return m_pImpl->TryGetResult(RequestId); }
void CWorker::Stop() { m_pImpl->Stop(); }
bool CWorker::IsStarted() const { return m_pImpl->IsStarted(); }

std::optional<int> RunWorkerProcessIfRequested(int Argc, const char **ppArgv)
{
#if !defined(CONF_FAMILY_WINDOWS)
	(void)Argc;
	(void)ppArgv;
	return std::nullopt;
#else
	if(Argc < 3 || std::string_view(ppArgv[1]) != "--amf-music-player-uia-worker")
		return std::nullopt;
	std::wstring PipeName;
	if(!ToWide(ppArgv[2], PipeName) || PipeName.empty())
		return 2;
#if defined(CONF_TESTS)
	const bool TestFixture = Argc >= 4 && std::string_view(ppArgv[3]) == "--amf-uia-test-fixture";
	const bool TestHang = Argc >= 4 && std::string_view(ppArgv[3]) == "--amf-uia-test-hang";
	const bool TestPositionEvent = Argc >= 5 && std::string_view(ppArgv[4]) == "--amf-uia-test-position-event";
	const bool TestStructureEvent = Argc >= 5 && std::string_view(ppArgv[4]) == "--amf-uia-test-structure-event";
#else
	const bool TestFixture = false;
	const bool TestHang = false;
	const bool TestPositionEvent = false;
	const bool TestStructureEvent = false;
#endif

	HANDLE Pipe = INVALID_HANDLE_VALUE;
	for(int Attempt = 0; Attempt < 20; ++Attempt)
	{
		Pipe = CreateFileW(PipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if(Pipe != INVALID_HANDLE_VALUE)
			break;
		if(GetLastError() != ERROR_PIPE_BUSY)
			return 3;
		if(!WaitNamedPipeW(PipeName.c_str(), 100))
			continue;
	}
	if(Pipe == INVALID_HANDLE_VALUE)
		return 4;

	SWireRequest Request;
	if(!ReadPipeExact(Pipe, &Request, sizeof(Request)) || Request.m_Magic != WIRE_MAGIC)
	{
		CloseHandle(Pipe);
		return 0;
	}
	const HRESULT ApartmentHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if(FAILED(ApartmentHr))
	{
		SWireResponse Response;
		Response.m_RequestId = Request.m_RequestId;
		Response.m_SessionGeneration = Request.m_SessionGeneration;
		Response.m_SessionIdentity = Request.m_SessionIdentity;
		Response.m_Status = WIRE_UIA_UNAVAILABLE;
		std::copy(std::begin(Request.m_aTrackIdentity), std::end(Request.m_aTrackIdentity), std::begin(Response.m_aTrackIdentity));
		CopyToFixed(L"com-initialize-failed-hr-" + std::to_wstring((uint32_t)ApartmentHr), Response.m_aError, std::size(Response.m_aError));
		WritePipeExact(Pipe, &Response, sizeof(Response));
		CloseHandle(Pipe);
		return 5;
	}
	int ExitCode = 0;
	{
		HANDLE ChangeEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, ChangeEventName(PipeName).c_str());
		HANDLE StructureEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, StructureEventName(PipeName).c_str());
		{
		CSoundCloudUiaReader Reader(ChangeEvent, StructureEvent);
		while(true)
		{
#if defined(CONF_TESTS)
			if(TestHang)
			{
				Sleep(INFINITE);
				break;
			}
			if(TestFixture)
			{
				SWireResponse Response;
				Response.m_RequestId = Request.m_RequestId;
				Response.m_SessionGeneration = Request.m_SessionGeneration;
				Response.m_SessionIdentity = Request.m_SessionIdentity;
				Response.m_Status = WIRE_OK;
				Response.m_PositionMs = 90000;
				Response.m_DurationMs = 200000;
				std::copy(std::begin(Request.m_aTrackIdentity), std::end(Request.m_aTrackIdentity), std::begin(Response.m_aTrackIdentity));
				std::copy(std::begin(Request.m_aTitle), std::end(Request.m_aTitle), std::begin(Response.m_aTitle));
				std::copy(std::begin(Request.m_aArtist), std::end(Request.m_aArtist), std::begin(Response.m_aArtist));
				if(!WritePipeExact(Pipe, &Response, sizeof(Response)))
					break;
				if(TestPositionEvent && ChangeEvent) SetEvent(ChangeEvent);
				if(TestStructureEvent && StructureEvent) SetEvent(StructureEvent);
			}
			else
#endif
			{
			SWireResponse Response;
			const TWorkerProgress Progress = [&Pipe, &Request](std::wstring_view Stage) {
				SWireResponse Update;
				Update.m_Status = WIRE_PROGRESS;
				Update.m_RequestId = Request.m_RequestId;
				Update.m_SessionGeneration = Request.m_SessionGeneration;
				Update.m_SessionIdentity = Request.m_SessionIdentity;
				if(!CopyToFixed(Stage, Update.m_aError, std::size(Update.m_aError)))
					return;
				std::copy(std::begin(Request.m_aTrackIdentity), std::end(Request.m_aTrackIdentity), std::begin(Update.m_aTrackIdentity));
				WritePipeExact(Pipe, &Update, sizeof(Update));
			};
			Reader.Query(Request, Response, Progress);
			if(!WritePipeExact(Pipe, &Response, sizeof(Response)))
				break;
			}
			if(!ReadPipeExact(Pipe, &Request, sizeof(Request)) || Request.m_Magic != WIRE_MAGIC)
				break;
		}
		}
		if(ChangeEvent) CloseHandle(ChangeEvent);
		if(StructureEvent) CloseHandle(StructureEvent);
	}
	CoUninitialize();
	CloseHandle(Pipe);
	return ExitCode;
#endif
}
} // namespace AmfMusicPlayerUia
