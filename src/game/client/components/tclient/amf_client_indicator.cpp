#include "amf_client_indicator.h"

#include <base/log.h>
#include <base/mem.h>

#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/ui_rect.h>

static constexpr const char *AMF_INDICATOR_TEXTURE_PATH = "amfclient/amf_cat.png";
static constexpr const char *AMF_INDICATOR_LUNAR_TEXTURE_PATH = "amfclient/amf_cat_lunar.png";
static constexpr const char *AMF_INDICATOR_FESTIVE_TEXTURE_PATH = "amfclient/amf_cat_festive.png";
static constexpr float AMF_INDICATOR_ASPECT = 327.0f / 287.0f;
static constexpr float AMF_INDICATOR_U1 = 378.0f / 1024.0f;
static constexpr float AMF_INDICATOR_V1 = 619.0f / 1536.0f;
static constexpr float AMF_INDICATOR_U2 = 705.0f / 1024.0f;
static constexpr float AMF_INDICATOR_V2 = 906.0f / 1536.0f;

CAmfClientIndicator::CAmfClientIndicator()
{
	OnReset();
}

void CAmfClientIndicator::OnInit()
{
	AmfClientIndicatorPolicy::MigrateLegacyHideSelf(g_Config.m_AmfClientIndicatorPosition, g_Config.m_AmfClientIndicatorHideSelf);

	CImageInfo Image;
	if(!Graphics()->LoadPng(Image, AMF_INDICATOR_TEXTURE_PATH, IStorage::TYPE_ALL))
	{
		log_error("amf_client", "Failed to load AMF Client indicator texture '%s'.", AMF_INDICATOR_TEXTURE_PATH);
	}
	else
		m_ClassicTexture = Graphics()->LoadTextureRawMove(Image, 0, AMF_INDICATOR_TEXTURE_PATH);
	if(m_ClassicTexture.IsValid() && g_Config.m_AmfPresenceDebug)
		log_info("amf_presence", "AMF indicator PNG loaded path='%s'", AMF_INDICATOR_TEXTURE_PATH);

	CImageInfo LunarImage;
	if(!Graphics()->LoadPng(LunarImage, AMF_INDICATOR_LUNAR_TEXTURE_PATH, IStorage::TYPE_ALL))
		log_warn("amf_client", "Failed to load optional AMF Client indicator texture '%s'; Classic will be used.", AMF_INDICATOR_LUNAR_TEXTURE_PATH);
	else
	{
		if(LunarImage.m_Height > 0)
			m_LunarAspect = static_cast<float>(LunarImage.m_Width) / static_cast<float>(LunarImage.m_Height);
		if(LunarImage.m_Width > 1 && LunarImage.m_Height > 1)
			m_LunarTexelInset = vec2(0.5f / LunarImage.m_Width, 0.5f / LunarImage.m_Height);
		m_LunarTexture = Graphics()->LoadTextureRawMove(LunarImage, 0, AMF_INDICATOR_LUNAR_TEXTURE_PATH);
		if(!m_LunarTexture.IsValid())
			log_warn("amf_client", "Failed to create optional AMF Client indicator texture '%s'; Classic will be used.", AMF_INDICATOR_LUNAR_TEXTURE_PATH);
		else if(g_Config.m_AmfPresenceDebug)
			log_info("amf_presence", "AMF indicator PNG loaded path='%s'", AMF_INDICATOR_LUNAR_TEXTURE_PATH);
	}

	CImageInfo FestiveImage;
	if(!Graphics()->LoadPng(FestiveImage, AMF_INDICATOR_FESTIVE_TEXTURE_PATH, IStorage::TYPE_ALL))
		log_warn("amf_client", "Failed to load optional AMF Client indicator texture '%s'; Classic will be used.", AMF_INDICATOR_FESTIVE_TEXTURE_PATH);
	else
	{
		if(FestiveImage.m_Height > 0)
			m_FestiveAspect = static_cast<float>(FestiveImage.m_Width) / static_cast<float>(FestiveImage.m_Height);
		if(FestiveImage.m_Width > 1 && FestiveImage.m_Height > 1)
			m_FestiveTexelInset = vec2(0.5f / FestiveImage.m_Width, 0.5f / FestiveImage.m_Height);
		m_FestiveTexture = Graphics()->LoadTextureRawMove(FestiveImage, 0, AMF_INDICATOR_FESTIVE_TEXTURE_PATH);
		if(!m_FestiveTexture.IsValid())
			log_warn("amf_client", "Failed to create optional AMF Client indicator texture '%s'; Classic will be used.", AMF_INDICATOR_FESTIVE_TEXTURE_PATH);
		else if(g_Config.m_AmfPresenceDebug)
			log_info("amf_presence", "AMF indicator PNG loaded path='%s'", AMF_INDICATOR_FESTIVE_TEXTURE_PATH);
	}
}

