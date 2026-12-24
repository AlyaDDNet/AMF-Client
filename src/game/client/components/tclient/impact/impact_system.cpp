/*
 * Copyright (c) 2026 alya?
 * Original AMF Impact / Run Statistics code, developed for AMF Client.
 * Licensed under licenses/AMF-Impact-LICENSE.txt.
 */
#include "impact_system.h"
#include "impact_collision.h"
#include "impact_context_policy.h"

#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/engine.h>
#include <engine/shared/json.h>
#include <engine/shared/jsonwriter.h>
#include <engine/shared/jobs.h>
#include <engine/serverbrowser.h>
#include <engine/storage.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

#include <game/client/gameclient.h>
#include <game/client/skin.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/race.h>
#include <game/collision.h>
#include <game/teamscore.h>
#include <game/mapitems.h>
#include <game/gamecore.h>

namespace AmfImpact
{
	class CImpactKillProfileScope
	{
		const char *m_pStep;
		uint64_t m_RunId;
		bool m_Active;
		std::chrono::nanoseconds m_Start;

	public:
		CImpactKillProfileScope(const char *pStep, uint64_t RunId, bool Active = true) :
			m_pStep(pStep),
			m_RunId(RunId),
			m_Active(Active && std::getenv("AMF_KILL_PROFILE") != nullptr),
			m_Start(m_Active ? time_get_nanoseconds() : std::chrono::nanoseconds{})
		{
		}

		~CImpactKillProfileScope()
		{
			if(m_Active)
				log_info("amf-impact-profile", "scope=%s run_id=%llu duration_ms=%.3f", m_pStep,
					static_cast<unsigned long long>(m_RunId),
					std::chrono::duration<double, std::milli>(time_get_nanoseconds() - m_Start).count());
		}
	};

	class CActivePersistenceQueue
	{
		struct SOperation
		{
			bool m_Remove = false;
			SRunSnapshot m_Snapshot;
			uint64_t m_NextRunId = 0;
			uint64_t m_NextEventId = 0;
		};
		class CDrainJob final : public IJob
		{
			std::shared_ptr<CLatestAsyncOperationQueue<SOperation>> m_pState;
			IStorage *m_pStorage;

		protected:
			void Run() override
			{
				while(true)
				{
					SOperation Operation;
					if(!m_pState->TakeNext(&Operation))
						return;

					const int64_t Started = time_get();
					if(Operation.m_Remove)
						CPersistence::RemoveActive(m_pStorage);
					else
					{
						const char *pFailureStage = nullptr;
						if(!CPersistence::SaveActive(m_pStorage, Operation.m_Snapshot, Operation.m_NextRunId, Operation.m_NextEventId, &pFailureStage))
							log_warn("amf-impact", "failed to persist active checkpoint run %llu at stage=%s", static_cast<unsigned long long>(Operation.m_Snapshot.m_RunId), pFailureStage != nullptr ? pFailureStage : "unknown");
					}
#if defined(CONF_DEBUG)
					const int64_t Duration = time_get() - Started;
					if(Duration >= time_freq() / 20)
						log_warn("amf-perf", "slow worker operation=impact.active_checkpoint_%s duration_ms=%.2f run_id=%llu",
							Operation.m_Remove ? "remove" : "write", static_cast<double>(Duration) * 1000.0 / time_freq(),
							static_cast<unsigned long long>(Operation.m_Snapshot.m_RunId));
#endif
				}
			}

		public:
			CDrainJob(std::shared_ptr<CLatestAsyncOperationQueue<SOperation>> pState, IStorage *pStorage) :
				m_pState(std::move(pState)),
				m_pStorage(pStorage)
			{
			}
		};

		IEngine *m_pEngine;
		IStorage *m_pStorage;
		std::shared_ptr<CLatestAsyncOperationQueue<SOperation>> m_pState = std::make_shared<CLatestAsyncOperationQueue<SOperation>>();

		void Enqueue(SOperation Operation)
		{
			// Only the latest desired active.json state remains pending. Operations
			// already taken by the worker finish before that pending state is applied.
			const bool ScheduleJob = m_pState->Enqueue(std::move(Operation));
			if(ScheduleJob)
				m_pEngine->AddJob(std::make_shared<CDrainJob>(m_pState, m_pStorage));
		}

	public:
		CActivePersistenceQueue(IEngine *pEngine, IStorage *pStorage) :
			m_pEngine(pEngine),
			m_pStorage(pStorage)
		{
		}

		void Save(SRunSnapshot SnapshotData, uint64_t NextRunId, uint64_t NextEventId)
		{
			SOperation Operation;
			Operation.m_Snapshot = std::move(SnapshotData);
			Operation.m_NextRunId = NextRunId;
			Operation.m_NextEventId = NextEventId;
			Enqueue(std::move(Operation));
		}

		void Remove()
		{
			SOperation Operation;
			Operation.m_Remove = true;
			Enqueue(std::move(Operation));
		}
	};

	class CHistoryPersistenceQueue
	{
	public:
		enum class EOperation
		{
			APPEND,
			DELETE,
		};
		struct SOperation
		{
			EOperation m_Type = EOperation::APPEND;
			uint64_t m_RunId = 0;
			SRunSnapshot m_Snapshot;
		};
		struct SCompletion
		{
			EOperation m_Type = EOperation::APPEND;
			uint64_t m_RunId = 0;
			bool m_Succeeded = false;
			std::vector<SRunHistoryIndexEntry> m_vEntries;
		};

	private:
		struct SState
		{
			CFifoAsyncOperationQueue<SOperation> m_Operations;
			std::mutex m_CompletionMutex;
			std::deque<SCompletion> m_vCompletions;

			void Publish(SCompletion Completion)
			{
				std::lock_guard<std::mutex> Lock(m_CompletionMutex);
				m_vCompletions.push_back(std::move(Completion));
			}
			bool TryTakeCompletion(SCompletion *pCompletion)
			{
				std::lock_guard<std::mutex> Lock(m_CompletionMutex);
				if(m_vCompletions.empty())
					return false;
				*pCompletion = std::move(m_vCompletions.front());
				m_vCompletions.pop_front();
				return true;
			}
		};
		class CDrainJob final : public IJob
		{
			std::shared_ptr<SState> m_pState;
			IStorage *m_pStorage;

		protected:
			void Run() override
			{
				SOperation Operation;
				while(m_pState->m_Operations.TakeNext(&Operation))
				{
					const bool Profile = std::getenv("AMF_KILL_PROFILE") != nullptr;
					const auto Started = Profile ? time_get_nanoseconds() : std::chrono::nanoseconds{};
					SCompletion Completion;
					Completion.m_Type = Operation.m_Type;
					Completion.m_RunId = Operation.m_RunId;
					if(Operation.m_Type == EOperation::APPEND)
					{
						Completion.m_Succeeded = CPersistence::AppendHistoryRunAtomic(m_pStorage, Operation.m_Snapshot, &Completion.m_vEntries);
						if(Completion.m_Succeeded && !CPersistence::RemovePendingHistoryRun(m_pStorage, Operation.m_RunId))
							log_warn("amf-impact", "saved finalized run %llu but could not remove its recovery outbox file",
								static_cast<unsigned long long>(Operation.m_RunId));
					}
					else
					{
						Completion.m_Succeeded = CPersistence::LoadOrBuildHistoryIndex(m_pStorage, &Completion.m_vEntries);
						if(Completion.m_Succeeded)
						{
							const bool Exists = std::any_of(Completion.m_vEntries.begin(), Completion.m_vEntries.end(), [&Operation](const SRunHistoryIndexEntry &Entry) {
								return Entry.m_Summary.m_RunId == Operation.m_RunId;
							});
							if(Exists)
								Completion.m_Succeeded = CPersistence::DeleteHistoryRunAtomic(m_pStorage, Operation.m_RunId, &Completion.m_vEntries);
						}
						if(Completion.m_Succeeded &&
							(!CPersistence::RemovePendingHistoryRun(m_pStorage, Operation.m_RunId) ||
								!CPersistence::RemovePendingHistoryDelete(m_pStorage, Operation.m_RunId)))
							log_warn("amf-impact", "completed history deletion %llu but could not remove all recovery outbox files",
								static_cast<unsigned long long>(Operation.m_RunId));
					}
					if(!Completion.m_Succeeded)
						log_warn("amf-impact", "background history %s failed for run %llu; its recovery outbox was retained",
							Operation.m_Type == EOperation::APPEND ? "append" : "delete", static_cast<unsigned long long>(Operation.m_RunId));
					if(Profile)
					{
						uint64_t SourceBytes = 0;
						IOHANDLE Source = m_pStorage->OpenFile("amf_impact/history.json", IOFLAG_READ, IStorage::TYPE_SAVE);
						if(Source)
						{
							const int64_t Length = io_length(Source);
						if(Length > 0)
							SourceBytes = static_cast<uint64_t>(Length);
						io_close(Source);
						}
						log_info("amf-impact-profile", "scope=history-worker operation=%s run_id=%llu success=%d source_bytes=%llu duration_ms=%.3f",
							Operation.m_Type == EOperation::APPEND ? "append" : "delete", static_cast<unsigned long long>(Operation.m_RunId),
							Completion.m_Succeeded ? 1 : 0, static_cast<unsigned long long>(SourceBytes),
							std::chrono::duration<double, std::milli>(time_get_nanoseconds() - Started).count());
					}
					m_pState->Publish(std::move(Completion));
				}
			}

		public:
			CDrainJob(std::shared_ptr<SState> pState, IStorage *pStorage) :
				m_pState(std::move(pState)),
				m_pStorage(pStorage)
			{
			}
		};

		IEngine *m_pEngine;
		IStorage *m_pStorage;
		std::shared_ptr<SState> m_pState = std::make_shared<SState>();

		void Enqueue(SOperation Operation)
		{
			if(m_pState->m_Operations.Enqueue(std::move(Operation)))
				m_pEngine->AddJob(std::make_shared<CDrainJob>(m_pState, m_pStorage));
		}

	public:
		CHistoryPersistenceQueue(IEngine *pEngine, IStorage *pStorage) :
			m_pEngine(pEngine),
			m_pStorage(pStorage)
		{
		}

		void Append(SRunSnapshot SnapshotData)
		{
			SOperation Operation;
			Operation.m_Type = EOperation::APPEND;
			Operation.m_RunId = SnapshotData.m_RunId;
			Operation.m_Snapshot = std::move(SnapshotData);
			Enqueue(std::move(Operation));
		}

		void Delete(uint64_t RunId)
		{
			SOperation Operation;
			Operation.m_Type = EOperation::DELETE;
			Operation.m_RunId = RunId;
			Enqueue(std::move(Operation));
		}

		bool TryTakeCompletion(SCompletion *pCompletion)
		{
			return m_pState->TryTakeCompletion(pCompletion);
		}
	};

	static constexpr const char *KOG_MAP_METADATA_FILE = "amf_impact/kog_map_metadata.json";
	static constexpr const char *KOG_MAP_METADATA_TEMP_FILE = "amf_impact/kog_map_metadata.json.tmp";
	static constexpr const char *KOG_MAP_METADATA_BACKUP_FILE = "amf_impact/kog_map_metadata.json.bak";
	static constexpr int MAPINFO_REQUEST_TIMEOUT_SECONDS = 4;
	static constexpr int MAPINFO_RETRY_DELAY_SECONDS = 5;
	static constexpr size_t MAX_KOG_MAP_METADATA_CACHE_ENTRIES = 512;

	static void AttachForensicEventIds(SImpactPhase2Output &Output)
	{
		for(SImpactForensicEvent &Forensic : Output.m_vForensic)
		{
			if(Forensic.m_EventId != 0)
				continue;
			for(const SImpactPhase2Debug &Debug : Output.m_vDebug)
			{
				if(Debug.m_EventId == 0 || Debug.m_Target != Forensic.m_Target)
					continue;
				const bool FallMatch = Forensic.m_Type == EImpactForensicType::FALL_CONFIRMED &&
					Debug.m_DebugLabel == "FALL_CONFIRM" && Forensic.m_FallEpisodeId != 0 &&
					Forensic.m_FallEpisodeId == Debug.m_EpisodeId;
				const bool SaveMatch = (Forensic.m_Type == EImpactForensicType::SAVE_CONFIRMED ||
					Forensic.m_Type == EImpactForensicType::CLUTCH_CONFIRMED) &&
					Debug.m_DebugLabel == "SAVE_CONFIRMED" && Forensic.m_SaveCandidateId != 0 &&
					Forensic.m_SaveCandidateId == Debug.m_EpisodeId && Forensic.m_Actor == Debug.m_PotentialSaver;
				if(FallMatch || SaveMatch)
				{
					Forensic.m_EventId = Debug.m_EventId;
					break;
				}
			}
		}
	}

	static bool IsKogCommunity(const char *pCommunityId)
	{
		return pCommunityId != nullptr && str_comp_nocase(pCommunityId, "kog") == 0;
	}

	static const SRawAuthoritativeCharacterObservation &RawCurrentObservation(const CGameClient *pGameClient, int ClientId)
	{
		return pGameClient->m_RawAuthoritativeSnapshotAdapter.Current()[ClientId];
	}

	static const SRawAuthoritativeCharacterObservation &RawPreviousObservation(const CGameClient *pGameClient, int ClientId)
	{
		return pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[ClientId];
	}

	struct SKogVoteRatingLookup
	{
		int m_OptionsTotal = 0;
		int m_ExactNameMatches = 0;
		bool m_Accepted = false;
		int m_Rating = -1;
		std::string m_RawOption;
		std::string m_Reason = "NO_EXACT_MAP_MATCH";
	};

	static std::string TrimKogVoteField(const std::string &Value)
	{
		size_t Begin = 0;
		while(Begin < Value.size() && std::isspace(static_cast<unsigned char>(Value[Begin])))
			++Begin;
		size_t End = Value.size();
		while(End > Begin && std::isspace(static_cast<unsigned char>(Value[End - 1])))
			--End;
		return Value.substr(Begin, End - Begin);
	}

	static bool KogVoteFirstFieldMatchesMap(const char *pOption, const char *pMapName)
	{
		if(pOption == nullptr || pMapName == nullptr || pOption[0] == '\0' || pMapName[0] == '\0')
			return false;
		const std::string Option(pOption);
		const size_t Separator = Option.find('|');
		return Separator != std::string::npos && TrimKogVoteField(Option.substr(0, Separator)) == pMapName;
	}

	static SKogVoteRatingLookup LookupKogVoteListRating(const CVoting &Voting, const char *pMapName)
	{
		SKogVoteRatingLookup Lookup;
		for(const CVoteOptionClient *pOption = Voting.FirstOption(); pOption != nullptr; pOption = pOption->m_pNext)
		{
			++Lookup.m_OptionsTotal;
			int Rating = -1;
			const char *pReason = nullptr;
			const bool Parsed = ParseKogVoteMapRating(pOption->m_aDescription, pMapName, &Rating, &pReason);
			if(KogVoteFirstFieldMatchesMap(pOption->m_aDescription, pMapName))
			{
				++Lookup.m_ExactNameMatches;
				if(!Parsed && Lookup.m_RawOption.empty())
				{
					Lookup.m_RawOption = pOption->m_aDescription;
					Lookup.m_Reason = pReason != nullptr ? pReason : "REJECTED";
				}
			}
			if(!Parsed)
				continue;
			Lookup.m_Accepted = true;
			Lookup.m_Rating = Rating;
			Lookup.m_RawOption = pOption->m_aDescription;
			Lookup.m_Reason = pReason != nullptr ? pReason : "ACCEPTED";
			return Lookup;
		}
		return Lookup;
	}

	static const json_value *MapMetadataField(const json_value *pObject, const char *pName)
	{
		return pObject != nullptr && pObject->type == json_object ? json_object_get(pObject, pName) : nullptr;
	}

	static bool ReadMapMetadataString(const json_value *pObject, const char *pName, std::string *pValue)
	{
		const json_value *pField = MapMetadataField(pObject, pName);
		if(pField == nullptr || pField->type != json_string || pValue == nullptr)
			return false;
		const char *pString = json_string_get(pField);
		if(pString == nullptr)
			return false;
		*pValue = pString;
		return true;
	}

