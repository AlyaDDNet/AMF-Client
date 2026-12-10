#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_IMPACT_IMPACT_PERSISTENCE_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_IMPACT_IMPACT_PERSISTENCE_H

/*
 * Copyright (c) 2026 alya?
 * Original AMF Impact / Run Statistics code, developed for AMF Client.
 * Licensed under licenses/AMF-Impact-LICENSE.txt.
 */

#include "impact_types.h"

#include <cstdint>
#include <vector>

class IStorage;

namespace AmfImpact
{
	struct SRunHistoryIndexEntry
	{
		// Only fields consumed by the history list are populated in this snapshot.
		SRunSnapshot m_Summary;
		size_t m_ParticipantCount = 0;
		uint64_t m_Offset = 0;
		uint64_t m_Length = 0;
		bool m_SourceIsBackup = false;
		// Runtime-only entry backed by the durable history outbox until the worker
		// commits it into history.json. Never serialized into history-index.json.
		bool m_PendingPersistence = false;
	};
	struct SHistoryIndexDocument;

	class CPersistence
	{
		static constexpr const char *HISTORY_FILE = "amf_impact/history.json";
		static constexpr const char *HISTORY_TEMP_FILE = "amf_impact/history.json.tmp";
		static constexpr const char *HISTORY_BACKUP_FILE = "amf_impact/history.json.bak";
		static constexpr const char *HISTORY_INDEX_FILE = "amf_impact/history-index.json";
		static constexpr const char *HISTORY_INDEX_TEMP_FILE = "amf_impact/history-index.json.tmp";
		static constexpr const char *HISTORY_INDEX_BACKUP_FILE = "amf_impact/history-index.json.bak";
		static constexpr const char *ACTIVE_FILE = "amf_impact/active.json";
		static constexpr const char *ACTIVE_TEMP_FILE = "amf_impact/active.json.tmp";
		static constexpr const char *ACTIVE_BACKUP_FILE = "amf_impact/active.json.bak";

		static bool WriteAtomic(IStorage *pStorage, const char *pFile, const char *pTempFile, const char *pBackupFile, const std::string &Data, const char **ppFailureStage = nullptr);
		static bool WriteHistoryIndex(IStorage *pStorage, const char *pSource, uint64_t RunsCloseOffset, std::vector<SRunHistoryIndexEntry> *pEntries);
		static bool ReadJson(IStorage *pStorage, const char *pFile, bool (*pReader)(const void *, void *), void *pUser);
		static bool ReadHistoryDocument(const void *pJson, void *pUser);
		static bool ReadHistoryIndexDocument(const void *pJson, void *pUser);
		static bool ReadCurrentHistoryIndex(IStorage *pStorage, SHistoryIndexDocument *pIndex);
		static bool ReadActiveDocument(const void *pJson, void *pUser);

	public:
		static bool SaveHistory(IStorage *pStorage, const std::vector<SRunSnapshot> &vHistory, bool HistoryLoadSucceeded = true);
		static bool LoadHistory(IStorage *pStorage, std::vector<SRunSnapshot> *pHistory);
		static bool BuildHistoryIndexFromJson(const char *pData, size_t Length, std::vector<SRunHistoryIndexEntry> *pEntries);
		static bool LoadOrBuildHistoryIndex(IStorage *pStorage, std::vector<SRunHistoryIndexEntry> *pEntries, bool *pRebuilt = nullptr);
		static bool LoadHistoryRun(IStorage *pStorage, const SRunHistoryIndexEntry &Entry, SRunSnapshot *pSnapshot);
		static bool AppendHistoryRunAtomic(IStorage *pStorage, const SRunSnapshot &SnapshotData, std::vector<SRunHistoryIndexEntry> *pEntries);
		static bool DeleteHistoryRunAtomic(IStorage *pStorage, uint64_t RunId, std::vector<SRunHistoryIndexEntry> *pEntries);
		// Durable, small outbox records let the live client defer the expensive
		// atomic history-file rewrite to a worker without losing finalized runs.
		static bool SavePendingHistoryRun(IStorage *pStorage, const SRunSnapshot &SnapshotData);
		static bool LoadPendingHistoryRuns(IStorage *pStorage, std::vector<SRunSnapshot> *pSnapshots);
		static bool RemovePendingHistoryRun(IStorage *pStorage, uint64_t RunId);
		static bool SavePendingHistoryDelete(IStorage *pStorage, uint64_t RunId);
		static bool LoadPendingHistoryDeletes(IStorage *pStorage, std::vector<uint64_t> *pRunIds);
		static bool RemovePendingHistoryDelete(IStorage *pStorage, uint64_t RunId);
		static bool SaveActive(IStorage *pStorage, const SRunSnapshot &SnapshotData, uint64_t NextRunId, uint64_t NextEventId, const char **ppFailureStage = nullptr);
		static bool LoadActive(IStorage *pStorage, SRunSnapshot *pSnapshot, uint64_t *pNextRunId, uint64_t *pNextEventId);
		static void RemoveActive(IStorage *pStorage);
	};
}

#endif
