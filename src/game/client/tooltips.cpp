#include "tooltips.h"

#include <base/time.h>

#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <game/client/ui.h>

#include <algorithm>

void CTooltips::Init(CUi *pUi, ITextRender *pTextRender)
{
	m_pUi = pUi;
	m_pTextRender = pTextRender;
	OnReset();
}

void CTooltips::OnReset()
{
	m_HoverTime = -1;
	m_Tooltips.clear();
	ClearActiveTooltip();
}

void CTooltips::SetActiveTooltip(CTooltip &Tooltip)
{
	if(!m_ActiveTooltip.has_value() || m_ActiveTooltip->get().m_pId != Tooltip.m_pId)
		Tooltip.m_HasAnchor = false;
	m_ActiveTooltip.emplace(Tooltip);
}

void CTooltips::ClearActiveTooltip()
{
	m_ActiveTooltip.reset();
	m_PreviousTooltip.reset();
}

void CTooltips::DoToolTip(const CTooltip &Tooltip)
{
	const uintptr_t Id = reinterpret_cast<uintptr_t>(Tooltip.m_pId);
	const auto &[Entry, WasInserted] = m_Tooltips.emplace(Id, Tooltip);
	CTooltip &StoredTooltip = Entry->second;
	if(!WasInserted)
	{
		const bool RectChanged = StoredTooltip.m_Rect.x != Tooltip.m_Rect.x || StoredTooltip.m_Rect.y != Tooltip.m_Rect.y || StoredTooltip.m_Rect.w != Tooltip.m_Rect.w || StoredTooltip.m_Rect.h != Tooltip.m_Rect.h;
		const bool ContentChanged = StoredTooltip.m_pText != Tooltip.m_pText || StoredTooltip.m_WidthHint != Tooltip.m_WidthHint || StoredTooltip.m_FontSize != Tooltip.m_FontSize || StoredTooltip.m_Truncated != Tooltip.m_Truncated || StoredTooltip.m_UseColoredLines != Tooltip.m_UseColoredLines || StoredTooltip.m_vColoredLines.size() != Tooltip.m_vColoredLines.size();
		bool ColoredLinesChanged = false;
		for(size_t i = 0; !ColoredLinesChanged && i < Tooltip.m_vColoredLines.size(); ++i)
		{
			const STooltipColoredLine &OldLine = StoredTooltip.m_vColoredLines[i];
			const STooltipColoredLine &NewLine = Tooltip.m_vColoredLines[i];
			ColoredLinesChanged = OldLine.m_Text != NewLine.m_Text || OldLine.m_Color.r != NewLine.m_Color.r || OldLine.m_Color.g != NewLine.m_Color.g || OldLine.m_Color.b != NewLine.m_Color.b || OldLine.m_Color.a != NewLine.m_Color.a;
		}
		if(RectChanged || ContentChanged || ColoredLinesChanged)
			StoredTooltip.m_HasAnchor = false;

		// Preserve AMF's per-tooltip fade override and cached placement while updating
		// values that can change because of window resizing, localization or UI state.
		StoredTooltip.m_Rect = Tooltip.m_Rect;
		StoredTooltip.m_pText = Tooltip.m_pText;
		StoredTooltip.m_WidthHint = Tooltip.m_WidthHint;
		StoredTooltip.m_FontSize = Tooltip.m_FontSize;
		StoredTooltip.m_Truncated = Tooltip.m_Truncated;
		StoredTooltip.m_vColoredLines = Tooltip.m_vColoredLines;
		StoredTooltip.m_UseColoredLines = Tooltip.m_UseColoredLines;
	}

	StoredTooltip.m_OnScreen = true;
	if(Ui()->HotItem() == StoredTooltip.m_pId)
		SetActiveTooltip(StoredTooltip);
}

void CTooltips::DoColoredToolTip(const void *pId, const CUIRect *pNearRect, const std::vector<STooltipColoredLine> &vLines, float FontSize)
{
	CTooltip Tooltip(pId, *pNearRect, "", -1.0f, FontSize, false);
	Tooltip.m_vColoredLines = vLines;
	Tooltip.m_UseColoredLines = true;
	DoToolTip(Tooltip);
}