	static bool WriteMapMetadataCacheAtomic(IStorage *pStorage, const std::string &Data)
	{
		if(pStorage == nullptr || !pStorage->CreateFolder("amf_impact", IStorage::TYPE_SAVE))
			return false;
		IOHANDLE File = pStorage->OpenFile(KOG_MAP_METADATA_TEMP_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
		if(!File)
			return false;
		const bool Written = io_write(File, Data.data(), static_cast<unsigned>(Data.size())) == Data.size();
		const bool Synced = Written && io_sync(File) == 0 && io_error(File) == 0;
		const bool Closed = io_close(File) == 0;
		if(!Written || !Synced || !Closed)
		{
			pStorage->RemoveFile(KOG_MAP_METADATA_TEMP_FILE, IStorage::TYPE_SAVE);
			return false;
		}

		const bool HadTarget = pStorage->FileExists(KOG_MAP_METADATA_FILE, IStorage::TYPE_SAVE);
		if(HadTarget)
		{
			pStorage->RemoveFile(KOG_MAP_METADATA_BACKUP_FILE, IStorage::TYPE_SAVE);
			if(!pStorage->RenameFile(KOG_MAP_METADATA_FILE, KOG_MAP_METADATA_BACKUP_FILE, IStorage::TYPE_SAVE))
			{
				pStorage->RemoveFile(KOG_MAP_METADATA_TEMP_FILE, IStorage::TYPE_SAVE);
				return false;
			}
		}
		if(!pStorage->RenameFile(KOG_MAP_METADATA_TEMP_FILE, KOG_MAP_METADATA_FILE, IStorage::TYPE_SAVE))
		{
			if(HadTarget)
				pStorage->RenameFile(KOG_MAP_METADATA_BACKUP_FILE, KOG_MAP_METADATA_FILE, IStorage::TYPE_SAVE);
			pStorage->RemoveFile(KOG_MAP_METADATA_TEMP_FILE, IStorage::TYPE_SAVE);
			return false;
		}
		return true;
	}
	static bool IsValidImpactTeam(int TeamId)
	{
		return CImpactSystem::IsValidRunTeamId(TeamId);
	}

	static bool IsSoloMap(const CGameClient *pGameClient)
	{
		// These are existing authoritative game/map settings. Do not infer the
		// map category from its name. Older servers that provide neither setting
		// remain an unknown category and are handled by the existing gates.
		return g_Config.m_SvSoloServer != 0 ||
			(g_Config.m_SvTeam == SV_TEAM_FORCED_SOLO && pGameClient->m_GameInfo.m_DDRaceTeam);
	}

	static const char *ImpactPhase2DebugStageName(EImpactPhase2DebugStage Stage)
	{
		switch(Stage)
		{
		case EImpactPhase2DebugStage::CANDIDATE: return "candidate";
		case EImpactPhase2DebugStage::CONFIRMED: return "confirmed";
		case EImpactPhase2DebugStage::CANCELLED: return "cancelled";
		}
		return "unknown";
	}

	static const char *ImpactRawFreezeStateName(int State)
	{
		switch(State)
		{
		case 0: return "UNKNOWN";
		case 1: return "UNFROZEN";
		case 2: return "FROZEN";
		default: return "INITIAL";
		}
	}

	static const char *Phase2DebugEventTypeName(const SImpactPhase2Debug &Debug)
	{
		// The public event enum is shared by the legacy pending-episode container,
		// so a FALL_CONFIRMED value can still be present on a diagnostic record that
		// is only a candidate or an observation. Prefer the lifecycle label whenever
		// it carries a more precise meaning; diagnostics must not call an active
		// problem episode a confirmed event.
		if(Debug.m_DebugLabel == "SAVE_INTERACTION")
			return "SAVE_INTERACTION";
		if(Debug.m_DebugLabel == "SAVE_REJECTED" || Debug.m_DebugLabel == "SAVE_REJECTED_REFREEZE")
			return Debug.m_DebugLabel.c_str();
		if(Debug.m_DebugLabel == "SAVE_RESTORE")
			return "SAVE_RESTORE";
		if(Debug.m_DebugLabel == "SAVE_PENDING")
			return "SAVE_PENDING";
		if(Debug.m_DebugLabel == "SAVE_CONFIRMED")
			return "SAVE_CONFIRMED";
		if(Debug.m_DebugLabel == "PROBLEM_EPISODE")
			return "PROBLEM_EPISODE";
		if(Debug.m_DebugLabel == "FALL_TRACE")
			return "PROBLEM_EPISODE";
		if(Debug.m_DebugLabel == "FALL_NOT_EMITTED" ||
			(Debug.m_DebugLabel == "FALL_CLEANUP" && !Debug.m_FallAlreadyConfirmed))
			return "FALL_NO_FALL";
		if(Debug.m_DebugLabel == "FALL_EPISODE_CLOSED")
			return Debug.m_FallAlreadyConfirmed ? "FALL_CONFIRMED" : "FALL_NO_FALL";
		if(Debug.m_DebugLabel == "FALL_CONFIRM" || Debug.m_DebugLabel == "FALL_DUPLICATE_SUPPRESSED" ||
			(Debug.m_DebugLabel == "FALL_CLEANUP" && Debug.m_FallAlreadyConfirmed))
			return "FALL_CONFIRMED";
		return ImpactEventTypeName(Debug.m_EventType);
	}

	static std::string Phase2ContributorList(const std::vector<SParticipantId> &vContributors)
	{
		std::string Result;
		for(const SParticipantId &Contributor : vContributors)
		{
			if(!Result.empty())
				Result += ',';
			Result += std::to_string(Contributor.m_ClientId);
			Result += ':';
			Result += std::to_string(Contributor.m_SlotGeneration);
		}
		return Result.empty() ? "-" : Result;
	}

	static bool IsAledResearchRelevantLabel(const std::string &Label)
	{
		return Label == "PROBLEM_EPISODE" || Label == "FALL_TRACE" || Label == "SAVE_INTERACTION" ||
			Label == "SAVE_RESTORE" || Label == "SAVE_PENDING" || Label == "SAVE_CONFIRMED" ||
			Label == "SAVE_REJECTED" || Label == "SAVE_REJECTED_REFREEZE";
	}

	static bool IsAledResearchFreezeTile(int Tile)
	{
		return Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_LFREEZE;
	}

	static const char *AledGeometryProbeAxisName(int Axis)
	{
		return Axis == 1 ? "HORIZONTAL" : Axis == 2 ? "VERTICAL" : Axis == 3 ? "MIXED" : "UNKNOWN";
	}

	static const char *AledGeometryProbeSideName(int Side)
	{
		return Side == 1 ? "NEGATIVE" : Side == 2 ? "POSITIVE" : Side == 3 ? "ON_BARRIER" : "UNKNOWN";
	}

	static const char *AledGeometryV2TopologyName(CImpactSystem::EAledGeometryV2Topology Topology)
	{
		switch(Topology)
		{
		case CImpactSystem::EAledGeometryV2Topology::VERTICAL: return "VERTICAL";
		case CImpactSystem::EAledGeometryV2Topology::HORIZONTAL: return "HORIZONTAL";
		case CImpactSystem::EAledGeometryV2Topology::DIAGONAL: return "DIAGONAL";
		case CImpactSystem::EAledGeometryV2Topology::AMBIGUOUS: return "AMBIGUOUS";
		default: return "UNKNOWN";
		}
	}

	static const char *AledGeometryV2StatusName(CImpactSystem::EAledGeometryV2Status Status)
	{
		switch(Status)
		{
		case CImpactSystem::EAledGeometryV2Status::VALID: return "VALID";
		case CImpactSystem::EAledGeometryV2Status::AMBIGUOUS: return "AMBIGUOUS";
		case CImpactSystem::EAledGeometryV2Status::INSUFFICIENT_EVIDENCE: return "INSUFFICIENT_EVIDENCE";
		default: return "SKIPPED";
		}
	}

	static const char *AledGeometryV2DiagonalOrientationName(int Orientation)
	{
		return Orientation == 1 ? "NW_SE" : Orientation == 2 ? "NE_SW" : "UNKNOWN";
	}

	static bool IsAledResearchRawPositionUsable(const SRawAuthoritativeCharacterObservation &Raw, bool Previous)
	{
		return Raw.m_Valid && (Previous ? Raw.m_FromRawPreviousSnapshot : Raw.m_FromRawCurrentSnapshot) && Raw.m_Present &&
			Raw.m_Alive && Raw.m_SnapshotServerTick >= 0 && Raw.m_ObjectTick >= 0;
	}

	static bool IsAledResearchRawFrozenAtSample(const SRawAuthoritativeCharacterObservation &Raw)
	{
		if(!Raw.m_HasExtendedData || Raw.m_SnapshotServerTick < 0)
			return false;
		const bool DeepFrozen = Raw.m_ExtendedData.m_FreezeEnd == -1;
		const bool LiveFrozen = (Raw.m_ExtendedData.m_Flags & CHARACTERFLAG_MOVEMENTS_DISABLED) != 0;
		const bool OrdinaryFrozen = Raw.m_ExtendedData.m_FreezeEnd > Raw.m_SnapshotServerTick && Raw.m_ExtendedData.m_FreezeEnd > 0;
		return DeepFrozen || LiveFrozen || OrdinaryFrozen;
	}

	static bool IsAledResearchPositionValid(const vec2 &Position)
	{
		return CImpactSystem::IsAledResearchPositionFinite(Position.x, Position.y);
	}

	static const char *AledResearchPhysicalSampleSourceName(const CImpactSystem::SAledResearchPhysicalSample &Sample)
	{
		return Sample.m_NativeSnapshotReckoned ? "DDNET_SNAPSHOT_RECKONED" : "RAW_AUTHORITATIVE_EXACT";
	}

	static bool IsAledResearchGeometryPositionSourceUsable(const std::string &Source)
	{
		return Source == "DDNET_SNAPSHOT_RECKONED" || Source == "RAW_AUTHORITATIVE_EXACT" || Source == "RAW_AUTHORITATIVE";
	}

	static const char *Phase2FallDecisionResult(const SImpactPhase2Debug &Debug)
	{
		if(Debug.m_DebugLabel == "FALL_CONFIRM" || Debug.m_FallAlreadyConfirmed)
			return "CONFIRMED";
		if(Debug.m_DebugLabel == "FALL_NOT_EMITTED" || Debug.m_FallSuppressed ||
			(Debug.m_DebugLabel == "FALL_CLEANUP" && !Debug.m_ConfirmedFall))
			return "NO_FALL";
		return "ACTIVE";
	}

	static const char *Phase2FallDecisionBasis(const SImpactPhase2Debug &Debug)
	{
		if(Debug.m_TeammateCause || Debug.m_ExternalCauseEvidence)
			return "PRE_FALL_TEAMMATE_CAUSE";
		if(Debug.m_Reset)
			return "RESET";
		// A closed episode carries its concrete reason even when the compatibility
		// physical-outcome field is intentionally UNKNOWN. Do not infer ALREADY_SAFE
		// from a blanket closure assignment: only the explicit positive reason may
		// describe the no-Fall result.
		if(Debug.m_Reason == "NO_FALL_SELF_SAFE")
			return "ALREADY_SAFE";
		if(Debug.m_Reason == "NO_FALL_SELF_RECOVERY")
			return "SELF_RECOVERY";
		// HARMFUL is retained on the normalized frame for compatibility/debug
		// readers, but the raw Fall resolver emits only after the complete physical
		// problem predicate has passed. Do not present that metadata as a separate
		// Fall producer in the live trace.
		if(Debug.m_DebugLabel == "FALL_CONFIRM" &&
			(Debug.m_Reason.find("no autonomous recovery") != std::string::npos ||
				Debug.m_Reason.find("frozen problem") != std::string::npos))
			return "FALL";
		// A compatibility HARMFUL label is not a raw Fall producer. If the
		// complete physical problem predicate confirmed a Fall, the branch above
		// already reports FALL; otherwise keep this diagnostic from inventing a
		// direct-harm basis that the raw resolver never used.
		if(Debug.m_PhysicalOutcome == EImpactPhysicalOutcome::SAFE || Debug.m_AutonomousRecoveryPossible)
		{
			if(Debug.m_Reason.find("recovered") != std::string::npos || Debug.m_Reason.find("unfreeze") != std::string::npos)
				return "SELF_RECOVERY";
			return "ALREADY_SAFE";
		}
		return Debug.m_DebugLabel == "PROBLEM_EPISODE" ? "ACTIVE_PROBLEM" : "UNCLASSIFIED";
	}

	static const char *Phase2SaveDecisionResult(const SImpactPhase2Debug &Debug)
	{
		if(Debug.m_DebugLabel == "SAVE_CONFIRMED" && Debug.m_Stage == EImpactPhase2DebugStage::CONFIRMED)
			return "CONFIRMED";
		if(Debug.m_DebugLabel == "SAVE_REJECTED" || Debug.m_DebugLabel == "SAVE_REJECTED_REFREEZE")
			return "REJECTED";
		if(Debug.m_DebugLabel == "SAVE_RESTORE" || Debug.m_DebugLabel == "SAVE_PENDING")
			return "PENDING";
		return "ACTIVE";
	}

	static bool IsSafeImpactPosition(const CGameClient *pGameClient, const vec2 &Pos)
	{
		return pGameClient != nullptr && IsSafeImpactMapPosition(pGameClient->Collision(), Pos);
	}

	static bool IsDeathImpactPosition(const CGameClient *pGameClient, const vec2 &Pos)
	{
		const float HalfSize = CCharacterCore::PhysicalSize() * 0.5f;
		const CCollision *pCollision = pGameClient->Collision();
		const vec2 aSamplePoints[] = {
			Pos,
			Pos + vec2(-HalfSize, -HalfSize),
			Pos + vec2(HalfSize, -HalfSize),
			Pos + vec2(-HalfSize, HalfSize),
			Pos + vec2(HalfSize, HalfSize),
		};
		for(const vec2 &SamplePos : aSamplePoints)
		{
			const int X = round_to_int(SamplePos.x);
			const int Y = round_to_int(SamplePos.y);
			if(pCollision->GetTile(X, Y) == TILE_DEATH || pCollision->GetFrontTile(X, Y) == TILE_DEATH)
				return true;
		}
		return false;
	}

	static bool HasStableDynamicTeeSupport(const CGameClient *pGameClient, int TargetId, int TeamId, int64_t ServerTick)
	{
		if(pGameClient == nullptr || TargetId < 0 || TargetId >= MAX_CLIENTS ||
			!IsValidImpactTeam(TeamId) || pGameClient->m_Teams.Team(TargetId) != TeamId)
			return false;

		const auto &TargetCharacter = pGameClient->m_Snap.m_aCharacters[TargetId];
		const auto &TargetRawCurrent = RawCurrentObservation(pGameClient, TargetId);
		const auto &TargetRawPrevious = RawPreviousObservation(pGameClient, TargetId);
		if(!TargetRawCurrent.m_FromRawCurrentSnapshot || !TargetRawPrevious.m_FromRawPreviousSnapshot ||
			!TargetRawCurrent.m_HasExtendedData || !TargetRawPrevious.m_HasExtendedData)
			return false;

		// Dynamic support is only an ordinary-freeze outcome. A finite, still-active
		// timer and an unchanged freeze start prove that the timer is running rather
		// than being refreshed by a freeze tile. The comparison uses the authoritative
		// DDNet end tick, not a new gameplay timeout.
		const CNetObj_DDNetCharacter &TargetExtended = TargetRawCurrent.m_ExtendedData;
		const CNetObj_DDNetCharacter &PreviousTargetExtended = TargetRawPrevious.m_ExtendedData;
		if(TargetExtended.m_FreezeEnd <= ServerTick || TargetExtended.m_FreezeEnd <= 0 ||
			PreviousTargetExtended.m_FreezeEnd <= 0 || TargetExtended.m_FreezeEnd > PreviousTargetExtended.m_FreezeEnd ||
			TargetExtended.m_FreezeStart < 0 || PreviousTargetExtended.m_FreezeStart != TargetExtended.m_FreezeStart)
			return false;

		// These are the same collision enablement sources used by the live character
		// core. The map's current tuning is the authoritative player-collision rule;
		// solo/collision-disabled/team barriers are applied per character.
		const bool PlayerCollision = pGameClient->m_GameWorld.GetTuning(0)->m_PlayerCollision != 0;
		if(!PlayerCollision)
			return false;

		const CGameClient::CClientData &TargetData = pGameClient->m_aClients[TargetId];
		const vec2 TargetPos(TargetRawCurrent.m_Character.m_X, TargetRawCurrent.m_Character.m_Y);
		const vec2 PreviousTargetPos(TargetCharacter.m_Prev.m_X, TargetCharacter.m_Prev.m_Y);
		const float PhysicalSize = CCharacterCore::PhysicalSize();
		for(int OtherId = 0; OtherId < MAX_CLIENTS; ++OtherId)
		{
			if(OtherId == TargetId || pGameClient->m_Teams.Team(OtherId) != TeamId)
				continue;
			const auto &OtherCharacter = pGameClient->m_Snap.m_aCharacters[OtherId];
			const auto &OtherRawCurrent = RawCurrentObservation(pGameClient, OtherId);
			const auto &OtherRawPrevious = RawPreviousObservation(pGameClient, OtherId);
			if(!OtherRawCurrent.m_FromRawCurrentSnapshot || !OtherRawPrevious.m_FromRawPreviousSnapshot)
				continue;

			const CGameClient::CClientData &OtherData = pGameClient->m_aClients[OtherId];
			const bool SuperCollision = TargetData.m_Super || OtherData.m_Super;
			if((!SuperCollision && !pGameClient->m_Teams.CanCollide(TargetId, OtherId)) ||
				(!SuperCollision && (TargetData.m_Solo || OtherData.m_Solo || TargetData.m_CollisionDisabled || OtherData.m_CollisionDisabled)))
				continue;

			const vec2 OtherPos(OtherRawCurrent.m_Character.m_X, OtherRawCurrent.m_Character.m_Y);
			const vec2 PreviousOtherPos(OtherCharacter.m_Prev.m_X, OtherCharacter.m_Prev.m_Y);
			// CCharacterCore::Move stops a character at D < PhysicalSize(). Requiring
			// that exact contact in both authoritative snapshots excludes a Tee that is
			// merely nearby or crosses the target for one snapshot.
			if(distance(TargetPos, OtherPos) >= PhysicalSize || distance(PreviousTargetPos, PreviousOtherPos) >= PhysicalSize)
				continue;

			const vec2 CurrentRelativePosition = TargetPos - OtherPos;
			const vec2 PreviousRelativePosition = PreviousTargetPos - PreviousOtherPos;
			const vec2 RelativeMovement = CurrentRelativePosition - PreviousRelativePosition;
			const vec2 RelativeVelocity(
				TargetRawCurrent.m_Character.m_VelX - OtherRawCurrent.m_Character.m_VelX,
				TargetRawCurrent.m_Character.m_VelY - OtherRawCurrent.m_Character.m_VelY);
			// Stable relative position is the observed support/stationary state. If
			// quantized positions remain at contact while velocities differ, require the
			// velocity to be non-closing instead of treating a pass-by as support.
			const bool RelativePositionStable = RelativeMovement == vec2(0, 0);
			const bool RelativeVelocityStable = RelativeVelocity == vec2(0, 0);
			const bool RelativeVelocityNonClosing = dot(CurrentRelativePosition, RelativeVelocity) >= 0.0f;
			if(RelativePositionStable && (RelativeVelocityStable || RelativeVelocityNonClosing))
				return true;
		}
		return false;
	}

	static bool HasImpactTileAtPosition(const CGameClient *pGameClient, const vec2 &Pos, int Tile)
	{
		return pGameClient != nullptr && HasImpactMapTileAtPosition(pGameClient->Collision(), Pos, Tile);
	}

	static bool HasImpactCenterTileAtPosition(const CGameClient *pGameClient, const vec2 &Pos, int Tile)
	{
		const CCollision *pCollision = pGameClient->Collision();
		const int MapIndex = pCollision->GetPureMapIndex(Pos);
		return pCollision->GetTileIndex(MapIndex) == Tile || pCollision->GetFrontTileIndex(MapIndex) == Tile;
	}

	struct SImpactTeleOutputClassification
	{
		bool m_Safe = false;
		bool m_Harmful = false;
		bool m_ClearsDeepFreeze = false;
	};

	static SImpactTeleOutputClassification ClassifyPositionalTeleOutput(const CGameClient *pGameClient, const vec2 &Pos, bool DeepFrozen)
	{
		SImpactTeleOutputClassification Classification;
		Classification.m_Harmful = IsDeathImpactPosition(pGameClient, Pos);
		if(Classification.m_Harmful)
			return Classification;

		Classification.m_ClearsDeepFreeze = HasImpactCenterTileAtPosition(pGameClient, Pos, TILE_DUNFREEZE);
		if(DeepFrozen)
		{
			// An ordinary platform or ordinary UNFREEZE tile cannot clear a deep
			// freeze. DUNFREEZE is the authoritative map mechanic that can do so.
			Classification.m_Safe = Classification.m_ClearsDeepFreeze;
			return Classification;
		}

		// A direct UNFREEZE/DUNFREEZE output is safe even before the next
		// authoritative character snapshot reports the cleared freeze bit. A
		// stable non-freeze platform is also safe for an ordinary frozen target.
		Classification.m_Safe = HasImpactCenterTileAtPosition(pGameClient, Pos, TILE_UNFREEZE) ||
			Classification.m_ClearsDeepFreeze || IsSafeImpactPosition(pGameClient, Pos);
		return Classification;
	}

	struct SImpactPositionalTeleIn
	{
		EImpactPositionalTeleportType m_Type = EImpactPositionalTeleportType::NONE;
		int m_Number = 0;
		bool m_Ambiguous = false;
	};

	static bool FindPositionalTeleIn(const CGameClient *pGameClient, const vec2 &PreviousPos, const vec2 &CurrentPos, SImpactPositionalTeleIn *pResult)
	{
		if(pResult == nullptr)
			return false;
		const CCollision *pCollision = pGameClient->Collision();
		SImpactPositionalTeleIn Found;
		const bool NormalCharacterTeleportEnabled = !g_Config.m_SvOldTeleportHook && !g_Config.m_SvOldTeleportWeapons;
		auto ConsiderMapIndex = [&](int MapIndex) {
			if(MapIndex < 0)
				return;
			int Number = NormalCharacterTeleportEnabled ? pCollision->IsTeleport(MapIndex) : 0;
			EImpactPositionalTeleportType Type = Number > 0 ? EImpactPositionalTeleportType::NORMAL : EImpactPositionalTeleportType::NONE;
			if(Number <= 0)
			{
				Number = pCollision->IsEvilTeleport(MapIndex);
				if(Number > 0)
					Type = EImpactPositionalTeleportType::EVIL;
			}
			if(Number <= 0)
				return;
			if(Found.m_Number == 0)
			{
				Found.m_Number = Number;
				Found.m_Type = Type;
			}
			else if(Found.m_Number != Number || Found.m_Type != Type)
				Found.m_Ambiguous = true;
		};

		// GetMapIndices follows the same local movement segment used by the
		// collision code, so a tele-in crossed between snapshots is not lost just
		// because the previous snapshot was one tile before the entry.
		for(const int MapIndex : pCollision->GetMapIndices(PreviousPos, CurrentPos))
			ConsiderMapIndex(MapIndex);
		// Include stationary/empty-map-index endpoint cases as well. These are
		// exact map lookups, not a coordinate-distance heuristic.
		ConsiderMapIndex(pCollision->GetPureMapIndex(PreviousPos));
		ConsiderMapIndex(pCollision->GetPureMapIndex(CurrentPos));
		if(Found.m_Ambiguous || Found.m_Number <= 0)
			return false;
		*pResult = Found;
		return true;
	}

	static bool HasImpactSlotObservation(const CGameClient *pGameClient, int ClientId)
	{
		if(ClientId < 0 || ClientId >= MAX_CLIENTS)
			return false;
		const auto &RawCurrent = RawCurrentObservation(pGameClient, ClientId);
		const auto &RawPrevious = RawPreviousObservation(pGameClient, ClientId);
		// PlayerInfo and Character are independent parts of a snapshot. Either
		// one is enough to keep the slot/generation observable for Impact. In
		// particular, a current character must not be discarded merely because a
		// sparse snapshot omitted PlayerInfo or the previous character object.
		return CImpactSystem::IsParticipantSlotObserved(
			pGameClient->m_Snap.m_apPlayerInfos[ClientId] != nullptr,
			RawCurrent.m_FromRawCurrentSnapshot,
			RawPrevious.m_FromRawPreviousSnapshot,
			pGameClient->m_aClients[ClientId].m_SpecCharPresent);
	}

	static bool IsImpactSpectator(const CGameClient *pGameClient, int ClientId)
	{
		if(ClientId < 0 || ClientId >= MAX_CLIENTS)
			return false;
		const CNetObj_PlayerInfo *pInfo = pGameClient->m_Snap.m_apPlayerInfos[ClientId];
		const bool PlayerInfoSpectator = pInfo != nullptr && pInfo->m_Team == TEAM_SPECTATORS;
		const bool CachedSpectator = pGameClient->m_aClients[ClientId].m_Team == TEAM_SPECTATORS;
		const bool CurrentTeeKnown = RawCurrentObservation(pGameClient, ClientId).m_FromRawCurrentSnapshot ||
			pGameClient->m_aClients[ClientId].m_SpecCharPresent;
		return CImpactSystem::IsImpactSpectatorObservation(pInfo != nullptr, PlayerInfoSpectator,
			CurrentTeeKnown, CachedSpectator);
	}

	static EImpactRecoveryNeed ClassifyLiveRecoveryNeed(const CGameClient *pGameClient, const SImpactGameplayInput &Input)
	{
		return CImpactSystem::ClassifyRecoveryNeedFromAuthoritativeState(Input,
			Input.m_SafeCollisionPositionKnown && Input.m_SafeCollisionPosition);
	}

	static std::vector<SImpactGameplayFrame> BuildGameplayFrames(const CGameClient *pGameClient, const CImpactRun &Run, const std::array<uint32_t, MAX_CLIENTS> &aSlotGeneration, int64_t ServerTick)
	{
		std::vector<SImpactGameplayFrame> vFrames;
		vFrames.reserve(MAX_CLIENTS);
		const int RunTeamId = Run.Context().m_TeamId;
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			if(aSlotGeneration[ClientId] == 0 || !HasImpactSlotObservation(pGameClient, ClientId) ||
				IsImpactSpectator(pGameClient, ClientId) || pGameClient->m_Teams.Team(ClientId) != RunTeamId)
				continue;

			const bool IsDummy = ClientId == pGameClient->m_aLocalIds[1] && ClientId != pGameClient->m_aLocalIds[0];
			const SParticipantId Participant{ClientId, aSlotGeneration[ClientId], IsDummy};
			if(Run.IsParticipantFinalized(Participant))
				continue;
			const auto &Character = pGameClient->m_Snap.m_aCharacters[ClientId];
			const auto &RawCurrent = RawCurrentObservation(pGameClient, ClientId);
			const auto &RawPrevious = RawPreviousObservation(pGameClient, ClientId);
			const auto &ClientData = pGameClient->m_aClients[ClientId];
			const CNetObj_Character &ServerCharacter = RawCurrent.m_Character;
			SImpactGameplayInput Input;
			Input.m_Participant = Participant;
			Input.m_TeamId = RunTeamId;
			Input.m_ServerTick = ServerTick;
			Input.m_Present = true;
			Input.m_Confirmed = true;
			Input.m_CurrentCharacterKnown = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_PreviousCharacterKnown = RawPrevious.m_FromRawPreviousSnapshot;
			Input.m_PhysicallyPausedCharacter = ClientData.m_SpecCharPresent;
			Input.m_PositionKnown = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_VelocityKnown = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_AliveKnown = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_Alive = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_SoloKnown = RawCurrent.m_HasExtendedData && RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_Solo = pGameClient->m_Teams.GetSolo(ClientId);
			Input.m_Eligible = Run.HasParticipant(Input.m_Participant);
			Input.m_Engaged = Run.IsParticipantEngaged(Input.m_Participant);
			Input.m_Finalized = Run.IsParticipantFinalized(Input.m_Participant);
			Input.m_Finished = ClientData.m_FinishTimeSeconds >= 0;
			// DDNetPlayer exposes a score/best-time presentation field, not the
			// current team-finish message. Do not use it as authoritative finish
			// duration; the live finish producer consumes SV_RACEFINISH below.
			Input.m_FinishTimeKnown = false;
			Input.m_FinishTimeMillis = -1;
			// Freeze state is authoritative only while the current snapshot carries
			// the DDNet character extension. Missing extension data is UNKNOWN.
			Input.m_FreezeKnown = RawCurrent.m_HasExtendedData && RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_FreezeEnd = Input.m_FreezeKnown ? ClientData.m_FreezeEnd : 0;
			Input.m_FreezeStart = Input.m_FreezeKnown ? RawCurrent.m_ExtendedData.m_FreezeStart : -1;
			Input.m_DeepFrozen = Input.m_FreezeKnown && ClientData.m_DeepFrozen;
			Input.m_LiveFrozen = Input.m_FreezeKnown && ClientData.m_LiveFrozen;
			Input.m_Frozen = Input.m_FreezeKnown && (Input.m_DeepFrozen || Input.m_LiveFrozen || Input.m_FreezeEnd > ServerTick);
			Input.m_X = ServerCharacter.m_X;
			Input.m_Y = ServerCharacter.m_Y;
			Input.m_VelX = ServerCharacter.m_VelX;
			Input.m_VelY = ServerCharacter.m_VelY;
			Input.m_SupportKnown = Input.m_PositionKnown;
			Input.m_Supported = Input.m_SupportKnown && pGameClient->Collision()->IsOnGround(
				vec2(Input.m_X, Input.m_Y), CCharacterCore::PhysicalSize());
			Input.m_DynamicSupportKnown = Input.m_CurrentCharacterKnown && Input.m_PreviousCharacterKnown &&
				RawCurrent.m_HasExtendedData && RawPrevious.m_HasExtendedData;
			Input.m_DynamicSupport = Input.m_DynamicSupportKnown &&
				HasStableDynamicTeeSupport(pGameClient, ClientId, RunTeamId, ServerTick);
			Input.m_SafeCollisionPositionKnown = Input.m_PositionKnown;
			Input.m_SafeCollisionPosition = Input.m_SafeCollisionPositionKnown && IsSafeImpactPosition(pGameClient, vec2(Input.m_X, Input.m_Y));
			Input.m_OrdinaryFreezeTileKnown = Input.m_PositionKnown;
			Input.m_OrdinaryFreezeTile = Input.m_OrdinaryFreezeTileKnown &&
				HasImpactTileAtPosition(pGameClient, vec2(Input.m_X, Input.m_Y), TILE_FREEZE);
			Input.m_HarmfulOutcomeCandidateKnown = Input.m_PositionKnown;
			Input.m_HarmfulOutcomeCandidate = Input.m_HarmfulOutcomeCandidateKnown && IsDeathImpactPosition(pGameClient, vec2(Input.m_X, Input.m_Y));
			// Resolve only character positional TELEIN/TELEINEVIL. Their numbered
			// outputs are authoritative map data and are intentionally separate from
			// TELEINWEAPON, TELEINHOOK and checkpoint teleports.
			if(Input.m_PreviousCharacterKnown)
			{
				SImpactPositionalTeleIn TeleIn;
				const vec2 PreviousPos(Character.m_Prev.m_X, Character.m_Prev.m_Y);
				const vec2 CurrentPos(Input.m_X, Input.m_Y);
				if(FindPositionalTeleIn(pGameClient, PreviousPos, CurrentPos, &TeleIn))
				{
					Input.m_TeleportType = TeleIn.m_Type;
					Input.m_TeleportNumber = TeleIn.m_Number;
					const std::vector<vec2> &vTeleOuts = pGameClient->Collision()->TeleOuts(TeleIn.m_Number - 1);
					if(!vTeleOuts.empty())
					{
						Input.m_TeleportOutputSetKnown = true;
						bool AllSafe = true;
						bool AllHarmful = true;
						bool AllClearDeepFreeze = true;
						for(const vec2 &TeleOut : vTeleOuts)
						{
							const SImpactTeleOutputClassification Classification = ClassifyPositionalTeleOutput(pGameClient, TeleOut, Input.m_DeepFrozen);
							AllSafe &= Classification.m_Safe;
							AllHarmful &= Classification.m_Harmful;
							AllClearDeepFreeze &= Classification.m_ClearsDeepFreeze;
						}
						Input.m_TeleportOutputSetAllSafe = AllSafe;
						Input.m_TeleportOutputSetAllHarmful = AllHarmful;
						Input.m_TeleportOutputSetClearsDeepFreeze = AllClearDeepFreeze;
						if(vTeleOuts.size() == 1)
						{
							const SImpactTeleOutputClassification Classification = ClassifyPositionalTeleOutput(pGameClient, vTeleOuts.front(), Input.m_DeepFrozen);
							Input.m_TeleportDestinationKnown = true;
							Input.m_TeleportDestinationSafe = Classification.m_Safe;
							Input.m_TeleportDestinationHarmful = Classification.m_Harmful;
							Input.m_TeleportDestinationClearsDeepFreeze = Classification.m_ClearsDeepFreeze;
						}

						// Once the authoritative current position is on one of the output
						// tiles, resolve the actual destination. For duplicate outputs on
						// one tile the physical outcome is identical, so tile identity is
						// sufficient and does not select a random output.
						const int CurrentMapIndex = pGameClient->Collision()->GetPureMapIndex(CurrentPos);
						for(const vec2 &TeleOut : vTeleOuts)
						{
							if(pGameClient->Collision()->GetPureMapIndex(TeleOut) != CurrentMapIndex)
								continue;
							const SImpactTeleOutputClassification Classification = ClassifyPositionalTeleOutput(pGameClient, CurrentPos, Input.m_DeepFrozen);
							Input.m_TeleportDestinationKnown = true;
							Input.m_TeleportDestinationSafe = Classification.m_Safe;
							Input.m_TeleportDestinationHarmful = Classification.m_Harmful;
							Input.m_TeleportDestinationClearsDeepFreeze = Classification.m_ClearsDeepFreeze;
							break;
						}
					}
				}
			}
			Input.m_HookKnown = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_HookedPlayer = ServerCharacter.m_HookedPlayer;
			Input.m_HookState = ServerCharacter.m_HookState;
			Input.m_AttackKnown = RawCurrent.m_FromRawCurrentSnapshot;
			Input.m_AttackTick = ServerCharacter.m_AttackTick;
			Input.m_Weapon = ServerCharacter.m_Weapon;
			if(RawCurrent.m_HasExtendedData)
			{
				Input.m_TargetX = RawCurrent.m_ExtendedData.m_TargetX;
				Input.m_TargetY = RawCurrent.m_ExtendedData.m_TargetY;
			}
			const bool GroundedKnown = Input.m_SupportKnown;
			const bool EndlessJump = RawCurrent.m_HasExtendedData &&
				(RawCurrent.m_ExtendedData.m_Flags & CHARACTERFLAG_ENDLESS_JUMP) != 0;
			Input.m_JumpState = CImpactSystem::ClassifyUsableJumpStateFromAuthoritativeState(
				Input.m_CurrentCharacterKnown,
				Input.m_AliveKnown,
				Input.m_Alive,
				Input.m_FreezeKnown,
				Input.m_Frozen,
				RawCurrent.m_HasExtendedData,
				RawCurrent.m_HasExtendedData ? RawCurrent.m_ExtendedData.m_Jumps : 0,
				ServerCharacter.m_Jumped,
				GroundedKnown,
				Input.m_Supported,
				EndlessJump);
			bool DownwardShot = false;
			Input.m_DownwardShotKnown = CImpactSystem::ClassifySelfDownwardShotFromAuthoritativeState(
				Input.m_CurrentCharacterKnown,
				Input.m_PreviousCharacterKnown,
				Input.m_AttackKnown,
				Input.m_AttackTick,
				Input.m_PreviousCharacterKnown ? Character.m_Prev.m_AttackTick : -1,
				RawCurrent.m_HasExtendedData && Input.m_CurrentCharacterKnown,
				Input.m_TargetY,
				Input.m_Weapon,
				&DownwardShot);
			Input.m_DownwardShot = Input.m_DownwardShotKnown && DownwardShot;
			// DDNet 19.9 does not expose whether a freeze entry was self-initiated
			// or caused by an unobserved world/teammate interaction. Keep this
			// evidence UNKNOWN; the Phase 2 producer must not infer intent.
			Input.m_SelfInitiatedFreezeKnown = false;
			Input.m_SelfInitiatedFreeze = false;
			// CNetEvent_HammerHit contains only a position, not the actor/target
			// pair. Do not turn a generic attack tick into target-specific evidence.
			Input.m_HammerTargetEvidenceKnown = false;
			Input.m_HammerTargetEvidence = false;
			Input.m_RecoveryNeed = ClassifyLiveRecoveryNeed(pGameClient, Input);
			SImpactGameplayFrame Frame = NormalizeGameplayFrame(Input);
			// This is an exact raw-snapshot continuity fact, not an age heuristic:
			// the authoritative snapshot advanced, but the character object's own tick
			// repeated. Freeze lifecycle fields from the current snapshot may therefore
			// be newer than the physical position object used for trajectory predicates.
			Frame.m_AuthoritativePhysicalStateStale = RawPrevious.m_Valid && RawCurrent.m_Valid &&
				RawPrevious.m_FromRawPreviousSnapshot && RawCurrent.m_FromRawCurrentSnapshot &&
				RawPrevious.m_SnapshotServerTick >= 0 && RawCurrent.m_SnapshotServerTick > RawPrevious.m_SnapshotServerTick &&
				RawPrevious.m_ObjectTick >= 0 && RawCurrent.m_ObjectTick >= 0 &&
				RawPrevious.m_ObjectTick == RawCurrent.m_ObjectTick;
			vFrames.push_back(std::move(Frame));
		}
		return vFrames;
	}

	int64_t CImpactSystem::CurrentTick() const
	{
		return Client()->GameTick(g_Config.m_ClDummy);
	}

	const SRunSnapshot *CImpactSystem::HistoryRun(uint64_t RunId)
	{
		if(RunId == 0)
			return nullptr;
		if(std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RunId) != m_vPendingHistoryDeletes.end())
			return nullptr;
		const auto Pending = std::find_if(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [RunId](const SRunSnapshot &SnapshotData) {
			return SnapshotData.m_RunId == RunId;
		});
		if(Pending != m_vPendingHistoryRuns.end())
			return &*Pending;
		if(m_HistoryDetailCacheValid && m_HistoryDetailCacheRunId == RunId)
			return &m_HistoryDetailCache;
		const auto IndexedRun = std::find_if(m_vHistoryIndex.begin(), m_vHistoryIndex.end(), [RunId](const SRunHistoryIndexEntry &Entry) {
			return Entry.m_Summary.m_RunId == RunId;
		});
		if(IndexedRun == m_vHistoryIndex.end())
			return nullptr;
		SRunSnapshot Loaded;
		if(!CPersistence::LoadHistoryRun(Storage(), *IndexedRun, &Loaded))
		{
			log_warn("amf-impact", "could not load a saved run detail from its history index");
			return nullptr;
		}
		m_HistoryDetailCache = std::move(Loaded);
		m_HistoryDetailCacheRunId = RunId;
		m_HistoryDetailCacheValid = true;
		return &m_HistoryDetailCache;
	}

	void CImpactSystem::LoadKogMapMetadataCache()
	{
		m_vKogMapMetadataCache.clear();
		if(Storage() == nullptr)
			return;
		void *pData = nullptr;
		unsigned Length = 0;
		{
			if(!Storage()->ReadFile(KOG_MAP_METADATA_FILE, IStorage::TYPE_SAVE, &pData, &Length) || pData == nullptr)
				return;
		}
		{
			json_value *pRoot = JsonParse(static_cast<const json_char *>(pData), Length);
			if(pRoot != nullptr)
			{
				const json_value *pEntries = MapMetadataField(pRoot, "entries");
				if(pRoot->type == json_object && pEntries != nullptr && pEntries->type == json_array)
				{
					for(int Index = 0; Index < json_array_length(pEntries) && m_vKogMapMetadataCache.size() < MAX_KOG_MAP_METADATA_CACHE_ENTRIES; ++Index)
					{
						const json_value *pEntry = json_array_get(pEntries, Index);
						std::string Map;
						std::string Category;
						if(!ReadMapMetadataString(pEntry, "map", &Map) || !ReadMapMetadataString(pEntry, "category", &Category))
							continue;
						int Stars = -1;
						const json_value *pStars = MapMetadataField(pEntry, "rating");
						if(pStars != nullptr && pStars->type == json_integer)
							Stars = json_int_get(pStars);
						SMapDifficultyMetadata Metadata;
						Metadata.m_Category = Category;
						Metadata.m_Stars = Stars;
						const std::string MapKey = NormalizeKogMapMetadataKey(Map.c_str());
						if(MapKey.empty() || !IsMapDifficultyMetadataUsable(Metadata) || Metadata.m_Stars < -1 || Metadata.m_Stars > MAX_MAP_DIFFICULTY_STARS)
							continue;
						bool Duplicate = false;
						for(const SKogMapMetadataCacheEntry &Cached : m_vKogMapMetadataCache)
							Duplicate |= Cached.m_MapKey == MapKey;
						if(!Duplicate)
							m_vKogMapMetadataCache.push_back({MapKey, std::move(Metadata)});
					}
				}
				json_value_free(pRoot);
			}
		}
		free(pData);
	}

	bool CImpactSystem::SaveKogMapMetadataCache() const
	{
		CJsonStringWriter Writer;
		Writer.BeginObject();
		Writer.WriteAttribute("version");
		Writer.WriteIntValue(1);
		Writer.WriteAttribute("entries");
		Writer.BeginArray();
		for(const SKogMapMetadataCacheEntry &Entry : m_vKogMapMetadataCache)
		{
			Writer.BeginObject();
			Writer.WriteAttribute("map");
			Writer.WriteStrValue(Entry.m_MapKey.c_str());
			Writer.WriteAttribute("category");
			Writer.WriteStrValue(Entry.m_Metadata.m_Category.c_str());
			Writer.WriteAttribute("rating");
			Writer.WriteIntValue(Entry.m_Metadata.m_Stars);
			Writer.EndObject();
		}
		Writer.EndArray();
		Writer.EndObject();
		return WriteMapMetadataCacheAtomic(Storage(), Writer.GetOutputString());
	}

	const SMapDifficultyMetadata *CImpactSystem::FindKogMapMetadata(const char *pMapName) const
	{
		const std::string MapKey = NormalizeKogMapMetadataKey(pMapName);
		if(MapKey.empty())
			return nullptr;
		for(const SKogMapMetadataCacheEntry &Entry : m_vKogMapMetadataCache)
			if(Entry.m_MapKey == MapKey)
				return &Entry.m_Metadata;
		return nullptr;
	}

	void CImpactSystem::StoreKogMapMetadata(const char *pMapName, const SMapDifficultyMetadata &Metadata, bool Authoritative)
	{
		const std::string MapKey = NormalizeKogMapMetadataKey(pMapName);
		if(MapKey.empty() || Metadata.m_Category.empty() || Metadata.m_Category.size() > MAX_CONTEXT_LENGTH ||
			Metadata.m_Stars < -1 || Metadata.m_Stars > MAX_MAP_DIFFICULTY_STARS)
			return;
		for(SKogMapMetadataCacheEntry &Entry : m_vKogMapMetadataCache)
		{
			if(Entry.m_MapKey != MapKey)
				continue;
			SMapDifficultyMetadata Merged;
			if(!MergeKogMapMetadata(Entry.m_Metadata, Metadata, &Merged))
			{
				if(g_Config.m_Debug)
					;
				if(!Authoritative)
					return;
				Entry.m_Metadata = Metadata;
				SaveKogMapMetadataCache();
				return;
			}
			if(Merged.m_Category != Entry.m_Metadata.m_Category || Merged.m_Stars != Entry.m_Metadata.m_Stars)
			{
				Entry.m_Metadata = std::move(Merged);
				SaveKogMapMetadataCache();
			}
			return;
		}
		if(m_vKogMapMetadataCache.size() >= MAX_KOG_MAP_METADATA_CACHE_ENTRIES)
			m_vKogMapMetadataCache.erase(m_vKogMapMetadataCache.begin());
		m_vKogMapMetadataCache.push_back({MapKey, Metadata});
		SaveKogMapMetadataCache();
	}

	void CImpactSystem::ResetMapInfoRequestState()
	{
		m_MapInfoCapturePending = false;
		m_MapInfoRequestAutomatic = false;
		m_MapInfoRequestAttempts = 0;
		m_MapInfoCaptureDeadlineTick = -1;
		m_MapInfoNextRequestTick = -1;
		m_MapInfoRequestExhausted = false;
		m_MapInfoSessionKey.clear();
	}

	void CImpactSystem::PumpMapInfoRequest()
	{
		if(!m_MapInfoCapturePending || m_MapInfoCaptureDeadlineTick < 0 ||
			(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK))
			return;
		const int64_t ServerTick = Client()->GameTick(0);
		if(ServerTick <= m_MapInfoCaptureDeadlineTick)
			return;
		const bool Automatic = m_MapInfoRequestAutomatic;
		m_MapInfoCapturePending = false;
		m_MapInfoRequestAutomatic = false;
		m_MapInfoCaptureDeadlineTick = -1;
		if(!Automatic)
		{
			;
			return;
		}
		if(m_MapInfoRequestAttempts >= MAX_AUTOMATIC_MAPINFO_REQUESTS)
		{
			m_MapInfoRequestExhausted = true;
			m_MapInfoNextRequestTick = -1;
			;
		}
		else
		{
			m_MapInfoNextRequestTick = ServerTick + std::max(1, Client()->GameTickSpeed()) * MAPINFO_RETRY_DELAY_SECONDS;
			;
		}
	}

	void CImpactSystem::MaybeRequestKogMapInfo(const SRunContext &Context, int64_t CurrentServerTick)
	{
		if(!IsKogCommunity(Context.m_CommunityId.c_str()) || Context.m_Map.empty() || Client()->State() != IClient::STATE_ONLINE)
			return;
		SMapDifficultyMetadata CurrentMetadata;
		CurrentMetadata.m_Category = Context.m_MapDifficulty;
		CurrentMetadata.m_Stars = Context.m_MapStars;
		if(IsMapDifficultyMetadataComplete(CurrentMetadata))
		{
			if(m_MapInfoCapturePending && m_MapInfoRequestAutomatic)
			{
				m_MapInfoCapturePending = false;
				m_MapInfoRequestAutomatic = false;
				m_MapInfoCaptureDeadlineTick = -1;
			}
			return;
		}
		if(m_MapInfoRequestExhausted)
		{
			;
			return;
		}
		if(!ShouldRequestKogMapInfo(true, CurrentMetadata, m_MapInfoCapturePending, m_MapInfoRequestAttempts, CurrentServerTick, m_MapInfoNextRequestTick))
			return;
		++m_MapInfoRequestAttempts;
		m_MapInfoCapturePending = true;
		m_MapInfoRequestAutomatic = true;
		m_MapInfoCaptureDeadlineTick = CurrentServerTick + std::max(1, Client()->GameTickSpeed()) * MAPINFO_REQUEST_TIMEOUT_SECONDS;
		m_MapInfoNextRequestTick = -1;
		GameClient()->m_Chat.SendChat(0, "/mapinfo", 0);
		;
	}

	bool CImpactSystem::IsCurrentServerContext() const
	{
		if(!m_ServerContextKnown || !HasLiveServerAddress(Client()->State()))
			return false;
		const CServerInfo &ServerInfo = Client()->ServerInfo();
		char aAddress[NETADDR_MAXSTRSIZE];
		net_addr_str(&Client()->ServerAddress(), aAddress, sizeof(aAddress), true);
		const std::string ServerKey = std::string(aAddress) + "|" + ServerInfo.m_aCommunityId;
		return m_ServerContext.m_ServerKey == ServerKey && m_ServerContext.m_Map == ServerInfo.m_aMap;
	}

	void CImpactSystem::ApplyResolvedMapMetadata(const SMapDifficultyMetadata &Metadata, const char *pSource)
	{
		// Metadata responses can arrive between the authoritative server-info map
		// update and the next snapshot refresh. Rebind the runtime context first so
		// a response for the new map cannot mutate the old map's metadata.
		if(!IsCurrentServerContext())
			RefreshServerContext(nullptr, nullptr);
		if(!IsCurrentServerContext() || !IsMapDifficultyMetadataUsable(Metadata))
			return;
		const std::string PreviousCategory = m_ServerContext.m_MapDifficulty;
		const int PreviousRating = m_ServerContext.m_MapStars;
		if(!Metadata.m_Category.empty())
			m_ServerContext.m_MapDifficulty = Metadata.m_Category;
		if(Metadata.m_Stars >= 0)
			m_ServerContext.m_MapStars = Metadata.m_Stars;
		if(g_Config.m_Debug && (PreviousCategory != m_ServerContext.m_MapDifficulty || PreviousRating != m_ServerContext.m_MapStars))
		{
			;
			;
		}
		std::string PreviousRunCategory;
		const bool RunIdentityMatches = m_HasCurrentRun && m_CurrentRun.Context().m_ServerKey == m_ServerContext.m_ServerKey && m_CurrentRun.Context().m_Map == m_ServerContext.m_Map;
		bool RunMetadataChanged = false;
		if(RunIdentityMatches)
		{
			PreviousRunCategory = m_CurrentRun.Context().m_MapDifficulty;
			RunMetadataChanged = m_CurrentRun.UpdateAuthoritativeMapDifficultyMetadata(Metadata);
		}
		if(RunMetadataChanged && g_Config.m_Debug)
		{
			;
			;
		}
		RefreshImpactEligibility();
	}

	void CImpactSystem::ApplyKogVoteListRating()
	{
		if(!IsCurrentServerContext())
			RefreshServerContext(nullptr, nullptr);
		if(!IsCurrentServerContext() || !IsKogCommunity(m_ServerContext.m_CommunityId.c_str()) || m_ServerContext.m_Map.empty() || m_ServerContext.m_MapStars >= 0)
			return;

		const SKogVoteRatingLookup Lookup = LookupKogVoteListRating(GameClient()->m_Voting, m_ServerContext.m_Map.c_str());
		const char *pLookupStatus = Lookup.m_Accepted ? "ACCEPTED" : (Lookup.m_ExactNameMatches > 0 ? "REJECTED" : "NOT_FOUND");
		;
		if(!Lookup.m_Accepted)
			return;
		const int Rating = Lookup.m_Rating;

		if(const SMapDifficultyMetadata *pCached = FindKogMapMetadata(m_ServerContext.m_Map.c_str()); pCached != nullptr && pCached->m_Stars >= 0)
		{
			if(pCached->m_Stars != Rating && g_Config.m_Debug)
				;
			return;
		}

		SMapDifficultyMetadata Metadata;
		Metadata.m_Category = m_ServerContext.m_MapDifficulty;
		Metadata.m_Stars = Rating;
		if(!Metadata.m_Category.empty())
			StoreKogMapMetadata(m_ServerContext.m_Map.c_str(), Metadata, false);
		m_ServerContext.m_MapStars = Rating;
		if(m_HasCurrentRun && m_CurrentRun.Context().m_ServerKey == m_ServerContext.m_ServerKey && m_CurrentRun.Context().m_Map == m_ServerContext.m_Map)
			m_CurrentRun.UpdateMapDifficultyMetadata(Metadata);

		// A complete vote-list result makes an automatic /mapinfo request
		// unnecessary. A later authoritative /mapinfo response may still replace
		// this rating through ApplyResolvedMapMetadata.
		if(!m_ServerContext.m_MapDifficulty.empty() && m_MapInfoCapturePending && m_MapInfoRequestAutomatic)
		{
			m_MapInfoCapturePending = false;
			m_MapInfoRequestAutomatic = false;
			m_MapInfoCaptureDeadlineTick = -1;
			m_MapInfoNextRequestTick = -1;
		}
		RefreshImpactEligibility();
	}

	void CImpactSystem::RefreshImpactEligibility()
	{
		if(!m_ServerContextKnown)
		{
			m_EngineActive = false;
			return;
		}
		const bool IsKog = IsKogCommunity(m_ServerContext.m_CommunityId.c_str());
		// KoG has a client-visible category provider (passive metadata, cache, or
		// the bounded /mapinfo request). Do not start production Impact on an
		// unknown KoG category: a late SOL response must never turn an already
		// collected run into an invalid Solo-map run. EGO retains its existing
		// community gate when no equivalent category source is available.
		const bool MapEligibilityKnown = !IsKog || !m_ServerContext.m_MapDifficulty.empty();
		SMapDifficultyMetadata ServerCategoryMetadata;
		const bool ServerCategoryIsSolo = IsKog && ParseKogServerCategory(m_ServerContext.m_ServerName.c_str(), &ServerCategoryMetadata) &&
			IsSoloMapCategory(ServerCategoryMetadata.m_Category.c_str());
		// A canonical Solo Gores server label is a safety override for a stale or
		// conflicting cached category. It can only disable Impact; it never
		// invents a non-Solo category or a rating.
		const bool SoloMap = IsSoloMap(GameClient()) || IsSoloMapCategory(m_ServerContext.m_MapDifficulty.c_str()) || ServerCategoryIsSolo;
		m_EngineActive = IsImpactMapEligibilityAllowed(
			IsSupportedCommunity(m_ServerContext.m_CommunityId.c_str()), MapEligibilityKnown, SoloMap);

		// A late authoritative Solo result invalidates only a run belonging to this
		// same server/map. A map/server transition is still finalized by the normal
		// lifecycle in OnNewSnapshot and must not be discarded here.
		if(SoloMap && m_HasCurrentRun && m_CurrentRun.Context().m_ServerKey == m_ServerContext.m_ServerKey &&
			m_CurrentRun.Context().m_Map == m_ServerContext.m_Map)
			DiscardActiveAnalysis();
	}






	void CImpactSystem::OnConsoleInit()
	{
		Console()->Register("amf_impact_delete_run", "i[run-id]", CFGFLAG_CLIENT, ConDeleteRun, this, "Delete an AMF Impact history run");
	}

	void CImpactSystem::ConDeleteRun(IConsole::IResult *pResult, void *pUserData)
	{
		CImpactSystem *pThis = static_cast<CImpactSystem *>(pUserData);
		if(pThis != nullptr && pResult->GetInteger(0) > 0)
			pThis->DeleteHistoryRun(static_cast<uint64_t>(pResult->GetInteger(0)));
	}

