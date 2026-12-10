#ifndef GAME_CLIENT_TOOLTIPS_H
#define GAME_CLIENT_TOOLTIPS_H

#include <game/client/ui_rect.h>

#include <base/color.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class CUi;
class ITextRender;

struct STooltipColoredLine
{
	std::string m_Text;
	ColorRGBA m_Color;
};

class CTooltip
{
public:
	CTooltip(const void *pId, const CUIRect &Rect, const char *pText, float WidthHint, float FontSize, bool Truncated) :
		m_pId(pId), m_Rect(Rect), m_pText(pText), m_WidthHint(WidthHint), m_FontSize(FontSize), m_Truncated(Truncated) {}

	const void *m_pId;
	CUIRect m_Rect;
	const char *m_pText;
	float m_WidthHint;
	float m_FontSize;
	bool m_Truncated;
	bool m_OnScreen = false; // Used to know if the tooltip should be rendered.
	float m_FadeTime = 0.75f;
	CUIRect m_AnchorRect{};
	bool m_HasAnchor = false;
	std::vector<STooltipColoredLine> m_vColoredLines;
	bool m_UseColoredLines = false;
};

/**
 * A UI-owned manager that caches and renders tooltips.
 *
 * Should be rendered after all other UI components have registered their tooltips.
 */
class CTooltips
{
	std::unordered_map<uintptr_t, CTooltip> m_Tooltips;
	std::optional<std::reference_wrapper<CTooltip>> m_ActiveTooltip;
	std::optional<std::reference_wrapper<CTooltip>> m_PreviousTooltip;
	int64_t m_HoverTime = -1;
	CUi *m_pUi = nullptr;
	ITextRender *m_pTextRender = nullptr;

	void SetActiveTooltip(CTooltip &Tooltip);
	void ClearActiveTooltip();
	CUi *Ui() const { return m_pUi; }
	ITextRender *TextRender() const { return m_pTextRender; }

public:
	void Init(CUi *pUi, ITextRender *pTextRender);
	void DoToolTip(const CTooltip &Tooltip);
	void DoColoredToolTip(const void *pId, const CUIRect *pNearRect, const std::vector<STooltipColoredLine> &vLines, float FontSize = 10.0f);
	void SetFadeTime(const void *pId, float Time);
	void OnReset();
	void OnRender();
};

#endif