void CTooltips::SetFadeTime(const void *pId, float Time)
{
	const auto It = m_Tooltips.find(reinterpret_cast<uintptr_t>(pId));
	if(It != m_Tooltips.end())
		It->second.m_FadeTime = Time;
}

void CTooltips::OnRender()
{
	if(!m_ActiveTooltip.has_value())
		return;

	CTooltip &Tooltip = m_ActiveTooltip->get();
	if(Ui()->HotItem() != Tooltip.m_pId || !Tooltip.m_Rect.Inside(Ui()->MousePos()))
	{
		Tooltip.m_OnScreen = false;
		ClearActiveTooltip();
		return;
	}
	if(!Tooltip.m_OnScreen)
		return;

	// Only reset the delay when the final tooltip chosen for this frame changes.
	if(!m_PreviousTooltip.has_value() || m_PreviousTooltip->get().m_pId != Tooltip.m_pId)
		m_HoverTime = time_get();
	m_PreviousTooltip.emplace(Tooltip);

	const float SecondsBeforeFadeIn = Tooltip.m_FadeTime;
	const float SecondsSinceActivation = (time_get() - m_HoverTime) / static_cast<float>(time_freq());
	if(SecondsSinceActivation < SecondsBeforeFadeIn)
		return;
	const float SecondsFadeIn = g_Config.m_AmfSmoothHud && g_Config.m_AmfAnimMenu ?
		std::clamp(g_Config.m_AmfAnimDuration / 1000.0f, 0.06f, 0.30f) :
		0.25f;
	const float AlphaFactor = SecondsSinceActivation < SecondsBeforeFadeIn + SecondsFadeIn ? (SecondsSinceActivation - SecondsBeforeFadeIn) / SecondsFadeIn : 1.0f;

	constexpr float Margin = 5.0f;
	constexpr float Padding = 5.0f;
	const float FontSize = Tooltip.m_FontSize;
	const CUIRect *pScreen = Ui()->Screen();
	const float LineWidth = Tooltip.m_Truncated && Tooltip.m_WidthHint <= 0.0f ? pScreen->w - 4 * Margin : Tooltip.m_WidthHint;

	CUIRect Rect;
	Rect.w = 0.0f;
	Rect.h = 0.0f;
	if(Tooltip.m_UseColoredLines)
	{
		for(const STooltipColoredLine &Line : Tooltip.m_vColoredLines)
			Rect.w = std::max(Rect.w, TextRender()->TextWidth(FontSize, Line.m_Text.c_str()));
		Rect.h = static_cast<float>(Tooltip.m_vColoredLines.size()) * (FontSize + 2.0f);
		Rect.w += 2.0f * Padding;
		Rect.h += 2.0f * Padding;
	}
	else
	{
		const STextBoundingBox BoundingBox = TextRender()->TextBoundingBox(FontSize, Tooltip.m_pText, -1, LineWidth);
		Rect.w = BoundingBox.m_W + 2.0f * Padding;
		Rect.h = BoundingBox.m_H + 2.0f * Padding;
	}

	Rect.w = std::min(Rect.w, pScreen->w - 2.0f * Margin);
	Rect.h = std::min(Rect.h, pScreen->h - 2.0f * Margin);

	if(Tooltip.m_Truncated && !Tooltip.m_UseColoredLines)
	{
		// DDNet 20.2.1 behavior: show truncated text as a directly aligned overlay,
		// moving it back onscreen if the label is close to a window edge.
		if(Tooltip.m_Rect.x + Rect.w < pScreen->w && Tooltip.m_Rect.y + Rect.h < pScreen->h)
		{
			Rect.x = Tooltip.m_Rect.x - Margin;
			Rect.y = Tooltip.m_Rect.y + (Tooltip.m_Rect.h - Rect.h) / 2.0f;
		}
		else
		{
			const float OffscreenRight = std::max(Tooltip.m_Rect.x + Rect.w - pScreen->w, 0.0f);
			const float OffscreenBottom = std::max(Tooltip.m_Rect.y + Rect.h - pScreen->h, 0.0f);
			Rect.x = std::max(0.0f, Tooltip.m_Rect.x - Margin - OffscreenRight);
			Rect.y = std::max(0.0f, Tooltip.m_Rect.y + (Tooltip.m_Rect.h - Rect.h) / 2.0f - OffscreenBottom);
		}
	}
	else if(!Tooltip.m_HasAnchor)
	{
		const float CenterX = Tooltip.m_Rect.x + Tooltip.m_Rect.w * 0.5f;
		const float CenterY = Tooltip.m_Rect.y + Tooltip.m_Rect.h * 0.5f;
		if(Tooltip.m_Rect.y - Rect.h - Margin > pScreen->y)
		{
			Rect.x = std::clamp(CenterX - Rect.w / 2.0f, Margin, pScreen->w - Rect.w - Margin);
			Rect.y = Tooltip.m_Rect.y - Rect.h - Margin;
		}
		else if(Tooltip.m_Rect.y + Tooltip.m_Rect.h + Margin < pScreen->h)
		{
			Rect.x = std::clamp(CenterX - Rect.w / 2.0f, Margin, pScreen->w - Rect.w - Margin);
			Rect.y = Tooltip.m_Rect.y + Tooltip.m_Rect.h + Margin;
		}
		else if(Tooltip.m_Rect.x + Tooltip.m_Rect.w + Margin + Rect.w < pScreen->w)
		{
			Rect.x = Tooltip.m_Rect.x + Tooltip.m_Rect.w + Margin;
			Rect.y = std::clamp(CenterY - Rect.h / 2.0f, Margin, pScreen->h - Rect.h - Margin);
		}
		else
		{
			Rect.x = std::clamp(Tooltip.m_Rect.x - Rect.w - Margin, Margin, pScreen->w - Rect.w - Margin);
			Rect.y = std::clamp(CenterY - Rect.h / 2.0f, Margin, pScreen->h - Rect.h - Margin);
		}
		Tooltip.m_AnchorRect = Rect;
		Tooltip.m_HasAnchor = true;
	}
	else
		Rect = Tooltip.m_AnchorRect;

	Rect.Draw(ColorRGBA(0.2f, 0.2f, 0.2f, 0.8f * AlphaFactor), IGraphics::CORNER_ALL, Padding);
	Rect.Margin(Padding, &Rect);

	if(Tooltip.m_UseColoredLines)
	{
		for(const STooltipColoredLine &ColoredLine : Tooltip.m_vColoredLines)
		{
			CUIRect LineRect;
			Rect.HSplitTop(FontSize + 2.0f, &LineRect, &Rect);
			SLabelProperties Props;
			Props.SetColor(ColoredLine.m_Color.WithMultipliedAlpha(AlphaFactor));
			Ui()->DoLabel(&LineRect, ColoredLine.m_Text.c_str(), FontSize, TEXTALIGN_ML, Props);
		}
	}
	else
	{
		CTextCursor Cursor;
		Cursor.SetPosition(Rect.TopLeft());
		Cursor.m_FontSize = FontSize;
		Cursor.m_LineWidth = LineWidth;

		STextContainerIndex TextContainerIndex;
		const unsigned OldRenderFlags = TextRender()->GetRenderFlags();
		TextRender()->SetRenderFlags(OldRenderFlags | TEXT_RENDER_FLAG_ONE_TIME_USE);
		TextRender()->CreateTextContainer(TextContainerIndex, &Cursor, Tooltip.m_pText);
		TextRender()->SetRenderFlags(OldRenderFlags);

		if(TextContainerIndex.Valid())
		{
			ColorRGBA TextColor = TextRender()->DefaultTextColor();
			TextColor.a *= AlphaFactor;
			ColorRGBA OutlineColor = TextRender()->DefaultTextOutlineColor();
			OutlineColor.a *= AlphaFactor;
			TextRender()->RenderTextContainer(TextContainerIndex, TextColor, OutlineColor);
		}
		TextRender()->DeleteTextContainer(TextContainerIndex);
	}

	Tooltip.m_OnScreen = false;
}
