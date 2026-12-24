/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "sounds.h"
#include <engine/client/sound_pack_policy.h>

#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/shared/config.h>
#include <engine/shared/linereader.h>
#include <engine/sound.h>
#include <engine/storage.h>

#include <generated/client_data.h>

#include <game/client/components/camera.h>
#include <game/client/components/menus.h>
#include <game/client/gameclient.h>
#include <game/localization.h>

#include <cstring>

namespace
{
bool IsSafeSoundPackName(const char *pName)
{
	return pName && pName[0] && str_comp(pName, ".") != 0 && str_comp(pName, "..") != 0 &&
		std::strchr(pName, '/') == nullptr && std::strchr(pName, '\\') == nullptr && std::strchr(pName, ':') == nullptr;
}

bool ReadBestClientSoundPack(IStorage *pStorage, char *pPack, size_t PackSize)
{
	CLineReader Reader;
	if(!Reader.OpenFile(pStorage->OpenFile("settings_BestClient.cfg", IOFLAG_READ, IStorage::TYPE_SAVE)))
		return false;

	char aPackLine[512];
	pPack[0] = '\0';
	bool SawPackSetting = false;
	while(const char *pLine = Reader.Get())
	{
		if(!str_startswith(pLine, "snd_pack "))
			continue;
		SawPackSetting = true;
		str_copy(aPackLine, pLine, sizeof(aPackLine));
		char *pValue = aPackLine + 9;
		while(*pValue == ' ' || *pValue == '\t')
			++pValue;
		if(*pValue == '"')
		{
			++pValue;
			char *pEnd = std::strrchr(pValue, '"');
			if(!pEnd)
				continue;
			*pEnd = '\0';
		}
		else
		{
			char *pEnd = pValue + str_length(pValue);
			while(pEnd > pValue && (pEnd[-1] == ' ' || pEnd[-1] == '\t' || pEnd[-1] == '\r'))
				*--pEnd = '\0';
		}
		if(IsSafeSoundPackName(pValue) && static_cast<size_t>(str_length(pValue)) < PackSize)
			str_copy(pPack, pValue, PackSize);
	}
	if(pPack[0] != '\0')
		return true;
	if(!SawPackSetting)
	{
		// BestClient's absent setting means its default sound pack.
		str_copy(pPack, "default", PackSize);
		return true;
	}
	return false;
}

bool SoundPackFolderExists(IStorage *pStorage, const char *pPack)
{
	char aPath[256];
	str_format(aPath, sizeof(aPath), "assets/audio/%s", pPack);
	if(pStorage->FolderExists(aPath, IStorage::TYPE_ALL))
		return true;
	str_format(aPath, sizeof(aPath), "audio/%s", pPack);
	return pStorage->FolderExists(aPath, IStorage::TYPE_ALL);
}
} // namespace

CSoundLoading::CSoundLoading(CGameClient *pGameClient, bool Render) :
	m_pGameClient(pGameClient),
	m_Render(Render)
{
	Abortable(true);
}

void CSoundLoading::Run()
{
	{
		std::lock_guard<std::mutex> Lock(m_Mutex);
		if(State() == IJob::STATE_ABORTED)
			return;
		m_Running = true;
	}

	const auto Finish = [this]() {
		{
			std::lock_guard<std::mutex> Lock(m_Mutex);
			m_Running = false;
		}
		m_Condition.notify_all();
	};

	for(int s = 0; s < g_pData->m_NumSounds; s++)
	{
		const char *pLoadingCaption = Localize("Loading DDNet Client");
		const char *pLoadingContent = Localize("Loading sound files");

		for(int i = 0; i < g_pData->m_aSounds[s].m_NumSounds; i++)
		{
			if(State() == IJob::STATE_ABORTED)
			{
				Finish();
				return;
			}

			const char *pFilename = g_pData->m_aSounds[s].m_aSounds[i].m_pFilename;
			int Id;
			if(str_comp(pFilename, "audio/amf_thunder.wv") == 0)
			{
				// This client-only effect has a bundled sound and is not part of user
				// weapon sound packs. Load the bundled sample directly so a pack that
				// does not contain it cannot silently disable thunder.
				void *pData = nullptr;
				unsigned DataSize = 0;
				if(m_pGameClient->Storage()->ReadFile(pFilename, IStorage::TYPE_ALL, &pData, &DataSize))
				{
					Id = m_pGameClient->Sound()->LoadWVFromMem(pData, DataSize, false, pFilename);
					free(pData);
				}
				else
					Id = -1;
			}
			else
				Id = m_pGameClient->Sound()->LoadWV(pFilename);
			g_pData->m_aSounds[s].m_aSounds[i].m_Id = Id;
			// try to render a frame
			if(m_Render)
				m_pGameClient->m_Menus.RenderLoading(pLoadingCaption, pLoadingContent, 0);
		}

		if(m_Render)
			m_pGameClient->m_Menus.RenderLoading(pLoadingCaption, pLoadingContent, 1);
	}
	Finish();
}

