#ifndef GAME_CLIENT_COMPONENTS_TCLIENT_AMF_CLIENT_INDICATOR_H
#define GAME_CLIENT_COMPONENTS_TCLIENT_AMF_CLIENT_INDICATOR_H

#include <game/client/component.h>
#include <engine/graphics.h>
#include <engine/shared/protocol.h>

#include "amf_client_indicator_policy.h"

class CUIRect;

class CAmfClientIndicator : public CComponent
{
public:
	CAmfClientIndicator();
	int Sizeof() const override { return sizeof(*this); }
	void OnInit() override;
	void OnShutdown() override;
	void OnReset() override;
	void OnStateChange(int NewState, int OldState) override;

	bool IsPlayerAmf(int ClientId) const;
	IGraphics::CTextureHandle Texture() const;
	bool CanRender(int ClientId) const;
	bool CanRenderInWorld(int ClientId) const;
	bool GetPlayerVersionLabel(int ClientId, char *pVersion, int VersionSize) const;
	bool LayoutName(const CUIRect &Available, int ClientId, float FontSize, float NameWidth, CUIRect &NameRect, CUIRect &IconRect, bool ForceRight = false) const;
	void RenderIcon(const CUIRect &Rect, float Alpha = 1.0f) const;

private:
	bool UseLunarTexture() const;
	bool UseFestiveTexture() const;
	IGraphics::CTextureHandle m_ClassicTexture;
	IGraphics::CTextureHandle m_LunarTexture;
	IGraphics::CTextureHandle m_FestiveTexture;
	float m_LunarAspect = 1.0f;
	vec2 m_LunarTexelInset = vec2(0.0f, 0.0f);
	float m_FestiveAspect = 1.0f;
	vec2 m_FestiveTexelInset = vec2(0.0f, 0.0f);
	mutable bool m_aDebugRenderedWorld[MAX_CLIENTS];
};

#endif
