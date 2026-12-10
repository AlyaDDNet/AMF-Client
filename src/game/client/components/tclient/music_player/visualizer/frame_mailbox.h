/* Copyright © 2026 BestProject Team */
#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_VISUALIZER_FRAME_MAILBOX_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_VISUALIZER_FRAME_MAILBOX_H

#include "types.h"

#include <mutex>

namespace BestClientVisualizer
{

// Keep frame publication independent from the PulseAudio worker's control-state lock.
// The mailbox deliberately keeps only the newest frame, matching the renderer's polling model.
class CVisualizerFrameMailbox
{
public:
	void Store(const SVisualizerFrame &Frame)
	{
		std::lock_guard<std::mutex> Lock(m_Mutex);
		m_Frame = Frame;
	}

	SVisualizerFrame Load() const
	{
		std::lock_guard<std::mutex> Lock(m_Mutex);
		return m_Frame;
	}

private:
	mutable std::mutex m_Mutex;
	SVisualizerFrame m_Frame;
};

} // namespace BestClientVisualizer

#endif // GAME_CLIENT_COMPONENTS_TCLIENT_MUSIC_PLAYER_VISUALIZER_FRAME_MAILBOX_H
