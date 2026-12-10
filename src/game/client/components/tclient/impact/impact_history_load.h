#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_IMPACT_IMPACT_HISTORY_LOAD_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_IMPACT_IMPACT_HISTORY_LOAD_H

#include "impact_types.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>

namespace AmfImpact
{
	// Transfers a read-only history result from an engine job to the client thread.
	// Polling is non-blocking; waiting is reserved for operations that must mutate
	// the complete history without risking overwriting entries not loaded yet.
	class CHistoryLoadState
	{
		std::mutex m_Mutex;
		std::condition_variable m_Condition;
		std::atomic<bool> m_Complete{false};
		bool m_Taken = false;
		bool m_Succeeded = false;
		std::vector<SRunSnapshot> m_vHistory;

	public:
		void Publish(bool Succeeded, std::vector<SRunSnapshot> vHistory)
		{
			{
				std::lock_guard<std::mutex> Lock(m_Mutex);
				m_Succeeded = Succeeded;
				m_vHistory = std::move(vHistory);
				m_Complete.store(true, std::memory_order_release);
			}
			m_Condition.notify_all();
		}

		void Wait()
		{
			std::unique_lock<std::mutex> Lock(m_Mutex);
			m_Condition.wait(Lock, [this] { return m_Complete.load(std::memory_order_acquire); });
		}

		bool TryTake(std::vector<SRunSnapshot> *pHistory, bool *pSucceeded)
		{
			if(pHistory == nullptr || pSucceeded == nullptr)
				return false;
			if(!m_Complete.load(std::memory_order_acquire))
				return false;
			std::lock_guard<std::mutex> Lock(m_Mutex);
			if(!m_Taken)
			{
				*pSucceeded = m_Succeeded;
				*pHistory = std::move(m_vHistory);
				m_Taken = true;
				return true;
			}
			else
				return false;
		}
	};
}

#endif
