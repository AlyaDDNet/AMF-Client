#include "envelope_state.h"

#include <base/time.h>

#include <game/client/gameclient.h>
#include <game/localization.h>

#include <chrono>

using namespace std::chrono_literals;

CEnvelopeState::CEnvelopeState(IMap *pMap, bool OnlineOnly) :
	m_pMap(pMap)
{
	m_pEnvelopePoints = std::make_shared<CMapBasedEnvelopePointAccess>(m_pMap);
	m_OnlineOnly = OnlineOnly;
}

void CEnvelopeState::EnvelopeEval(int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels) const
{
	Evaluate(TimeOffsetMillis, EnvelopeIndex, Result, Channels, nullptr, nullptr, nullptr);
}

bool CEnvelopeState::EnvelopeEvalWithSegment(
	int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels,
	ColorRGBA &SegmentStart, ColorRGBA &SegmentEnd, bool &SegmentStationary) const
{
	return Evaluate(TimeOffsetMillis, EnvelopeIndex, Result, Channels, &SegmentStart, &SegmentEnd, &SegmentStationary);
}

bool CEnvelopeState::Evaluate(
	int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels,
	ColorRGBA *pSegmentStart, ColorRGBA *pSegmentEnd, bool *pSegmentStationary) const
{
	using namespace std::chrono;

	if(!m_pMap)
		return false;

	int EnvelopeStart, EnvelopeNum;
	m_pMap->GetType(MAPITEMTYPE_ENVELOPE, &EnvelopeStart, &EnvelopeNum);
	if(EnvelopeIndex < 0 || EnvelopeIndex >= EnvelopeNum)
		return false;

	const CMapItemEnvelope *pItem = (CMapItemEnvelope *)m_pMap->GetItem(EnvelopeStart + EnvelopeIndex);
	if(pItem->m_Channels <= 0)
		return false;
	Channels = std::min({Channels, (size_t)pItem->m_Channels, (size_t)CEnvPoint::MAX_CHANNELS});

	m_pEnvelopePoints->SetPointsRange(pItem->m_StartPoint, pItem->m_NumPoints);
	if(m_pEnvelopePoints->NumPoints() == 0)
		return false;

	nanoseconds Time;

	// offline rendering (like menu background) relies on local time
	if(!m_OnlineOnly)
	{
		Time = time_get_nanoseconds();
	}
	else
	{
		// online rendering
		if(GameClient()->m_Snap.m_pGameInfoObj)
		{
			static const nanoseconds s_NanosPerTick = nanoseconds(1s) / static_cast<int64_t>(Client()->GameTickSpeed());

			// get the lerp of the current tick and prev
			int EnvelopeTick;
			double TickRatio;
			if(Client()->State() == IClient::STATE_DEMOPLAYBACK || !g_Config.m_ClPredict ||
				(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId != SPEC_FREEVIEW))
			{
				EnvelopeTick = Client()->PrevGameTick(g_Config.m_ClDummy) - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick;
				const int CurTick = Client()->GameTick(g_Config.m_ClDummy) - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick;
				TickRatio = mix<double>(0, CurTick - EnvelopeTick, (double)Client()->IntraGameTick(g_Config.m_ClDummy));
			}
			else
			{
				EnvelopeTick = Client()->PredGameTick(g_Config.m_ClDummy) - 1 - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick;
				TickRatio = (double)Client()->PredIntraGameTick(g_Config.m_ClDummy);
			}
			Time = duration_cast<nanoseconds>(TickRatio * s_NanosPerTick) + EnvelopeTick * s_NanosPerTick;
		}
		else
		{
			Time = nanoseconds::zero();
		}
	}

	Time += milliseconds(TimeOffsetMillis);
	CRenderMap::RenderEvalEnvelope(m_pEnvelopePoints.get(), Time, Result, Channels);

	if(!pSegmentStart || !pSegmentEnd || !pSegmentStationary || m_pEnvelopePoints->NumPoints() < 2)
		return false;

	const CEnvPoint *pLastPoint = m_pEnvelopePoints->GetPoint(m_pEnvelopePoints->NumPoints() - 1);
	const int64_t MaxPointTime = (int64_t)pLastPoint->m_Time.GetInternal() * nanoseconds(1ms).count();
	if(MaxPointTime > 0)
		Time = nanoseconds(Time.count() % MaxPointTime);
	else
		Time = nanoseconds::zero();
	const double TimeMillis = Time.count() / (double)nanoseconds(1ms).count();
	const int SegmentCount = m_pEnvelopePoints->NumPoints() - 1;
	int FoundIndex = m_pEnvelopePoints->FindPointIndex(CFixedTime(TimeMillis));
	const bool InHoldBeforeFirstPoint = FoundIndex < 0;
	if(InHoldBeforeFirstPoint)
		FoundIndex = SegmentCount - 1;

	auto GetSegment = [&](int Index, ColorRGBA &Start, ColorRGBA &End) {
		const CEnvPoint *pCurrentPoint = m_pEnvelopePoints->GetPoint(Index);
		const CEnvPoint *pNextPoint = m_pEnvelopePoints->GetPoint(Index + 1);
		if(pNextPoint->m_Time - pCurrentPoint->m_Time <= CFixedTime(0))
			return false;

		Start = ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
		End = ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
		bool Stationary = true;
		for(size_t Channel = 0; Channel < Channels; Channel++)
		{
			Start[Channel] = fx2f(pCurrentPoint->m_aValues[Channel]);
			End[Channel] = fx2f(pNextPoint->m_aValues[Channel]);
			if(pCurrentPoint->m_Curvetype != CURVETYPE_STEP && Start[Channel] != End[Channel])
				Stationary = false;
		}
		if(Stationary && pCurrentPoint->m_Curvetype == CURVETYPE_BEZIER)
		{
			const CEnvPointBezier *pCurrentBezier = m_pEnvelopePoints->GetBezier(Index);
			const CEnvPointBezier *pNextBezier = m_pEnvelopePoints->GetBezier(Index + 1);
			if(pCurrentBezier && pNextBezier)
			{
				for(size_t Channel = 0; Channel < Channels; Channel++)
				{
					if(pCurrentBezier->m_aOutTangentDeltaY[Channel] != 0 || pNextBezier->m_aInTangentDeltaY[Channel] != 0)
						Stationary = false;
				}
			}
		}
		return !Stationary;
	};

	ColorRGBA CurrentStart(0.0f, 0.0f, 0.0f, 0.0f);
	ColorRGBA CurrentEnd(0.0f, 0.0f, 0.0f, 0.0f);
	const bool CurrentMoving = !InHoldBeforeFirstPoint && GetSegment(FoundIndex, CurrentStart, CurrentEnd);
	if(CurrentMoving)
	{
		*pSegmentStart = CurrentStart;
		*pSegmentEnd = CurrentEnd;
		*pSegmentStationary = false;
		return true;
	}

	// While a tile pauses at an endpoint, keep the last moving segment's two
	// endpoints so the route markers remain visible through the turnaround.
	for(int Offset = InHoldBeforeFirstPoint ? 0 : 1; Offset < SegmentCount; Offset++)
	{
		const int PreviousIndex = (FoundIndex - Offset + SegmentCount) % SegmentCount;
		ColorRGBA PreviousStart(0.0f, 0.0f, 0.0f, 0.0f);
		ColorRGBA PreviousEnd(0.0f, 0.0f, 0.0f, 0.0f);
		if(GetSegment(PreviousIndex, PreviousStart, PreviousEnd))
		{
			*pSegmentStart = PreviousStart;
			*pSegmentEnd = PreviousEnd;
			*pSegmentStationary = false;
			return true;
		}
	}

	*pSegmentStart = CurrentStart;
	*pSegmentEnd = CurrentEnd;
	*pSegmentStationary = true;
	return true;
}