void CSoundLoading::AbortAndWait()
{
	std::unique_lock<std::mutex> Lock(m_Mutex);
	if(State() != IJob::STATE_DONE)
		IJob::Abort();
	m_Condition.wait(Lock, [this] { return !m_Running; });
}

void CSounds::UpdateChannels()
{
	const float NewGuiSoundVolume = g_Config.m_SndChatVolume / 100.0f;
	if(NewGuiSoundVolume != m_GuiSoundVolume)
	{
		m_GuiSoundVolume = NewGuiSoundVolume;
		Sound()->SetChannel(CSounds::CHN_GUI, m_GuiSoundVolume, 0.0f);
	}

	const float NewGameSoundVolume = g_Config.m_SndGameVolume / 100.0f;
	if(NewGameSoundVolume != m_GameSoundVolume)
	{
		m_GameSoundVolume = NewGameSoundVolume;
		Sound()->SetChannel(CSounds::CHN_WORLD, 0.9f * m_GameSoundVolume, 1.0f);
		Sound()->SetChannel(CSounds::CHN_GLOBAL, m_GameSoundVolume, 0.0f);
	}

	const float NewMapSoundVolume = g_Config.m_SndMapVolume / 100.0f;
	if(NewMapSoundVolume != m_MapSoundVolume)
	{
		m_MapSoundVolume = NewMapSoundVolume;
		Sound()->SetChannel(CSounds::CHN_MAPSOUND, m_MapSoundVolume, 1.0f);
	}

	const float NewBackgroundMusicVolume = g_Config.m_SndBackgroundMusicVolume / 100.0f;
	if(NewBackgroundMusicVolume != m_BackgroundMusicVolume)
	{
		m_BackgroundMusicVolume = NewBackgroundMusicVolume;
		Sound()->SetChannel(CSounds::CHN_MUSIC, m_BackgroundMusicVolume, 1.0f);
	}
}

int CSounds::GetSampleId(int SetId)
{
	if(!g_Config.m_SndEnable || !Sound()->IsSoundEnabled() || m_WaitForSoundJob || SetId < 0 || SetId >= g_pData->m_NumSounds)
		return -1;

	CDataSoundset *pSet = &g_pData->m_aSounds[SetId];
	if(!pSet->m_NumSounds)
		return -1;

	if(pSet->m_NumSounds == 1)
		return pSet->m_aSounds[0].m_Id;

	// return random one
	int Id;
	do
	{
		Id = rand() % pSet->m_NumSounds;
	} while(Id == pSet->m_Last);
	pSet->m_Last = Id;
	return pSet->m_aSounds[Id].m_Id;
}

void CSounds::OnInit()
{
	UpdateChannels();
	ClearQueue();
	m_SoundPackConfigLoaded = false;
	m_SoundPackPreferenceResolved = false;
	str_copy(m_aLoadedSoundPack, g_Config.m_SndPack);

	// load sounds
	if(g_Config.m_ClThreadsoundloading)
	{
		m_pSoundJob = std::make_shared<CSoundLoading>(GameClient(), false);
		GameClient()->Engine()->AddJob(m_pSoundJob);
		m_WaitForSoundJob = true;
		GameClient()->m_Menus.RenderLoading(Localize("Loading DDNet Client"), Localize("Loading sound files"), 0);
	}
	else
	{
		CSoundLoading(GameClient(), true).Run();
		m_WaitForSoundJob = false;
	}
}

