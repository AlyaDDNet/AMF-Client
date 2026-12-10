#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_BESTCLIENT_PORT_POLICY_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_BESTCLIENT_PORT_POLICY_H

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace AmfBestClientPortPolicy
{
template<typename TCheckNewInput>
bool ShouldRepredictConfiguredInput(bool HasConfiguredInput, bool PreserveLegacyReprediction, TCheckNewInput &&CheckNewInput)
{
	if(!HasConfiguredInput)
		return false;

	const bool HasNewInput = std::forward<TCheckNewInput>(CheckNewInput)();
	return PreserveLegacyReprediction || HasNewInput;
}

template<typename TCheckNewInput>
bool ShouldRepredictFastInput(bool HasFastInput, TCheckNewInput &&CheckNewInput)
{
	return ShouldRepredictConfiguredInput(HasFastInput, false, std::forward<TCheckNewInput>(CheckNewInput));
}

inline bool ShouldThrottleSkinUpdate(bool HasPendingFinishedSkins, bool HasPreviousUpdate, std::chrono::nanoseconds Elapsed)
{
	return !HasPendingFinishedSkins && HasPreviousUpdate && Elapsed < std::chrono::milliseconds(50);
}

inline bool HasDecodedSkinName(bool SkinNameDecoded, const char *pSkinName)
{
	return SkinNameDecoded && pSkinName != nullptr && pSkinName[0] != '\0';
}

inline bool ShouldCopyPlayerSkin(bool HasSkinName)
{
	return HasSkinName;
}

inline bool ShouldSuppressSkinForGame(bool VanillaSkinsOnly, bool IsVanilla, bool DownloadsEnabled, bool IsDownload, bool CacheAvailable)
{
	return (VanillaSkinsOnly && !IsVanilla) || (!DownloadsEnabled && IsDownload && !CacheAvailable);
}

inline bool ShouldIncludeSkinInRandomization(
	bool CacheOnly, bool VanillaSkinsOnly, bool IsVanilla, bool IsError, bool IsNotFound, bool IsSpecial)
{
	return !CacheOnly && (!VanillaSkinsOnly || IsVanilla) && !IsError && !IsNotFound && !IsSpecial;
}

inline bool ShouldShowCacheOnlySkin(bool CacheOnly, bool SelectedMain, bool SelectedDummy, bool Favorite)
{
	return !CacheOnly || SelectedMain || SelectedDummy || Favorite;
}

inline bool ShouldLoadSkinFromCache(bool IsCachedType, bool CacheAvailable)
{
	return IsCachedType || CacheAvailable;
}

inline bool ShouldDeferSkinUpload(size_t LoadedThisUpdate, std::chrono::nanoseconds Elapsed)
{
	return LoadedThisUpdate >= 1 || Elapsed >= std::chrono::microseconds(1500);
}

inline bool ShouldSkipEmptyBackgroundDraw(bool ItemsEmpty, bool HasInput)
{
	return ItemsEmpty && !HasInput;
}

inline bool ShouldUpdateMovementInfoText(int CurrentTick, int LastTick)
{
	return LastTick == -1 || CurrentTick - LastTick >= 2 || CurrentTick < LastTick;
}

inline float MovementInfoBoxHeight(bool ShowPosition, bool ShowSpeed, bool ShowAngle, float LineHeight, float Padding)
{
	const int Sections = static_cast<int>(ShowPosition) + static_cast<int>(ShowSpeed);
	const int Lines = 3 * Sections + static_cast<int>(ShowAngle);
	return Lines == 0 ? 0.0f : Lines * LineHeight + Padding;
}

inline bool ShouldRefreshFreezeSkinCache(bool Initialized, std::uint64_t CachedRevision, std::uint64_t CurrentRevision)
{
	return !Initialized || CachedRevision != CurrentRevision;
}

inline bool IsMatchingPracticePickup(int ExistingType, int ExistingSubtype, int Type, int Subtype, float Distance)
{
	return ExistingType == Type && ExistingSubtype == Subtype && Distance < 17.0f;
}

inline bool ShouldUpdateNameplate(bool IsInitialized, bool DemoPaused, int LastGameTick, int CurrentGameTick, float LastAlpha, float Alpha, bool ForceUpdate)
{
	return DemoPaused || !IsInitialized || LastGameTick != CurrentGameTick || std::abs(Alpha - LastAlpha) > 0.05f || ForceUpdate;
}

inline bool ShouldShowScoreboardFriendMark(bool HasClientId, bool IsFriend, bool Enabled)
{
	return HasClientId && IsFriend && Enabled;
}

inline int NormalizeCountryFlag(int CountryFlag, int Minimum, int Maximum, int Default, int UnchangedSentinel = -2)
{
	if(CountryFlag == UnchangedSentinel)
		return UnchangedSentinel;
	return CountryFlag >= Minimum && CountryFlag <= Maximum ? CountryFlag : Default;
}
} // namespace AmfBestClientPortPolicy

#endif