void CAmfClientIndicator::OnShutdown()
{
	if(m_ClassicTexture.IsValid())
		Graphics()->UnloadTexture(&m_ClassicTexture);
	if(m_LunarTexture.IsValid())
		Graphics()->UnloadTexture(&m_LunarTexture);
	if(m_FestiveTexture.IsValid())
		Graphics()->UnloadTexture(&m_FestiveTexture);
}

bool CAmfClientIndicator::UseLunarTexture() const
{
	return AmfClientIndicatorPolicy::UsesLunarTexture(g_Config.m_AmfClientIndicatorCatStyle, m_LunarTexture.IsValid());
}

bool CAmfClientIndicator::UseFestiveTexture() const
{
	return AmfClientIndicatorPolicy::UsesFestiveTexture(g_Config.m_AmfClientIndicatorCatStyle, m_FestiveTexture.IsValid());
}

IGraphics::CTextureHandle CAmfClientIndicator::Texture() const
{
	if(UseFestiveTexture())
		return m_FestiveTexture;
	return UseLunarTexture() ? m_LunarTexture : m_ClassicTexture;
}

void CAmfClientIndicator::OnReset()
{
	mem_zero(m_aDebugRenderedWorld, sizeof(m_aDebugRenderedWorld));
}

void CAmfClientIndicator::OnStateChange(int NewState, int OldState)
{
	(void)OldState;
	if(NewState == IClient::STATE_OFFLINE)
		mem_zero(m_aDebugRenderedWorld, sizeof(m_aDebugRenderedWorld));
}

bool CAmfClientIndicator::IsPlayerAmf(int ClientId) const
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	if(Client()->State() != IClient::STATE_ONLINE)
		return false;

	for(const int LocalId : GameClient()->m_aLocalIds)
	{
		if(ClientId == LocalId)
			return true;
	}
	return GameClient()->m_AmfPresenceResolver.IsConfirmedAmf(ClientId);
}

bool CAmfClientIndicator::GetPlayerVersionLabel(int ClientId, char *pVersion, int VersionSize) const
{
	if(!pVersion || VersionSize <= 0)
		return false;
	pVersion[0] = '\0';
	if(!IsPlayerAmf(ClientId))
		return false;

	return GameClient()->m_AmfPresenceResolver.GetPlayerVersion(ClientId, pVersion, VersionSize);
}

bool CAmfClientIndicator::CanRender(int ClientId) const
{
	if(!g_Config.m_AmfClientIndicator || !Texture().IsValid() || !IsPlayerAmf(ClientId))
		return false;

	return true;
}

bool CAmfClientIndicator::CanRenderInWorld(int ClientId) const
{
	if(!CanRender(ClientId))
		return false;

	// Both settings are local presentation preferences. Match own Tee and Dummy
	// by their stable client IDs, independent of which connection is controlled.
	const int MainClientId = GameClient()->m_aLocalIds[IClient::CONN_MAIN];
	const int DummyClientId = Client()->DummyConnected() ? GameClient()->m_aLocalIds[IClient::CONN_DUMMY] : -1;
	const bool IsLocalClient = AmfClientIndicatorPolicy::IsLocalClientId(ClientId, MainClientId, DummyClientId);
	if(!AmfClientIndicatorPolicy::ShouldShowForRole(true, IsLocalClient, g_Config.m_AmfClientIndicatorHideSelf, g_Config.m_AmfClientIndicatorHideOthers))
		return false;

	if(g_Config.m_AmfPresenceDebug && IsPlayerAmf(ClientId) && !m_aDebugRenderedWorld[ClientId])
	{
		m_aDebugRenderedWorld[ClientId] = true;
		log_info("amf_presence", "AMF world indicator renderer accepted client_id=%d texture_loaded=%d", ClientId, Texture().IsValid());
	}
	return true;
}