#if defined(CONF_DEBUG)
#endif






	void CImpactSystem::LogRawHookActionObservation(const SImpactGameplayFrame &Actor, const SImpactGameplayFrame &Target)
	{
		const int ActorId = Actor.m_Participant.m_ClientId;
		const int TargetId = Target.m_Participant.m_ClientId;
		if(ActorId < 0 || ActorId >= MAX_CLIENTS || TargetId < 0 || TargetId >= MAX_CLIENTS)
			return;
		const SRawAuthoritativeCharacterObservation &ActorPrevious = GameClient()->m_RawAuthoritativeSnapshotAdapter.Previous()[ActorId];
		const SRawAuthoritativeCharacterObservation &ActorCurrent = GameClient()->m_RawAuthoritativeSnapshotAdapter.Current()[ActorId];
		const SRawAuthoritativeCharacterObservation &TargetPrevious = GameClient()->m_RawAuthoritativeSnapshotAdapter.Previous()[TargetId];
		const SRawAuthoritativeCharacterObservation &TargetCurrent = GameClient()->m_RawAuthoritativeSnapshotAdapter.Current()[TargetId];
		const bool StrictlyBeforeObservedAction = TargetPrevious.m_Valid && TargetCurrent.m_Valid &&
			TargetPrevious.m_ObjectTick < TargetCurrent.m_ObjectTick;
		const int64_t PreviousTick = TargetPrevious.m_Valid ? TargetPrevious.m_ObjectTick : -1;
		const int64_t CurrentTick = TargetCurrent.m_Valid ? TargetCurrent.m_ObjectTick : -1;
		const int64_t TickGap = TargetPrevious.m_Valid && TargetCurrent.m_Valid ? CurrentTick - PreviousTick : -1;
		const bool PreviousRawOrdinaryFrozen = TargetPrevious.m_Valid && TargetPrevious.m_HasExtendedData &&
			TargetPrevious.m_ExtendedData.m_FreezeEnd > PreviousTick && TargetPrevious.m_ExtendedData.m_FreezeEnd > 0 &&
			TargetPrevious.m_ExtendedData.m_FreezeEnd != -1;
		const vec2 PreviousRawPosition(TargetPrevious.m_Character.m_X, TargetPrevious.m_Character.m_Y);
		const bool PreviousRawSupported = PreviousRawOrdinaryFrozen && GameClient()->Collision() != nullptr &&
			GameClient()->Collision()->IsOnGround(PreviousRawPosition, CCharacterCore::PhysicalSize());
		const bool PreviousRawSafe = PreviousRawSupported && IsSafeImpactPosition(GameClient(), PreviousRawPosition);
		const bool PreviousRawFreezeTile = TargetPrevious.m_Valid && GameClient()->Collision() != nullptr &&
			HasImpactTileAtPosition(GameClient(), PreviousRawPosition, TILE_FREEZE);
		const bool ActorWasNotHookingTarget = !ActorPrevious.m_Valid ||
			(ActorPrevious.m_Character.m_HookState != HOOK_GRABBED && ActorPrevious.m_Character.m_HookedPlayer != TargetId);
		const bool PlatformPreexistedAction = StrictlyBeforeObservedAction && TargetPrevious.m_Present && TargetPrevious.m_Alive &&
			PreviousRawOrdinaryFrozen && PreviousRawSafe && !PreviousRawFreezeTile &&
			TargetPrevious.m_Character.m_HookState != HOOK_GRABBED && ActorWasNotHookingTarget;
		const int PreviousHookState = ActorPrevious.m_Valid ? ActorPrevious.m_Character.m_HookState : -1;
		const int PreviousHookedPlayer = ActorPrevious.m_Valid ? ActorPrevious.m_Character.m_HookedPlayer : -1;
		const int CurrentHookState = ActorCurrent.m_Valid ? ActorCurrent.m_Character.m_HookState : -1;
		const int CurrentHookedPlayer = ActorCurrent.m_Valid ? ActorCurrent.m_Character.m_HookedPlayer : -1;
		const int64_t FirstObservedTick = Actor.m_ServerTick;
		;
		;
		if(Actor.m_ServerTick == Target.m_ServerTick && Target.m_Supported && Target.m_SafeCollisionPosition)
		{
			;
		}
	}

	void CImpactSystem::RunShadowAutonomousDiagnostics(std::vector<SImpactGameplayFrame> &vFrames)
	{
		// This bound is only a safety boundary for a non-positive diagnostic result.
		// It is never a Fall/Save timeout; only SELF_SAFE can affect Phase2.
		constexpr int MAX_SAFE_SIMULATION_TICKS = SERVER_TICK_SPEED * 12;
		for(SImpactGameplayFrame &Frame : vFrames)
		{
			Frame.m_SpeedupTrajectoryPending = false;
			if(!Frame.m_Frozen || Frame.m_AutonomousRecoveryKnown || !Frame.m_Participant.IsValid() ||
				!m_Phase2.DebugHasActiveFrozenEpisode(Frame.m_Participant))
				continue;

			const int ClientId = Frame.m_Participant.m_ClientId;
			const SRawAuthoritativeCharacterObservation &RawCurrent = GameClient()->m_RawAuthoritativeSnapshotAdapter.Current()[ClientId];
			const SRawAuthoritativeCharacterObservation &RawPrevious = GameClient()->m_RawAuthoritativeSnapshotAdapter.Previous()[ClientId];
			bool ExternalInteractionActive = false;
			bool CurrentHammerInteraction = false;
			int NewHookActorCount = 0;
			for(const SImpactGameplayFrame &Actor : vFrames)
			{
				if(Actor.m_Participant == Frame.m_Participant)
					continue;
				const bool HookEvidence = Actor.m_HookKnown && Actor.m_HookState == HOOK_GRABBED && Actor.m_HookedPlayer == ClientId;
				const bool HammerEvidence = Actor.m_HammerTargetEvidenceKnown && Actor.m_HammerTargetEvidence;
				ExternalInteractionActive |= HookEvidence || HammerEvidence;
				CurrentHammerInteraction |= HammerEvidence;
				if(!HookEvidence || !IsAledResearchClientIdValid(Actor.m_Participant.m_ClientId))
					continue;
				const SRawAuthoritativeCharacterObservation &ActorCurrent = GameClient()->m_RawAuthoritativeSnapshotAdapter.Current()[Actor.m_Participant.m_ClientId];
				const SRawAuthoritativeCharacterObservation &ActorPrevious = GameClient()->m_RawAuthoritativeSnapshotAdapter.Previous()[Actor.m_Participant.m_ClientId];
				const bool AlignedSnapshots = ActorPrevious.m_Valid && ActorPrevious.m_FromRawPreviousSnapshot &&
					ActorCurrent.m_Valid && ActorCurrent.m_FromRawCurrentSnapshot &&
					ActorPrevious.m_SnapshotServerTick == RawPrevious.m_SnapshotServerTick &&
					ActorCurrent.m_SnapshotServerTick == RawCurrent.m_SnapshotServerTick &&
					ActorCurrent.m_SnapshotServerTick > ActorPrevious.m_SnapshotServerTick &&
					ActorCurrent.m_ObjectTick > ActorPrevious.m_ObjectTick;
				const bool WasAlreadyHookingTarget = ActorPrevious.m_Character.m_HookState == HOOK_GRABBED &&
					ActorPrevious.m_Character.m_HookedPlayer == ClientId;
				const bool RawCurrentHooksTarget = ActorCurrent.m_Character.m_HookState == HOOK_GRABBED &&
					ActorCurrent.m_Character.m_HookedPlayer == ClientId;
				if(AlignedSnapshots && !WasAlreadyHookingTarget && RawCurrentHooksTarget)
					++NewHookActorCount;
			}
			bool PreviousTargetHookActive = false;
			for(int ActorId = 0; ActorId < MAX_CLIENTS; ++ActorId)
			{
				const SRawAuthoritativeCharacterObservation &ActorPrevious = GameClient()->m_RawAuthoritativeSnapshotAdapter.Previous()[ActorId];
				if(ActorPrevious.m_Valid && ActorPrevious.m_FromRawPreviousSnapshot && ActorPrevious.m_Present && ActorPrevious.m_Alive &&
					ActorPrevious.m_Character.m_HookState == HOOK_GRABBED && ActorPrevious.m_Character.m_HookedPlayer == ClientId)
				{
					PreviousTargetHookActive = true;
					break;
				}
			}
			// If exactly one teammate begins a hook in this snapshot, and no teammate
			// hook was active in the preceding raw snapshot, replay the target's prior
			// authoritative state without the new interaction. This native DDNet
			// counterfactual can prove a trajectory was already SELF_SAFE before that
			// actor touched it. Multiple/uncertain interactions remain UNKNOWN.
			const bool PreActionReplay = ExternalInteractionActive && !CurrentHammerInteraction &&
				NewHookActorCount == 1 && !PreviousTargetHookActive;
			const SRawAuthoritativeCharacterObservation &Raw = PreActionReplay ? RawPrevious : RawCurrent;

			if(!Raw.m_Valid || (PreActionReplay ? !Raw.m_FromRawPreviousSnapshot : !Raw.m_FromRawCurrentSnapshot))
			{
				;
				continue;
			}
			if(PreActionReplay && (!RawCurrent.m_Valid || !RawCurrent.m_FromRawCurrentSnapshot ||
				RawCurrent.m_SnapshotServerTick <= Raw.m_SnapshotServerTick || RawCurrent.m_ObjectTick <= Raw.m_ObjectTick ||
				Raw.m_SnapshotServerTick != GameClient()->m_RawAuthoritativeSnapshotAdapter.Previous()[ClientId].m_SnapshotServerTick ||
				RawCurrent.m_TeamId != Frame.m_TeamId || Raw.m_TeamId != Frame.m_TeamId ||
				!RawCurrent.m_HasExtendedData || RawCurrent.m_ExtendedData.m_FreezeEnd != Raw.m_ExtendedData.m_FreezeEnd ||
				RawCurrent.m_ExtendedData.m_FreezeEnd <= RawCurrent.m_ObjectTick))
			{
				;
				continue;
			}
			if(!Raw.m_HasExtendedData)
			{
				;
				continue;
			}
			if(Raw.m_ObjectTick < 0)
			{
				;
				continue;
			}
		const bool DeepFrozen = Raw.m_ExtendedData.m_FreezeEnd == -1;
		const bool LiveFrozen = (Raw.m_ExtendedData.m_Flags & CHARACTERFLAG_MOVEMENTS_DISABLED) != 0;
		if(DeepFrozen || LiveFrozen)
		{
				;
				continue;
		}
		if(Raw.m_ExtendedData.m_FreezeEnd <= Raw.m_ObjectTick)
			{
				;
				continue;
			}
			if(Raw.m_Character.m_HookState == HOOK_GRABBED || Raw.m_Character.m_HookedPlayer >= 0)
			{
				;
				continue;
			}
			const CCharacter *pLiveCharacter = GameClient()->m_GameWorld.GetCharacterById(ClientId);
			if(!PreActionReplay && pLiveCharacter == nullptr)
			{
				;
				continue;
			}
			if(!PreActionReplay && pLiveCharacter->m_CanMoveInFreeze)
			{
				;
				continue;
			}
			if(ExternalInteractionActive && !PreActionReplay)
		{
			;
			continue;
		}
		if(GameClient()->m_GameWorld.Collision() == nullptr)
		{
			;
			continue;
		}
		if(GameClient()->m_GameWorld.m_WorldConfig.m_PredictFreeze == 0)
		{
			;
			continue;
		}
		// In AMF 19.9 CGameClient::UpdatePrediction explicitly set the main
		// authoritative world's m_PredictTeleports=false before component snapshot
		// processing. DDNet 20.1 removed that field; the legacy guard was therefore
		// unreachable on this production path.

		CGameWorld ShadowWorld;
		ShadowWorld.CopyWorldClean(&GameClient()->m_GameWorld);
		ShadowWorld.Clear();
		ShadowWorld.m_GameTick = Raw.m_ObjectTick;
		ShadowWorld.m_WorldConfig.m_PredictEvents = false;
		CNetObj_Character ShadowCharacter = Raw.m_Character;
		CNetObj_DDNetCharacter ShadowExtended = Raw.m_ExtendedData;
		// NetCharAdd only admits characters belonging to the clone's local team.
		// Make the isolated target slot the clone-local id; the CCharacter itself
		// remains non-local, so this changes only clone admission, not gameplay.
		ShadowWorld.NetObjBegin(GameClient()->m_Teams, ClientId);
		ShadowWorld.NetCharAdd(ClientId, &ShadowCharacter, &ShadowExtended, Frame.m_TeamId, false);
		ShadowWorld.NetObjEnd();
		CCharacter *pCharacter = ShadowWorld.GetCharacterById(ClientId);
		if(pCharacter == nullptr)
		{
			;
			continue;
		}
		if(PreActionReplay && pCharacter->m_CanMoveInFreeze)
		{
			;
			continue;
		}

		const int StartTick = Raw.m_ObjectTick;
		const vec2 StartPosition = pCharacter->Core()->m_Pos;
		const vec2 StartVelocity = pCharacter->Core()->m_Vel;
		bool SafeSupportObserved = false;
		bool FreezeRefreshObserved = false;
		bool SpeedupInfluencedTrajectory = false;
		int PreviousFreezeTime = pCharacter->m_FreezeTime;
		int PreviousFreezeEnd = pCharacter->Core()->m_FreezeEnd;
		int SimulationTicks = 0;
		const char *pTerminal = "MAX_SAFE_SIMULATION_BOUNDARY";
		const char *pResult = "UNRESOLVED";
		const char *pReason = "native frozen-only simulation reached its diagnostic boundary";
		int TerminalTile = -1;
		bool TerminalSupported = false;
		vec2 TerminalPosition = StartPosition;
		vec2 TerminalVelocity = StartVelocity;
		const int FreezeEnd = Raw.m_ExtendedData.m_FreezeEnd;
		// Include the first state observation after the authoritative freeze end.
		// Native freeze tiles can refresh this deadline while a speedup carries the
		// Tee across the map, so the bound is extended only when the cloned native
		// character actually reports a later freeze end. The existing hard cap still
		// bounds work for persistent/ambiguous trajectories.
		int SimulationLimit = std::min(MAX_SAFE_SIMULATION_TICKS, std::max(1, FreezeEnd - StartTick + 3));

		for(int Step = 0; Step < SimulationLimit; ++Step)
		{
			pCharacter = ShadowWorld.GetCharacterById(ClientId);
			if(pCharacter == nullptr)
			{
				pTerminal = "DEATH";
				pResult = "UNRESOLVED";
				pReason = "native clone character disappeared";
				break;
			}
			const vec2 Position = pCharacter->Core()->m_Pos;
			const vec2 Velocity = pCharacter->Core()->m_Vel;
			const bool Frozen = pCharacter->m_FreezeTime > 0 || pCharacter->Core()->m_DeepFrozen || pCharacter->Core()->m_LiveFrozen;
			const bool Supported = ShadowWorld.Collision()->IsOnGround(Position, CCharacterCore::PhysicalSize());
			const bool SafePosition = IsSafeImpactPosition(GameClient(), Position);
			const bool FreezeTile = HasImpactTileAtPosition(GameClient(), Position, TILE_FREEZE);
			TerminalPosition = Position;
			TerminalVelocity = Velocity;
			TerminalSupported = Supported;
			TerminalTile = ShadowWorld.Collision()->GetPureMapIndex(Position);
			if(IsDeathImpactPosition(GameClient(), Position))
			{
				pTerminal = "DEATH";
				pResult = SpeedupInfluencedTrajectory ? "HARMFUL" : "UNRESOLVED";
				pReason = SpeedupInfluencedTrajectory ?
					"native Speedup-influenced clone reached a death tile before autonomous recovery" :
					"native clone reached a death tile without a proven Speedup influence";
				break;
			}
			if(Frozen && Supported && SafePosition && !FreezeTile && !FreezeRefreshObserved)
				SafeSupportObserved = true;
			if(Frozen && (!Supported || !SafePosition || FreezeTile))
				SafeSupportObserved = false;
			if(!Frozen)
			{
				pTerminal = "NATURAL_UNFREEZE";
				// Preserve the exact 2.0.1 natural-unfreeze rule for ordinary
				// trajectories. A proven Speedup trajectory has its separate boundary
				// rule because a legitimate refresh may occur while it is being carried.
				const bool SafeAutonomousBoundary = SpeedupInfluencedTrajectory ?
					(SafeSupportObserved || FreezeRefreshObserved) :
					(!FreezeRefreshObserved && (SafeSupportObserved || !Frozen));
				if(Supported && SafePosition && !FreezeTile && SafeAutonomousBoundary)
				{
					pResult = "SELF_SAFE";
					pReason = SafeSupportObserved ?
						(FreezeRefreshObserved ? "native clone reached natural unfreeze after refreshed freeze and safe autonomous support" : "native clone reached natural unfreeze after safe autonomous support") :
						"native Speedup-influenced clone reached natural unfreeze at a safe supported boundary";
				}
				else
				{
					pResult = "UNRESOLVED";
					pReason = "native clone reached unfreeze before a safe autonomous boundary; future input may matter";
				}
				break;
			}

			ShadowWorld.m_GameTick = StartTick + SimulationTicks + 1;
			ShadowWorld.Tick();
			++SimulationTicks;
			pCharacter = ShadowWorld.GetCharacterById(ClientId);
			if(pCharacter == nullptr)
			{
				pTerminal = "DEATH";
				pResult = SpeedupInfluencedTrajectory ? "HARMFUL" : "UNRESOLVED";
				pReason = SpeedupInfluencedTrajectory ?
					"native Speedup-influenced clone died during Tick before autonomous recovery" :
					"native clone disappeared during Tick without a proven Speedup influence";
				break;
			}
			SpeedupInfluencedTrajectory |= pCharacter->m_SpeedupInfluencedTrajectory;
			const int CurrentFreezeTime = pCharacter->m_FreezeTime;
			const int CurrentFreezeEnd = pCharacter->Core()->m_FreezeEnd;
			if(CurrentFreezeTime > PreviousFreezeTime + 1 || CurrentFreezeEnd > PreviousFreezeEnd + 1)
			{
				FreezeRefreshObserved = true;
				SafeSupportObserved = false;
				if(SpeedupInfluencedTrajectory)
				{
					const int64_t RefreshedLimit64 = static_cast<int64_t>(CurrentFreezeEnd) - StartTick + 3;
					const int RefreshedLimit = static_cast<int>(std::clamp<int64_t>(RefreshedLimit64, 1, MAX_SAFE_SIMULATION_TICKS));
					SimulationLimit = std::max(SimulationLimit, RefreshedLimit);
				}
			}
			PreviousFreezeTime = CurrentFreezeTime;
			PreviousFreezeEnd = CurrentFreezeEnd;
		}

		const bool PositiveSelfSafe = str_comp(pResult, "SELF_SAFE") == 0;
		const bool PositiveAutonomousHarmful = str_comp(pResult, "HARMFUL") == 0;
		// A previous-snapshot counterfactual is Save attribution metadata only. It
		// must not rewrite current RecoveryNeed or feed Fall/Clutch processing.
		if(PreActionReplay)
		{
			if(PositiveSelfSafe)
				Frame.m_PreActionAutonomousSelfSafeTick = Raw.m_ObjectTick;
		}
		else
		{
			// Preserve normal current-snapshot behavior for existing SELF_SAFE
			// diagnostics and consumers.
			Frame.m_AutonomousRecoveryEvaluated = true;
			Frame.m_SpeedupTrajectoryPending = SpeedupInfluencedTrajectory && !PositiveSelfSafe && !PositiveAutonomousHarmful;
			if(PositiveSelfSafe)
			{
				Frame.m_AutonomousRecoveryKnown = true;
				Frame.m_AutonomousRecoveryPossible = true;
				Frame.m_RecoveryNeed = EImpactRecoveryNeed::SELF_SAFE;
			}
			else if(PositiveAutonomousHarmful)
			{
				Frame.m_AutonomousRecoveryKnown = true;
				Frame.m_AutonomousRecoveryPossible = false;
			}
		}
		if(g_Config.m_Debug)
			;
		}
	}

	void CImpactSystem::ResetAledResearchState()
	{
		for(std::string &Key : m_aLastAledActionLogKey)
			Key.clear();
		for(std::string &Key : m_aLastAledStateLogKey)
			Key.clear();
		for(std::string &Key : m_aLastAledRestoreLogKey)
			Key.clear();
		for(SAledResearchGeometryProbeRecord &Record : m_aAledGeometryProbe)
			Record = {};
		for(SAledHammerObservation &Observation : m_aLastAledHammerObservation)
			Observation = {};
	}

	void CImpactSystem::CaptureAledHammerObservations(const std::vector<SImpactGameplayFrame> &vFrames)
	{
		CGameClient *pGameClient = GameClient();
		if(pGameClient == nullptr)
			return;
		for(const SImpactGameplayFrame &Frame : vFrames)
		{
			const int ActorId = Frame.m_Participant.m_ClientId;
			if(!Frame.m_Participant.IsValid() || !IsAledResearchClientIdValid(ActorId) ||
				!Frame.m_AttackKnown || Frame.m_Weapon != WEAPON_HAMMER || Frame.m_AttackTick < 0)
				continue;
			const SRawAuthoritativeCharacterObservation &Current = pGameClient->m_RawAuthoritativeSnapshotAdapter.Current()[ActorId];
			const SRawAuthoritativeCharacterObservation &Previous = pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[ActorId];
			const bool AttackEdge = Current.m_Valid && Current.m_FromRawCurrentSnapshot &&
				(!Previous.m_Valid || Current.m_Character.m_AttackTick != Previous.m_Character.m_AttackTick);
			if(!AttackEdge)
				continue;
			SAledHammerObservation &Observation = m_aLastAledHammerObservation[ActorId];
			Observation.m_Valid = true;
			Observation.m_ActorGeneration = Frame.m_Participant.m_SlotGeneration;
			Observation.m_AttackTick = Frame.m_AttackTick;
			Observation.m_ObjectTick = Current.m_ObjectTick;
			Observation.m_SnapshotSequence = Current.m_SnapshotSequence;
		}
	}

	void CImpactSystem::CaptureAledCandidate(const SImpactPhase2Debug &Debug)
	{
		if(Debug.m_DebugLabel != "SAVE_RESTORE" || Debug.m_EventType != EImpactEventType::SAVE_CONFIRMED ||
			!IsAledResearchClientIdValid(Debug.m_Target.m_ClientId))
			return;
		SAledResearchGeometryProbeRecord &Record = m_aAledGeometryProbe[Debug.m_Target.m_ClientId];
		if(!Record.m_Recorded || Record.m_ProblemEpisodeId != Debug.m_EpisodeId ||
			Record.m_RecoveryEpisodeId != Debug.m_RelatedRecoveryEpisodeId ||
			Record.m_TargetGeneration != Debug.m_Target.m_SlotGeneration)
		{
			Record = BuildAledResearchGeometryProbe(Debug);
			Record.m_Recorded = true;
		}
		if(!Record.m_V2Computed)
		{
			LogAledGeometryV2(Record);
			if(g_Config.m_Debug)
				Record.m_V2ProbeLogged = true;
		}
		Record.m_ActorGeneration = Debug.m_PotentialSaver.m_SlotGeneration;
		const int ActorId = Debug.m_PotentialSaver.m_ClientId;
		const bool ActorValid = Debug.m_PotentialSaver.IsValid() && IsAledResearchClientIdValid(ActorId) &&
			Debug.m_PotentialSaver != Debug.m_Target;
		const bool TargetValid = Debug.m_Target.IsValid() && IsAledResearchClientIdValid(Debug.m_Target.m_ClientId);
		const bool RecoveryValid = Debug.m_EpisodeId != 0 && Debug.m_RelatedRecoveryEpisodeId != 0 &&
			Debug.m_EpisodeId == Debug.m_RelatedRecoveryEpisodeId;
		if(!ActorValid || !TargetValid || !RecoveryValid)
			return;
		const SAledHammerObservation &Hammer = m_aLastAledHammerObservation[ActorId];
		const bool Candidate = IsAledV2CandidateEvidenceSufficient(
			ActorValid, TargetValid, RecoveryValid, Record.m_V2IsAledGeometryValid,
			Hammer.m_Valid && Hammer.m_ActorGeneration == Debug.m_PotentialSaver.m_SlotGeneration,
			Hammer.m_AttackTick, Debug.m_RestorationTick);
		if(g_Config.m_Debug && !Record.m_V2DecisionLogged)
		{
			;
			Record.m_V2DecisionLogged = true;
		}
		if(!Candidate)
			return;
		Record.m_HammerAttackTick = Hammer.m_AttackTick;
		Record.m_HammerObjectTick = Hammer.m_ObjectTick;
		Record.m_AledCandidate = true;
		if(g_Config.m_Debug && !Record.m_CandidateLogged)
		{
			LogAledCandidate(Record);
			Record.m_CandidateLogged = true;
		}
	}

	void CImpactSystem::QueueAledConfirmedEvent(const SImpactPhase2Debug &Debug, STickEventBatch &Batch)
	{
		if(Debug.m_Stage != EImpactPhase2DebugStage::CONFIRMED || Debug.m_EventType != EImpactEventType::SAVE_CONFIRMED ||
			!IsAledResearchClientIdValid(Debug.m_Target.m_ClientId))
			return;
		SAledResearchGeometryProbeRecord &Record = m_aAledGeometryProbe[Debug.m_Target.m_ClientId];
		if(!Record.m_Recorded || !Record.m_AledCandidate || Record.m_AledEventQueued || Record.m_AledConfirmed ||
			Record.m_ProblemEpisodeId != Debug.m_EpisodeId || Record.m_RecoveryEpisodeId != Debug.m_RelatedRecoveryEpisodeId ||
			Record.m_TargetGeneration != Debug.m_Target.m_SlotGeneration || Record.m_ActorId != Debug.m_PotentialSaver.m_ClientId ||
			Record.m_ActorGeneration != Debug.m_PotentialSaver.m_SlotGeneration)
			return;
		SImpactEvent *pSaveEvent = nullptr;
		for(SImpactEvent &Event : Batch.m_vCandidates)
		{
			if(Event.m_Type == EImpactEventType::SAVE_CONFIRMED && Event.m_Target == Debug.m_Target &&
				Event.m_Actor == Debug.m_PotentialSaver && Event.m_StartTick == Debug.m_StartTick)
			{
				pSaveEvent = &Event;
				break;
			}
		}
		if(pSaveEvent == nullptr)
			return;
		SImpactEvent AledEvent = *pSaveEvent;
		AledEvent.m_EventId = 0;
		AledEvent.m_Type = EImpactEventType::ALED_CONFIRMED;
		AledEvent.m_RawDelta = {};
		AledEvent.m_RawDelta.m_Aleds = 1;
		AledEvent.m_vTags.clear();
		AledEvent.m_vTags.push_back("ALED");
		AledEvent.m_CausalReason = "ALED side-car: confirmed Save with hammer context through freeze geometry";
		AledEvent.m_AppliedExactlyOnce = false;
		Batch.m_vCandidates.push_back(std::move(AledEvent));
		Record.m_AledEventQueued = true;
	}

	void CImpactSystem::CommitAledConfirmedEvents(const STickEventBatch &Batch, bool Applied)
	{
		for(SAledResearchGeometryProbeRecord &Record : m_aAledGeometryProbe)
		{
			if(!Record.m_AledEventQueued)
				continue;
			bool Accepted = false;
			if(Applied)
			{
				for(const SImpactEvent &Event : Batch.m_vCandidates)
				{
					if(Event.m_Type == EImpactEventType::ALED_CONFIRMED && Event.m_Actor.m_ClientId == Record.m_ActorId &&
						Event.m_Actor.m_SlotGeneration == Record.m_ActorGeneration && Event.m_Target.m_ClientId == Record.m_TargetId &&
						Event.m_Target.m_SlotGeneration == Record.m_TargetGeneration)
					{
						Accepted = true;
						Record.m_ConfirmTick = Event.m_ResolveTick;
						break;
					}
				}
			}
			Record.m_AledEventQueued = false;
			if(!Accepted)
				continue;
			Record.m_AledConfirmed = true;
			if(g_Config.m_Debug && !Record.m_ConfirmedLogged)
			{
				const int AledCountAfter = m_HasCurrentRun ? m_CurrentRun.RawStats().m_Aleds : 0;
				LogAledConfirmed(Record, AledCountAfter);
				Record.m_ConfirmedLogged = true;
			}
		}
	}

	void CImpactSystem::LogAledCandidate(const SAledResearchGeometryProbeRecord &Record)
	{
		;
	}

	void CImpactSystem::LogAledConfirmed(const SAledResearchGeometryProbeRecord &Record, int AledCountAfter)
	{
		;
	}

	CImpactSystem::SAledResearchGeometryProbeRecord CImpactSystem::BuildAledResearchGeometryProbe(const SImpactPhase2Debug &Debug)
	{
		constexpr int MAX_ALED_GEOMETRY_TILES_TO_SCAN = 128;
		SAledResearchGeometryProbeRecord Record;
		Record.m_ProblemEpisodeId = Debug.m_EpisodeId;
		Record.m_RecoveryEpisodeId = Debug.m_RelatedRecoveryEpisodeId;
		Record.m_ActorGeneration = Debug.m_PotentialSaver.m_SlotGeneration;
		Record.m_TargetGeneration = Debug.m_Target.m_SlotGeneration;
		Record.m_ActorId = Debug.m_PotentialSaver.m_ClientId;
		Record.m_TargetId = Debug.m_Target.m_ClientId;
		Record.m_SnapshotSequence = 0;
		Record.m_ServerTick = Debug.m_ServerTick;
		Record.m_RestoreTick = Debug.m_RestorationTick;
		Record.m_Status = "SKIPPED";
		Record.m_Reason = "UNKNOWN";

		if(!Debug.m_PotentialSaver.IsValid() || !IsAledResearchClientIdValid(Record.m_ActorId))
		{
			Record.m_Reason = "NO_ACTOR";
			return Record;
		}
		if(!IsAledResearchClientIdValid(Record.m_TargetId))
		{
			Record.m_Reason = "NO_TARGET";
			return Record;
		}
		CGameClient *pGameClient = GameClient();
		if(pGameClient == nullptr)
		{
			Record.m_Reason = "COLLISION_UNINITIALIZED";
			return Record;
		}
		const int64_t GeometrySampleTick = Client()->PrevGameTick(g_Config.m_ClDummy);
		if(GeometrySampleTick < 0)
		{
			Record.m_Reason = "INSUFFICIENT_AUTHORITATIVE_HISTORY";
			Record.m_SampleSelectionReason = "NO_PREVIOUS_SNAPSHOT_TICK";
			return Record;
		}
		const SRawAuthoritativeCharacterObservation &TargetRaw = pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[Record.m_TargetId];
		if(!IsAledResearchRawPositionUsable(TargetRaw, true))
		{
			Record.m_Reason = "TARGET_RAW_UNAVAILABLE";
			return Record;
		}
		if(TargetRaw.m_SnapshotServerTick != GeometrySampleTick)
		{
			Record.m_Reason = "INSUFFICIENT_AUTHORITATIVE_HISTORY";
			Record.m_SampleSelectionReason = "TARGET_RAW_SNAPSHOT_TICK_MISMATCH";
			return Record;
		}
		if(!IsAledResearchRawFrozenAtSample(TargetRaw))
		{
			Record.m_Reason = "TARGET_PRE_UNFREEZE_POSITION_UNAVAILABLE";
			return Record;
		}

		const auto &TargetCharacter = pGameClient->m_Snap.m_aCharacters[Record.m_TargetId];
		const auto &TargetRawPrevious = RawPreviousObservation(pGameClient, Record.m_TargetId);
		SAledResearchPhysicalSample TargetNativeSample;
		TargetNativeSample.m_Valid = TargetCharacter.m_Active && TargetRawPrevious.m_FromRawPreviousSnapshot &&
			TargetCharacter.m_Prev.m_Tick == GeometrySampleTick;
		TargetNativeSample.m_Frozen = true;
		TargetNativeSample.m_NativeSnapshotReckoned = true;
		TargetNativeSample.m_SnapshotTick = GeometrySampleTick;
		TargetNativeSample.m_PhysicalTick = TargetCharacter.m_Prev.m_Tick;
		TargetNativeSample.m_ObjectTick = TargetRaw.m_ObjectTick;
		TargetNativeSample.m_X = TargetCharacter.m_Prev.m_X;
		TargetNativeSample.m_Y = TargetCharacter.m_Prev.m_Y;

		SAledResearchPhysicalSample TargetExactRawSample;
		TargetExactRawSample.m_Valid = IsAledResearchRawPositionUsable(TargetRaw, true);
		TargetExactRawSample.m_Frozen = true;
		TargetExactRawSample.m_SnapshotTick = TargetRaw.m_SnapshotServerTick;
		TargetExactRawSample.m_PhysicalTick = TargetRaw.m_ObjectTick;
		TargetExactRawSample.m_ObjectTick = TargetRaw.m_ObjectTick;
		TargetExactRawSample.m_X = TargetRaw.m_Character.m_X;
		TargetExactRawSample.m_Y = TargetRaw.m_Character.m_Y;

		SAledResearchPhysicalSample TargetSample;
		if(!SelectAledResearchPhysicalSample(TargetNativeSample, TargetExactRawSample, GeometrySampleTick, true, TargetSample))
		{
			Record.m_Reason = "INSUFFICIENT_AUTHORITATIVE_HISTORY";
			Record.m_SampleSelectionReason = "TARGET_FRESH_NATIVE_SAMPLE_UNAVAILABLE";
			return Record;
		}
		Record.m_TargetPositionSource = AledResearchPhysicalSampleSourceName(TargetSample);
		Record.m_SnapshotSequence = TargetRaw.m_SnapshotSequence;
		Record.m_TargetSampleTick = TargetSample.m_SnapshotTick;
		Record.m_TargetPhysicalTick = TargetSample.m_PhysicalTick;
		Record.m_TargetObjectTick = TargetSample.m_ObjectTick;
		Record.m_TargetRestoreTickGap = Debug.m_RestorationTick >= 0 ? Debug.m_RestorationTick - Record.m_TargetSampleTick : -1;
		Record.m_TargetX = TargetSample.m_X;
		Record.m_TargetY = TargetSample.m_Y;

		const auto &ActorCharacter = pGameClient->m_Snap.m_aCharacters[Record.m_ActorId];
		const SRawAuthoritativeCharacterObservation &ActorRawPrevious = pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[Record.m_ActorId];
		SAledResearchPhysicalSample ActorNativeSample;
		ActorNativeSample.m_Valid = IsAledResearchRawPositionUsable(ActorRawPrevious, true) && ActorRawPrevious.m_SnapshotServerTick == GeometrySampleTick &&
			ActorCharacter.m_Active && ActorRawPrevious.m_FromRawPreviousSnapshot &&
			ActorCharacter.m_Prev.m_Tick == GeometrySampleTick;
		ActorNativeSample.m_NativeSnapshotReckoned = true;
		ActorNativeSample.m_SnapshotTick = GeometrySampleTick;
		ActorNativeSample.m_PhysicalTick = ActorCharacter.m_Prev.m_Tick;
		ActorNativeSample.m_ObjectTick = ActorRawPrevious.m_ObjectTick;
		ActorNativeSample.m_X = ActorCharacter.m_Prev.m_X;
		ActorNativeSample.m_Y = ActorCharacter.m_Prev.m_Y;

		SAledResearchPhysicalSample ActorExactRawSample;
		ActorExactRawSample.m_Valid = IsAledResearchRawPositionUsable(ActorRawPrevious, true);
		ActorExactRawSample.m_SnapshotTick = ActorRawPrevious.m_SnapshotServerTick;
		ActorExactRawSample.m_PhysicalTick = ActorRawPrevious.m_ObjectTick;
		ActorExactRawSample.m_ObjectTick = ActorRawPrevious.m_ObjectTick;
		ActorExactRawSample.m_X = ActorRawPrevious.m_Character.m_X;
		ActorExactRawSample.m_Y = ActorRawPrevious.m_Character.m_Y;

		SAledResearchPhysicalSample ActorSample;
		if(!SelectAledResearchPhysicalSample(ActorNativeSample, ActorExactRawSample, GeometrySampleTick, false, ActorSample))
		{
			Record.m_Reason = "INSUFFICIENT_AUTHORITATIVE_HISTORY";
			Record.m_SampleSelectionReason = "ACTOR_FRESH_NATIVE_SAMPLE_UNAVAILABLE";
			return Record;
		}
		if(ActorSample.m_SnapshotTick != TargetSample.m_SnapshotTick || ActorSample.m_PhysicalTick != TargetSample.m_PhysicalTick)
		{
			Record.m_Status = "INSUFFICIENT_EVIDENCE";
			Record.m_Reason = "MISALIGNED_SAMPLE";
			Record.m_SampleSelectionReason = "ACTOR_TARGET_PHYSICAL_TICKS_DIFFER";
			return Record;
		}
		Record.m_ActorPositionSource = AledResearchPhysicalSampleSourceName(ActorSample);
		Record.m_ActorSampleTick = ActorSample.m_SnapshotTick;
		Record.m_ActorPhysicalTick = ActorSample.m_PhysicalTick;
		Record.m_ActorObjectTick = ActorSample.m_ObjectTick;
		Record.m_ActorTargetTickGap = std::llabs(ActorSample.m_PhysicalTick - TargetSample.m_PhysicalTick);
		Record.m_ActorTargetObjectTickGap = std::llabs(ActorSample.m_ObjectTick - TargetSample.m_ObjectTick);
		Record.m_ActorX = ActorSample.m_X;
		Record.m_ActorY = ActorSample.m_Y;
		Record.m_SampleSelectionReason = ActorSample.m_NativeSnapshotReckoned && TargetSample.m_NativeSnapshotReckoned ?
			"NATIVE_SNAPSHOT_PREVIOUS_PAIR" : "NATIVE_SNAPSHOT_WITH_EXACT_RAW_FALLBACK";

		if(Record.m_ActorTargetTickGap != 0 || (Debug.m_RestorationTick >= 0 && Record.m_TargetRestoreTickGap < 0))
		{
			Record.m_Status = "INSUFFICIENT_EVIDENCE";
			Record.m_Reason = "MISALIGNED_SAMPLE";
			return Record;
		}

		const vec2 ActorPosition(static_cast<float>(Record.m_ActorX), static_cast<float>(Record.m_ActorY));
		const vec2 TargetPosition(static_cast<float>(Record.m_TargetX), static_cast<float>(Record.m_TargetY));
		if(!IsAledResearchPositionValid(ActorPosition) || !IsAledResearchPositionValid(TargetPosition))
		{
			Record.m_Reason = "NONFINITE_POSITION";
			return Record;
		}
		const CCollision *pCollision = pGameClient->Collision();
		if(pCollision == nullptr)
		{
			Record.m_Reason = "COLLISION_UNINITIALIZED";
			return Record;
		}
		const int Width = pCollision->GetWidth();
		const int Height = pCollision->GetHeight();
		const int64_t TileCount = static_cast<int64_t>(Width) * Height;
		if(Width <= 0 || Height <= 0 || TileCount <= 0 || TileCount > std::numeric_limits<int>::max())
		{
			Record.m_Reason = "INVALID_MAP_DIMENSIONS";
			return Record;
		}
		const CTile *pGameLayer = pCollision->GameLayer();
		if(pGameLayer == nullptr)
		{
			Record.m_Reason = "MAP_UNAVAILABLE";
			return Record;
		}
		const auto WorldToTile = [](int Coordinate, int &Tile) {
			const double Value = std::floor(static_cast<double>(Coordinate) / 32.0);
			if(!std::isfinite(Value) || Value < std::numeric_limits<int>::min() || Value > std::numeric_limits<int>::max())
				return false;
			Tile = static_cast<int>(Value);
			return true;
		};
		if(!WorldToTile(Record.m_ActorX, Record.m_ActorTileX) || !WorldToTile(Record.m_ActorY, Record.m_ActorTileY))
		{
			Record.m_Reason = "UNKNOWN";
			return Record;
		}
		if(!WorldToTile(Record.m_TargetX, Record.m_TargetTileX) || !WorldToTile(Record.m_TargetY, Record.m_TargetTileY))
		{
			Record.m_Reason = "UNKNOWN";
			return Record;
		}
		Record.m_ScanStartX = Record.m_ActorTileX;
		Record.m_ScanStartY = Record.m_ActorTileY;
		Record.m_ScanEndX = Record.m_TargetTileX;
		Record.m_ScanEndY = Record.m_TargetTileY;
		const auto InBounds = [Width, Height](int X, int Y) { return X >= 0 && Y >= 0 && X < Width && Y < Height; };
		if(!InBounds(Record.m_ActorTileX, Record.m_ActorTileY))
		{
			Record.m_Reason = "ACTOR_TILE_OUT_OF_BOUNDS";
			return Record;
		}
		if(!InBounds(Record.m_TargetTileX, Record.m_TargetTileY))
		{
			Record.m_Reason = "TARGET_TILE_OUT_OF_BOUNDS";
			return Record;
		}
		const int64_t DeltaX = static_cast<int64_t>(Record.m_TargetTileX) - Record.m_ActorTileX;
		const int64_t DeltaY = static_cast<int64_t>(Record.m_TargetTileY) - Record.m_ActorTileY;
		const int64_t AbsDeltaX = DeltaX < 0 ? -DeltaX : DeltaX;
		const int64_t AbsDeltaY = DeltaY < 0 ? -DeltaY : DeltaY;
		if(std::max(AbsDeltaX, AbsDeltaY) + 1 > MAX_ALED_GEOMETRY_TILES_TO_SCAN)
		{
			Record.m_Reason = "SEGMENT_TOO_LARGE";
			return Record;
		}

		const CTile *pFrontLayer = pCollision->FrontLayer();
		const CSwitchTile *pSwitchLayer = pCollision->SwitchLayer();
		const int TargetTeam = TargetRaw.m_TeamId;
		std::vector<std::pair<int, int>> vFreezeTiles;
		bool SwitchStateUnknown = false;
		int64_t X = Record.m_ActorTileX;
		int64_t Y = Record.m_ActorTileY;
		const int64_t StepX = DeltaX < 0 ? -1 : 1;
		const int64_t StepY = DeltaY < 0 ? -1 : 1;
		int64_t Error = AbsDeltaX - AbsDeltaY;
		for(int Step = 0; Step < MAX_ALED_GEOMETRY_TILES_TO_SCAN; ++Step)
		{
			if(!InBounds(static_cast<int>(X), static_cast<int>(Y)))
			{
				Record.m_Reason = "INVALID_TILE_INDEX";
				return Record;
			}
			const int64_t MapIndex64 = Y * Width + X;
			if(MapIndex64 < 0 || MapIndex64 >= TileCount)
			{
				Record.m_Reason = "INVALID_TILE_INDEX";
				return Record;
			}
			const int MapIndex = static_cast<int>(MapIndex64);
			++Record.m_TilesScanned;
			const int GameTile = pGameLayer[MapIndex].m_Index;
			const int FrontTile = pFrontLayer != nullptr ? pFrontLayer[MapIndex].m_Index : -1;
			if(IsAledResearchFreezeTile(GameTile))
				++Record.m_GameFreezeCount;
			if(IsAledResearchFreezeTile(FrontTile))
				++Record.m_FrontFreezeCount;
			bool ActiveSwitchFreeze = false;
			if(pSwitchLayer != nullptr && IsAledResearchFreezeTile(pSwitchLayer[MapIndex].m_Type))
			{
				const int SwitchNumber = pSwitchLayer[MapIndex].m_Number;
				if(SwitchNumber == 0 || TargetTeam == TEAM_SUPER)
					ActiveSwitchFreeze = true;
				else if(IsAledResearchSwitchAccessValid(SwitchNumber, TargetTeam, static_cast<int>(pGameClient->Switchers().size())))
					ActiveSwitchFreeze = pGameClient->Switchers()[SwitchNumber].m_aStatus[TargetTeam];
				else
					SwitchStateUnknown = true;
				if(ActiveSwitchFreeze)
					++Record.m_SwitchFreezeCount;
			}
			if(IsAledResearchFreezeTile(GameTile) || IsAledResearchFreezeTile(FrontTile) || ActiveSwitchFreeze)
				vFreezeTiles.emplace_back(static_cast<int>(X), static_cast<int>(Y));
			if(X == Record.m_TargetTileX && Y == Record.m_TargetTileY)
				break;
			const int64_t DoubleError = 2 * Error;
			if(DoubleError > -AbsDeltaY)
			{
				Error -= AbsDeltaY;
				X += StepX;
			}
			if(DoubleError < AbsDeltaX)
			{
				Error += AbsDeltaX;
				Y += StepY;
			}
			if(Step == MAX_ALED_GEOMETRY_TILES_TO_SCAN - 1)
			{
				Record.m_Reason = "SEGMENT_TOO_LARGE";
				return Record;
			}
		}
		if(X != Record.m_TargetTileX || Y != Record.m_TargetTileY)
		{
			Record.m_Reason = "SEGMENT_TOO_LARGE";
			return Record;
		}
		SAledResearchGeometryGridResult GridResult;
		if(!AnalyzeAledResearchGeometryGrid(Width, Height, Record.m_ActorTileX, Record.m_ActorTileY, Record.m_TargetTileX, Record.m_TargetTileY,
			vFreezeTiles, MAX_ALED_GEOMETRY_TILES_TO_SCAN, GridResult))
		{
			Record.m_Reason = "INVALID_TILE_INDEX";
			return Record;
		}
		Record.m_TilesScanned = GridResult.m_TilesScanned;
		Record.m_FreezeTileCount = GridResult.m_FreezeTileCount;
		Record.m_NearestFreezeX = GridResult.m_NearestFreezeX;
		Record.m_NearestFreezeY = GridResult.m_NearestFreezeY;
		Record.m_BarrierAxis = GridResult.m_BarrierAxis;
		Record.m_ActorSide = GridResult.m_ActorSide;
		Record.m_TargetSide = GridResult.m_TargetSide;
		Record.m_FreezeBetween = GridResult.m_FreezeBetween;
		Record.m_OppositeSides = GridResult.m_OppositeSides;
		if(SwitchStateUnknown)
		{
			Record.m_SwitchFreezeCount = -1;
			Record.m_Status = "INSUFFICIENT_EVIDENCE";
			Record.m_Reason = "UNSUPPORTED_FREEZE_LAYER";
		}
		else if(Record.m_FreezeTileCount > 0 && (Record.m_BarrierAxis == 3 || Record.m_OppositeSides < 0))
		{
			Record.m_Status = "INSUFFICIENT_EVIDENCE";
			Record.m_Reason = "AMBIGUOUS_BARRIER_GEOMETRY";
		}
		else
		{
			Record.m_Status = "VALID";
			Record.m_Reason = "NONE";
		}
		return Record;
	}

	void CImpactSystem::LogAledGeometryProbe(const SAledResearchGeometryProbeRecord &Record)
	{
		;
		;
		;
		;
	}

	void CImpactSystem::LogAledGeometryResult(const SAledResearchGeometryProbeRecord &Record, const SImpactPhase2Debug &Debug)
	{
		;
	}

	void CImpactSystem::LogAledGeometryV2(SAledResearchGeometryProbeRecord &Record)
	{
		if(Record.m_V2Computed)
			return;
		constexpr int MAX_ALED_GEOMETRY_V2_TILES = 128;
		constexpr int MAX_ALED_GEOMETRY_V2_LOCAL_READS = 64;
		constexpr int ALED_GEOMETRY_V2_LOCAL_RADIUS = 2;
		SAledResearchGeometryV2GridResult Result;
		std::string Reason = "UNKNOWN";

		const auto LogSkipped = [this, &Record, &Reason]() {
			Record.m_V2Computed = true;
			Record.m_V2IsAledGeometryValid = false;
			Record.m_V2Topology = EAledGeometryV2Topology::UNKNOWN;
			Record.m_V2Orientation = EAledGeometryV2Topology::UNKNOWN;
			Record.m_V2Status = EAledGeometryV2Status::SKIPPED;
			Record.m_V2Result = {};
			Record.m_V2Reason = Reason;
			;
			;
		};

		if(!IsAledResearchClientIdValid(Record.m_ActorId))
		{
			Reason = "NO_ACTOR";
			;
			return;
		}
		if(!IsAledResearchClientIdValid(Record.m_TargetId))
		{
			Reason = "NO_TARGET";
			;
			return;
		}
		if(Record.m_Reason == "INSUFFICIENT_AUTHORITATIVE_HISTORY" || Record.m_Reason == "MISALIGNED_SAMPLE")
		{
			Reason = Record.m_Reason;
			;
			return;
		}
		if(!IsAledResearchGeometryPositionSourceUsable(Record.m_ActorPositionSource))
		{
			Reason = "ACTOR_RAW_UNAVAILABLE";
			;
			return;
		}
		if(!IsAledResearchGeometryPositionSourceUsable(Record.m_TargetPositionSource))
		{
			Reason = "TARGET_PRE_UNFREEZE_POSITION_UNAVAILABLE";
			;
			return;
		}
		if(Record.m_ActorTargetTickGap != 0 || Record.m_TargetRestoreTickGap < 0)
		{
			Reason = "TEMPORAL_ALIGNMENT_TOO_WEAK";
			;
			return;
		}
		if(!IsAledResearchPositionFinite(static_cast<float>(Record.m_ActorX), static_cast<float>(Record.m_ActorY)) ||
			!IsAledResearchPositionFinite(static_cast<float>(Record.m_TargetX), static_cast<float>(Record.m_TargetY)))
		{
			Reason = "NONFINITE_POSITION";
			;
			return;
		}

		CGameClient *pGameClient = GameClient();
		if(pGameClient == nullptr || pGameClient->Collision() == nullptr)
		{
			Reason = "COLLISION_UNINITIALIZED";
			;
			return;
		}
		const CCollision *pCollision = pGameClient->Collision();
		const int Width = pCollision->GetWidth();
		const int Height = pCollision->GetHeight();
		const int64_t TileCount = static_cast<int64_t>(Width) * Height;
		if(Width <= 0 || Height <= 0 || TileCount <= 0 || TileCount > std::numeric_limits<int>::max())
		{
			Reason = "INVALID_MAP_DIMENSIONS";
			;
			return;
		}
		const CTile *pGameLayer = pCollision->GameLayer();
		if(pGameLayer == nullptr)
		{
			Reason = "MAP_UNAVAILABLE";
			;
			return;
		}
		const auto TileInBounds = [Width, Height](int X, int Y) {
			return X >= 0 && Y >= 0 && X < Width && Y < Height;
		};
		if(!TileInBounds(Record.m_ActorTileX, Record.m_ActorTileY))
		{
			Reason = "ACTOR_TILE_OUT_OF_BOUNDS";
			;
			return;
		}
		if(!TileInBounds(Record.m_TargetTileX, Record.m_TargetTileY))
		{
			Reason = "TARGET_TILE_OUT_OF_BOUNDS";
			;
			return;
		}

		const int64_t WindowMinX64 = std::max<int64_t>(0, static_cast<int64_t>(std::min(Record.m_ActorTileX, Record.m_TargetTileX)) - ALED_GEOMETRY_V2_LOCAL_RADIUS);
		const int64_t WindowMaxX64 = std::min<int64_t>(Width - 1, static_cast<int64_t>(std::max(Record.m_ActorTileX, Record.m_TargetTileX)) + ALED_GEOMETRY_V2_LOCAL_RADIUS);
		const int64_t WindowMinY64 = std::max<int64_t>(0, static_cast<int64_t>(std::min(Record.m_ActorTileY, Record.m_TargetTileY)) - ALED_GEOMETRY_V2_LOCAL_RADIUS);
		const int64_t WindowMaxY64 = std::min<int64_t>(Height - 1, static_cast<int64_t>(std::max(Record.m_ActorTileY, Record.m_TargetTileY)) + ALED_GEOMETRY_V2_LOCAL_RADIUS);
		const int64_t WindowWidth = WindowMaxX64 - WindowMinX64 + 1;
		const int64_t WindowHeight = WindowMaxY64 - WindowMinY64 + 1;
		if(WindowWidth <= 0 || WindowHeight <= 0 || WindowWidth > MAX_ALED_GEOMETRY_V2_LOCAL_READS ||
			WindowHeight > MAX_ALED_GEOMETRY_V2_LOCAL_READS || WindowWidth * WindowHeight > MAX_ALED_GEOMETRY_V2_LOCAL_READS)
		{
			Reason = "SEGMENT_TOO_LARGE";
			;
			return;
		}

		const CTile *pFrontLayer = pCollision->FrontLayer();
		const CSwitchTile *pSwitchLayer = pCollision->SwitchLayer();
		const SRawAuthoritativeCharacterObservation &TargetRaw = pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[Record.m_TargetId];
		const int TargetTeam = TargetRaw.m_Valid ? TargetRaw.m_TeamId : TEAM_FLOCK;
		std::vector<std::pair<int, int>> vFreezeTiles;
		vFreezeTiles.reserve(static_cast<size_t>(WindowWidth * WindowHeight));
		bool SwitchStateUnknown = false;
		int GameFreezeCount = 0;
		int FrontFreezeCount = 0;
		int SwitchFreezeCount = 0;
		int TileReads = 0;
		for(int Y = static_cast<int>(WindowMinY64); Y <= static_cast<int>(WindowMaxY64); ++Y)
		{
			for(int X = static_cast<int>(WindowMinX64); X <= static_cast<int>(WindowMaxX64); ++X)
			{
				if(++TileReads > MAX_ALED_GEOMETRY_V2_LOCAL_READS)
				{
					Reason = "SEGMENT_TOO_LARGE";
					;
					return;
				}
				const int64_t MapIndex64 = static_cast<int64_t>(Y) * Width + X;
				if(MapIndex64 < 0 || MapIndex64 >= TileCount)
				{
					Reason = "INVALID_TILE_INDEX";
					;
					return;
				}
				const int MapIndex = static_cast<int>(MapIndex64);
				const int GameTile = pGameLayer[MapIndex].m_Index;
				const int FrontTile = pFrontLayer != nullptr ? pFrontLayer[MapIndex].m_Index : -1;
				const bool GameFreeze = IsAledResearchFreezeTile(GameTile);
				const bool FrontFreeze = IsAledResearchFreezeTile(FrontTile);
				if(GameFreeze)
					++GameFreezeCount;
				if(FrontFreeze)
					++FrontFreezeCount;
				bool ActiveSwitchFreeze = false;
				if(pSwitchLayer != nullptr && IsAledResearchFreezeTile(pSwitchLayer[MapIndex].m_Type))
				{
					const int SwitchNumber = pSwitchLayer[MapIndex].m_Number;
					if(SwitchNumber == 0 || TargetTeam == TEAM_SUPER)
						ActiveSwitchFreeze = true;
					else if(IsAledResearchSwitchAccessValid(SwitchNumber, TargetTeam, static_cast<int>(pGameClient->Switchers().size())))
						ActiveSwitchFreeze = pGameClient->Switchers()[SwitchNumber].m_aStatus[TargetTeam];
					else
						SwitchStateUnknown = true;
					if(ActiveSwitchFreeze)
						++SwitchFreezeCount;
				}
				if(GameFreeze || FrontFreeze || ActiveSwitchFreeze)
					vFreezeTiles.emplace_back(X, Y);
			}
		}
		if(SwitchStateUnknown)
		{
			Reason = "UNSUPPORTED_FREEZE_LAYER";
			;
			return;
		}
		if(!AnalyzeAledResearchGeometryV2Grid(Width, Height, Record.m_ActorTileX, Record.m_ActorTileY,
			Record.m_TargetTileX, Record.m_TargetTileY, vFreezeTiles, MAX_ALED_GEOMETRY_V2_TILES,
			MAX_ALED_GEOMETRY_V2_LOCAL_READS, Result))
		{
			Reason = "INVALID_TILE_INDEX";
			;
			return;
		}
		Result.m_TileReads = TileReads;

		if(Result.m_Status == EAledGeometryV2Status::VALID)
		{
			if(Result.m_Topology == EAledGeometryV2Topology::DIAGONAL)
				Reason = Result.m_CornerFreezePair != 0 ? "DOUBLE_FREEZE_CORNER" : "DIAGONAL_STAIRCASE_TOPOLOGY";
			else if(Result.m_Topology == EAledGeometryV2Topology::VERTICAL)
				Reason = "VERTICAL_NEIGHBORING_FREEZE";
			else if(Result.m_Topology == EAledGeometryV2Topology::HORIZONTAL)
				Reason = "HORIZONTAL_NEIGHBORING_FREEZE";
			else
				Reason = "NONE";
		}
		else if(Result.m_Status == EAledGeometryV2Status::AMBIGUOUS)
			Reason = "AMBIGUOUS_LOCAL_TOPOLOGY";
		else if(Result.m_FreezeTileCount == 0)
			Reason = "NO_FREEZE_BETWEEN";
		else if(Result.m_ActorOnFreeze != 0 || Result.m_TargetOnFreeze != 0)
			Reason = "ENDPOINT_ONLY_FREEZE";
		else
			Reason = "INSUFFICIENT_LOCAL_TOPOLOGY";
		Record.m_V2Computed = true;
		Record.m_V2Result = Result;
		Record.m_V2IsAledGeometryValid = IsAledGeometryV2ProductionValid(Result);
		Record.m_V2Topology = Result.m_Topology;
		Record.m_V2Orientation = AledGeometryV2ProductionOrientation(Result);
		Record.m_V2Status = Result.m_Status;
		Record.m_V2GameFreezeCount = GameFreezeCount;
		Record.m_V2FrontFreezeCount = FrontFreezeCount;
		Record.m_V2SwitchFreezeCount = SwitchFreezeCount;
		Record.m_V2Reason = Reason;

		;
		if(Result.m_CornerFreezePair != 0)
		{
			;
		}
		const char *pConfidence = Result.m_Status == EAledGeometryV2Status::VALID ? "VALID" :
			Result.m_Status == EAledGeometryV2Status::AMBIGUOUS ? "AMBIGUOUS" : "UNKNOWN";
		;
	}

	void CImpactSystem::LogAledResearch(const SImpactPhase2Debug &Debug, const std::vector<SImpactGameplayFrame> &vFrames)
	{
		if(!g_Config.m_Debug || !Debug.m_Target.IsValid() || !IsAledResearchRelevantLabel(Debug.m_DebugLabel))
			return;
		const int TargetId = Debug.m_Target.m_ClientId;
		if(!CImpactSystem::IsAledResearchClientIdValid(TargetId))
			return;
		CGameClient *pGameClient = GameClient();
		if(pGameClient == nullptr)
			return;
		const SImpactGameplayFrame *pTargetFrame = nullptr;
		const SImpactGameplayFrame *pActorFrame = nullptr;
		for(const SImpactGameplayFrame &Frame : vFrames)
		{
			if(Frame.m_Participant == Debug.m_Target)
				pTargetFrame = &Frame;
			if(Debug.m_PotentialSaver.IsValid() && Frame.m_Participant == Debug.m_PotentialSaver)
				pActorFrame = &Frame;
		}
		const SRawAuthoritativeCharacterObservation &TargetCurrent = pGameClient->m_RawAuthoritativeSnapshotAdapter.Current()[TargetId];
		const SRawAuthoritativeCharacterObservation &TargetPrevious = pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[TargetId];
		const int64_t TargetObjectTick = TargetCurrent.m_Valid ? TargetCurrent.m_ObjectTick : -1;
		const int64_t TargetPreviousTick = TargetPrevious.m_Valid ? TargetPrevious.m_ObjectTick : -1;
		const int64_t RawTickGap = TargetCurrent.m_Valid && TargetPrevious.m_Valid ? TargetObjectTick - TargetPreviousTick : -1;
		const bool TargetRawAuthoritative = TargetCurrent.m_Valid && TargetCurrent.m_FromRawCurrentSnapshot;
		const char *pPositionSource = TargetRawAuthoritative ? "RAW_AUTHORITATIVE" : "UNKNOWN";
		int64_t HookReleaseTick = -1;
		int RehookCount = -1;
		if(!Debug.m_vHookSpans.empty())
		{
			RehookCount = 0;
			for(const SImpactHookSpanDebug &Span : Debug.m_vHookSpans)
			{
				if(Span.m_EndTick >= 0)
					HookReleaseTick = std::max(HookReleaseTick, Span.m_EndTick);
				if(Span.m_Rehook)
					++RehookCount;
			}
		}
		const int TargetX = TargetCurrent.m_Valid ? TargetCurrent.m_Character.m_X : (pTargetFrame != nullptr ? pTargetFrame->m_X : 0);
		const int TargetY = TargetCurrent.m_Valid ? TargetCurrent.m_Character.m_Y : (pTargetFrame != nullptr ? pTargetFrame->m_Y : 0);
		const int TargetVelX = TargetCurrent.m_Valid ? TargetCurrent.m_Character.m_VelX : (pTargetFrame != nullptr ? pTargetFrame->m_VelX : 0);
		const int TargetVelY = TargetCurrent.m_Valid ? TargetCurrent.m_Character.m_VelY : (pTargetFrame != nullptr ? pTargetFrame->m_VelY : 0);
		const bool TargetFrozen = pTargetFrame != nullptr && pTargetFrame->m_Frozen;
		const bool TargetDeepFrozen = pTargetFrame != nullptr && pTargetFrame->m_DeepFrozen;
		const bool TargetLiveFrozen = pTargetFrame != nullptr && pTargetFrame->m_LiveFrozen;
		const bool TargetAlive = pTargetFrame != nullptr && pTargetFrame->m_AliveKnown && pTargetFrame->m_Alive;
		const bool TargetPresent = pTargetFrame != nullptr && pTargetFrame->m_Present;
		char StateKey[1536];
		str_format(StateKey, sizeof(StateKey), "%s|%llu|%llu|%d|%u|%llu|%lld|%lld|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%lld|%lld|%lld|%lld|%lld|%d|%d|%d|%d|%d|%d|%lld|%lld|%d|%s",
			Debug.m_DebugLabel.c_str(), static_cast<unsigned long long>(Debug.m_EpisodeId), static_cast<unsigned long long>(Debug.m_RelatedRecoveryEpisodeId),
			TargetId, Debug.m_Target.m_SlotGeneration, static_cast<unsigned long long>(TargetCurrent.m_SnapshotSequence), static_cast<long long>(TargetObjectTick), static_cast<long long>(RawTickGap),
			TargetRawAuthoritative ? 1 : 0, TargetX, TargetY, TargetVelX, TargetVelY, TargetFrozen ? 1 : 0, TargetDeepFrozen ? 1 : 0,
			TargetLiveFrozen ? 1 : 0, TargetAlive ? 1 : 0, TargetPresent ? 1 : 0, Debug.m_HookState, Debug.m_HookedPlayer,
			Debug.m_HookEvidence ? 1 : 0, Debug.m_HammerTargetEvidenceKnown ? 1 : 0, Debug.m_HammerEvidence ? 1 : 0,
			Debug.m_TargetSpecificEvidence ? 1 : 0, Debug.m_FreezeKnown ? 1 : 0, static_cast<long long>(Debug.m_ServerTick),
			static_cast<long long>(Debug.m_RestorationTick), static_cast<long long>(Debug.m_ConfirmationStartTick), static_cast<long long>(Debug.m_ConfirmedTicks),
			static_cast<long long>(Debug.m_RequiredTicks), Debug.m_UnknownInterruption ? 1 : 0, Debug.m_FallAlreadyConfirmed ? 1 : 0,
			Debug.m_ConfirmedFall ? 1 : 0, Debug.m_Present ? 1 : 0, Debug.m_AliveKnown ? 1 : 0, Debug.m_Alive ? 1 : 0,
			static_cast<long long>(Debug.m_FreezeStart), static_cast<long long>(Debug.m_FreezeEnd), Debug.m_HookControlContinuity ? 1 : 0, Debug.m_Reason.c_str());
		if(m_aLastAledStateLogKey[TargetId] != StateKey)
		{
			m_aLastAledStateLogKey[TargetId] = StateKey;
			;
		}

		if(Debug.m_DebugLabel == "SAVE_RESTORE")
		{
			SAledResearchGeometryProbeRecord &Probe = m_aAledGeometryProbe[TargetId];
			if(!Probe.m_Recorded || Probe.m_ProblemEpisodeId != Debug.m_EpisodeId || Probe.m_RecoveryEpisodeId != Debug.m_RelatedRecoveryEpisodeId ||
				Probe.m_TargetGeneration != Debug.m_Target.m_SlotGeneration)
			{
				Probe = BuildAledResearchGeometryProbe(Debug);
				Probe.m_Recorded = true;
			}
			if(!Probe.m_ProbeLogged)
			{
				LogAledGeometryProbe(Probe);
				Probe.m_ProbeLogged = true;
			}
			if(!Probe.m_V2ProbeLogged)
			{
				LogAledGeometryV2(Probe);
				Probe.m_V2ProbeLogged = true;
			}
		}

		bool HasHammerAction = false;
		int64_t AssociatedAttackTick = -1;
		for(const SImpactGameplayFrame &ActionFrame : vFrames)
		{
			const int ActorId = ActionFrame.m_Participant.m_ClientId;
			if(!ActionFrame.m_Participant.IsValid() || !CImpactSystem::IsAledResearchClientIdValid(ActorId) || ActorId == TargetId || !ActionFrame.m_AttackKnown)
				continue;
			const SRawAuthoritativeCharacterObservation &ActorCurrent = pGameClient->m_RawAuthoritativeSnapshotAdapter.Current()[ActorId];
			const SRawAuthoritativeCharacterObservation &ActorPrevious = pGameClient->m_RawAuthoritativeSnapshotAdapter.Previous()[ActorId];
			const bool AttackEdge = ActorCurrent.m_Valid && (!ActorPrevious.m_Valid || ActorCurrent.m_Character.m_AttackTick != ActorPrevious.m_Character.m_AttackTick);
			const bool HammerAction = AttackEdge && ActionFrame.m_Weapon == WEAPON_HAMMER;
			if(ActionFrame.m_Participant == Debug.m_PotentialSaver)
			{
				HasHammerAction = HammerAction;
				AssociatedAttackTick = AttackEdge ? ActionFrame.m_AttackTick : -1;
			}
			if(AttackEdge)
			{
				char ActionKey[1024];
				str_format(ActionKey, sizeof(ActionKey), "%llu|%llu|%d|%u|%llu|%lld|%lld|%d|%d|%d|%d",
					static_cast<unsigned long long>(Debug.m_EpisodeId), static_cast<unsigned long long>(Debug.m_RelatedRecoveryEpisodeId), ActorId,
					ActionFrame.m_Participant.m_SlotGeneration, static_cast<unsigned long long>(ActorCurrent.m_SnapshotSequence),
					static_cast<long long>(ActorCurrent.m_ObjectTick), static_cast<long long>(ActionFrame.m_AttackTick), ActionFrame.m_Weapon,
					Debug.m_Target.m_ClientId, Debug.m_Target.m_SlotGeneration, HammerAction ? 1 : 0);
				if(m_aLastAledActionLogKey[ActorId] != ActionKey)
				{
					m_aLastAledActionLogKey[ActorId] = ActionKey;
					;
				}
			}
		}

		const bool HasSaveResult = Debug.m_Stage == EImpactPhase2DebugStage::CONFIRMED &&
			(Debug.m_EventType == EImpactEventType::SAVE_CONFIRMED || Debug.m_EventType == EImpactEventType::UPDOWN_CONFIRMED || Debug.m_EventType == EImpactEventType::ALED_CONFIRMED);
		if(Debug.m_RestorationTick >= 0 && (Debug.m_DebugLabel == "SAVE_RESTORE" || Debug.m_DebugLabel == "SAVE_PENDING" || HasSaveResult))
		{
			char RestoreKey[1536];
			str_format(RestoreKey, sizeof(RestoreKey), "%llu|%llu|%d|%u|%llu|%lld|%lld|%lld|%lld|%d|%d|%d|%d|%d",
				static_cast<unsigned long long>(Debug.m_EpisodeId), static_cast<unsigned long long>(Debug.m_RelatedRecoveryEpisodeId), TargetId, Debug.m_Target.m_SlotGeneration,
				static_cast<unsigned long long>(TargetCurrent.m_SnapshotSequence), static_cast<long long>(Debug.m_RestorationTick), static_cast<long long>(Debug.m_ConfirmationStartTick),
				static_cast<long long>(Debug.m_ConfirmedTicks), static_cast<long long>(Debug.m_RequiredTicks), Debug.m_FrozenNow ? 1 : 0, Debug.m_Alive ? 1 : 0,
				HasHammerAction ? 1 : 0, AssociatedAttackTick >= 0 ? 1 : 0, Debug.m_UnknownInterruption ? 1 : 0);
			if(m_aLastAledRestoreLogKey[TargetId] != RestoreKey)
			{
				m_aLastAledRestoreLogKey[TargetId] = RestoreKey;
				const int PreX = TargetPrevious.m_Valid ? TargetPrevious.m_Character.m_X : 0;
				const int PreY = TargetPrevious.m_Valid ? TargetPrevious.m_Character.m_Y : 0;
				;
			}
		}

		if(HasSaveResult)
		{
			SAledResearchGeometryProbeRecord &Probe = m_aAledGeometryProbe[TargetId];
			if(Probe.m_Recorded && Probe.m_ProblemEpisodeId == Debug.m_EpisodeId && Probe.m_RecoveryEpisodeId == Debug.m_RelatedRecoveryEpisodeId &&
				Probe.m_TargetGeneration == Debug.m_Target.m_SlotGeneration && !Probe.m_ResultLogged)
			{
				LogAledGeometryResult(Probe, Debug);
				Probe.m_ResultLogged = true;
			}
		}
	}

	void CImpactSystem::OnInit()
	{
		{
			m_LocalProcessingToggleInitialized = true;
			m_LocalRunEnableGate.Reset();
			ResetDisabledStartObservations();
			if(!g_Config.m_AmfImpactStatisticsAccessMigration)
			{
				// Preserve either previous visible-statistics preference as access to
				// the Statistics page. The new setting is the only active value after
				// this one-time migration.
				if(g_Config.m_AmfImpactShowOthersLegacy != 0 || g_Config.m_AmfImpactEnabledLegacy != 0)
					g_Config.m_AmfImpactStatisticsAccess = 1;
				g_Config.m_AmfImpactShowOthersLegacy = 0;
				g_Config.m_AmfImpactEnabledLegacy = 0;
				g_Config.m_AmfImpactStatisticsAccessMigration = 1;
			}
			m_LastLocalProcessingEnabled = g_Config.m_AmfImpactStatisticsAccess != 0;
		}
		{
			m_Phase2.Reset();
			m_vGameplayMessages.clear();
			m_vRecentNetworkMessages.clear();
			m_NextGameplayMessageId = 1;
			m_aLastDebugFreezeState.fill(-1);
			m_aLastDebugHookKnown.fill(-1);
			m_aLastDebugHookState.fill(-1);
			m_aLastDebugHookedPlayer.fill(-1);
			ResetMapInfoRequestState();
		}
		{
			LoadKogMapMetadataCache();
		}
		{
			m_aLastDebugUiFallGeneration.fill(0);
			m_aLastDebugUiFalls.fill(-1);
			ResetAledResearchState();
			ResetStartTracking();
			m_vHistoryIndex.clear();
			m_vPersistentHistoryIndex.clear();
			m_HistoryDetailCache = {};
			m_HistoryDetailCacheRunId = 0;
			m_HistoryDetailCacheValid = false;
			m_HistoryIndexReady = false;
			m_vPendingSaveRuns.clear();
			m_vPendingHistoryRuns.clear();
			m_vPendingHistoryDeletes.clear();
			m_vQueuedHistoryRunIds.clear();
			m_vQueuedHistoryDeleteIds.clear();
			m_HistoryPersistenceRetryAt = 0;
			m_pActivePersistenceQueue.reset();
			m_pHistoryPersistenceQueue.reset();
			m_LocalResetSnapshot = {};
			m_NextRunId = 1;
		}
		{
			m_HistoryIndexReady = CPersistence::LoadOrBuildHistoryIndex(Storage(), &m_vPersistentHistoryIndex);
			if(m_HistoryIndexReady)
				for(const SRunHistoryIndexEntry &Entry : m_vPersistentHistoryIndex)
					m_NextRunId = std::max(m_NextRunId, Entry.m_Summary.m_RunId + 1);
			CPersistence::LoadPendingHistoryRuns(Storage(), &m_vPendingHistoryRuns);
			CPersistence::LoadPendingHistoryDeletes(Storage(), &m_vPendingHistoryDeletes);
			for(const SRunSnapshot &SnapshotData : m_vPendingHistoryRuns)
				m_NextRunId = std::max(m_NextRunId, SnapshotData.m_RunId + 1);
			for(uint64_t RunId : m_vPendingHistoryDeletes)
				if(RunId < std::numeric_limits<uint64_t>::max())
					m_NextRunId = std::max(m_NextRunId, RunId + 1);
			RebuildVisibleHistoryIndex();
		}
		{
			SRunSnapshot RestoredSnapshot;
			uint64_t RestoredNextRunId = 0;
			uint64_t RestoredNextEventId = 0;
			if(m_LastLocalProcessingEnabled && CPersistence::LoadActive(Storage(), &RestoredSnapshot, &RestoredNextRunId, &RestoredNextEventId))
			{
				m_NextRunId = std::max(m_NextRunId, RestoredNextRunId);
				m_NextEventId = std::max<uint64_t>(1, RestoredNextEventId);
				const bool HasPendingDelete = std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RestoredSnapshot.m_RunId) != m_vPendingHistoryDeletes.end();
				const bool HasDurableFinalizedOutbox = std::any_of(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [&RestoredSnapshot](const SRunSnapshot &Pending) {
					return Pending.m_RunId == RestoredSnapshot.m_RunId;
				});
				if(HasPendingDelete || HasDurableFinalizedOutbox)
				{
					// A durable outbox record or tombstone is newer than a stale active
					// checkpoint with the same ID. Do not resurrect or duplicate it.
					CPersistence::RemoveActive(Storage());
				}
				else if(RestoredSnapshot.m_State == EAnalysisState::FINALIZED)
				{
					// Older clients could leave a finalized snapshot in the active
					// checkpoint. Migrate it to the current policy: a finished or
					// already-long-enough run is saved automatically, while a legacy
					// short snapshot gets one local decision window.
					if(ShouldAutoSaveFinalizedRun(RestoredSnapshot.m_Result, RestoredSnapshot.m_ActiveAnalysisTicks, RestoredSnapshot.m_Context.m_TickSpeed))
					{
						if(AppendHistoryRun(RestoredSnapshot))
							CPersistence::RemoveActive(Storage());
					}
					else
					{
						QueuePendingSaveRun(RestoredSnapshot);
					}
				}
				else if(m_CurrentRun.RestoreSnapshot(RestoredSnapshot))
				{
					m_HasCurrentRun = true;
					RestoreParticipantCosmeticsFromSnapshot(RestoredSnapshot);
					m_Phase2.SetRunContext(m_CurrentRun.RunId(), m_CurrentRun.Context().m_TeamId);
					m_Phase2.SetPendingEpisodes(m_CurrentRun.PendingEpisodes());
				}
				else
				{
					log_warn("amf-impact", "ignored invalid active run checkpoint");
					CPersistence::RemoveActive(Storage());
				}
			}
			else if(!m_LastLocalProcessingEnabled)
			{
				// A disabled local feature must not reopen a previously checkpointed
				// partial run on a later enable/restart. Finalized history is untouched.
				CPersistence::RemoveActive(Storage());
			}
		}
		{
			m_bImpactPersistenceShuttingDown = false;
			if(Engine() && Storage())
			{
				m_pActivePersistenceQueue = std::make_shared<CActivePersistenceQueue>(Engine(), Storage());
				m_pHistoryPersistenceQueue = std::make_shared<CHistoryPersistenceQueue>(Engine(), Storage());
				QueuePendingHistoryOperations();
			}
		}
	}

	void CImpactSystem::OnShutdown()
	{
		// Client shutdown drains the engine job pool before component shutdown.
		// Keep the final checkpoint synchronous after that drain.
		m_bImpactPersistenceShuttingDown = true;
		const bool LocalProcessingEnabled = SynchronizeLocalProcessingToggle();
		if(LocalProcessingEnabled && m_HasCurrentRun && !m_CurrentRun.IsFinalized() &&
			(m_CurrentRun.State() != EAnalysisState::WAITING || !m_CurrentRun.Participants().empty()))
			SaveActiveCheckpoint(true);
	}

	void CImpactSystem::OnReset()
	{
		SynchronizeLocalProcessingToggle();
		m_RunCompletionToast = {};
		m_LocalResetSnapshot = {};
		m_Phase2.Reset();
		m_vGameplayMessages.clear();
		m_vRecentNetworkMessages.clear();
		m_aSlotGeneration.fill(0);
		m_aSlotActive.fill(false);
		m_aSlotMissingSnapshots.fill(0);
		m_aSlotMissingSinceTick.fill(-1);
		m_aSlotMissingLastTick.fill(-1);
		m_aSlotDisconnectConfirmed.fill(false);
		m_aPendingResetGenerationAdvance.fill(false);
		m_aResetSawCharacterAbsence.fill(false);
		m_aLastDebugFreezeState.fill(-1);
		m_aLastDebugHookKnown.fill(-1);
		m_aLastDebugHookState.fill(-1);
		m_aLastDebugHookedPlayer.fill(-1);
		ResetMapInfoRequestState();
		m_aLastDebugUiFallGeneration.fill(0);
		m_aLastDebugUiFalls.fill(-1);
		ResetAledResearchState();
		ResetStartTracking();
		ResetDisabledStartObservations();
	}

	void CImpactSystem::OnStateChange(int NewState, int OldState)
	{
		SynchronizeLocalProcessingToggle();
		if(NewState < IClient::STATE_ONLINE)
			m_RunCompletionToast = {};
		if(m_HasCurrentRun && OldState >= IClient::STATE_ONLINE && NewState < IClient::STATE_ONLINE)
		{
			const ERunResult Result = NewState == IClient::STATE_OFFLINE ? ERunResult::ABORTED_CONNECTION : ERunResult::ABORTED_SERVER_CHANGE;
			HandleInterruptedRun(Result);
		}
		if(NewState < IClient::STATE_ONLINE)
		{
			m_LocalRunEnableGate.Reset();
			ResetDisabledStartObservations();
			m_Phase2.Reset();
			m_vGameplayMessages.clear();
			m_vRecentNetworkMessages.clear();
			m_EngineActive = false;
			m_ServerContextKnown = false;
			for(bool &Active : m_aSlotActive)
				Active = false;
			m_aSlotMissingSnapshots.fill(0);
			m_aSlotMissingSinceTick.fill(-1);
			m_aSlotMissingLastTick.fill(-1);
			m_aSlotDisconnectConfirmed.fill(false);
			m_aPendingResetGenerationAdvance.fill(false);
			m_aResetSawCharacterAbsence.fill(false);
			m_aLastDebugFreezeState.fill(-1);
			m_aLastDebugHookKnown.fill(-1);
			m_aLastDebugHookState.fill(-1);
			m_aLastDebugHookedPlayer.fill(-1);
			ResetMapInfoRequestState();
			m_aLastDebugUiFallGeneration.fill(0);
			m_aLastDebugUiFalls.fill(-1);
			ResetAledResearchState();
		}
	}

	void CImpactSystem::OnMapLoad()
	{
		SynchronizeLocalProcessingToggle();
		if(g_Config.m_AmfImpactStatisticsAccess == 0)
		{
			m_LocalRunEnableGate.Reset();
			ResetDisabledStartObservations();
			m_Phase2.Reset();
			m_vGameplayMessages.clear();
			m_vRecentNetworkMessages.clear();
			m_EngineActive = false;
			m_ServerContextKnown = false;
			return;
		}
		m_Phase2.Reset();
		m_vGameplayMessages.clear();
		m_vRecentNetworkMessages.clear();
		m_aSlotMissingSnapshots.fill(0);
		m_aSlotMissingSinceTick.fill(-1);
		m_aSlotMissingLastTick.fill(-1);
		m_aSlotDisconnectConfirmed.fill(false);
		m_aPendingResetGenerationAdvance.fill(false);
		m_aResetSawCharacterAbsence.fill(false);
		m_aLastDebugFreezeState.fill(-1);
		m_aLastDebugHookKnown.fill(-1);
		m_aLastDebugHookState.fill(-1);
		m_aLastDebugHookedPlayer.fill(-1);
		ResetMapInfoRequestState();
		ResetAledResearchState();
		if(m_HasCurrentRun)
			HandleInterruptedRun(ERunResult::ABORTED_MAP_CHANGE);
	}

	void CImpactSystem::RefreshServerContext(bool *pChanged, bool *pMapChanged)
	{
		if(pChanged)
			*pChanged = false;
		if(pMapChanged)
			*pMapChanged = false;
		if(!HasLiveServerAddress(Client()->State()))
		{
			m_EngineActive = false;
			m_ServerContextKnown = false;
			return;
		}

		const CServerInfo &ServerInfo = Client()->ServerInfo();
		char aAddress[NETADDR_MAXSTRSIZE];
		net_addr_str(&Client()->ServerAddress(), aAddress, sizeof(aAddress), true);
		SRunContext NewContext;
		NewContext.m_ServerKey = std::string(aAddress) + "|" + ServerInfo.m_aCommunityId;
		NewContext.m_ServerName = ServerInfo.m_aName;
		NewContext.m_CommunityId = ServerInfo.m_aCommunityId;
		NewContext.m_Map = ServerInfo.m_aMap;
		NewContext.m_TickSpeed = Client()->GameTickSpeed();
		const bool IsKog = IsKogCommunity(NewContext.m_CommunityId.c_str());
		const bool HadPreviousContext = m_ServerContextKnown;
		const std::string PreviousServerKey = HadPreviousContext ? m_ServerContext.m_ServerKey : "";
		const std::string PreviousServerName = HadPreviousContext ? m_ServerContext.m_ServerName : "";
		const std::string PreviousMap = HadPreviousContext ? m_ServerContext.m_Map : "";
		const std::string PreviousCategory = HadPreviousContext ? m_ServerContext.m_MapDifficulty : "";
		const int PreviousRating = HadPreviousContext ? m_ServerContext.m_MapStars : -1;
		const bool ServerChanged = m_ServerContextKnown && NewContext.m_ServerKey != m_ServerContext.m_ServerKey;
		const bool MapChanged = m_ServerContextKnown && NewContext.m_Map != m_ServerContext.m_Map;
		if(ServerChanged || MapChanged)
		{
			// Detach old runtime metadata as soon as the new authoritative identity
			// is observed. Keep the old identity itself until the normal context swap
			// below so run transition detection remains unchanged.
			m_ServerContext.m_MapDifficulty.clear();
			m_ServerContext.m_MapStars = -1;
		}
		const std::string MapInfoSessionKey = std::string(aAddress) + "|" + NewContext.m_CommunityId + "|" + NewContext.m_Map;
		const bool MapSessionChanged = m_MapInfoSessionKey != MapInfoSessionKey;
		if(MapSessionChanged)
		{
			ResetMapInfoRequestState();
			m_MapInfoSessionKey = MapInfoSessionKey;
		}
		const bool ServerNameChanged = HadPreviousContext && PreviousServerName != NewContext.m_ServerName;
		const bool CategoryContextChanged = !HadPreviousContext || ServerChanged || MapChanged || ServerNameChanged;
		SMapDifficultyMetadata PassiveMetadata;
		bool HasPassiveMetadata = IsKog && ParseKogMapInfoDifficulty(GameClient()->m_aMapDescription, NewContext.m_Map.c_str(), &PassiveMetadata);
		if(!HasPassiveMetadata)
			HasPassiveMetadata = ParseMapInfoDifficulty(GameClient()->m_aMapDescription, NewContext.m_Map.c_str(), &PassiveMetadata);
		SMapDifficultyMetadata CachedMetadata;
		bool HasCachedMetadata = false;
		if(IsKog)
		{
			if(const SMapDifficultyMetadata *pCached = FindKogMapMetadata(NewContext.m_Map.c_str()))
			{
				CachedMetadata = *pCached;
				HasCachedMetadata = IsMapDifficultyMetadataUsable(CachedMetadata);
				if(MapSessionChanged)
				{
					if(g_Config.m_Debug)
						;
					;
				}
			}
			else if(MapSessionChanged)
			{
				if(g_Config.m_Debug)
					;
				;
			}
		}
		SMapDifficultyMetadata ServerCategoryMetadata;
		const bool HasServerCategory = IsKog && ParseKogServerCategory(NewContext.m_ServerName.c_str(), &ServerCategoryMetadata);
		if((MapSessionChanged || CategoryContextChanged) && IsKog && g_Config.m_Debug)
		{
			;
		}
		if(MapSessionChanged && HasPassiveMetadata)
			;
		if(MapSessionChanged && HasServerCategory)
			;

		SMapDifficultyMetadata MapDifficulty;
		const char *pCategorySource = "NONE";
		const char *pRatingSource = "NONE";
		bool HasMapDifficulty = false;
		if(IsKog)
		{
			const SKogMapMetadataResolution Resolution = ResolveKogMapMetadata(
				PassiveMetadata, HasPassiveMetadata, CachedMetadata, HasCachedMetadata, ServerCategoryMetadata, HasServerCategory);
			MapDifficulty = Resolution.m_Metadata;
			pCategorySource = Resolution.m_CategorySource;
			pRatingSource = Resolution.m_RatingSource;
			HasMapDifficulty = IsMapDifficultyMetadataUsable(MapDifficulty);
			if(MapSessionChanged && HasCachedMetadata && !CachedMetadata.m_Category.empty() && !MapDifficulty.m_Category.empty() &&
				CachedMetadata.m_Category != MapDifficulty.m_Category && std::strcmp(pCategorySource, "CACHE") != 0)
				;
		}
		else if(HasPassiveMetadata)
		{
			MapDifficulty = PassiveMetadata;
			pCategorySource = !MapDifficulty.m_Category.empty() ? "PASSIVE_SV_MAPINFO" : "NONE";
			pRatingSource = MapDifficulty.m_Stars >= 0 ? "PASSIVE_SV_MAPINFO" : "NONE";
			HasMapDifficulty = IsMapDifficultyMetadataUsable(MapDifficulty);
		}
		const char *pMetadataSource = !MapDifficulty.m_Category.empty() ? pCategorySource : pRatingSource;
		if(IsKog && MapSessionChanged && HasMapDifficulty && MapDifficulty.m_Stars < 0)
		{
			const SKogVoteRatingLookup Lookup = LookupKogVoteListRating(GameClient()->m_Voting, NewContext.m_Map.c_str());
			const char *pLookupStatus = Lookup.m_Accepted ? "ACCEPTED" : (Lookup.m_ExactNameMatches > 0 ? "REJECTED" : "NOT_FOUND");
			;
			if(Lookup.m_Accepted)
			{
				MapDifficulty.m_Stars = Lookup.m_Rating;
				pRatingSource = "KOG_VOTE_LIST";
				if(g_Config.m_Debug)
					;
			}
		}
		if(HasMapDifficulty)
		{
			NewContext.m_MapDifficulty = MapDifficulty.m_Category;
			NewContext.m_MapStars = MapDifficulty.m_Stars;
			if(IsKog && std::strcmp(pMetadataSource, "NONE") != 0)
				StoreKogMapMetadata(NewContext.m_Map.c_str(), MapDifficulty,
					std::strcmp(pCategorySource, "PASSIVE_SV_MAPINFO") == 0 || std::strcmp(pCategorySource, "SERVER_CATEGORY") == 0);
		}
		if(m_ServerContextKnown)
			RebindMapMetadataForIdentity(m_ServerContext, &NewContext);
		SMapDifficultyMetadata ResolvedMetadata;
		ResolvedMetadata.m_Category = NewContext.m_MapDifficulty;
		ResolvedMetadata.m_Stars = NewContext.m_MapStars;
		const bool HasResolvedMetadata = IsMapDifficultyMetadataUsable(ResolvedMetadata);
		const bool ActiveRunIdentityMatches = m_HasCurrentRun && m_CurrentRun.Context().m_ServerKey == NewContext.m_ServerKey && m_CurrentRun.Context().m_Map == NewContext.m_Map;
		std::string PreviousRunCategory;
		int PreviousRunRating = -1;
		if(ActiveRunIdentityMatches)
		{
			PreviousRunCategory = m_CurrentRun.Context().m_MapDifficulty;
			PreviousRunRating = m_CurrentRun.Context().m_MapStars;
		}
		if(ActiveRunIdentityMatches && HasResolvedMetadata)
		{
			const bool CurrentCategoryIsAuthoritative = std::strcmp(pCategorySource, "PASSIVE_SV_MAPINFO") == 0 || std::strcmp(pCategorySource, "SERVER_CATEGORY") == 0;
			const bool RunMetadataChanged = CurrentCategoryIsAuthoritative ? m_CurrentRun.UpdateAuthoritativeMapDifficultyMetadata(ResolvedMetadata) : m_CurrentRun.UpdateMapDifficultyMetadata(ResolvedMetadata);
			if(RunMetadataChanged && g_Config.m_Debug)
				;
		}
		if(g_Config.m_Debug && (MapSessionChanged || CategoryContextChanged))
		{
			const char *pStatus = !m_HasCurrentRun ? "REJECTED" : !ActiveRunIdentityMatches ? "REJECTED" : !HasResolvedMetadata ? "REJECTED" : "ACCEPTED";
			const char *pReason = !m_HasCurrentRun ? "NO_ACTIVE_RUN" : !ActiveRunIdentityMatches ? "RUN_IDENTITY_MISMATCH" : !HasResolvedMetadata ? "NO_RESOLVED_METADATA" : "RUNTIME_PROPAGATED_OR_UNCHANGED";
			;
		}
		if(g_Config.m_Debug && (MapSessionChanged || !m_ServerContextKnown || m_ServerContext.m_Map != NewContext.m_Map ||
			m_ServerContext.m_MapDifficulty != NewContext.m_MapDifficulty || m_ServerContext.m_MapStars != NewContext.m_MapStars))
			;
		if(g_Config.m_Debug && (MapSessionChanged || !m_ServerContextKnown || m_ServerContext.m_Map != NewContext.m_Map ||
			m_ServerContext.m_MapDifficulty != NewContext.m_MapDifficulty || m_ServerContext.m_MapStars != NewContext.m_MapStars))
			;
		;
		MaybeRequestKogMapInfo(NewContext, Client()->GameTick(0));
		const bool Changed = ServerChanged || MapChanged;
		if(pChanged)
			*pChanged = Changed;
		if(pMapChanged)
			*pMapChanged = MapChanged;
		m_ServerContext = std::move(NewContext);
		m_ServerContextKnown = true;
		RefreshImpactEligibility();
	}

	void CImpactSystem::UpdateSlotGenerations()
	{
		const int64_t Tick = CurrentTick();
		const int TickSpeed = m_HasCurrentRun ? m_CurrentRun.Context().m_TickSpeed : m_ServerContext.m_TickSpeed;
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			const auto &RawCurrent = RawCurrentObservation(GameClient(), ClientId);
			const auto &RawPrevious = RawPreviousObservation(GameClient(), ClientId);
			const bool Observed = HasImpactSlotObservation(GameClient(), ClientId);
			const bool WasActive = m_aSlotActive[ClientId];
			const bool HasUnfinalizedRunParticipant = m_HasCurrentRun && std::any_of(
				m_CurrentRun.Participants().begin(), m_CurrentRun.Participants().end(), [ClientId](const SParticipant &Participant) {
					return Participant.m_Id.m_ClientId == ClientId && !Participant.m_Finalized;
				});
			bool GenerationChanged = false;
			if(m_aPendingResetGenerationAdvance[ClientId] && !RawCurrent.m_FromRawCurrentSnapshot)
				m_aResetSawCharacterAbsence[ClientId] = true;

			if(Observed)
			{
				m_aSlotMissingSnapshots[ClientId] = 0;
				m_aSlotMissingSinceTick[ClientId] = -1;
				m_aSlotMissingLastTick[ClientId] = -1;
				if(!WasActive)
				{
					if(++m_aSlotGeneration[ClientId] == 0)
						m_aSlotGeneration[ClientId] = 1;
					GenerationChanged = true;
					m_aPendingResetGenerationAdvance[ClientId] = false;
					m_aResetSawCharacterAbsence[ClientId] = false;
				}
				else if(m_aPendingResetGenerationAdvance[ClientId] && m_aResetSawCharacterAbsence[ClientId] && RawCurrent.m_FromRawCurrentSnapshot)
				{
					if(++m_aSlotGeneration[ClientId] == 0)
						m_aSlotGeneration[ClientId] = 1;
					GenerationChanged = true;
					m_aPendingResetGenerationAdvance[ClientId] = false;
					m_aResetSawCharacterAbsence[ClientId] = false;
				}
				m_aSlotActive[ClientId] = true;
			}
			else if(WasActive || HasUnfinalizedRunParticipant)
			{
				if(m_aSlotMissingSinceTick[ClientId] < 0)
				{
					m_aSlotMissingSinceTick[ClientId] = Tick;
					m_aSlotMissingSnapshots[ClientId] = 1;
					m_aSlotMissingLastTick[ClientId] = Tick;
				}
				else if(Tick > m_aSlotMissingLastTick[ClientId])
				{
					++m_aSlotMissingSnapshots[ClientId];
					m_aSlotMissingLastTick[ClientId] = Tick;
				}
				if(IsParticipantDisconnectConfirmed(m_aSlotMissingSnapshots[ClientId], Tick - m_aSlotMissingSinceTick[ClientId], TickSpeed))
				{
					m_aSlotActive[ClientId] = false;
					m_aSlotDisconnectConfirmed[ClientId] = true;
					m_aPendingResetGenerationAdvance[ClientId] = false;
					m_aResetSawCharacterAbsence[ClientId] = false;
				}
			}

			const bool SlotChanged = m_aSlotActive[ClientId] != WasActive;
			if(g_Config.m_Debug && (SlotChanged || GenerationChanged))
			{
				const int TeamId = GameClient()->m_Teams.Team(ClientId);
				const bool TeamMember = m_aSlotActive[ClientId] && !IsImpactSpectator(GameClient(), ClientId) && IsValidImpactTeam(TeamId);
				const SParticipantId Participant{ClientId, m_aSlotGeneration[ClientId], ClientId == GameClient()->m_aLocalIds[1] && ClientId != GameClient()->m_aLocalIds[0]};
				const bool RosterMember = m_HasCurrentRun && m_CurrentRun.HasParticipant(Participant);
				const bool Started = m_HasCurrentRun && m_CurrentRun.HasStartedParticipant(Participant);
				const bool Engaged = m_HasCurrentRun && m_CurrentRun.IsParticipantEngaged(Participant);
				;
			}
		}
	}

	void CImpactSystem::ResetStartTracking()
	{
		m_aStartTrackingGeneration.fill(0);
		m_aStartTrackingTeam.fill(0);
		m_aDeferredStartGeneration.fill(0);
		m_aDeferredStartTeam.fill(0);
		m_aDeferredStartObservation.fill(false);
		m_aDeferredStartTick.fill(-1);
		m_aStartOnTile.fill(false);
		m_aStartLastCharacterTick.fill(-1);
		m_aStartDebugGeneration.fill(0);
	}

	void CImpactSystem::ResetDisabledStartObservations(bool BaselinePending)
	{
		m_aDisabledStartSeen.fill(false);
		m_aDisabledStartTeam.fill(0);
		m_aDisabledDeferredStart.fill(false);
		m_aDisabledDeferredStartTeam.fill(0);
		m_DisabledStartBaselinePending = BaselinePending;
	}

	bool CImpactSystem::SynchronizeLocalProcessingToggle()
	{
		const bool RequestedEnabled = g_Config.m_AmfImpactStatisticsAccess != 0;
		if(!m_LocalProcessingToggleInitialized)
		{
			m_LocalProcessingToggleInitialized = true;
			m_LastLocalProcessingEnabled = RequestedEnabled;
			return RequestedEnabled;
		}
		if(RequestedEnabled == m_LastLocalProcessingEnabled)
			return RequestedEnabled;

		if(!RequestedEnabled)
		{
			if(m_HasCurrentRun && m_CurrentRun.StartedParticipantCount() > 0)
				m_LocalRunEnableGate.LockForStartedRun(m_CurrentRun.Context().m_TeamId);
			if(m_HasCurrentRun)
				DiscardActiveAnalysis();
			m_vGameplayMessages.clear();
			m_vRecentNetworkMessages.clear();
			m_RunCompletionToast = {};
			m_LastLocalProcessingEnabled = false;
			ResetDisabledStartObservations();
			;
			return false;
		}

		// The config can be toggled between authoritative snapshots. Re-evaluate
		// the last raw current/previous pair before accepting enable, so a START
		// that arrived while disabled cannot slip through this frame boundary.
		if(Client()->State() == IClient::STATE_ONLINE)
			ObserveDisabledStartLifecycle();
		if(!m_LocalRunEnableGate.CanEnable())
		{
			g_Config.m_AmfImpactStatisticsAccess = 0;
			GameClient()->m_Menus.ShowAmfRunStatisticsEnableWarning();
			;
			return false;
		}

		m_LastLocalProcessingEnabled = true;
		ResetDisabledStartObservations();
		return true;
	}

	void CImpactSystem::ObserveDisabledStartLifecycle()
	{
		if(m_LocalRunEnableGate.m_RunLocked || Client()->State() != IClient::STATE_ONLINE || !GameClient()->m_GameInfo.m_Race)
		{
			if(!m_LocalRunEnableGate.m_RunLocked)
				ResetDisabledStartObservations();
			return;
		}

		if(m_DisabledStartBaselinePending)
		{
			// A server-confirmed reset creates a fresh pre-run baseline. Do not
			// mistake the reset teleport back onto the start tile for a new START.
			for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
			{
				const auto &RawCurrent = RawCurrentObservation(GameClient(), ClientId);
				if(GameClient()->m_Snap.m_apPlayerInfos[ClientId] == nullptr || !RawCurrent.m_FromRawCurrentSnapshot || IsImpactSpectator(GameClient(), ClientId))
					continue;
				m_aDisabledStartSeen[ClientId] = true;
				m_aDisabledStartTeam[ClientId] = GameClient()->m_Teams.Team(ClientId);
			}
			m_DisabledStartBaselinePending = false;
			return;
		}

		int SelectedTeamId = 0;
		for(const int ClientId : GameClient()->m_aLocalIds)
		{
			if(ClientId < 0 || ClientId >= MAX_CLIENTS || GameClient()->m_Snap.m_apPlayerInfos[ClientId] == nullptr ||
				!RawCurrentObservation(GameClient(), ClientId).m_FromRawCurrentSnapshot || IsImpactSpectator(GameClient(), ClientId))
				continue;
			const int TeamId = GameClient()->m_Teams.Team(ClientId);
			if(IsValidImpactTeam(TeamId))
			{
				SelectedTeamId = TeamId;
				break;
			}
		}
		if(!IsValidImpactTeam(SelectedTeamId))
		{
			ResetDisabledStartObservations();
			return;
		}

		int TeamMemberCount = 0;
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			if(GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr && !IsImpactSpectator(GameClient(), ClientId) &&
				GameClient()->m_Teams.Team(ClientId) == SelectedTeamId)
				++TeamMemberCount;
		}
		const bool TeamContextConfirmed = IsStartTeamContextUsable(SelectedTeamId, TeamMemberCount, false, SelectedTeamId) &&
			IsStartTeamMembershipConfirmed(SelectedTeamId, TeamMemberCount);

		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			const CNetObj_PlayerInfo *pInfo = GameClient()->m_Snap.m_apPlayerInfos[ClientId];
			const auto &RawCurrent = RawCurrentObservation(GameClient(), ClientId);
			const auto &RawPrevious = RawPreviousObservation(GameClient(), ClientId);
			if(pInfo == nullptr || !RawCurrent.m_FromRawCurrentSnapshot || IsImpactSpectator(GameClient(), ClientId))
			{
				m_aDisabledStartSeen[ClientId] = false;
				m_aDisabledStartTeam[ClientId] = 0;
				m_aDisabledDeferredStart[ClientId] = false;
				m_aDisabledDeferredStartTeam[ClientId] = 0;
				continue;
			}

			const int TeamId = GameClient()->m_Teams.Team(ClientId);
			if(m_aDisabledDeferredStart[ClientId] && m_aDisabledDeferredStartTeam[ClientId] != 0 &&
				m_aDisabledDeferredStartTeam[ClientId] != TeamId)
			{
				m_aDisabledDeferredStart[ClientId] = false;
				m_aDisabledDeferredStartTeam[ClientId] = 0;
			}
			const bool FirstReliableObservation = !m_aDisabledStartSeen[ClientId] || m_aDisabledStartTeam[ClientId] != TeamId;
			const bool PreviousCharacterKnown = RawPrevious.m_FromRawPreviousSnapshot;
			const vec2 Position(RawCurrent.m_Character.m_X, RawCurrent.m_Character.m_Y);
			const vec2 PreviousPosition(RawPrevious.m_Character.m_X, RawPrevious.m_Character.m_Y);
			const bool OnStartTile = GameClient()->RaceHelper()->IsStart(ClientId, Position, Position);
			const bool CrossedStart = PreviousCharacterKnown && GameClient()->RaceHelper()->IsStart(ClientId, PreviousPosition, Position);
			const bool StartSignal = IsStartObservationConfirmed(FirstReliableObservation, PreviousCharacterKnown, OnStartTile, CrossedStart, false);
			const bool DeferredStart = IsDeferredStartObservationConfirmed(m_aDisabledDeferredStart[ClientId], TeamContextConfirmed, false);
			const protocol7::CNetObj_PlayerInfoRace *pRaceInfo = Client()->IsSixup() ? Client()->m_TranslationContext.m_apPlayerInfosRace[ClientId] : nullptr;
			const bool AuthoritativeStart = IsAuthoritativeStartedParticipant(pInfo != nullptr, pRaceInfo != nullptr,
				pRaceInfo == nullptr ? -1 : pRaceInfo->m_RaceStartTick, CurrentTick(), TeamId, SelectedTeamId,
				TeamId == SelectedTeamId ? TeamMemberCount : 0, false);
			if(AuthoritativeStart || (TeamContextConfirmed && (StartSignal || DeferredStart)))
			{
				m_LocalRunEnableGate.LockForStartedRun(SelectedTeamId);
				;
				return;
			}
			if(StartSignal && !TeamContextConfirmed)
			{
				m_aDisabledDeferredStart[ClientId] = true;
				m_aDisabledDeferredStartTeam[ClientId] = TeamId;
			}
			m_aDisabledStartSeen[ClientId] = true;
			m_aDisabledStartTeam[ClientId] = TeamId;
		}
	}

	void CImpactSystem::DetectStartCrossings()
	{
		if(!GameClient()->m_GameInfo.m_Race)
		{
			ResetStartTracking();
			return;
		}
		STickEventBatch StartBatch;
		StartBatch.m_ServerTick = CurrentTick();
		int SelectedTeamId = m_HasCurrentRun ? m_CurrentRun.Context().m_TeamId : CurrentLocalTeamId();

		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			const auto &Character = GameClient()->m_Snap.m_aCharacters[ClientId];
			const auto &RawCurrent = RawCurrentObservation(GameClient(), ClientId);
			const auto &RawPrevious = RawPreviousObservation(GameClient(), ClientId);
			if(!m_aSlotActive[ClientId] || IsImpactSpectator(GameClient(), ClientId))
			{
				m_aStartTrackingGeneration[ClientId] = 0;
				m_aStartTrackingTeam[ClientId] = 0;
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
				m_aStartOnTile[ClientId] = false;
				m_aStartLastCharacterTick[ClientId] = -1;
				m_aStartDebugGeneration[ClientId] = 0;
				continue;
			}
			const uint32_t Generation = m_aSlotGeneration[ClientId];
			const int TeamId = GameClient()->m_Teams.Team(ClientId);
			const SParticipantId Participant{ClientId, Generation, ClientId == GameClient()->m_aLocalIds[1] && ClientId != GameClient()->m_aLocalIds[0]};
			const int StartRosterMemberCount = CountStartRosterMembers(TeamId);
			const bool CurrentRunMatchesTeam = m_HasCurrentRun && m_CurrentRun.Context().m_TeamId == TeamId;
			const bool AlreadyStarted = CurrentRunMatchesTeam && m_CurrentRun.HasStartedParticipant(Participant);
			const protocol7::CNetObj_PlayerInfoRace *pRaceInfo = Client()->IsSixup() ? Client()->m_TranslationContext.m_apPlayerInfosRace[ClientId] : nullptr;
			const int64_t RaceStartTick = pRaceInfo == nullptr ? -1 : pRaceInfo->m_RaceStartTick;
			if(IsAuthoritativeStartedParticipant(GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr, pRaceInfo != nullptr,
				RaceStartTick, StartBatch.m_ServerTick, TeamId, SelectedTeamId, StartRosterMemberCount, AlreadyStarted))
			{
				m_aStartTrackingGeneration[ClientId] = Generation;
				m_aStartTrackingTeam[ClientId] = TeamId;
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
				m_aStartOnTile[ClientId] = false;
				m_aStartLastCharacterTick[ClientId] = RawCurrent.m_FromRawCurrentSnapshot ? Character.m_Cur.m_Tick : -1;
				m_aStartDebugGeneration[ClientId] = Generation;
				;
				SImpactEvent Event;
				Event.m_EventId = m_NextEventId++;
				Event.m_Type = EImpactEventType::START_CROSSING;
				Event.m_Actor = Participant;
				Event.m_TeamId = TeamId;
				Event.m_ActorName = GameClient()->m_aClients[ClientId].m_aName;
				Event.m_StartTick = RaceStartTick;
				Event.m_ResolveTick = StartBatch.m_ServerTick;
				Event.m_Confirmed = true;
				StartBatch.m_vCandidates.push_back(std::move(Event));
				continue;
			}
			if(!RawCurrent.m_FromRawCurrentSnapshot)
				continue;

			// Team changes are a new personal-start context even when DDNet keeps the
			// same client slot generation. Do not let a start accepted in Team 5 be
			// reused when that slot later appears in Team 15.
			if(m_aStartTrackingGeneration[ClientId] == Generation && m_aStartTrackingTeam[ClientId] != 0 &&
				m_aStartTrackingTeam[ClientId] != TeamId)
			{
				m_aStartTrackingGeneration[ClientId] = 0;
				m_aStartTrackingTeam[ClientId] = 0;
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
				m_aStartOnTile[ClientId] = false;
				m_aStartLastCharacterTick[ClientId] = -1;
				m_aStartDebugGeneration[ClientId] = 0;
			}
			const vec2 PrevPos(Character.m_Prev.m_X, Character.m_Prev.m_Y);
			const vec2 Pos(RawCurrent.m_Character.m_X, RawCurrent.m_Character.m_Y);
			const bool PreviousCharacterKnown = RawPrevious.m_FromRawPreviousSnapshot;
			const bool OnStartTile = GameClient()->RaceHelper()->IsStart(ClientId, Pos, Pos);
			const bool PreviousOnStartTile = PreviousCharacterKnown && GameClient()->RaceHelper()->IsStart(ClientId, PrevPos, PrevPos);
			const int TeamMemberCount = StartRosterMemberCount;
			const bool TeamMembershipConfirmed = IsStartTeamMembershipConfirmed(TeamId, TeamMemberCount);
			const bool ExistingParticipantContext = m_HasCurrentRun &&
				TeamId == SelectedTeamId && m_CurrentRun.StartedParticipantCount() > 0;
			const bool HasValidTeam = IsStartTeamContextUsable(TeamId, TeamMemberCount, ExistingParticipantContext, SelectedTeamId);
			// HasParticipant is keyed by slot generation, while a participant's
			// personal Start is also scoped to the current DDNet team context.  Do
			// not let a stale participant from Team 5 make the same slot look
			// already-started after it has moved to Team 15 before the old run was
			// retired by the next complete snapshot.
			// ExistingParticipantContext keeps an established run usable across a
			// sparse roster snapshot, but it must not promote a new personal Start.
			// A new Start is accepted only after the current non-zero team is
			// observed with the authoritative two-member roster.
			const bool StartTeamContextConfirmed = HasValidTeam && TeamMembershipConfirmed;
			// Team 0 means that the character/start observation arrived before the
			// team-state snapshot. It is intentionally compatible with the first
			// later non-zero team for this slot generation; a known non-zero team is
			// only compatible with that same team context.
			if(m_aDeferredStartGeneration[ClientId] == Generation && m_aDeferredStartObservation[ClientId] &&
				m_aDeferredStartTeam[ClientId] != 0 && TeamId != 0 && m_aDeferredStartTeam[ClientId] != TeamId)
			{
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
			}
			const bool DeferredStartObservation = m_aDeferredStartGeneration[ClientId] == Generation &&
				(m_aDeferredStartTeam[ClientId] == 0 || m_aDeferredStartTeam[ClientId] == TeamId) &&
				m_aDeferredStartObservation[ClientId];
			const bool FirstReliableObservation = m_aStartTrackingGeneration[ClientId] != Generation;
			const bool CrossedStart = PreviousCharacterKnown && GameClient()->RaceHelper()->IsStart(ClientId, PrevPos, Pos);
			const bool StartSignal = IsStartObservationConfirmed(FirstReliableObservation, PreviousCharacterKnown, OnStartTile, CrossedStart, AlreadyStarted);
			const bool StartCandidate = StartSignal && StartTeamContextConfirmed;
			const bool DeferredStartCandidate = IsDeferredStartObservationConfirmed(DeferredStartObservation, StartTeamContextConfirmed, AlreadyStarted);
			const bool StartTileChanged = OnStartTile != m_aStartOnTile[ClientId];
			const bool ShouldLogStartObservation = m_aStartDebugGeneration[ClientId] != Generation || StartTileChanged || (CrossedStart && !AlreadyStarted) || DeferredStartObservation;
			auto LogStartObservation = [&](const char *pResult) {
				if(!ShouldLogStartObservation)
					return;
				const vec2 LoggedPrevPos = PreviousCharacterKnown ? PrevPos : vec2(-1.0f, -1.0f);
				;
				m_aStartDebugGeneration[ClientId] = Generation;
			};
			if(m_aStartTrackingGeneration[ClientId] != Generation)
			{
				// A deferred remote Start is not accepted merely because one snapshot
				// happens to carry a non-zero team id. Wait for the same team to be
				// confirmed by the normal two-member roster gate; this keeps a sparse
				// team-state update from binding the Start to the wrong run context.
				if(DeferredStartObservation && AlreadyStarted)
				{
					m_aStartTrackingGeneration[ClientId] = Generation;
					m_aStartTrackingTeam[ClientId] = TeamId;
					m_aDeferredStartGeneration[ClientId] = 0;
					m_aDeferredStartTeam[ClientId] = 0;
					m_aDeferredStartObservation[ClientId] = false;
					m_aDeferredStartTick[ClientId] = -1;
					LogStartObservation("already_started");
				}
				if(DeferredStartCandidate)
				{
					const int64_t DeferredStartTick = m_aDeferredStartTick[ClientId] >= 0 ? m_aDeferredStartTick[ClientId] : StartBatch.m_ServerTick;
					LogStartObservation("accepted_deferred");
					if(g_Config.m_Debug)
						log_debug("amf-impact", "deferred start candidate accepted client=%d generation=%u team=%d team_member=1 start_tile=0 started=0 eligible=1 reason='first start observation preceded valid team context'", ClientId, Generation, TeamId);
					;
					m_aStartTrackingGeneration[ClientId] = Generation;
					m_aStartTrackingTeam[ClientId] = TeamId;
					m_aStartOnTile[ClientId] = OnStartTile;
					m_aStartLastCharacterTick[ClientId] = Character.m_Cur.m_Tick;
					m_aDeferredStartGeneration[ClientId] = 0;
					m_aDeferredStartTeam[ClientId] = 0;
					m_aDeferredStartObservation[ClientId] = false;
					m_aDeferredStartTick[ClientId] = -1;
					SImpactEvent Event;
					Event.m_EventId = m_NextEventId++;
					Event.m_Type = EImpactEventType::START_CROSSING;
					Event.m_Actor = Participant;
					Event.m_TeamId = TeamId;
					Event.m_ActorName = GameClient()->m_aClients[ClientId].m_aName;
					Event.m_StartTick = DeferredStartTick;
					Event.m_ResolveTick = DeferredStartTick;
					Event.m_Confirmed = true;
					StartBatch.m_vCandidates.push_back(std::move(Event));
					continue;
				}
				// Do not consume the first observation before the authoritative
				// DDNet team state is available. A remote player can be present on
				// the start tile in the character snapshot one tick before
				// SV_TEAMSSTATE assigns the non-zero team. Keeping the generation
				// untracked lets that same current start condition register once
				// the ordinary team metadata becomes valid.
				if(!StartTeamContextConfirmed)
				{
					LogStartObservation(StartSignal ? "deferred" : "not_start");
					if(StartSignal && g_Config.m_Debug)
						log_debug("amf-impact", "start observation deferred client=%d generation=%u team=%d reason='team context not yet valid'", ClientId, Generation, TeamId);
					if(StartSignal)
						;
					if(StartSignal)
					{
						m_aDeferredStartGeneration[ClientId] = Generation;
						m_aDeferredStartTeam[ClientId] = TeamId;
						m_aDeferredStartObservation[ClientId] = true;
						m_aDeferredStartTick[ClientId] = StartBatch.m_ServerTick;
					}
					continue;
				}
				// A first reliable snapshot on the authoritative start condition is a
				// valid crossing. There is no previous object to use for a delta yet.
				m_aStartTrackingGeneration[ClientId] = Generation;
				m_aStartTrackingTeam[ClientId] = TeamId;
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
				m_aStartOnTile[ClientId] = OnStartTile;
				m_aStartLastCharacterTick[ClientId] = Character.m_Cur.m_Tick;
				if(IsStartObservationConfirmed(FirstReliableObservation, PreviousCharacterKnown, OnStartTile, CrossedStart, AlreadyStarted) && HasValidTeam)
				{
					LogStartObservation("accepted");
					if(g_Config.m_Debug)
						log_debug("amf-impact", "start candidate accepted client=%d generation=%u team=%d team_member=1 start_tile=%d started=0 eligible=1 first_current=%d crossed=%d", ClientId, Generation, TeamId, OnStartTile ? 1 : 0, RawPrevious.m_FromRawPreviousSnapshot ? 0 : 1, CrossedStart ? 1 : 0);
					;
					SImpactEvent Event;
					Event.m_EventId = m_NextEventId++;
					Event.m_Type = EImpactEventType::START_CROSSING;
					Event.m_Actor = Participant;
					Event.m_TeamId = TeamId;
					Event.m_ActorName = GameClient()->m_aClients[ClientId].m_aName;
					Event.m_StartTick = StartBatch.m_ServerTick;
					Event.m_ResolveTick = StartBatch.m_ServerTick;
					Event.m_Confirmed = true;
					StartBatch.m_vCandidates.push_back(std::move(Event));
				}
				else if(StartSignal && g_Config.m_Debug)
				{
					LogStartObservation(AlreadyStarted ? "already_started" : "rejected_team");
					log_debug("amf-impact", "start candidate rejected client=%d generation=%u team=%d start_tile=%d started=%d reason='%s'", ClientId, Generation, TeamId,
						OnStartTile ? 1 : 0, AlreadyStarted ? 1 : 0, AlreadyStarted ? "already started" : "invalid or different team");
				}
				else if(StartSignal)
				{
					LogStartObservation(AlreadyStarted ? "already_started" : "rejected_team");
					;
				}
				else
					LogStartObservation("not_start");
				continue;
			}
			// A generation may already have a movement baseline when the current
			// snapshot exposes a real Start crossing, but the roster/team snapshot can
			// still be incomplete. Keep that evidence instead of taking the rejecting
			// branch below. It is consumed only after the same team has a confirmed
			// two-member roster.
			if(StartSignal && !StartTeamContextConfirmed)
			{
				LogStartObservation("deferred");
				if(g_Config.m_Debug)
					log_debug("amf-impact", "start observation deferred client=%d generation=%u team=%d reason='team context not yet valid after movement baseline'", ClientId, Generation, TeamId);
				;
				m_aDeferredStartGeneration[ClientId] = Generation;
				m_aDeferredStartTeam[ClientId] = TeamId;
				m_aDeferredStartObservation[ClientId] = true;
				if(m_aDeferredStartTick[ClientId] < 0)
					m_aDeferredStartTick[ClientId] = StartBatch.m_ServerTick;
				m_aStartOnTile[ClientId] = OnStartTile;
				continue;
			}
			if(DeferredStartObservation && AlreadyStarted)
			{
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
				LogStartObservation("already_started");
			}
			if(DeferredStartCandidate)
			{
				const int64_t DeferredStartTick = m_aDeferredStartTick[ClientId] >= 0 ? m_aDeferredStartTick[ClientId] : StartBatch.m_ServerTick;
				LogStartObservation("accepted_deferred");
				if(g_Config.m_Debug)
					log_debug("amf-impact", "deferred start candidate accepted client=%d generation=%u team=%d team_member=1 start_tile=%d started=0 eligible=1 reason='first start observation preceded valid team context'", ClientId, Generation, TeamId, OnStartTile ? 1 : 0);
				;
				m_aStartTrackingTeam[ClientId] = TeamId;
				m_aStartOnTile[ClientId] = OnStartTile;
				m_aStartLastCharacterTick[ClientId] = Character.m_Cur.m_Tick;
				m_aDeferredStartGeneration[ClientId] = 0;
				m_aDeferredStartTeam[ClientId] = 0;
				m_aDeferredStartObservation[ClientId] = false;
				m_aDeferredStartTick[ClientId] = -1;
				SImpactEvent Event;
				Event.m_EventId = m_NextEventId++;
				Event.m_Type = EImpactEventType::START_CROSSING;
				Event.m_Actor = Participant;
				Event.m_TeamId = TeamId;
				Event.m_ActorName = GameClient()->m_aClients[ClientId].m_aName;
				Event.m_StartTick = DeferredStartTick;
				Event.m_ResolveTick = DeferredStartTick;
				Event.m_Confirmed = true;
				StartBatch.m_vCandidates.push_back(std::move(Event));
				continue;
			}
			if(m_aStartLastCharacterTick[ClientId] == Character.m_Cur.m_Tick && !StartCandidate)
			{
				LogStartObservation(AlreadyStarted ? "already_started" : "not_start");
				continue;
			}
			m_aStartLastCharacterTick[ClientId] = Character.m_Cur.m_Tick;

			if(StartCandidate)
			{
				LogStartObservation("accepted");
				if(g_Config.m_Debug)
					log_debug("amf-impact", "start candidate accepted client=%d generation=%u team=%d team_member=1 start_tile=%d started=0 eligible=1 crossed=%d current_character=%d previous_character=%d", ClientId, Generation, TeamId, OnStartTile ? 1 : 0, CrossedStart ? 1 : 0, RawCurrent.m_FromRawCurrentSnapshot ? 1 : 0, RawPrevious.m_FromRawPreviousSnapshot ? 1 : 0);
				;
				SImpactEvent Event;
				Event.m_EventId = m_NextEventId++;
				Event.m_Type = EImpactEventType::START_CROSSING;
				Event.m_Actor = Participant;
				Event.m_TeamId = TeamId;
				Event.m_ActorName = GameClient()->m_aClients[ClientId].m_aName;
				Event.m_StartTick = StartBatch.m_ServerTick;
				Event.m_ResolveTick = StartBatch.m_ServerTick;
				Event.m_Confirmed = true;
				StartBatch.m_vCandidates.push_back(std::move(Event));
			}
			else if(StartSignal && g_Config.m_Debug)
			{
				LogStartObservation(AlreadyStarted ? "already_started" : "rejected_team");
				log_debug("amf-impact", "start candidate rejected client=%d generation=%u team=%d reason='%s'", ClientId, Generation, TeamId,
					AlreadyStarted ? "already started" : !IsValidImpactTeam(TeamId) ? "invalid team" : "different run team");
			}
			else if(StartSignal)
			{
				LogStartObservation(AlreadyStarted ? "already_started" : "rejected_team");
				;
			}
			else
				LogStartObservation("not_start");
			m_aStartOnTile[ClientId] = OnStartTile;
		}

		if(!StartBatch.m_vCandidates.empty())
			SubmitTickEventBatch(StartBatch);
	}

	void CImpactSystem::UpdateConfirmedParticipants()
	{
		if(!m_HasCurrentRun)
		{
			m_aSlotDisconnectConfirmed.fill(false);
			return;
		}
		if(m_CurrentRun.StartedParticipantCount() > 0)
			ReconcileCurrentTeamRoster(CurrentTick());
		for(const SParticipant &Participant : m_CurrentRun.Participants())
			if(!Participant.m_Finalized)
				CaptureParticipantCosmetics(Participant.m_Id);
		STickEventBatch PresenceBatch;
		PresenceBatch.m_ServerTick = CurrentTick();
		for(const SParticipant &Participant : m_CurrentRun.Participants())
		{
			if(Participant.m_Finalized)
				continue;
			const int ClientId = Participant.m_Id.m_ClientId;
			if(ClientId >= 0 && ClientId < MAX_CLIENTS &&
				(m_aSlotDisconnectConfirmed[ClientId] ||
					(m_aSlotActive[ClientId] && m_aSlotGeneration[ClientId] != Participant.m_Id.m_SlotGeneration)))
			{
				FinalizeParticipant(Participant.m_Id, PresenceBatch.m_ServerTick, false);
				continue;
			}
			bool Present = false;
			const char *pName = nullptr;
			if(ClientId >= 0 && ClientId < MAX_CLIENTS && m_aSlotActive[ClientId] && m_aSlotGeneration[ClientId] == Participant.m_Id.m_SlotGeneration)
			{
				Present = !IsImpactSpectator(GameClient(), ClientId) &&
					IsValidImpactTeam(m_CurrentRun.Context().m_TeamId) &&
					GameClient()->m_Teams.Team(ClientId) == m_CurrentRun.Context().m_TeamId;
				if(GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr)
					pName = GameClient()->m_aClients[ClientId].m_aName;
			}
			if(pName != nullptr)
				m_CurrentRun.UpdateParticipantName(Participant.m_Id, pName);
			if(Present != Participant.m_Present)
			{
				;
				SImpactEvent Event;
				Event.m_EventId = m_NextEventId++;
				Event.m_Type = EImpactEventType::PARTICIPANT_PRESENCE;
				Event.m_Actor = Participant.m_Id;
				Event.m_Confirmed = true;
				Event.m_Present = Present;
				Event.m_StartTick = PresenceBatch.m_ServerTick;
				Event.m_ResolveTick = PresenceBatch.m_ServerTick;
				PresenceBatch.m_vCandidates.push_back(std::move(Event));
			}
		}
		if(!PresenceBatch.m_vCandidates.empty())
			SubmitTickEventBatch(PresenceBatch);
		m_aSlotDisconnectConfirmed.fill(false);
	}

	void CImpactSystem::CaptureParticipantCosmetics(const SParticipantId &Participant)
	{
		if(!m_HasCurrentRun || m_CurrentRun.IsFinalized() || !Participant.IsValid())
			return;
		const int ClientId = Participant.m_ClientId;
		if(ClientId < 0 || ClientId >= MAX_CLIENTS || !m_aSlotActive[ClientId] ||
			m_aSlotGeneration[ClientId] != Participant.m_SlotGeneration ||
			GameClient()->m_Snap.m_apPlayerInfos[ClientId] == nullptr ||
			IsImpactSpectator(GameClient(), ClientId) ||
			GameClient()->m_Teams.Team(ClientId) != m_CurrentRun.Context().m_TeamId)
			return;

		const CGameClient::CClientData &ClientData = GameClient()->m_aClients[ClientId];
		if(!CSkin::IsValidName(ClientData.m_aSkinName))
			return;
		SParticipantCosmeticSnapshot Cosmetics;
		Cosmetics.m_Available = true;
		Cosmetics.m_SkinName = ClientData.m_aSkinName;
		Cosmetics.m_UseCustomColor = ClientData.m_UseCustomColor != 0;
		Cosmetics.m_ColorBody = ClientData.m_ColorBody;
		Cosmetics.m_ColorFeet = ClientData.m_ColorFeet;
		auto It = std::find_if(m_vRunParticipantCosmetics.begin(), m_vRunParticipantCosmetics.end(), [&Participant](const SRunParticipantCosmetic &Entry) {
			return Entry.m_Id == Participant;
		});
		if(It == m_vRunParticipantCosmetics.end())
			m_vRunParticipantCosmetics.push_back({Participant, std::move(Cosmetics)});
		else
			It->m_Cosmetics = std::move(Cosmetics);
	}

	void CImpactSystem::CopyParticipantCosmeticsToSnapshot(SRunSnapshot *pSnapshot) const
	{
		if(pSnapshot == nullptr)
			return;
		for(SParticipant &Participant : pSnapshot->m_vParticipants)
		{
			const auto It = std::find_if(m_vRunParticipantCosmetics.begin(), m_vRunParticipantCosmetics.end(), [&Participant](const SRunParticipantCosmetic &Entry) {
				return Entry.m_Id == Participant.m_Id;
			});
			if(It != m_vRunParticipantCosmetics.end())
				Participant.m_Cosmetics = It->m_Cosmetics;
		}
	}

	void CImpactSystem::RestoreParticipantCosmeticsFromSnapshot(const SRunSnapshot &SnapshotData)
	{
		m_vRunParticipantCosmetics.clear();
		for(const SParticipant &Participant : SnapshotData.m_vParticipants)
			if(Participant.m_Cosmetics.m_Available)
				m_vRunParticipantCosmetics.push_back({Participant.m_Id, Participant.m_Cosmetics});
	}

	void CImpactSystem::FinalizeParticipant(const SParticipantId &Participant, int64_t Tick, bool IsReset, uint64_t ResetMessageId, int ResetTeamId)
	{
		if(!m_HasCurrentRun || !m_CurrentRun.HasParticipant(Participant) || m_CurrentRun.IsParticipantFinalized(Participant))
			return;
		CImpactKillProfileScope Profile("participant-finalize", m_CurrentRun.RunId());
		CaptureParticipantCosmetics(Participant);
		SImpactEvent Event;
		Event.m_Type = EImpactEventType::PARTICIPANT_FINALIZED;
		Event.m_Actor = Participant;
		Event.m_TeamId = m_CurrentRun.Context().m_TeamId;
		Event.m_StartTick = Tick;
		Event.m_ResolveTick = Tick;
		Event.m_Confirmed = true;
		Event.m_CausalReason = IsReset ? "confirmed participant self-reset" : "participant absent from authoritative server roster";
		STickEventBatch Batch;
		Batch.m_ServerTick = Tick;
		Batch.m_vCandidates.push_back(std::move(Event));
		if(!SubmitTickEventBatch(Batch) || !m_CurrentRun.IsParticipantFinalized(Participant))
			return;

		// Reuse Phase2's existing participant-boundary path so pending attribution
		// and old observed character context cannot cross this finalized identity.
		SImpactGameplayMessage Disconnect;
		Disconnect.m_MessageId = m_NextGameplayMessageId++;
		Disconnect.m_Type = EImpactGameplayMessageType::DISCONNECT;
		Disconnect.m_ServerTick = Tick;
		Disconnect.m_Confirmed = true;
		Disconnect.m_ClientId = Participant.m_ClientId;
		Disconnect.m_Target = Participant;
		if(m_vGameplayMessages.size() >= 64)
			m_vGameplayMessages.erase(m_vGameplayMessages.begin());
		m_vGameplayMessages.push_back(std::move(Disconnect));

		if(IsReset && Participant.m_ClientId >= 0 && Participant.m_ClientId < MAX_CLIENTS &&
			m_aSlotGeneration[Participant.m_ClientId] == Participant.m_SlotGeneration)
		{
			m_aPendingResetGenerationAdvance[Participant.m_ClientId] = true;
			m_aResetSawCharacterAbsence[Participant.m_ClientId] =
				!RawCurrentObservation(GameClient(), Participant.m_ClientId).m_FromRawCurrentSnapshot;

			// Every client freezes the same participant in the shared run. Only the
			// resetter's own client needs a separate save decision for its final view.
			const bool LocalResetter = Participant.m_ClientId == GameClient()->m_aLocalIds[0] ||
				Participant.m_ClientId == GameClient()->m_aLocalIds[1];
			if(LocalResetter)
			{
				SRunSnapshot ResetSnapshot;
				const uint64_t SnapshotRunId = m_NextRunId;
				if(m_CurrentRun.MakeParticipantResetSnapshot(Participant, SnapshotRunId, Tick, time_timestamp(), &ResetSnapshot))
				{
					CopyParticipantCosmeticsToSnapshot(&ResetSnapshot);
					++m_NextRunId;
					FinalizeRunSnapshot(ResetSnapshot, false);
					m_LocalResetSnapshot.m_RunId = SnapshotRunId;
					m_LocalResetSnapshot.m_SourceRunId = m_CurrentRun.RunId();
					m_LocalResetSnapshot.m_Participant = Participant;
					m_LocalResetSnapshot.m_TeamId = ResetTeamId;
					m_LocalResetSnapshot.m_ServerTick = Tick;
					m_LocalResetSnapshot.m_ResetMessageId = ResetMessageId;
					// The cut snapshot has its own immutable archive identity; persist
					// the advanced allocator while retaining the live team's checkpoint.
					SaveActiveCheckpoint(true);
				}
			}
		}
	}

	void CImpactSystem::EnsureRun(int TeamId)
	{
		if(m_HasCurrentRun || !m_ServerContextKnown || !IsValidImpactTeam(TeamId))
			return;
		// Never block server entry on history parsing. A valid compact index is
		// required before allocating a persistent RunId.
		if(!m_HistoryIndexReady)
			return;
		m_ServerContext.m_TeamId = TeamId;
		m_CurrentRun.Initialize(m_NextRunId++, m_ServerContext);
		m_Phase2.Reset();
		m_Phase2.SetRunContext(m_CurrentRun.RunId(), TeamId);
		m_HasCurrentRun = true;
		if(g_Config.m_Debug)
			;
	}

	void CImpactSystem::ReconcileCurrentTeamRoster(int64_t Tick, const STickEventBatch *pStartBatch)
	{
		if(!m_HasCurrentRun || m_CurrentRun.IsFinalized() || !IsValidImpactTeam(m_CurrentRun.Context().m_TeamId))
			return;
		const int TeamId = m_CurrentRun.Context().m_TeamId;
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			if(!IsCurrentTeamRosterEntry(m_aSlotActive[ClientId], GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr,
				IsImpactSpectator(GameClient(), ClientId), GameClient()->m_Teams.Team(ClientId), TeamId, m_aSlotGeneration[ClientId]))
				continue;
			const bool IsDummy = ClientId == GameClient()->m_aLocalIds[1] && ClientId != GameClient()->m_aLocalIds[0];
			const SParticipantId Participant{ClientId, m_aSlotGeneration[ClientId], IsDummy};
			m_CurrentRun.AddRosterMember(Participant, GameClient()->m_aClients[ClientId].m_aName, Tick,
				m_CurrentRun.StartedParticipantCount() == 0 ? "current exact-team roster at first canonical START" : "late exact-team roster discovery");
		}
		if(pStartBatch == nullptr)
			return;
		for(const SImpactEvent &Event : pStartBatch->m_vCandidates)
		{
			if(!Event.m_Confirmed || Event.m_Type != EImpactEventType::START_CROSSING || Event.m_TeamId != TeamId || !Event.m_Actor.IsValid())
				continue;
			m_CurrentRun.AddRosterMember(Event.m_Actor, Event.m_ActorName.c_str(), Tick, "canonical START actor in current-run batch");
		}
	}

	int CImpactSystem::CurrentLocalTeamId() const
	{
		const auto LocalTeamForClient = [this](int ClientId) {
			if(ClientId < 0 || ClientId >= MAX_CLIENTS)
				return 0;
			// PlayerInfo/team state can outlive a disconnected or replaced local
			// character for a sparse snapshot. A current Character is the required
			// local presence signal; remote participant continuity is handled by
			// UpdateSlotGenerations.
			return LocalParticipationTeamForSlot(GameClient()->m_Teams.Team(ClientId), m_aSlotActive[ClientId],
				IsImpactSpectator(GameClient(), ClientId), RawCurrentObservation(GameClient(), ClientId).m_FromRawCurrentSnapshot);
		};
		return SelectLocalParticipationTeam(LocalTeamForClient(GameClient()->m_aLocalIds[0]), LocalTeamForClient(GameClient()->m_aLocalIds[1]));
	}

	int CImpactSystem::CountTeamMembers(int TeamId) const
	{
		if(!IsValidImpactTeam(TeamId))
			return 0;
		int Count = 0;
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			if(m_aSlotActive[ClientId] && RawCurrentObservation(GameClient(), ClientId).m_FromRawCurrentSnapshot &&
				!IsImpactSpectator(GameClient(), ClientId) && GameClient()->m_Teams.Team(ClientId) == TeamId)
				++Count;
		}
		return Count;
	}

	int CImpactSystem::CountStartRosterMembers(int TeamId) const
	{
		if(!IsValidImpactTeam(TeamId))
			return 0;
		int Count = 0;
		for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
		{
			// PlayerInfo and DDNet team state are not camera-clipped with the
			// character snapshot. They prove roster membership, but do not prove a
			// participant Start; that still requires either a real crossing or the
			// server-authored sixup RaceStartTick checked above.
			if(m_aSlotActive[ClientId] && GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr &&
				!IsImpactSpectator(GameClient(), ClientId) && GameClient()->m_Teams.Team(ClientId) == TeamId)
				++Count;
		}
		return Count;
	}

	const CImpactRun *CImpactSystem::LocalViewRun() const
	{
		if(!m_HasCurrentRun)
			return nullptr;
		const int LocalClientId = GameClient()->m_aLocalIds[g_Config.m_ClDummy ? 1 : 0];
		return IsLocalRunViewFinalized(m_CurrentRun, LocalClientId) ? nullptr : &m_CurrentRun;
	}

	const SRunSnapshot *CImpactSystem::LocalResetSnapshot()
	{
		if(m_LocalResetSnapshot.m_RunId == 0)
			return nullptr;
		if(const SRunSnapshot *pPending = PendingSaveRun(m_LocalResetSnapshot.m_RunId))
			return pPending;
	return HistoryRun(m_LocalResetSnapshot.m_RunId);
	}

	int CImpactSystem::TeamMemberCount() const
	{
		const int TeamId = m_HasCurrentRun ? m_CurrentRun.Context().m_TeamId : CurrentLocalTeamId();
		return CountTeamMembers(TeamId);
	}

	int CImpactSystem::StartedParticipantCount() const
	{
		return m_HasCurrentRun ? m_CurrentRun.StartedParticipantCount() : 0;
	}

	int CImpactSystem::EngagedParticipantCount() const
	{
		return m_HasCurrentRun ? m_CurrentRun.EngagedParticipantCount() : 0;
	}

	int CImpactSystem::EligibleParticipantCount() const
	{
		return m_HasCurrentRun ? m_CurrentRun.EligibleParticipantCount() : 0;
	}

	void CImpactSystem::DebugLogUiFallValue(const SParticipantId &Participant, int Falls)
	{
		if(!g_Config.m_Debug || !Participant.IsValid() || Participant.m_ClientId < 0 || Participant.m_ClientId >= MAX_CLIENTS)
			return;
		const int ClientId = Participant.m_ClientId;
		if(m_aLastDebugUiFallGeneration[ClientId] == Participant.m_SlotGeneration && m_aLastDebugUiFalls[ClientId] == Falls)
			return;
		m_aLastDebugUiFallGeneration[ClientId] = Participant.m_SlotGeneration;
		m_aLastDebugUiFalls[ClientId] = Falls;
		;
	}

	bool CImpactSystem::CanCollect() const
	{
		return m_EngineActive && m_ServerContextKnown;
	}

	bool CImpactSystem::HasConfirmedStart(const STickEventBatch &Batch) const
	{
		for(const SImpactEvent &Event : Batch.m_vCandidates)
			if(Event.m_Confirmed && Event.m_Type == EImpactEventType::START_CROSSING)
				return true;
		return false;
	}

	bool CImpactSystem::HasStartForCurrentParticipant(const STickEventBatch &Batch) const
	{
		if(!m_HasCurrentRun)
			return false;
		for(const SImpactEvent &Event : Batch.m_vCandidates)
			if(Event.m_Confirmed && Event.m_Type == EImpactEventType::START_CROSSING && m_CurrentRun.HasStartedParticipant(Event.m_Actor))
				return true;
		return false;
	}

	int CImpactSystem::PendingSaveSecondsRemaining() const
	{
		if(m_vPendingSaveRuns.empty())
			return 0;
		return PendingSaveSecondsRemaining(m_vPendingSaveRuns.front().m_Snapshot.m_RunId);
	}

	std::vector<uint64_t> CImpactSystem::PendingSaveRunIds()
	{
		ExpirePendingSaveRuns();
		std::vector<uint64_t> vRunIds;
		vRunIds.reserve(m_vPendingSaveRuns.size());
		for(const SPendingSaveRun &Pending : m_vPendingSaveRuns)
			vRunIds.push_back(Pending.m_Snapshot.m_RunId);
		return vRunIds;
}

	const SRunSnapshot *CImpactSystem::PendingSaveRun(uint64_t RunId) const
	{
		if(RunId == 0)
			return nullptr;
		const auto It = std::find_if(m_vPendingSaveRuns.begin(), m_vPendingSaveRuns.end(), [RunId](const SPendingSaveRun &Pending) {
			return Pending.m_Snapshot.m_RunId == RunId;
		});
		return It == m_vPendingSaveRuns.end() ? nullptr : &It->m_Snapshot;
}

	int CImpactSystem::PendingSaveSecondsRemaining(uint64_t RunId) const
	{
		const auto It = std::find_if(m_vPendingSaveRuns.begin(), m_vPendingSaveRuns.end(), [RunId](const SPendingSaveRun &Pending) {
			return Pending.m_Snapshot.m_RunId == RunId;
		});
		if(It == m_vPendingSaveRuns.end())
			return 0;
		const int64_t Remaining = It->m_Deadline - time_get();
		if(Remaining <= 0)
			return 0;
		const int64_t Frequency = std::max<int64_t>(1, time_freq());
		return static_cast<int>((Remaining + Frequency - 1) / Frequency);
	}

	bool CImpactSystem::HistoryContainsRun(uint64_t RunId)
	{
		if(RunId == 0)
			return false;
		if(std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RunId) != m_vPendingHistoryDeletes.end())
			return false;
		const bool InHistory = std::any_of(m_vPersistentHistoryIndex.begin(), m_vPersistentHistoryIndex.end(), [RunId](const SRunHistoryIndexEntry &Entry) {
			return Entry.m_Summary.m_RunId == RunId;
		});
		return InHistory || std::any_of(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [RunId](const SRunSnapshot &SnapshotData) {
			return SnapshotData.m_RunId == RunId;
		});
	}

	void CImpactSystem::RebuildVisibleHistoryIndex()
	{
		m_vHistoryIndex = m_vPersistentHistoryIndex;
		for(const SRunSnapshot &SnapshotData : m_vPendingHistoryRuns)
		{
			if(std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), SnapshotData.m_RunId) != m_vPendingHistoryDeletes.end())
				continue;
			const bool AlreadyStored = std::any_of(m_vPersistentHistoryIndex.begin(), m_vPersistentHistoryIndex.end(), [&SnapshotData](const SRunHistoryIndexEntry &Entry) {
				return Entry.m_Summary.m_RunId == SnapshotData.m_RunId;
			});
			if(AlreadyStored)
				continue;
			SRunHistoryIndexEntry Entry;
			SRunSnapshot &Summary = Entry.m_Summary;
			Summary.m_RunId = SnapshotData.m_RunId;
			Summary.m_RunUid = SnapshotData.m_RunUid;
			Summary.m_Context.m_ServerName = SnapshotData.m_Context.m_ServerName;
			Summary.m_Context.m_Map = SnapshotData.m_Context.m_Map;
			Summary.m_Context.m_MapDifficulty = SnapshotData.m_Context.m_MapDifficulty;
			Summary.m_Context.m_MapStars = SnapshotData.m_Context.m_MapStars;
			Summary.m_Context.m_TickSpeed = SnapshotData.m_Context.m_TickSpeed;
			Summary.m_State = SnapshotData.m_State;
			Summary.m_Result = SnapshotData.m_Result;
			Summary.m_RunStartedTick = SnapshotData.m_RunStartedTick;
			Summary.m_ActiveAnalysisTicks = SnapshotData.m_ActiveAnalysisTicks;
			Summary.m_EndTick = SnapshotData.m_EndTick;
			Summary.m_AuthoritativeFinishTimeMillis = SnapshotData.m_AuthoritativeFinishTimeMillis;
			Summary.m_SavedAt = SnapshotData.m_SavedAt;
			Entry.m_ParticipantCount = SnapshotData.m_vParticipants.size();
			Entry.m_PendingPersistence = true;
			m_vHistoryIndex.push_back(std::move(Entry));
		}
		if(!m_vPendingHistoryDeletes.empty())
			m_vHistoryIndex.erase(std::remove_if(m_vHistoryIndex.begin(), m_vHistoryIndex.end(), [this](const SRunHistoryIndexEntry &Entry) {
				return std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), Entry.m_Summary.m_RunId) != m_vPendingHistoryDeletes.end();
			}), m_vHistoryIndex.end());
	}

	void CImpactSystem::RemovePendingHistoryRun(uint64_t RunId)
	{
		m_vPendingHistoryRuns.erase(std::remove_if(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [RunId](const SRunSnapshot &SnapshotData) {
			return SnapshotData.m_RunId == RunId;
		}), m_vPendingHistoryRuns.end());
	}

	bool CImpactSystem::QueueHistoryRun(const SRunSnapshot &SnapshotData, bool AlreadyPersistedToOutbox)
	{
		if(SnapshotData.m_RunId == 0 || Storage() == nullptr)
			return false;
		if(std::any_of(m_vPersistentHistoryIndex.begin(), m_vPersistentHistoryIndex.end(), [&SnapshotData](const SRunHistoryIndexEntry &Entry) {
			return Entry.m_Summary.m_RunId == SnapshotData.m_RunId;
		}))
		{
			CPersistence::RemovePendingHistoryRun(Storage(), SnapshotData.m_RunId);
			RemovePendingHistoryRun(SnapshotData.m_RunId);
			RebuildVisibleHistoryIndex();
			return true;
		}
		if(std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), SnapshotData.m_RunId) != m_vPendingHistoryDeletes.end())
			return false;
		const auto Existing = std::find_if(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [&SnapshotData](const SRunSnapshot &Pending) {
			return Pending.m_RunId == SnapshotData.m_RunId;
		});
		if(Existing == m_vPendingHistoryRuns.end())
		{
			const auto Started = std::getenv("AMF_KILL_PROFILE") != nullptr ? time_get_nanoseconds() : std::chrono::nanoseconds{};
			if(!AlreadyPersistedToOutbox && !CPersistence::SavePendingHistoryRun(Storage(), SnapshotData))
				return false;
			if(Started.count() != 0)
				log_info("amf-impact-profile", "scope=history-outbox-stage run_id=%llu duration_ms=%.3f",
					static_cast<unsigned long long>(SnapshotData.m_RunId),
					std::chrono::duration<double, std::milli>(time_get_nanoseconds() - Started).count());
			m_vPendingHistoryRuns.push_back(SnapshotData);
		}
		if(!m_pHistoryPersistenceQueue || m_bImpactPersistenceShuttingDown)
			return AppendHistoryRun(SnapshotData);
		if(std::find(m_vQueuedHistoryRunIds.begin(), m_vQueuedHistoryRunIds.end(), SnapshotData.m_RunId) == m_vQueuedHistoryRunIds.end())
		{
			m_vQueuedHistoryRunIds.push_back(SnapshotData.m_RunId);
			m_pHistoryPersistenceQueue->Append(SnapshotData);
		}
		RebuildVisibleHistoryIndex();
		return true;
	}

	void CImpactSystem::QueuePendingHistoryOperations()
	{
		if(!m_pHistoryPersistenceQueue || m_bImpactPersistenceShuttingDown)
			return;
		for(auto It = m_vPendingHistoryRuns.begin(); It != m_vPendingHistoryRuns.end();)
		{
			const uint64_t RunId = It->m_RunId;
			const bool DeletePending = std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RunId) != m_vPendingHistoryDeletes.end();
			const bool AlreadyStored = std::any_of(m_vPersistentHistoryIndex.begin(), m_vPersistentHistoryIndex.end(), [RunId](const SRunHistoryIndexEntry &Entry) {
				return Entry.m_Summary.m_RunId == RunId;
			});
			if(!ShouldQueuePendingHistoryAppend(DeletePending, AlreadyStored))
			{
				CPersistence::RemovePendingHistoryRun(Storage(), RunId);
				It = m_vPendingHistoryRuns.erase(It);
				continue;
			}
			if(std::find(m_vQueuedHistoryRunIds.begin(), m_vQueuedHistoryRunIds.end(), RunId) == m_vQueuedHistoryRunIds.end())
			{
				m_vQueuedHistoryRunIds.push_back(RunId);
				m_pHistoryPersistenceQueue->Append(*It);
			}
			++It;
		}
		for(uint64_t RunId : m_vPendingHistoryDeletes)
			if(std::find(m_vQueuedHistoryDeleteIds.begin(), m_vQueuedHistoryDeleteIds.end(), RunId) == m_vQueuedHistoryDeleteIds.end())
			{
				m_vQueuedHistoryDeleteIds.push_back(RunId);
				m_pHistoryPersistenceQueue->Delete(RunId);
			}
		RebuildVisibleHistoryIndex();
	}

	void CImpactSystem::PumpHistoryPersistence()
	{
		if(!m_pHistoryPersistenceQueue)
			return;
		CHistoryPersistenceQueue::SCompletion Completion;
		while(m_pHistoryPersistenceQueue->TryTakeCompletion(&Completion))
		{
			auto &vQueuedIds = Completion.m_Type == CHistoryPersistenceQueue::EOperation::APPEND ? m_vQueuedHistoryRunIds : m_vQueuedHistoryDeleteIds;
			vQueuedIds.erase(std::remove(vQueuedIds.begin(), vQueuedIds.end(), Completion.m_RunId), vQueuedIds.end());
			if(!Completion.m_Succeeded)
			{
				m_HistoryPersistenceRetryAt = time_get() + 5 * std::max<int64_t>(1, time_freq());
				continue;
			}
			m_vPersistentHistoryIndex = std::move(Completion.m_vEntries);
			if(Completion.m_Type == CHistoryPersistenceQueue::EOperation::APPEND)
			{
				const auto Pending = std::find_if(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [&Completion](const SRunSnapshot &SnapshotData) {
					return SnapshotData.m_RunId == Completion.m_RunId;
				});
				if(Pending != m_vPendingHistoryRuns.end())
				{
					if(m_RunCompletionToast.m_RunId == Completion.m_RunId && m_RunCompletionToast.m_Active)
						m_RunCompletionToast.m_PendingSave = false;
					RemovePendingHistoryRun(Completion.m_RunId);
				}
			}
			else
			{
				m_vPendingHistoryDeletes.erase(std::remove(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), Completion.m_RunId), m_vPendingHistoryDeletes.end());
				RemovePendingHistoryRun(Completion.m_RunId);
			}
			m_HistoryDetailCacheValid = false;
			RebuildVisibleHistoryIndex();
		}
	}

	void CImpactSystem::RetryPendingHistoryOperations()
	{
		if(m_HistoryPersistenceRetryAt == 0 || time_get() < m_HistoryPersistenceRetryAt)
			return;
		m_HistoryPersistenceRetryAt = 0;
		QueuePendingHistoryOperations();
	}

	bool CImpactSystem::AppendHistoryRun(const SRunSnapshot &SnapshotData)
	{
		if(!m_HistoryIndexReady || Storage() == nullptr || SnapshotData.m_RunId == 0)
			return false;
		if(std::any_of(m_vPersistentHistoryIndex.begin(), m_vPersistentHistoryIndex.end(), [&SnapshotData](const SRunHistoryIndexEntry &Entry) {
			return Entry.m_Summary.m_RunId == SnapshotData.m_RunId;
		}))
		{
			CPersistence::RemovePendingHistoryRun(Storage(), SnapshotData.m_RunId);
			RemovePendingHistoryRun(SnapshotData.m_RunId);
			RebuildVisibleHistoryIndex();
			return true;
		}
		if(std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), SnapshotData.m_RunId) != m_vPendingHistoryDeletes.end())
			return false;
		;
		if(CPersistence::AppendHistoryRunAtomic(Storage(), SnapshotData, &m_vPersistentHistoryIndex))
		{
			CPersistence::RemovePendingHistoryRun(Storage(), SnapshotData.m_RunId);
			RemovePendingHistoryRun(SnapshotData.m_RunId);
			RebuildVisibleHistoryIndex();
			m_HistoryDetailCacheValid = false;
			return true;
		}
		log_warn("amf-impact", "failed to persist finalized run %llu", static_cast<unsigned long long>(SnapshotData.m_RunId));
		return false;
	}

	void CImpactSystem::QueuePendingSaveRun(const SRunSnapshot &SnapshotData)
	{
		if(SnapshotData.m_RunId == 0 || HistoryContainsRun(SnapshotData.m_RunId))
			return;
		for(const SPendingSaveRun &Pending : m_vPendingSaveRuns)
			if(Pending.m_Snapshot.m_RunId == SnapshotData.m_RunId)
				return;
		const int64_t Frequency = std::max<int64_t>(1, time_freq());
		SPendingSaveRun Pending;
		Pending.m_Snapshot = SnapshotData;
		Pending.m_Deadline = time_get() + static_cast<int64_t>(SHORT_RUN_DECISION_SECONDS) * Frequency;
		m_vPendingSaveRuns.push_back(std::move(Pending));
		;
		;
	}

	void CImpactSystem::ExpirePendingSaveRuns()
	{
		const int64_t Now = time_get();
		bool ExpiredAny = false;
		for(auto It = m_vPendingSaveRuns.begin(); It != m_vPendingSaveRuns.end();)
		{
			if(It->m_Deadline > Now)
			{
				++It;
				continue;
			}
			;
			ExpiredAny = true;
			It = m_vPendingSaveRuns.erase(It);
		}
		// New pending decisions are in memory by design. Only an old legacy
		// finalized checkpoint can remain in ACTIVE_FILE, and it is safe to
		// remove it once no current run is using that file.
		if(ShouldRemoveExpiredActiveCheckpoint(ExpiredAny, m_HasCurrentRun, m_vPendingSaveRuns.size()))
			RemoveActiveCheckpoint();
	}

	void CImpactSystem::FinalizeRunSnapshot(const SRunSnapshot &SnapshotData, bool RemoveActiveFile)
	{
		CImpactKillProfileScope Profile("finalize-run-snapshot", SnapshotData.m_RunId);
		;
		// This only controls the presentation notice; the save decision below remains authoritative.
		const bool ShowCompletionToast = IsStatisticsUiAccessible(g_Config.m_AmfImpactStatisticsAccess) &&
			(SnapshotData.m_Result == ERunResult::FINISHED || IsResetRelatedToastResult(SnapshotData.m_Result));
		const auto PlayResetToastSound = [&]() {
			if(!m_RunCompletionToast.ConsumeResetSound(g_Config.m_AmfImpactStatisticsAccess))
				return;
			GameClient()->m_Sounds.Play(CSounds::CHN_GLOBAL, SOUND_AMF_RUN_RESET, 0.70f);
			log_info("amf-impact", "RESET_TOAST_SOUND run=%llu set=%d channel=%d voice_started=%d",
				static_cast<unsigned long long>(SnapshotData.m_RunId), SOUND_AMF_RUN_RESET, CSounds::CHN_GLOBAL,
				GameClient()->m_Sounds.IsPlaying(SOUND_AMF_RUN_RESET) ? 1 : 0);
		};
		if(ShouldAutoSaveFinalizedRun(SnapshotData.m_Result, SnapshotData.m_ActiveAnalysisTicks, SnapshotData.m_Context.m_TickSpeed))
		{
			const bool DeferMutation = ShouldDeferFinalizedHistoryMutation(m_pHistoryPersistenceQueue != nullptr, m_bImpactPersistenceShuttingDown);
			const bool Stored = DeferMutation ? QueueHistoryRun(SnapshotData) : AppendHistoryRun(SnapshotData);
			// A durable outbox record makes the asynchronous append recoverable if
			// the client exits before the worker reaches the large atomic rewrite.
			if(Stored)
			{
				if(RemoveActiveFile)
					RemoveActiveCheckpoint();
				if(ShowCompletionToast)
				{
					if(m_RunCompletionToast.m_RunId != SnapshotData.m_RunId)
						m_RunCompletionToast.m_ResetSoundPlayed = false;
					m_RunCompletionToast.m_Active = true;
					m_RunCompletionToast.m_Result = SnapshotData.m_Result;
					m_RunCompletionToast.m_RunId = SnapshotData.m_RunId;
					m_RunCompletionToast.m_PendingSave = false;
					m_RunCompletionToast.m_Dismissing = false;
					m_RunCompletionToast.m_StartTime = time_get();
					PlayResetToastSound();
				}
			}
			else if(DeferMutation)
			{
				// Preserve the existing durable failure path if staging the outbox or
				// scheduling the worker is unavailable.
				if(AppendHistoryRun(SnapshotData) && RemoveActiveFile)
					RemoveActiveCheckpoint();
			}
			return;
		}

		// The immutable snapshot is queued before CurrentRun is cleared. The
		// pending queue is intentionally memory-only until the user chooses Save;
		// this keeps the unspecified client-restart behavior out of persistence.
		const bool WasPending = PendingSaveRun(SnapshotData.m_RunId) != nullptr;
		QueuePendingSaveRun(SnapshotData);
		if(ShowCompletionToast && !WasPending && PendingSaveRun(SnapshotData.m_RunId) != nullptr)
		{
			if(m_RunCompletionToast.m_RunId != SnapshotData.m_RunId)
				m_RunCompletionToast.m_ResetSoundPlayed = false;
			m_RunCompletionToast.m_Active = true;
			m_RunCompletionToast.m_Result = SnapshotData.m_Result;
			m_RunCompletionToast.m_RunId = SnapshotData.m_RunId;
			m_RunCompletionToast.m_PendingSave = true;
			m_RunCompletionToast.m_Dismissing = false;
			m_RunCompletionToast.m_StartTime = time_get();
			PlayResetToastSound();
		}
		if(RemoveActiveFile)
			RemoveActiveCheckpoint();
	}

	void CImpactSystem::HandleFinalizedRun()
	{
		if(!m_HasCurrentRun || !m_CurrentRun.IsFinalized())
			return;
		SRunSnapshot SnapshotData = m_CurrentRun.Snapshot(CurrentTick(), time_timestamp());
		CopyParticipantCosmeticsToSnapshot(&SnapshotData);
		FinalizeRunSnapshot(SnapshotData);
		RemoveCurrentRun();
	}

	void CImpactSystem::HandleInterruptedRun(ERunResult Result)
	{
		if(!m_HasCurrentRun || m_CurrentRun.IsFinalized())
			return;
		if(m_CurrentRun.State() == EAnalysisState::WAITING && m_CurrentRun.Participants().empty())
		{
			// A pre-start display context is not a run result and must not survive a
			// map/server transition as an empty analysis.
			RemoveActiveCheckpoint();
			RemoveCurrentRun();
			return;
		}
		const int64_t Tick = CurrentTick();
		if(!m_CurrentRun.Finalize(Result, Tick))
			return;
		SRunSnapshot SnapshotData = m_CurrentRun.Snapshot(Tick, time_timestamp());
		CopyParticipantCosmeticsToSnapshot(&SnapshotData);
		FinalizeRunSnapshot(SnapshotData);
		RemoveCurrentRun();
	}

	void CImpactSystem::SaveActiveCheckpoint(bool Force)
	{
		const bool WaitingWithoutParticipants = m_HasCurrentRun && m_CurrentRun.State() == EAnalysisState::WAITING && m_CurrentRun.Participants().empty();
		const bool IntervalElapsed = time_get() - m_LastCheckpointTime >= time_freq() * 2;
		if(!ShouldSaveActiveCheckpoint(g_Config.m_AmfImpactStatisticsAccess != 0, m_HasCurrentRun,
			m_HasCurrentRun && m_CurrentRun.IsFinalized(), WaitingWithoutParticipants, Force, IntervalElapsed))
			return;
		SRunSnapshot SnapshotData = m_CurrentRun.Snapshot(CurrentTick(), time_timestamp());
		CopyParticipantCosmeticsToSnapshot(&SnapshotData);
		;
		if(!m_bImpactPersistenceShuttingDown && m_pActivePersistenceQueue)
		{
			m_pActivePersistenceQueue->Save(std::move(SnapshotData), m_NextRunId, m_NextEventId);
			m_LastCheckpointTime = time_get();
		}
		else if(CPersistence::SaveActive(Storage(), SnapshotData, m_NextRunId, m_NextEventId))
			m_LastCheckpointTime = time_get();
	}

	void CImpactSystem::RemoveActiveCheckpoint()
	{
		if(!m_bImpactPersistenceShuttingDown && m_pActivePersistenceQueue)
			m_pActivePersistenceQueue->Remove();
		else
			CPersistence::RemoveActive(Storage());
	}

	void CImpactSystem::RemoveCurrentRun()
	{
		m_CurrentRun.Clear();
		m_HasCurrentRun = false;
		m_vRunParticipantCosmetics.clear();
		m_Phase2.Reset();
		m_aSlotMissingSnapshots.fill(0);
		m_aSlotMissingSinceTick.fill(-1);
		m_aSlotMissingLastTick.fill(-1);
		m_aSlotDisconnectConfirmed.fill(false);
		m_aPendingResetGenerationAdvance.fill(false);
		m_aResetSawCharacterAbsence.fill(false);
		ResetAledResearchState();
		// Personal-start observations belong to the run context as well as to the
		// slot generation. A new run may reuse the same client ids and team id, so
		// retaining this table would make the next run report already_started.
		ResetStartTracking();
		m_vGameplayMessages.clear();
		m_LastCheckpointTime = 0;
	}

	void CImpactSystem::DiscardActiveAnalysis()
	{
		if(!m_HasCurrentRun)
			return;
		RemoveCurrentRun();
		RemoveActiveCheckpoint();
	}

	void CImpactSystem::OnUpdate()
	{
		PumpHistoryPersistence();
		RetryPendingHistoryOperations();
		if(!SynchronizeLocalProcessingToggle())
			return;
		ExpirePendingSaveRuns();
		m_RunCompletionToast.SuppressIfDisabled(g_Config.m_AmfImpactStatisticsAccess);
		if(m_RunCompletionToast.m_Active)
		{
			const int64_t Frequency = std::max<int64_t>(1, time_freq());
			const int64_t ToastDuration = Frequency * RUN_COMPLETION_TOAST_DURATION_MS / 1000;
			const bool PendingRunResolved = m_RunCompletionToast.m_PendingSave && PendingSaveRun(m_RunCompletionToast.m_RunId) == nullptr;
			const int64_t Now = time_get();
			if(PendingRunResolved && !m_RunCompletionToast.m_Dismissing)
			{
				m_RunCompletionToast.m_Dismissing = true;
				m_RunCompletionToast.m_StartTime = Now - Frequency * (RUN_COMPLETION_TOAST_DURATION_MS - RUN_COMPLETION_TOAST_EXIT_MS) / 1000;
			}
			if(Now - m_RunCompletionToast.m_StartTime >= ToastDuration)
				m_RunCompletionToast = {};
		}
		PumpMapInfoRequest();
		if(!m_EngineActive)
			return;
		SaveActiveCheckpoint(false);
	}

	void CImpactSystem::UpdatePhase2()
	{
		const bool HasTerminalMessage = std::any_of(m_vGameplayMessages.begin(), m_vGameplayMessages.end(), [](const SImpactGameplayMessage &Message) {
			return Message.m_Type == EImpactGameplayMessageType::KILL || Message.m_Type == EImpactGameplayMessageType::TEAM_RESET ||
				Message.m_Type == EImpactGameplayMessageType::TEAM_WIPE;
		});
		CImpactKillProfileScope Profile("phase2-terminal-message", m_HasCurrentRun ? m_CurrentRun.RunId() : 0, HasTerminalMessage);
		if(!m_HasCurrentRun)
		{
			if(g_Config.m_Debug)
			{
				for(const SImpactGameplayMessage &Message : m_vGameplayMessages)
				{
					if(Message.m_Type != EImpactGameplayMessageType::KILL)
						continue;
					const int VictimId = Message.m_Victim;
					const bool ValidVictim = VictimId >= 0 && VictimId < MAX_CLIENTS;
					const uint32_t Generation = ValidVictim ? m_aSlotGeneration[VictimId] : 0;
					const int TeamId = ValidVictim ? GameClient()->m_Teams.Team(VictimId) : 0;
					;
					;
				}
			}
			m_vGameplayMessages.clear();
			return;
		}

		const int64_t Tick = CurrentTick();
		std::vector<SImpactGameplayMessage> vMessages = std::move(m_vGameplayMessages);
		m_vGameplayMessages.clear();
		const bool TeamBoundary = HasConfirmedTeamBoundary(vMessages, m_CurrentRun.Context().m_TeamId);
		if(m_LocalResetSnapshot.m_RunId != 0)
		{
			const int ResetClientId = m_LocalResetSnapshot.m_Participant.m_ClientId;
			const uint32_t CurrentGeneration = ResetClientId >= 0 && ResetClientId < MAX_CLIENTS ? m_aSlotGeneration[ResetClientId] : 0;
			const uint64_t CurrentRunId = m_HasCurrentRun ? m_CurrentRun.RunId() : 0;
			const auto MatchingBoundary = std::find_if(vMessages.begin(), vMessages.end(), [this, CurrentGeneration, CurrentRunId](const SImpactGameplayMessage &Message) {
				return IsTeamBoundaryForRecentLocalReset(Message, m_LocalResetSnapshot.m_TeamId, m_CurrentRun.Context().m_TeamId, CurrentRunId,
					m_LocalResetSnapshot.m_SourceRunId, m_LocalResetSnapshot.m_Participant, CurrentGeneration,
					m_LocalResetSnapshot.m_ServerTick, m_LocalResetSnapshot.m_ResetMessageId);
			});
			if(MatchingBoundary != vMessages.end())
			{
				const uint64_t SupersededRunId = m_LocalResetSnapshot.m_RunId;
				EraseRunSnapshotsById(m_vPendingSaveRuns, SupersededRunId, [](const SPendingSaveRun &Pending) {
					return Pending.m_Snapshot.m_RunId;
				});
				if(HistoryContainsRun(SupersededRunId))
					DeleteHistoryRun(SupersededRunId);
				if(m_RunCompletionToast.m_RunId == SupersededRunId)
					m_RunCompletionToast = {};
				m_LocalResetSnapshot = {};
			}
		}
		struct SParticipantReset
		{
			SParticipantId m_Participant;
			int64_t m_Tick;
			uint64_t m_MessageId;
			int m_TeamId;
		};
		std::vector<SParticipantReset> vParticipantResets;
		for(const SImpactGameplayMessage &Message : vMessages)
		{
			// SV_KILLMSGTEAM comes from KillTeam: m_First names the initiator, but
			// the server killed the whole team. That boundary takes precedence over
			// any individual death message in the same network batch.
			if(Message.m_Type != EImpactGameplayMessageType::KILL ||
				Message.m_Victim < 0 || Message.m_Victim >= MAX_CLIENTS)
				continue;
			const int CandidateClientId = Message.m_Victim;
			const bool IsDummy = CandidateClientId == GameClient()->m_aLocalIds[1] && CandidateClientId != GameClient()->m_aLocalIds[0];
			const SParticipantId Candidate{CandidateClientId, m_aSlotGeneration[CandidateClientId], IsDummy};
			const bool Started = m_CurrentRun.HasParticipant(Candidate) && !m_CurrentRun.IsParticipantFinalized(Candidate);
			if(!ShouldFinalizeParticipantReset(Message, Started, TeamBoundary))
				continue;
			const auto Existing = std::find_if(vParticipantResets.begin(), vParticipantResets.end(), [&Candidate](const SParticipantReset &Entry) {
				return Entry.m_Participant == Candidate;
			});
			if(Existing == vParticipantResets.end())
				vParticipantResets.push_back({Candidate, Message.m_ServerTick >= 0 ? Message.m_ServerTick : Tick, Message.m_MessageId, Message.m_TeamId});
			else if(Message.m_ServerTick >= 0 && Message.m_ServerTick < Existing->m_Tick)
			{
				Existing->m_Tick = Message.m_ServerTick;
				Existing->m_MessageId = Message.m_MessageId;
				Existing->m_TeamId = Message.m_TeamId;
			}
		}
		std::sort(vParticipantResets.begin(), vParticipantResets.end(), [](const SParticipantReset &Left, const SParticipantReset &Right) {
			if(Left.m_Tick != Right.m_Tick)
				return Left.m_Tick < Right.m_Tick;
			return Left.m_Participant.m_ClientId < Right.m_Participant.m_ClientId;
		});
		bool Phase2Active = IsPhase2ProcessingAllowed(m_CurrentRun.State(), m_CurrentRun.ActiveParticipantCount());
		std::vector<SImpactGameplayFrame> vFrames;
		bool HasUnengagedPotentialInput = false;
		if(!Phase2Active)
		{
			for(const SParticipant &Participant : m_CurrentRun.Participants())
			{
				const int ClientId = Participant.m_Id.m_ClientId;
				if(Participant.m_Finalized || Participant.m_Engaged || !Participant.m_Present || ClientId < 0 || ClientId >= MAX_CLIENTS ||
					!m_aSlotActive[ClientId] || m_aSlotGeneration[ClientId] != Participant.m_Id.m_SlotGeneration ||
					GameClient()->m_Teams.Team(ClientId) != m_CurrentRun.Context().m_TeamId)
					continue;
				const auto &RawCurrent = RawCurrentObservation(GameClient(), ClientId);
				if(!RawCurrent.m_FromRawCurrentSnapshot)
					continue;
				const bool FrozenSignal = RawCurrent.m_HasExtendedData &&
					(RawCurrent.m_ExtendedData.m_FreezeStart >= 0 || GameClient()->m_aClients[ClientId].m_DeepFrozen ||
						GameClient()->m_aClients[ClientId].m_LiveFrozen || GameClient()->m_aClients[ClientId].m_FreezeEnd > Tick);
				const bool HookSignal = RawCurrent.m_Character.m_HookState == HOOK_GRABBED && RawCurrent.m_Character.m_HookedPlayer >= 0;
				if(FrozenSignal || HookSignal)
				{
					HasUnengagedPotentialInput = true;
					break;
				}
			}
			if(!HasUnengagedPotentialInput)
			{
				for(const SImpactGameplayMessage &Message : vMessages)
				{
					if(!Message.m_Confirmed || (Message.m_TeamId != 0 && Message.m_TeamId != m_CurrentRun.Context().m_TeamId))
						continue;
					for(const SParticipant &Participant : m_CurrentRun.Participants())
						if(!Participant.m_Engaged && !Participant.m_Finalized &&
							(Participant.m_Id == Message.m_Actor || Participant.m_Id == Message.m_Target ||
								Participant.m_Id.m_ClientId == Message.m_Victim || Participant.m_Id.m_ClientId == Message.m_ClientId))
							HasUnengagedPotentialInput = true;
					if(HasUnengagedPotentialInput)
						break;
				}
			}
		}
		if(g_Config.m_Debug || Phase2Active || HasUnengagedPotentialInput)
			vFrames = BuildGameplayFrames(GameClient(), m_CurrentRun, m_aSlotGeneration, Tick);
		CaptureAledHammerObservations(vFrames);
		if(Phase2Active || HasUnengagedPotentialInput)
			RunShadowAutonomousDiagnostics(vFrames);
		if(g_Config.m_Debug)
		{
			;
		}
		SImpactPhase2Output Output;
		bool Phase2OutputAlreadyProcessed = false;
		if(!Phase2Active && HasUnengagedPotentialInput && CImpactPhase2::HasPotentialEngagementEvidence(vFrames, m_CurrentRun.Context().m_TeamId, vMessages))
		{
			CImpactPhase2 Phase2Probe = m_Phase2;
			SImpactPhase2Output ProbeOutput = Phase2Probe.Update(m_CurrentRun.RunId(), m_CurrentRun.Context().m_TeamId,
				m_CurrentRun.Context().m_TickSpeed, vFrames, vMessages);
			for(const SImpactPhase2Output::SEngagementProof &Proof : ProbeOutput.m_vEngagementProofs)
				m_CurrentRun.ProveParticipantEngaged(Proof.m_Participant, Proof.m_Tick, Proof.m_Reason.c_str());
			if(IsPhase2ProcessingAllowed(m_CurrentRun.State(), m_CurrentRun.ActiveParticipantCount()))
			{
				m_Phase2 = std::move(Phase2Probe);
				Output = std::move(ProbeOutput);
				Phase2Active = true;
				Phase2OutputAlreadyProcessed = true;
				;
			}
		}
		if(!Phase2Active)
		{
			if(g_Config.m_Debug)
			{
				const EAnalysisState RunState = m_CurrentRun.State();
				const int ActiveParticipants = m_CurrentRun.ActiveParticipantCount();
				;
				for(const SImpactGameplayFrame &Frame : vFrames)
				{
					if(!Frame.m_Frozen && !Frame.m_HarmfulOutcomeCandidate)
						continue;
					;
				}
				for(const SImpactGameplayMessage &Message : vMessages)
				{
					if(Message.m_Type != EImpactGameplayMessageType::KILL)
						continue;
					const int VictimId = Message.m_Victim;
					const bool ValidVictim = VictimId >= 0 && VictimId < MAX_CLIENTS;
					const bool IsDummy = ValidVictim && VictimId == GameClient()->m_aLocalIds[1] && VictimId != GameClient()->m_aLocalIds[0];
					const SParticipantId Victim{VictimId, ValidVictim ? m_aSlotGeneration[VictimId] : 0, IsDummy};
					const bool RosterMember = m_HasCurrentRun && Victim.IsValid() && m_CurrentRun.HasParticipant(Victim);
					bool Eligible = false;
					if(RosterMember)
						m_CurrentRun.ParticipantPresent(Victim, &Eligible);
					const int TeamId = ValidVictim ? GameClient()->m_Teams.Team(VictimId) : m_CurrentRun.Context().m_TeamId;
					;
					;
				}
			}
			for(const auto &Reset : vParticipantResets)
				FinalizeParticipant(Reset.m_Participant, Reset.m_Tick, true, Reset.m_MessageId, Reset.m_TeamId);
			// A quorum pause suppresses gameplay observations, but it must not
			// swallow an authoritative terminal team boundary. Resolve only those
			// lifecycle messages with no gameplay frames so pending episodes close
			// and the existing team result is still finalized.
			if(TeamBoundary && m_HasCurrentRun && !m_CurrentRun.IsFinalized())
			{
				std::vector<SImpactGameplayMessage> vBoundaryMessages;
				for(const SImpactGameplayMessage &Message : vMessages)
					if(IsConfirmedTeamBoundaryMessage(Message, m_CurrentRun.Context().m_TeamId))
						vBoundaryMessages.push_back(Message);
				const std::vector<SImpactGameplayFrame> vNoGameplayFrames;
				SImpactPhase2Output BoundaryOutput = m_Phase2.Update(m_CurrentRun.RunId(), m_CurrentRun.Context().m_TeamId,
					m_CurrentRun.Context().m_TickSpeed, vNoGameplayFrames, vBoundaryMessages);
				m_CurrentRun.SetPendingEpisodes(BoundaryOutput.m_vPendingEpisodes);
				for(SImpactEvent &Event : BoundaryOutput.m_vEvents)
					if(Event.m_EventId == 0)
						Event.m_EventId = m_NextEventId++;
				AttachForensicEventIds(BoundaryOutput);
				m_CurrentRun.AppendForensicEvents(BoundaryOutput.m_vForensic,
					BoundaryOutput.m_ForensicTraceTruncated, BoundaryOutput.m_ForensicDroppedEvents);
				if(!BoundaryOutput.m_vEvents.empty())
				{
					STickEventBatch BoundaryBatch;
					BoundaryBatch.m_ServerTick = Tick;
					BoundaryBatch.m_vCandidates = std::move(BoundaryOutput.m_vEvents);
					SubmitTickEventBatch(BoundaryBatch);
				}
			}
			return;
		}
		if(!Phase2OutputAlreadyProcessed)
			Output = m_Phase2.Update(m_CurrentRun.RunId(), m_CurrentRun.Context().m_TeamId, m_CurrentRun.Context().m_TickSpeed, vFrames, vMessages);
		for(const SImpactPhase2Output::SEngagementProof &Proof : Output.m_vEngagementProofs)
			m_CurrentRun.ProveParticipantEngaged(Proof.m_Participant, Proof.m_Tick, Proof.m_Reason.c_str());
		m_CurrentRun.SetPendingEpisodes(Output.m_vPendingEpisodes);
		STickEventBatch Batch;
		if(!Output.m_vEvents.empty())
		{
			Batch.m_ServerTick = Tick;
			Batch.m_vCandidates = std::move(Output.m_vEvents);
		}
		for(const SImpactPhase2Debug &Debug : Output.m_vDebug)
		{
			CaptureAledCandidate(Debug);
		}
		if(!Batch.m_vCandidates.empty())
		{
			for(const SImpactPhase2Debug &Debug : Output.m_vDebug)
				QueueAledConfirmedEvent(Debug, Batch);
			for(SImpactEvent &Event : Batch.m_vCandidates)
				if(Event.m_EventId == 0)
					Event.m_EventId = m_NextEventId++;
			for(SImpactPhase2Debug &Debug : Output.m_vDebug)
			{
				if(Debug.m_Stage != EImpactPhase2DebugStage::CONFIRMED || Debug.m_EventId != 0)
					continue;
				for(const SImpactEvent &Event : Batch.m_vCandidates)
					if(Event.m_Type == Debug.m_EventType && Event.m_Target == Debug.m_Target && Event.m_StartTick == Debug.m_StartTick)
					{
						Debug.m_EventId = Event.m_EventId;
						break;
				}
			}
		}
		AttachForensicEventIds(Output);
		m_CurrentRun.AppendForensicEvents(Output.m_vForensic, Output.m_ForensicTraceTruncated, Output.m_ForensicDroppedEvents);
		const bool HasEvents = !Batch.m_vCandidates.empty();
		if(g_Config.m_Debug)
		{
			for(const SImpactPhase2Debug &Debug : Output.m_vDebug)
			{
				LogAledResearch(Debug, vFrames);
				;
				log_debug("amf-impact", "phase2 %s source_tick=%lld event_tick=%lld episode=%llu event_id=%llu type=%s target=%d potential_saver=%d team=%d start=%lld frozen_known=%d frozen_before=%d frozen_now=%d freeze_start=%lld freeze_end=%lld pos_known=%d velocity_known=%d support_known=%d safe_known=%d safe_position=%d autonomous_known=%d autonomous_possible=%d displacement=%d pos=%d,%d vel=%d,%d recovery_need=%s unfreeze_cause=%s hook=%d hook_first=%lld hook_last=%lld hook_continuity=%d hammer_target_known=%d hammer=%d restoration=%lld deadline=%lld state=%s ownership=%s unknown_interruption=%d reason='%s'",
					ImpactPhase2DebugStageName(Debug.m_Stage), static_cast<long long>(Debug.m_ServerTick), static_cast<long long>(Debug.m_EmissionTick), static_cast<unsigned long long>(Debug.m_EpisodeId), static_cast<unsigned long long>(Debug.m_EventId), Phase2DebugEventTypeName(Debug),
					Debug.m_Target.m_ClientId, Debug.m_PotentialSaver.m_ClientId, Debug.m_TeamId, static_cast<long long>(Debug.m_StartTick), Debug.m_FreezeKnown ? 1 : 0,
					Debug.m_FrozenBefore ? 1 : 0, Debug.m_FrozenNow ? 1 : 0, static_cast<long long>(Debug.m_FreezeStart), static_cast<long long>(Debug.m_FreezeEnd),
					Debug.m_PositionKnown ? 1 : 0, Debug.m_VelocityKnown ? 1 : 0, Debug.m_SupportKnown ? 1 : 0,
					Debug.m_SafeCollisionPositionKnown ? 1 : 0, Debug.m_SafeCollisionPosition ? 1 : 0,
					Debug.m_AutonomousRecoveryKnown ? 1 : 0, Debug.m_AutonomousRecoveryPossible ? 1 : 0,
					Debug.m_DisplacementRecoveryEvidence ? 1 : 0, Debug.m_X, Debug.m_Y, Debug.m_VelX, Debug.m_VelY,
					RecoveryNeedName(Debug.m_RecoveryNeed), UnfreezeCauseName(Debug.m_UnfreezeCause), Debug.m_HookEvidence ? 1 : 0,
					static_cast<long long>(Debug.m_HookFirstTick), static_cast<long long>(Debug.m_HookLastTick), Debug.m_HookControlContinuity ? 1 : 0,
					Debug.m_HammerTargetEvidenceKnown ? 1 : 0, Debug.m_HammerEvidence ? 1 : 0,
					static_cast<long long>(Debug.m_RestorationTick), static_cast<long long>(Debug.m_ConfirmationDeadlineTick),
					ImpactEpisodeStateName(Debug.m_EpisodeState), OwnershipStatusName(Debug.m_OwnershipStatus), Debug.m_UnknownInterruption ? 1 : 0, Debug.m_Reason.c_str());
			}
		}

		bool AnyApplied = false;
		if(vParticipantResets.empty())
		{
			if(HasEvents)
			{
				AnyApplied = SubmitTickEventBatch(Batch);
				if(AnyApplied && g_Config.m_Debug)
				{
					for(const SImpactEvent &Event : Batch.m_vCandidates)
					{
						log_debug("amf-impact", "phase2 confirmed event_id=%llu type=%s actor=%d target=%d start=%lld resolve=%lld state=%s ownership=%s confidence=%s cause='%s'",
							static_cast<unsigned long long>(Event.m_EventId), ImpactEventTypeName(Event.m_Type), Event.m_Actor.m_ClientId, Event.m_Target.m_ClientId,
							static_cast<long long>(Event.m_StartTick), static_cast<long long>(Event.m_ResolveTick),
							ImpactEpisodeStateName(Event.m_EpisodeState), OwnershipStatusName(Event.m_OwnershipStatus),
							CausalConfidenceName(Event.m_CausalConfidence), Event.m_CausalReason.c_str());
						;
						if(Event.m_RawDelta.m_Clutches > 0)
						{
							int ClutchesAfter = -1;
						for(const SParticipant &Participant : m_CurrentRun.Participants())
							if(Participant.m_Id == Event.m_Actor)
							{
								ClutchesAfter = Participant.m_RawStats.m_Clutches;
								break;
							}
							;
						}
					}
				}
			}
			else
				SaveActiveCheckpoint(false);
		}
		else
		{
			std::vector<SImpactEvent> vRemaining = Batch.m_vCandidates;
			for(const auto &Reset : vParticipantResets)
			{
				if(!m_HasCurrentRun || m_CurrentRun.IsFinalized())
					break;
				STickEventBatch BeforeReset;
				BeforeReset.m_ServerTick = Reset.m_Tick;
				std::vector<SImpactEvent> vAfterReset;
				vAfterReset.reserve(vRemaining.size());
				for(SImpactEvent &Event : vRemaining)
				{
					const int64_t EventTick = Event.m_ResolveTick >= 0 ? Event.m_ResolveTick :
						(Batch.m_ServerTick >= 0 ? Batch.m_ServerTick : Tick);
					if(EventTick <= Reset.m_Tick)
						BeforeReset.m_vCandidates.push_back(std::move(Event));
					else
						vAfterReset.push_back(std::move(Event));
				}
				vRemaining = std::move(vAfterReset);
				if(!BeforeReset.m_vCandidates.empty())
					AnyApplied = SubmitTickEventBatch(BeforeReset) || AnyApplied;
				if(m_HasCurrentRun && !m_CurrentRun.IsFinalized())
					FinalizeParticipant(Reset.m_Participant, Reset.m_Tick, true, Reset.m_MessageId, Reset.m_TeamId);
			}
			if(m_HasCurrentRun && !m_CurrentRun.IsFinalized() && !vRemaining.empty())
			{
				STickEventBatch AfterResets;
				AfterResets.m_ServerTick = Tick;
				AfterResets.m_vCandidates = std::move(vRemaining);
				AnyApplied = SubmitTickEventBatch(AfterResets) || AnyApplied;
			}
			if(!m_HasCurrentRun)
				AnyApplied = true;
		}
		if(HasEvents)
			CommitAledConfirmedEvents(Batch, AnyApplied);
	}

	void CImpactSystem::SetPhase2RunContext()
	{
		if(m_HasCurrentRun)
		{
			m_Phase2.SetRunContext(m_CurrentRun.RunId(), m_CurrentRun.Context().m_TeamId);
			m_Phase2.SetPendingEpisodes(m_CurrentRun.PendingEpisodes());
		}
	}

	void CImpactSystem::OnNewSnapshot()
	{
		if(!SynchronizeLocalProcessingToggle())
		{
			ObserveDisabledStartLifecycle();
			return;
		}
		RefreshServerContext(nullptr, nullptr);
		if(m_HasCurrentRun && m_ServerContextKnown &&
			(m_CurrentRun.Context().m_ServerKey != m_ServerContext.m_ServerKey || m_CurrentRun.Context().m_Map != m_ServerContext.m_Map))
		{
			const bool RunMapChanged = m_CurrentRun.Context().m_Map != m_ServerContext.m_Map;
			HandleInterruptedRun(RunMapChanged ? ERunResult::ABORTED_MAP_CHANGE : ERunResult::ABORTED_SERVER_CHANGE);
		}
		if(!CanCollect())
			return;
		UpdateSlotGenerations();
		const int LocalTeamId = CurrentLocalTeamId();
		// A confirmed local TeamId change is a new run context. Finalize the old
		// run before creating the new context so its participants/start state cannot
		// leak into the new team. A temporary Team 0 snapshot is intentionally not a
		// barrier; the next confirmed non-zero team decides the transition.
		if(m_HasCurrentRun && IsValidImpactTeam(LocalTeamId) &&
			m_CurrentRun.Context().m_TeamId != LocalTeamId)
			HandleInterruptedRun(ERunResult::TEAM_RESET);
		if(m_HasCurrentRun && m_CurrentRun.State() == EAnalysisState::WAITING && m_CurrentRun.Participants().empty())
		{
			if(LocalTeamId != m_CurrentRun.Context().m_TeamId)
			{
				// A pre-start display context follows the local team. Never carry an
				// empty Team 3 context into Team 4 (or Team 0).
				RemoveCurrentRun();
				EnsureRun(LocalTeamId);
			}
		}
		if(!m_HasCurrentRun)
			EnsureRun(LocalTeamId);
		// A confirmed server team kill closes the old attempt before a respawned
		// Tee can contribute a START to it. The next snapshot may start a new run.
		if(m_HasCurrentRun && m_CurrentRun.StartedParticipantCount() > 0 &&
			HasConfirmedTeamBoundary(m_vGameplayMessages, m_CurrentRun.Context().m_TeamId))
		{
			SetPhase2RunContext();
			UpdatePhase2();
			return;
		}
		DetectStartCrossings();
		UpdateConfirmedParticipants();
		SetPhase2RunContext();
		UpdatePhase2();
	}

	void CImpactSystem::DebugLogRawNetworkMessage(int Msg, int Conn, bool Decoded)
	{
		if(!SynchronizeLocalProcessingToggle())
			return;
		const char *pType = nullptr;
		if(Msg == NETMSGTYPE_SV_KILLMSG)
			pType = "SV_KILLMSG";
		else if(Msg == NETMSGTYPE_SV_KILLMSGTEAM)
			pType = "SV_KILLMSGTEAM";
		else if(Msg == NETMSGTYPE_SV_RACEFINISH)
			pType = "SV_RACEFINISH";
		if(pType == nullptr)
			return;
		const int64_t Tick = Conn >= 0 ? Client()->GameTick(Conn) : -1;
		;
	}

	void CImpactSystem::OnMessageFromConnection(int Msg, void *pRawMsg, int Conn)
	{
		if(pRawMsg == nullptr)
			return;
		if(!SynchronizeLocalProcessingToggle())
		{
			if(Msg == NETMSGTYPE_SV_KILLMSGTEAM)
			{
				const CNetMsg_Sv_KillMsgTeam *pTeamKill = static_cast<const CNetMsg_Sv_KillMsgTeam *>(pRawMsg);
				if(m_LocalRunEnableGate.ObserveExplicitTeamReset(pTeamKill->m_Team, pTeamKill->m_First >= 0))
				{
					ResetDisabledStartObservations(true);
					;
				}
			}
			return;
		}
		SImpactGameplayMessage Message;
		Message.m_MessageId = m_NextGameplayMessageId++;
		Message.m_ServerTick = Conn >= 0 ? Client()->GameTick(Conn) : CurrentTick();
		Message.m_Confirmed = true;
		if(Msg == NETMSGTYPE_SV_KILLMSG)
		{
			const CNetMsg_Sv_KillMsg *pKill = static_cast<const CNetMsg_Sv_KillMsg *>(pRawMsg);
			Message.m_Type = EImpactGameplayMessageType::KILL;
			Message.m_Killer = pKill->m_Killer;
			Message.m_Victim = pKill->m_Victim;
			Message.m_Weapon = pKill->m_Weapon;
		}
		else if(Msg == NETMSGTYPE_SV_KILLMSGTEAM)
		{
			const CNetMsg_Sv_KillMsgTeam *pTeamKill = static_cast<const CNetMsg_Sv_KillMsgTeam *>(pRawMsg);
			Message.m_Type = EImpactGameplayMessageType::TEAM_WIPE;
			Message.m_TeamId = pTeamKill->m_Team;
			Message.m_First = pTeamKill->m_First;
			// DDNet uses m_First >= 0 for the explicit self/team reset path. A
			// team kill with m_First < 0 is the server-confirmed harmful outcome
			// path. It is still only context: Phase2 confirms already-tracked
			// harmful episodes and never turns every team member into a Fall.
			if(Message.m_First < 0)
			{
				Message.m_CausalConfirmed = true;
				Message.m_CausalConfidence = ECausalConfidence::CONFIRMED;
			}
			;
		}
		else if(Msg == NETMSGTYPE_SV_RACEFINISH)
		{
			const CNetMsg_Sv_RaceFinish *pFinish = static_cast<const CNetMsg_Sv_RaceFinish *>(pRawMsg);
			Message.m_Type = EImpactGameplayMessageType::FINISH;
			Message.m_ClientId = pFinish->m_ClientId;
			Message.m_FinishTimeMillis = pFinish->m_Time >= 0 ? pFinish->m_Time : -1;
		}
		else
			return;

		if(Message.m_Type == EImpactGameplayMessageType::KILL)
		{
			const int VictimId = Message.m_Victim;
			const bool ValidVictim = VictimId >= 0 && VictimId < MAX_CLIENTS;
			if(ValidVictim)
				Message.m_TeamId = GameClient()->m_Teams.Team(VictimId);
			;
			const bool IsDummy = ValidVictim && VictimId == GameClient()->m_aLocalIds[1] && VictimId != GameClient()->m_aLocalIds[0];
			const SParticipantId Victim{VictimId, ValidVictim ? m_aSlotGeneration[VictimId] : 0, IsDummy};
			const bool ParticipantFound = m_HasCurrentRun && Victim.IsValid() && m_CurrentRun.HasParticipant(Victim);
			bool Eligible = false;
			if(ParticipantFound)
				m_CurrentRun.ParticipantPresent(Victim, &Eligible);
			const bool LastCharacterContext = ValidVictim && m_Phase2.DebugHasLastCharacterContext(VictimId);
			const int TeamId = ValidVictim ? GameClient()->m_Teams.Team(VictimId) : (m_HasCurrentRun ? m_CurrentRun.Context().m_TeamId : 0);
			;
		}

		// Main and dummy connections can receive the same server-confirmed
		// outcome. Preserve dummy parity without applying one outcome twice.
		const int64_t Tick = Message.m_ServerTick;
		for(size_t i = 0; i < m_vRecentNetworkMessages.size();)
		{
			if(Tick >= 0 && m_vRecentNetworkMessages[i].m_ServerTick >= 0 && Tick - m_vRecentNetworkMessages[i].m_ServerTick > 2)
				m_vRecentNetworkMessages.erase(m_vRecentNetworkMessages.begin() + i);
			else
				++i;
		}
		auto SameNetworkMessage = [](const SImpactGameplayMessage &Left, const SImpactGameplayMessage &Right) {
			const int64_t TickDelta = Left.m_ServerTick - Right.m_ServerTick;
			const bool SameServerTickWindow = Left.m_ServerTick < 0 || Right.m_ServerTick < 0 ||
				(TickDelta >= -2 && TickDelta <= 2);
			return Left.m_Type == Right.m_Type && SameServerTickWindow &&
				Left.m_Killer == Right.m_Killer && Left.m_Victim == Right.m_Victim &&
				Left.m_Weapon == Right.m_Weapon && Left.m_TeamId == Right.m_TeamId &&
				Left.m_First == Right.m_First && Left.m_ClientId == Right.m_ClientId;
		};
		for(const SImpactGameplayMessage &Recent : m_vRecentNetworkMessages)
			if(SameNetworkMessage(Recent, Message))
				return;
		if(m_vRecentNetworkMessages.size() >= 32)
			m_vRecentNetworkMessages.erase(m_vRecentNetworkMessages.begin());
		m_vRecentNetworkMessages.push_back(Message);

		if(m_vGameplayMessages.size() >= 64)
			m_vGameplayMessages.erase(m_vGameplayMessages.begin());
		m_vGameplayMessages.push_back(std::move(Message));
	}

	void CImpactSystem::OnMessage(int Msg, void *pRawMsg)
	{
		if(!SynchronizeLocalProcessingToggle())
		{
			// Explicit server reset is the only Impact message consumed while local
			// statistics are disabled; it only releases the local re-enable gate.
			if(Msg == NETMSGTYPE_SV_KILLMSGTEAM)
				OnMessageFromConnection(Msg, pRawMsg, -1);
			return;
		}
		if(Msg == NETMSGTYPE_SV_CHAT && pRawMsg != nullptr && m_MapInfoCapturePending)
		{
			PumpMapInfoRequest();
			if(m_MapInfoCapturePending)
			{
				const CNetMsg_Sv_Chat *pMsg = static_cast<const CNetMsg_Sv_Chat *>(pRawMsg);
				if(pMsg->m_ClientId < 0)
				{
					const int64_t ServerTick = Client()->GameTick(0);
					char aRaw[2048];
					str_copy(aRaw, pMsg->m_pMessage != nullptr ? pMsg->m_pMessage : "");
					str_sanitize_cc(aRaw);
					const CServerInfo &ServerInfo = Client()->ServerInfo();
					SMapDifficultyMetadata Metadata;
					const bool IsKog = IsKogCommunity(ServerInfo.m_aCommunityId);
					bool Parsed = IsKog && ParseKogMapInfoDifficulty(pMsg->m_pMessage, ServerInfo.m_aMap, &Metadata);
					if(!Parsed)
						Parsed = ParseMapInfoDifficulty(pMsg->m_pMessage, ServerInfo.m_aMap, &Metadata);
					if(Parsed)
					{
						const bool Automatic = m_MapInfoRequestAutomatic;
						const int Attempt = Automatic ? m_MapInfoRequestAttempts : 0;
						if(IsKogCommunity(ServerInfo.m_aCommunityId))
							StoreKogMapMetadata(ServerInfo.m_aMap, Metadata, true);
						ApplyResolvedMapMetadata(Metadata);
						SRunContext Context = m_ServerContext;
						Context.m_Map = ServerInfo.m_aMap;
						Context.m_ServerName = ServerInfo.m_aName;
						Context.m_CommunityId = ServerInfo.m_aCommunityId;
						Context.m_MapDifficulty = Metadata.m_Category;
						Context.m_MapStars = Metadata.m_Stars;
						;
						;
						m_MapInfoCapturePending = false;
						m_MapInfoRequestAutomatic = false;
						m_MapInfoCaptureDeadlineTick = -1;
						m_MapInfoNextRequestTick = -1;
						m_MapInfoRequestExhausted = true;
					}
					else if(!m_MapInfoRequestAutomatic)
					{
						;
						m_MapInfoCapturePending = false;
						m_MapInfoRequestAutomatic = false;
						m_MapInfoCaptureDeadlineTick = -1;
					}
				}
			}
		}
		if(Msg == NETMSGTYPE_SV_VOTECLEAROPTIONS)
		{
			if(g_Config.m_Debug)
				;
		}
		else if(g_Config.m_Debug && Msg == NETMSGTYPE_SV_VOTEOPTIONGROUPEND)
			;
		else if(g_Config.m_Debug && Msg == NETMSGTYPE_SV_VOTEOPTIONADD)
			;
		else if(g_Config.m_Debug && Msg == NETMSGTYPE_SV_VOTEOPTIONLISTADD && !GameClient()->m_Voting.IsReceivingOptions())
			;
		if((Msg == NETMSGTYPE_SV_VOTEOPTIONLISTADD || Msg == NETMSGTYPE_SV_VOTEOPTIONADD || Msg == NETMSGTYPE_SV_VOTEOPTIONGROUPEND) &&
			!GameClient()->m_Voting.IsReceivingOptions())
			ApplyKogVoteListRating();
		OnMessageFromConnection(Msg, pRawMsg, -1);
	}

	bool CImpactSystem::SubmitTickEventBatch(const STickEventBatch &Batch)
	{
		if(!CanCollect() || Batch.m_vCandidates.empty())
		{
			return false;
		}

		int ScopedTeamId = m_HasCurrentRun ? m_CurrentRun.Context().m_TeamId : 0;
		if(m_HasCurrentRun && !IsValidImpactTeam(ScopedTeamId))
		{
			return false;
		}
		if(!m_HasCurrentRun)
		{
			// START observation remains cross-client, but only a team containing a
			// currently present local main/dummy Tee may seed this user's Current Run.
			// Remote STARTs alone are not local participation, regardless of count.
			ScopedTeamId = SelectNewRunStartTeam(Batch, CurrentLocalTeamId());
			if(!IsValidImpactTeam(ScopedTeamId))
			{
				return false;
			}
		}
		STickEventBatch NormalizedBatch;
		NormalizedBatch.m_ServerTick = Batch.m_ServerTick;
		NormalizedBatch.m_vCandidates.reserve(std::min(Batch.m_vCandidates.size(), MAX_LEDGER_EVENTS));
		for(const SImpactEvent &Candidate : Batch.m_vCandidates)
		{
			if(!m_HasCurrentRun && Candidate.m_Type != EImpactEventType::START_CROSSING)
				continue;
			if(m_HasCurrentRun && Candidate.m_TeamId != 0 && Candidate.m_TeamId != ScopedTeamId)
				continue;
			if(Candidate.m_Type == EImpactEventType::START_CROSSING &&
				(!Candidate.m_Confirmed || Candidate.m_TeamId != ScopedTeamId))
				continue;
			if(NormalizedBatch.m_vCandidates.size() >= MAX_LEDGER_EVENTS)
				break;
			SImpactEvent Event = Candidate;
			if(Event.m_TeamId == 0)
				Event.m_TeamId = ScopedTeamId;
			if(Event.m_EventId == 0)
				Event.m_EventId = m_NextEventId++;
			else if(Event.m_EventId >= m_NextEventId)
				m_NextEventId = Event.m_EventId + 1;
			NormalizedBatch.m_vCandidates.push_back(std::move(Event));
		}
		if(NormalizedBatch.m_vCandidates.empty())
		{
			return false;
		}
		if(HasStartForCurrentParticipant(NormalizedBatch))
		{
			// A crossing by an existing participant normally starts a new attempt.
			// A participant that temporarily left the scoped team can instead
			// rejoin that same team and resume a paused run through its own start.
			if(m_CurrentRun.State() != EAnalysisState::PAUSED_NO_TEAM)
				DiscardActiveAnalysis();
		}
		if(!m_HasCurrentRun)
			EnsureRun(ScopedTeamId);
		if(!m_HasCurrentRun)
			return false;
		if(m_CurrentRun.StartedParticipantCount() == 0 && HasConfirmedStart(NormalizedBatch))
			ReconcileCurrentTeamRoster(NormalizedBatch.m_ServerTick, &NormalizedBatch);
		std::vector<int> vFallsBefore(NormalizedBatch.m_vCandidates.size(), -1);
		for(size_t EventIndex = 0; EventIndex < NormalizedBatch.m_vCandidates.size(); ++EventIndex)
		{
			const SImpactEvent &Event = NormalizedBatch.m_vCandidates[EventIndex];
			if(Event.m_RawDelta.m_Falls == 0)
				continue;
			const SParticipantId RawTarget = Event.m_Type == EImpactEventType::FALL_CONFIRMED && Event.m_Target.IsValid() ? Event.m_Target : Event.m_Actor;
			for(const SParticipant &Participant : m_CurrentRun.Participants())
				if(Participant.m_Id == RawTarget)
				{
					vFallsBefore[EventIndex] = Participant.m_RawStats.m_Falls;
					break;
				}
		}
		const bool Changed = m_CurrentRun.ApplyTickEventBatch(NormalizedBatch);
		if(Changed && m_LocalResetSnapshot.m_RunId != 0)
		{
			for(const SImpactEvent &Event : NormalizedBatch.m_vCandidates)
			{
				if(Event.m_Type == EImpactEventType::START_CROSSING &&
					(Event.m_Actor.m_ClientId == GameClient()->m_aLocalIds[0] || Event.m_Actor.m_ClientId == GameClient()->m_aLocalIds[1]) &&
					m_CurrentRun.HasParticipant(Event.m_Actor) && !m_CurrentRun.IsParticipantFinalized(Event.m_Actor))
				{
					m_LocalResetSnapshot = {};
					break;
				}
			}
		}
		for(size_t EventIndex = 0; EventIndex < NormalizedBatch.m_vCandidates.size(); ++EventIndex)
		{
			const SImpactEvent &Event = NormalizedBatch.m_vCandidates[EventIndex];
			if(Event.m_RawDelta.m_Falls == 0)
				continue;
			const SParticipantId RawTarget = Event.m_Type == EImpactEventType::FALL_CONFIRMED && Event.m_Target.IsValid() ? Event.m_Target : Event.m_Actor;
			int NewFalls = -1;
			for(const SParticipant &Participant : m_CurrentRun.Participants())
				if(Participant.m_Id == RawTarget)
				{
					NewFalls = Participant.m_RawStats.m_Falls;
					break;
				}
			bool LedgerAccepted = false;
			for(const SImpactEvent &AcceptedEvent : m_CurrentRun.Events())
				if(AcceptedEvent.m_EventId == Event.m_EventId && AcceptedEvent.m_AppliedExactlyOnce)
				{
					LedgerAccepted = true;
					break;
				}
			;
		}
		if(m_CurrentRun.IsFinalized())
			HandleFinalizedRun();
		else if(Changed)
			SaveActiveCheckpoint(true);
		return Changed;
	}

	bool CImpactSystem::SubmitStartCrossing(const SParticipantId &Participant, const char *pName, int64_t Tick, int TeamId)
	{
		if(!CanCollect())
			return false;
		SImpactEvent Event;
		Event.m_Type = EImpactEventType::START_CROSSING;
		Event.m_Actor = Participant;
		Event.m_TeamId = TeamId;
		Event.m_ActorName = pName ? pName : "";
		Event.m_StartTick = Tick;
		Event.m_ResolveTick = Tick;
		Event.m_Confirmed = true;
		STickEventBatch Batch;
		Batch.m_ServerTick = Tick;
		Batch.m_vCandidates.push_back(std::move(Event));
		return SubmitTickEventBatch(Batch);
	}

	bool CImpactSystem::SubmitParticipantPresence(const SParticipantId &Participant, bool Present, int64_t Tick)
	{
		if(!CanCollect() || !m_HasCurrentRun || !m_CurrentRun.HasParticipant(Participant))
			return false;
		SImpactEvent Event;
		Event.m_Type = EImpactEventType::PARTICIPANT_PRESENCE;
		Event.m_Actor = Participant;
		Event.m_StartTick = Tick;
		Event.m_ResolveTick = Tick;
		Event.m_Confirmed = true;
		Event.m_Present = Present;
		STickEventBatch Batch;
		Batch.m_ServerTick = Tick;
		Batch.m_vCandidates.push_back(std::move(Event));
		return SubmitTickEventBatch(Batch);
	}

	bool CImpactSystem::SubmitRunResult(ERunResult Result, int64_t Tick)
	{
		if(!CanCollect() || !m_HasCurrentRun || !IsTerminalResult(Result))
			return false;
		SImpactEvent Event;
		Event.m_Type = Result == ERunResult::FINISHED ? EImpactEventType::FINISH_CONFIRMED :
			Result == ERunResult::WIPED ? EImpactEventType::WIPE_CONFIRMED :
			Result == ERunResult::TEAM_RESET ? EImpactEventType::TEAM_RESET_CONFIRMED :
			Result == ERunResult::ABORTED_MAP_CHANGE ? EImpactEventType::MAP_CHANGE :
			Result == ERunResult::ABORTED_SERVER_CHANGE ? EImpactEventType::SERVER_CHANGE : EImpactEventType::CONNECTION_LOST;
		Event.m_StartTick = Tick;
		Event.m_ResolveTick = Tick;
		Event.m_Confirmed = true;
		STickEventBatch Batch;
		Batch.m_ServerTick = Tick;
		Batch.m_vCandidates.push_back(std::move(Event));
		return SubmitTickEventBatch(Batch);
	}

	bool CImpactSystem::SavePendingRun()
	{
		ExpirePendingSaveRuns();
		if(m_vPendingSaveRuns.empty())
			return false;
		return SavePendingRun(m_vPendingSaveRuns.front().m_Snapshot.m_RunId);
	}

	bool CImpactSystem::SavePendingRun(uint64_t RunId)
	{
		ExpirePendingSaveRuns();
		const auto It = std::find_if(m_vPendingSaveRuns.begin(), m_vPendingSaveRuns.end(), [RunId](const SPendingSaveRun &Pending) {
			return Pending.m_Snapshot.m_RunId == RunId;
		});
		if(It == m_vPendingSaveRuns.end())
			return false;
		const SRunSnapshot SnapshotData = It->m_Snapshot;
		if(!QueueHistoryRun(SnapshotData))
			return false;
		m_vPendingSaveRuns.erase(It);
		if(!m_HasCurrentRun)
			RemoveActiveCheckpoint();
		return true;
	}

	void CImpactSystem::DiscardPendingRun()
	{
		ExpirePendingSaveRuns();
		if(m_vPendingSaveRuns.empty())
			return;
		DiscardPendingRun(m_vPendingSaveRuns.front().m_Snapshot.m_RunId);
	}

	bool CImpactSystem::DiscardPendingRun(uint64_t RunId)
	{
		ExpirePendingSaveRuns();
		const auto It = std::find_if(m_vPendingSaveRuns.begin(), m_vPendingSaveRuns.end(), [RunId](const SPendingSaveRun &Pending) {
			return Pending.m_Snapshot.m_RunId == RunId;
		});
		if(It == m_vPendingSaveRuns.end())
			return false;
		m_vPendingSaveRuns.erase(It);
		if(!m_HasCurrentRun)
			RemoveActiveCheckpoint();
		return true;
	}

	bool CImpactSystem::DeleteHistoryRun(uint64_t RunId)
	{
		if(!m_HistoryIndexReady || Storage() == nullptr)
			return false;
		const bool InPersistentHistory = std::any_of(m_vPersistentHistoryIndex.begin(), m_vPersistentHistoryIndex.end(), [RunId](const SRunHistoryIndexEntry &Entry) {
			return Entry.m_Summary.m_RunId == RunId;
		});
		const bool InPendingHistory = std::any_of(m_vPendingHistoryRuns.begin(), m_vPendingHistoryRuns.end(), [RunId](const SRunSnapshot &SnapshotData) {
			return SnapshotData.m_RunId == RunId;
		});
		if(!InPersistentHistory && !InPendingHistory)
			return std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RunId) != m_vPendingHistoryDeletes.end();
		if(m_pHistoryPersistenceQueue && !m_bImpactPersistenceShuttingDown)
		{
			if(std::find(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RunId) == m_vPendingHistoryDeletes.end())
			{
				if(!CPersistence::SavePendingHistoryDelete(Storage(), RunId))
					return false;
				m_vPendingHistoryDeletes.push_back(RunId);
			}
			if(std::find(m_vQueuedHistoryDeleteIds.begin(), m_vQueuedHistoryDeleteIds.end(), RunId) == m_vQueuedHistoryDeleteIds.end())
			{
				m_vQueuedHistoryDeleteIds.push_back(RunId);
				m_pHistoryPersistenceQueue->Delete(RunId);
			}
			RebuildVisibleHistoryIndex();
			return true;
		}
		if(InPersistentHistory && !CPersistence::DeleteHistoryRunAtomic(Storage(), RunId, &m_vPersistentHistoryIndex))
			return false;
		if(!InPersistentHistory)
			CPersistence::RemovePendingHistoryRun(Storage(), RunId);
		CPersistence::RemovePendingHistoryDelete(Storage(), RunId);
		RemovePendingHistoryRun(RunId);
		m_vPendingHistoryDeletes.erase(std::remove(m_vPendingHistoryDeletes.begin(), m_vPendingHistoryDeletes.end(), RunId), m_vPendingHistoryDeletes.end());
		RebuildVisibleHistoryIndex();
		m_HistoryDetailCacheValid = false;
		return true;
	}
}