void CSounds::OnUpdate()
{
	if(m_SoundPackPreferenceResolved)
		return;

	// Client settings are executed after component OnInit. Resolve the imported
	// preference only now, when the saved AMF/DDNet values have finished loading.
	m_SoundPackConfigLoaded = true;
	char aPreviousPack[sizeof(g_Config.m_SndPack)];
	const bool HasPreviousPack = ReadBestClientSoundPack(Storage(), aPreviousPack, sizeof(aPreviousPack));
	const bool PreviousPackAvailable = HasPreviousPack && SoundPackFolderExists(Storage(), aPreviousPack);
	const bool HasBaseline = g_Config.m_AmfSoundPackBestClientLastSeen[0] != '\0';
	const bool PreviousPreferenceChanged = HasBaseline && HasPreviousPack &&
		str_comp(g_Config.m_AmfSoundPackBestClientLastSeen, aPreviousPack) != 0;
	const bool ImportPreviousPack = PreviousPackAvailable &&
		SoundPackPolicy::ShouldImportPreviousPreference(
			HasBaseline,
			PreviousPreferenceChanged,
			g_Config.m_SndPack,
			aPreviousPack,
			true,
			g_Config.m_AmfSoundPackMigrationDone,
			g_Config.m_AmfSoundPackUserPreference != 0);

	bool PersistPreference = true;
	if(ImportPreviousPack && str_comp(g_Config.m_SndPack, aPreviousPack) != 0)
	{
		char aPreviousAmfPack[sizeof(g_Config.m_SndPack)];
		str_copy(aPreviousAmfPack, g_Config.m_SndPack);
		str_copy(g_Config.m_SndPack, aPreviousPack);
		if(!ConfigManager()->SaveDomain(ConfigDomain::DDNET))
		{
			str_copy(g_Config.m_SndPack, aPreviousAmfPack);
			PersistPreference = false;
		}
	}

	if(PersistPreference)
	{
		bool AmfStateChanged = false;
		if(PreviousPackAvailable)
		{
			str_copy(m_aLastBestClientPack, aPreviousPack);
			if(str_comp(g_Config.m_AmfSoundPackBestClientLastSeen, aPreviousPack) != 0)
			{
				str_copy(g_Config.m_AmfSoundPackBestClientLastSeen, aPreviousPack);
				AmfStateChanged = true;
			}
		}
		else if(!HasPreviousPack)
		{
			str_copy(m_aLastBestClientPack, "<none>");
			if(!HasBaseline)
			{
				str_copy(g_Config.m_AmfSoundPackBestClientLastSeen, "<none>");
				AmfStateChanged = true;
			}
		}
		else
			str_copy(m_aLastBestClientPack, aPreviousPack);

		if(g_Config.m_AmfSoundPackMigrationDone < SoundPackPolicy::CURRENT_SYNC_VERSION && (PreviousPackAvailable || !HasBaseline))
		{
			g_Config.m_AmfSoundPackMigrationDone = SoundPackPolicy::CURRENT_SYNC_VERSION;
			AmfStateChanged = true;
		}
		if(ImportPreviousPack && g_Config.m_AmfSoundPackUserPreference)
		{
			g_Config.m_AmfSoundPackUserPreference = 0;
			AmfStateChanged = true;
		}
		if(AmfStateChanged)
			ConfigManager()->SaveDomain(ConfigDomain::AMFCLIENT);
	}
	else
		str_copy(m_aLastBestClientPack, HasPreviousPack ? aPreviousPack : "<none>");

	// A config loaded after OnInit or a migrated preference may differ from the
	// pack whose samples were loaded at startup. Reload once with the final value.
	if(str_comp(m_aLoadedSoundPack, g_Config.m_SndPack) != 0)
		Clear();
	m_SoundPackPreferenceResolved = true;
}

void CSounds::MarkSoundPackPreferenceExplicit()
{
	if(!m_SoundPackConfigLoaded)
		return;
	g_Config.m_AmfSoundPackUserPreference = 1;
	str_copy(g_Config.m_AmfSoundPackBestClientLastSeen, m_aLastBestClientPack[0] ? m_aLastBestClientPack : "<none>");
	g_Config.m_AmfSoundPackMigrationDone = SoundPackPolicy::CURRENT_SYNC_VERSION;
	ConfigManager()->SaveDomain(ConfigDomain::AMFCLIENT);
}

void CSounds::OnReset()
{
	if(Client()->State() >= IClient::STATE_ONLINE)
	{
		Sound()->StopAll();
		ClearQueue();
	}
}

void CSounds::OnStateChange(int NewState, int OldState)
{
	if(NewState == IClient::STATE_ONLINE || NewState == IClient::STATE_DEMOPLAYBACK)
		OnReset();
}

void CSounds::Clear()
{
	// DDNet 20.1 can report an abort before a running job has actually stopped.
	// Wait for its final sample write before unloading shared sound data.
	if(m_WaitForSoundJob && m_pSoundJob)
	{
		m_pSoundJob->AbortAndWait();
		m_WaitForSoundJob = false;
	}

	Sound()->StopAll();
	ClearQueue();
	str_copy(m_aLoadedSoundPack, g_Config.m_SndPack);

	for(int s = 0; s < g_pData->m_NumSounds; s++)
	{
		for(int i = 0; i < g_pData->m_aSounds[s].m_NumSounds; i++)
		{
			if(g_pData->m_aSounds[s].m_aSounds[i].m_Id != -1)
			{
				Sound()->UnloadSample(g_pData->m_aSounds[s].m_aSounds[i].m_Id);
				g_pData->m_aSounds[s].m_aSounds[i].m_Id = -1;
			}
		}
	}

	if(g_Config.m_ClThreadsoundloading)
	{
		m_pSoundJob = std::make_shared<CSoundLoading>(GameClient(), false);
		GameClient()->Engine()->AddJob(m_pSoundJob);
		m_WaitForSoundJob = true;
	}
	else
	{
		CSoundLoading(GameClient(), false).Run();
	}
}