bool CAmfClientIndicator::LayoutName(const CUIRect &Available, int ClientId, float FontSize, float NameWidth, CUIRect &NameRect, CUIRect &IconRect, bool ForceRight) const
{
	NameRect = Available;
	if(!CanRender(ClientId))
		return false;

	const float IconHeight = std::min(Available.h, std::max(12.0f, FontSize * 1.25f));
	const float IconWidth = IconHeight * AMF_INDICATOR_ASPECT;
	const float Spacing = std::max(2.0f, FontSize * 0.25f);
	if(!ForceRight && g_Config.m_AmfClientIndicatorPosition == 0)
	{
		IconRect = {
			Available.x - Spacing - IconWidth,
			Available.y + (Available.h - IconHeight) / 2.0f,
			IconWidth,
			IconHeight};
	}
	else
	{
		const float VisibleNameWidth = std::min(NameWidth, Available.w);
		IconRect = {
			Available.x + VisibleNameWidth + Spacing,
			Available.y + (Available.h - IconHeight) / 2.0f,
			IconWidth,
			IconHeight};
	}
	return true;
}

void CAmfClientIndicator::RenderIcon(const CUIRect &Rect, float Alpha) const
{
	const bool Lunar = UseLunarTexture();
	const bool Festive = UseFestiveTexture();
	const IGraphics::CTextureHandle &SelectedTexture = Festive ? m_FestiveTexture : (Lunar ? m_LunarTexture : m_ClassicTexture);
	if(!SelectedTexture.IsValid())
		return;

	Graphics()->TextureSet(SelectedTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
	if(Lunar)
		Graphics()->QuadsSetSubset(m_LunarTexelInset.x, m_LunarTexelInset.y, 1.0f - m_LunarTexelInset.x, 1.0f - m_LunarTexelInset.y);
	else if(Festive)
		Graphics()->QuadsSetSubset(m_FestiveTexelInset.x, m_FestiveTexelInset.y, 1.0f - m_FestiveTexelInset.x, 1.0f - m_FestiveTexelInset.y);
	else
		Graphics()->QuadsSetSubset(AMF_INDICATOR_U1, AMF_INDICATOR_V1, AMF_INDICATOR_U2, AMF_INDICATOR_V2);
	// Keep the shared layout box and center, but fit each image at its native
	// aspect ratio so Lunar is never stretched to match Classic's sprite crop.
	const float Aspect = Festive ? m_FestiveAspect : (Lunar ? m_LunarAspect : AMF_INDICATOR_ASPECT);
	AmfClientIndicatorPolicy::SIconRect IconRect = AmfClientIndicatorPolicy::FitTextureAspect(Rect.x, Rect.y, Rect.w, Rect.h, Aspect);
	if(Lunar)
		IconRect = AmfClientIndicatorPolicy::ScaleAroundCenter(IconRect, AmfClientIndicatorPolicy::LUNAR_VISIBLE_AREA_SCALE);
	else if(Festive)
		IconRect = AmfClientIndicatorPolicy::ScaleAroundCenter(IconRect, AmfClientIndicatorPolicy::FESTIVE_VISIBLE_AREA_SCALE);
	const IGraphics::CQuadItem Quad(
		IconRect.m_X,
		IconRect.m_Y,
		IconRect.m_Width,
		IconRect.m_Height);
	Graphics()->QuadsDrawTL(&Quad, 1);
	Graphics()->QuadsEnd();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
}
