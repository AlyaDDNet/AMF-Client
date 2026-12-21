#ifndef GAME_CLIENT_COMPONENTS_ENVELOPE_STATE_H
#define GAME_CLIENT_COMPONENTS_ENVELOPE_STATE_H

#include <game/client/component.h>
#include <game/map/render_interfaces.h>
#include <game/map/render_map.h>

#include <memory>

class CEnvelopeState : public CComponent, public IEnvelopeEval
{
public:
	CEnvelopeState() :
		m_pEnvelopePoints(nullptr), m_pMap(nullptr) {}
	CEnvelopeState(IMap *pMap, bool OnlineOnly);
	void EnvelopeEval(int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels) const override;
	bool EnvelopeEvalWithSegment(
		int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels,
		ColorRGBA &SegmentStart, ColorRGBA &SegmentEnd, bool &SegmentStationary) const;

	int Sizeof() const override { return sizeof(*this); }

private:
	bool Evaluate(
		int TimeOffsetMillis, int EnvelopeIndex, ColorRGBA &Result, size_t Channels,
		ColorRGBA *pSegmentStart, ColorRGBA *pSegmentEnd, bool *pSegmentStationary) const;
	std::shared_ptr<CMapBasedEnvelopePointAccess> m_pEnvelopePoints;
	IMap *m_pMap;
	bool m_OnlineOnly;
};

#endif
