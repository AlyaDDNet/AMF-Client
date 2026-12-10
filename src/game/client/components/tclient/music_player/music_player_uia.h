#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_MUSIC_PLAYER_UIA_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_MUSIC_PLAYER_UIA_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace AmfMusicPlayerUia
{
struct SRequest
{
	uint64_t m_Id = 0;
	uint64_t m_SessionGeneration = 0;
	uint64_t m_SyncEpoch = 0;
	uintptr_t m_SessionIdentity = 0;
	std::string m_TrackIdentity;
	std::string m_SourceAppId;
	std::string m_Title;
	std::string m_Artist;
};

struct SResult
{
	uint64_t m_Id = 0;
	uint64_t m_SessionGeneration = 0;
	uintptr_t m_SessionIdentity = 0;
	std::string m_TrackIdentity;
	std::string m_SourceAppId;
	std::string m_Title;
	std::string m_Artist;
	std::string m_Error;
	int64_t m_PositionMs = 0;
	int64_t m_DurationMs = 0;
	bool m_Valid = false;
	bool m_PositionDiscontinuity = false;
	bool m_StructureChanged = false;
};

bool IsPositionDiscontinuity(int64_t PreviousMs, int64_t CurrentMs, int64_t ElapsedMs);

bool IsSoundCloudSource(const std::string &SourceAppId);
bool ParseTimeLabel(const std::string &Label, int64_t &OutMilliseconds);
bool IsValidResult(const SResult &Result, const SRequest &Request);

class CWorker
{
public:
	using TCompletion = std::function<void(const SResult &)>;
	enum class ETestMode
	{
		NONE,
		FIXTURE,
		FIXTURE_TRANSIENT_FAILURE,
		FIXTURE_INITIAL_REQUEST_FAILURE,
		FIXTURE_INITIAL_START_FAILURE,
		FIXTURE_POSITION_EVENT,
		FIXTURE_STRUCTURE_EVENT,
		HANG,
		HANG_FIRST_REQUEST_THEN_FIXTURE,
	};

private:
	class CImpl;
	std::unique_ptr<CImpl> m_pImpl;

public:
	explicit CWorker(ETestMode TestMode = ETestMode::NONE);
	~CWorker();
	CWorker(const CWorker &) = delete;
	CWorker &operator=(const CWorker &) = delete;

	// Enqueue is non-blocking. Repeated events for the same session/track return
	// the same request id and do not traverse the UI Automation tree again.
	uint64_t Request(const SRequest &Request, TCompletion Completion);
	std::optional<SResult> TryGetResult(uint64_t RequestId) const;
	void Stop();
	bool IsStarted() const;
};

// Called at the very start of the client/test-runner entry point. It returns
// a value only for the private child-process command line; ordinary launches
// remain untouched.
std::optional<int> RunWorkerProcessIfRequested(int Argc, const char **ppArgv);
} // namespace AmfMusicPlayerUia

#endif