void CSounds::OnRender()
{
	// check for sound initialisation
	if(m_WaitForSoundJob)
	{
		if(m_pSoundJob->State() == IJob::STATE_DONE)
			m_WaitForSoundJob = false;
		else
			return;
	}

	Sound()->SetListenerPosition(GameClient()->m_Camera.m_Center);
	UpdateChannels();

	// play sound from queue
	if(m_QueuePos > 0)
	{
		int64_t Now = time();
		if(m_QueueWaitTime <= Now)
		{
			Play(m_aQueue[0].m_Channel, m_aQueue[0].m_SetId, 1.0f);
			m_QueueWaitTime = Now + time_freq() * 3 / 10; // wait 300ms before playing the next one
			if(--m_QueuePos > 0)
				mem_move(m_aQueue, m_aQueue + 1, m_QueuePos * sizeof(CQueueEntry));
		}
	}
}

void CSounds::ClearQueue()
{
	mem_zero(m_aQueue, sizeof(m_aQueue));
	m_QueuePos = 0;
	m_QueueWaitTime = time();
}

void CSounds::Enqueue(int Channel, int SetId)
{
	if(GameClient()->m_SuppressEvents)
		return;
	if(m_QueuePos >= QUEUE_SIZE)
		return;
	if(Channel != CHN_MUSIC && g_Config.m_ClEditor)
		return;

	m_aQueue[m_QueuePos].m_Channel = Channel;
	m_aQueue[m_QueuePos++].m_SetId = SetId;
}

void CSounds::PlayAndRecord(int Channel, int SetId, float Volume, vec2 Position)
{
	// TODO: Volume and position are currently not recorded for sounds played with this function
	// TODO: This also causes desync sounds during demo playback of demos recorded on high ping servers:
	//       https://github.com/ddnet/ddnet/issues/1282
	CNetMsg_Sv_SoundGlobal Msg;
	Msg.m_SoundId = SetId;
	Client()->SendPackMsgActive(&Msg, MSGFLAG_NOSEND | MSGFLAG_RECORD);

	PlayAt(Channel, SetId, Volume, Position);
}

void CSounds::Play(int Channel, int SetId, float Volume)
{
	PlaySample(Channel, GetSampleId(SetId), 0, Volume);
}

void CSounds::PlayAt(int Channel, int SetId, float Volume, vec2 Position)
{
	PlaySampleAt(Channel, GetSampleId(SetId), 0, Volume, Position);
}

void CSounds::Stop(int SetId)
{
	if(m_WaitForSoundJob || SetId < 0 || SetId >= g_pData->m_NumSounds)
		return;

	const CDataSoundset *pSet = &g_pData->m_aSounds[SetId];
	for(int i = 0; i < pSet->m_NumSounds; i++)
		if(pSet->m_aSounds[i].m_Id != -1)
			Sound()->Stop(pSet->m_aSounds[i].m_Id);
}

bool CSounds::IsPlaying(int SetId)
{
	if(m_WaitForSoundJob || SetId < 0 || SetId >= g_pData->m_NumSounds)
		return false;

	const CDataSoundset *pSet = &g_pData->m_aSounds[SetId];
	for(int i = 0; i < pSet->m_NumSounds; i++)
		if(pSet->m_aSounds[i].m_Id != -1 && Sound()->IsPlaying(pSet->m_aSounds[i].m_Id))
			return true;
	return false;
}

ISound::CVoiceHandle CSounds::PlaySample(int Channel, int SampleId, int Flags, float Volume)
{
	if(GameClient()->m_SuppressEvents || (Channel == CHN_MUSIC && !g_Config.m_SndMusic) || SampleId == -1)
		return ISound::CVoiceHandle();

	if(Channel == CHN_MUSIC)
		Flags |= ISound::FLAG_LOOP;

	return Sound()->Play(Channel, SampleId, Flags, Volume);
}

ISound::CVoiceHandle CSounds::PlaySampleAt(int Channel, int SampleId, int Flags, float Volume, vec2 Position)
{
	if(GameClient()->m_SuppressEvents || (Channel == CHN_MUSIC && !g_Config.m_SndMusic) || SampleId == -1)
		return ISound::CVoiceHandle();

	if(Channel == CHN_MUSIC)
		Flags |= ISound::FLAG_LOOP;

	return Sound()->PlayAt(Channel, SampleId, Flags, Volume, Position);
}
