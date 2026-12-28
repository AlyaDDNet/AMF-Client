#pragma once

#include <algorithm>
#include <cmath>

namespace AmfMusicPlayerLayoutPolicy
{
struct SRect
{
	float m_X = 0.0f;
	float m_Y = 0.0f;
	float m_W = 0.0f;
	float m_H = 0.0f;
};

inline float FullSizeExpandedHeight(float Scale)
{
	return 35.5f * std::max(Scale, 0.001f);
}

inline bool FullSizeGroupVisible(float ControlsT, bool GeometryFits, bool SnapshotValid)
{
	return ControlsT > 0.45f && GeometryFits && SnapshotValid;
}

inline bool TransportGroupVisible(float ControlsRenderT, bool MiniLayout, bool MiniControlsVisible, bool TransportFits)
{
	return ControlsRenderT > 0.001f && (MiniLayout ? MiniControlsVisible : TransportFits);
}

inline SRect AnchoredRect(float X, float Y, float CanvasWidth, float CanvasHeight, float Width, float Height)
{
	return {std::clamp(X, 0.0f, CanvasWidth), std::clamp(Y, 0.0f, CanvasHeight), Width, Height};
}

// The saved HUD point is the center of the complete player, including its footer.
inline SRect CenteredRect(float CenterX, float CenterY, float Width, float Height, float FooterHeight = 0.0f)
{
	return {CenterX - Width * 0.5f, CenterY - (Height + std::max(0.0f, FooterHeight)) * 0.5f, Width, Height};
}

// During hover expansion the top edge stays at the captured position while
// the panel width remains centered on its saved HUD anchor.
inline SRect TopAnchoredRect(float CenterX, float TopY, float Width, float Height)
{
	return {CenterX - Width * 0.5f, TopY, Width, Height};
}

struct SCurtainTopAnchor
{
	float m_TopY = 0.0f;
	bool m_Active = false;
};

inline void CaptureCurtainTop(SCurtainTopAnchor &Anchor, float TopY)
{
	if(!Anchor.m_Active)
	{
		Anchor.m_TopY = TopY;
		Anchor.m_Active = true;
	}
}

inline void ResetCurtainTop(SCurtainTopAnchor &Anchor)
{
	Anchor = {};
}

inline void BeginCurtainIfNeeded(SCurtainTopAnchor &Anchor, bool TargetExpanded, float CurrentTopY, bool Reset)
{
	if(Reset)
		ResetCurtainTop(Anchor);
	else if(TargetExpanded)
		CaptureCurtainTop(Anchor, CurrentTopY);
}

inline void ResetPlayerHoverGeometry(float &Expansion, float &Hover, SCurtainTopAnchor &Curtain)
{
	Expansion = 0.0f;
	Hover = 0.0f;
	ResetCurtainTop(Curtain);
}

inline SRect PositionPlayerPanel(float CenterX, float CenterY, float Width, float Height, float FooterHeight, const SCurtainTopAnchor &Curtain)
{
	return Curtain.m_Active ? TopAnchoredRect(CenterX, Curtain.m_TopY, Width, Height) : CenteredRect(CenterX, CenterY, Width, Height, FooterHeight);
}

inline SRect ComputePlayerFrameRect(float CenterX, float CenterY,
	float CompactWidth, float CompactHeight, float ExpandedWidth, float ExpandedHeight,
	float ExpansionT, float FooterHeight, const SCurtainTopAnchor &Curtain)
{
	ExpansionT = std::clamp(ExpansionT, 0.0f, 1.0f);
	const float Width = CompactWidth + (ExpandedWidth - CompactWidth) * ExpansionT;
	const float Height = CompactHeight + (ExpandedHeight - CompactHeight) * ExpansionT;
	return PositionPlayerPanel(CenterX, CenterY, Width, Height, FooterHeight, Curtain);
}

struct SAnimatedScalar
{
	float m_Value = 0.0f;
	float m_Start = 0.0f;
	float m_Target = 0.0f;
	float m_Progress = 1.0f;
	bool m_Initialized = false;
};

struct SExpansionAnimation
{
	float m_Value = 0.0f;
	float m_Velocity = 0.0f;
	bool m_Initialized = false;
};

// Player geometry always follows its own animation, independently of Smooth HUD.
inline float AdvanceAnimatedScalar(SAnimatedScalar &Animation, float Target, float Delta, int DurationMs)
{
	if(!Animation.m_Initialized)
	{
		Animation.m_Value = Target;
		Animation.m_Start = Target;
		Animation.m_Target = Target;
		Animation.m_Progress = 1.0f;
		Animation.m_Initialized = true;
		return Target;
	}

	if(std::abs(Target - Animation.m_Target) > 0.01f)
	{
		Animation.m_Start = Animation.m_Value;
		Animation.m_Target = Target;
		Animation.m_Progress = 0.0f;
	}

	if(Animation.m_Progress < 1.0f)
	{
		const float Duration = std::max(DurationMs, 40) / 1000.0f;
		const float FrameDelta = std::min(std::max(Delta, 0.0f), 0.035f);
		Animation.m_Progress = std::min(1.0f, Animation.m_Progress + FrameDelta / Duration);
		const float T = Animation.m_Progress * Animation.m_Progress * (3.0f - 2.0f * Animation.m_Progress);
		Animation.m_Value = Animation.m_Start + (Animation.m_Target - Animation.m_Start) * T;
	}
	return Animation.m_Value;
}

// Critically damped expansion keeps velocity through quick hover reversals.
// Unlike restarting a smoothstep segment, changing direction does not inject a
// stop at the reversal frame. The scalar still approaches exact endpoints.
inline float AdvanceExpansionAnimation(SExpansionAnimation &Animation, float Current, float Target, float Delta, int DurationMs)
{
	if(!Animation.m_Initialized)
	{
		Animation.m_Value = std::clamp(Current, 0.0f, 1.0f);
		Animation.m_Initialized = true;
	}
	Target = std::clamp(Target, 0.0f, 1.0f);
	const float FrameDelta = std::min(std::max(Delta, 0.0f), 0.035f);
	if(FrameDelta <= 0.0f)
		return Animation.m_Value;

	const float Duration = std::max(DurationMs, 40) / 1000.0f;
	const float Omega = 4.0f / Duration;
	const float Offset = Animation.m_Value - Target;
	const float Temp = (Animation.m_Velocity + Omega * Offset) * FrameDelta;
	const float Decay = expf(-Omega * FrameDelta);
	const float NewOffset = (Offset + Temp) * Decay;
	const float NewVelocity = (Animation.m_Velocity - Omega * Temp) * Decay;
	const float NewValue = Target + NewOffset;
	if((Target - Animation.m_Value) * (Target - NewValue) <= 0.0f)
	{
		Animation.m_Value = Target;
		Animation.m_Velocity = 0.0f;
	}
	else
	{
		Animation.m_Value = std::clamp(NewValue, 0.0f, 1.0f);
		Animation.m_Velocity = NewVelocity;
	}
	if(std::abs(Target - Animation.m_Value) < 0.0005f && std::abs(Animation.m_Velocity) < 0.005f)
	{
		Animation.m_Value = Target;
		Animation.m_Velocity = 0.0f;
	}
	return Animation.m_Value;
}

inline float AdvanceExpansion(float Current, float Target, float Delta, int DurationMs)
{
	const float Duration = std::max(DurationMs, 40) / 1000.0f;
	const float FrameDelta = std::min(std::max(Delta, 0.0f), 0.035f);
	const float Step = FrameDelta / Duration;
	return Current + std::clamp(Target - Current, -Step, Step);
}

inline float ExpansionProgress(float Progress)
{
	Progress = std::clamp(Progress, 0.0f, 1.0f);
	return Progress * Progress * (3.0f - 2.0f * Progress);
}

inline float StableTransitionFont(float CompactFont, float ExpandedFont, float TransitionProgress)
{
	(void)CompactFont;
	(void)TransitionProgress;
	return ExpandedFont;
}

inline SRect SnapRectToPixelGrid(float PixelWidth, float PixelHeight, const SRect &Rect)
{
	if(PixelWidth <= 0.0f || PixelHeight <= 0.0f)
		return Rect;
	const float Left = roundf(Rect.m_X / PixelWidth) * PixelWidth;
	const float Top = roundf(Rect.m_Y / PixelHeight) * PixelHeight;
	const float Right = roundf((Rect.m_X + Rect.m_W) / PixelWidth) * PixelWidth;
	const float Bottom = roundf((Rect.m_Y + Rect.m_H) / PixelHeight) * PixelHeight;
	const float Width = Rect.m_W > 0.0f ? std::max(PixelWidth, Right - Left) : 0.0f;
	const float Height = Rect.m_H > 0.0f ? std::max(PixelHeight, Bottom - Top) : 0.0f;
	return {Left, Top, Width, Height};
}

inline float SnapFontToPixelGrid(float PixelSize, float FontSize)
{
	if(PixelSize <= 0.0f || FontSize <= 0.0f)
		return FontSize;
	return std::max(PixelSize, roundf(FontSize / PixelSize) * PixelSize);
}

inline void SnapCenteredRectXToPixelGrid(float PixelWidth, float CenterX, float &X, float &W)
{
	if(PixelWidth <= 0.0f || W <= 0.0f)
		return;
	W = std::max(PixelWidth, roundf(W / PixelWidth) * PixelWidth);
	X = CenterX - W * 0.5f;
}

inline float AdvancedLyricsFont(float Scale, float TextScale, bool MiniMode)
{
	return (MiniMode ? 6.0f : 5.25f) * Scale * TextScale;
}

inline float AdvancedTextContentBottom(float Scale, float TextScale, float LyricsRows, bool MiniMode)
{
	float Bottom = 0.8f + (5.25f * TextScale + 0.3f) + 0.25f + (3.45f * TextScale + 0.25f);
	const float FirstLineT = std::clamp(LyricsRows, 0.0f, 1.0f);
	const float SecondLineT = std::clamp(LyricsRows - 1.0f, 0.0f, 1.0f);
	Bottom += FirstLineT * (0.45f + AdvancedLyricsFont(Scale, TextScale, MiniMode) / Scale + 0.2f);
	Bottom += SecondLineT * (0.35f + AdvancedLyricsFont(Scale, TextScale, MiniMode) / Scale + 0.16f);
	return Bottom * Scale;
}

inline float AdvancedStackHeight(float Scale, float TextScale, float LyricsRows, bool MiniMode)
{
	return AdvancedTextContentBottom(Scale, TextScale, LyricsRows, MiniMode) + 1.1f * Scale;
}

inline float AdvancedControlsOffset(float Scale, float TextScale, float LyricsRows, bool MiniMode)
{
	return std::max(0.0f, AdvancedTextContentBottom(Scale, TextScale, LyricsRows, MiniMode) + 0.55f * Scale - 17.1f * Scale);
}

// Keep the Expanded outer panel at its two-line lyrics height in every content
// state and style. The larger Mini/Full layout is used so changing layout mode
// cannot change the panel's final height either.
inline float MaximumExpandedPanelHeight(float Scale, float TextScale)
{
	const float MiniLyricsSpace = AdvancedControlsOffset(Scale, TextScale, 2.0f, true);
	const float FullLyricsSpace = AdvancedControlsOffset(Scale, TextScale, 2.0f, false);
	return FullSizeExpandedHeight(Scale) + std::max(MiniLyricsSpace, FullLyricsSpace);
}

inline float ExpandedPanelWidth(float BaseWidth, float TextSlotWidth, float LeftInset, float RightInset, float StylePadding)
{
	return std::max(BaseWidth, TextSlotWidth + 2.0f * std::max(LeftInset, RightInset)) + StylePadding;
}

inline bool RectanglesOverlap(const SRect &A, const SRect &B)
{
	return A.m_X < B.m_X + B.m_W && B.m_X < A.m_X + A.m_W &&
		A.m_Y < B.m_Y + B.m_H && B.m_Y < A.m_Y + A.m_H;
}

inline bool PointInsideBodyOrFooter(const SRect &Body, const SRect &Footer, bool HasFooter, float X, float Y)
{
	const bool InBody = X >= Body.m_X && X <= Body.m_X + Body.m_W && Y >= Body.m_Y && Y <= Body.m_Y + Body.m_H;
	const bool InFooter = HasFooter && X >= Footer.m_X && X <= Footer.m_X + Footer.m_W && Y >= Footer.m_Y && Y <= Footer.m_Y + Footer.m_H;
	return InBody || InFooter;
}

inline SRect ExpandRect(const SRect &Rect, float PadX, float PadY)
{
	return {Rect.m_X - PadX, Rect.m_Y - PadY, Rect.m_W + 2.0f * PadX, Rect.m_H + 2.0f * PadY};
}

inline SRect AspectFitCentered(float X, float Y, float BoxWidth, float BoxHeight, float TextureWidth, float TextureHeight)
{
	if(BoxWidth <= 0.0f || BoxHeight <= 0.0f || TextureWidth <= 0.0f || TextureHeight <= 0.0f)
		return {X + BoxWidth * 0.5f, Y + BoxHeight * 0.5f, 0.0f, 0.0f};
	const float Aspect = TextureWidth / TextureHeight;
	float Width = BoxWidth;
	float Height = Width / Aspect;
	if(Height > BoxHeight)
	{
		Height = BoxHeight;
		Width = Height * Aspect;
	}
	return {X + (BoxWidth - Width) * 0.5f, Y + (BoxHeight - Height) * 0.5f, Width, Height};
}

struct SFullSizeControlGeometry
{
	bool m_ControlsFit = false;
	bool m_TransportFits = false;
	bool m_SeekFits = false;
	bool m_VolumeFits = false;
	SRect m_Previous;
	SRect m_PlayPause;
	SRect m_Next;
	SRect m_PreviousHitbox;
	SRect m_PlayPauseHitbox;
	SRect m_NextHitbox;
	SRect m_SeekBar;
	SRect m_SeekHitbox;
	SRect m_CurrentTime;
	SRect m_TotalTime;
	SRect m_Mute;
	SRect m_MuteHitbox;
	SRect m_VolumeBar;
	SRect m_VolumeHitbox;
	SRect m_VolumeValue;
};

inline SFullSizeControlGeometry ComputeFullSizeControlGeometry(
	const SRect &View,
	const SRect &Content,
	float ArtistBottom,
	float Scale,
	float WidthScale,
	float ControlsYOffset,
	float PixelWidth,
	float AdditionalControlsYOffset = 0.0f,
	bool AdvancedLayout = false)
{
	SFullSizeControlGeometry Result;
	Scale = std::max(Scale, 0.001f);
	WidthScale = std::max(WidthScale, 0.0f);

	// Keep the Full Size sliders on the same proportions as the supplied 310x97
	// panel reference. These are relative to the real HUD view, not screen pixels.
	constexpr float ReferencePanelWidth = 310.0f;
	constexpr float ReferencePanelHeight = 97.0f;
	const float SideInset = View.m_W * (15.0f / ReferencePanelWidth);
	const float TimeWidth = 15.0f * Scale;
	const float TimeHeight = 2.2f * Scale;
	// Keep the existing time font and size, but place the text well inside the
	// lower panel edge instead of using the old 1.7-unit content margin.
	const float TimeBottomInset = 2.8f * Scale;
	const float TimeY = std::max(Content.m_Y, View.m_Y + View.m_H - TimeBottomInset - TimeHeight);
	Result.m_CurrentTime = {View.m_X + SideInset, TimeY, TimeWidth, TimeHeight};
	Result.m_TotalTime = {View.m_X + View.m_W - SideInset - TimeWidth, TimeY, TimeWidth, TimeHeight};

	// Keep the existing AMF full-size transport controls in their original top-band
	// geometry. The extra panel height is reserved for seek/time controls below them.
	const float CenterX = View.m_X + View.m_W * 0.5f;
	const float ButtonY = View.m_Y + 17.8f * Scale + std::clamp(ControlsYOffset, 0.0f, 0.75f * Scale) + std::max(0.0f, AdditionalControlsYOffset);
	Result.m_Previous = {CenterX - 10.05f * Scale * WidthScale, ButtonY, 4.8f * Scale * WidthScale, 4.8f * Scale};
	Result.m_PlayPause = {CenterX - 3.45f * Scale * WidthScale, ButtonY - 0.7f * Scale, 6.9f * Scale * WidthScale, 6.9f * Scale};
	Result.m_Next = {CenterX + 5.25f * Scale * WidthScale, ButtonY, 4.8f * Scale * WidthScale, 4.8f * Scale};
	const float ButtonGap = 1.8f * Scale * WidthScale;
	const float ButtonHitMarginX = std::min(1.2f * Scale, ButtonGap * 0.45f);
	const float MinButtonHitY = ArtistBottom + 0.1f * Scale;
	const float MaxButtonHitY = std::max(MinButtonHitY, Result.m_CurrentTime.m_Y - 0.1f * Scale);
	auto ButtonHitbox = [&](const SRect &Rect) {
		const float Top = std::min(Rect.m_Y + Rect.m_H * 0.5f, std::max(MinButtonHitY, Rect.m_Y - 0.45f * Scale));
		const float Bottom = std::min(MaxButtonHitY, Rect.m_Y + Rect.m_H + 0.45f * Scale);
		return SRect{Rect.m_X - ButtonHitMarginX, Top, Rect.m_W + 2.0f * ButtonHitMarginX, std::max(0.0f, Bottom - Top)};
	};
	Result.m_PreviousHitbox = ButtonHitbox(Result.m_Previous);
	Result.m_PlayPauseHitbox = ButtonHitbox(Result.m_PlayPause);
	Result.m_NextHitbox = ButtonHitbox(Result.m_Next);

	const float SeekHeight = std::max(PixelWidth, View.m_H * (4.0f / ReferencePanelHeight));
	const float BaseSeekY = View.m_Y + View.m_H * (72.5f / ReferencePanelHeight);
	const float SeekHitTopPadding = 0.4f * Scale;
	const float SeekRevealClearance = 0.6f * Scale;
	const float SeekButtonHitboxBottom = std::max({
		Result.m_PreviousHitbox.m_Y + Result.m_PreviousHitbox.m_H,
		Result.m_PlayPauseHitbox.m_Y + Result.m_PlayPauseHitbox.m_H,
		Result.m_NextHitbox.m_Y + Result.m_NextHitbox.m_H});
	const float MinSeekY = SeekButtonHitboxBottom + SeekHitTopPadding + SeekRevealClearance;
	// Keep a full Classic-sized reveal margin above the time row, including the
	// maximum seek hitbox padding, so Lyrics cannot push the track out of bounds.
	const float MaxSeekY = TimeY - SeekHeight - (1.0f + 0.1f + 0.6f) * Scale;
	const float SeekY = AdvancedLayout && MinSeekY <= MaxSeekY ? std::clamp(BaseSeekY, MinSeekY, MaxSeekY) : BaseSeekY;
	const float SeekHitBottomPadding = std::min(1.0f * Scale,
		std::max(0.0f, TimeY - SeekY - SeekHeight - 0.25f * Scale));
	Result.m_SeekBar = {View.m_X + SideInset, SeekY, std::max(0.0f, View.m_W - SideInset * 2.0f), SeekHeight};
	Result.m_SeekHitbox = {Result.m_SeekBar.m_X - 0.6f * Scale, SeekY - SeekHitTopPadding,
		Result.m_SeekBar.m_W + 1.2f * Scale, SeekHeight + SeekHitTopPadding + SeekHitBottomPadding};

	const float ButtonBottom = std::max({Result.m_Previous.m_Y + Result.m_Previous.m_H,
		Result.m_PlayPause.m_Y + Result.m_PlayPause.m_H, Result.m_Next.m_Y + Result.m_Next.m_H});
	const float ButtonTop = std::min({Result.m_Previous.m_Y, Result.m_PlayPause.m_Y, Result.m_Next.m_Y});
	const float TransportCenterY = (ButtonTop + ButtonBottom) * 0.5f;

	// Full Size-only volume placement follows the reference's horizontal
	// proportions, while its row is vertically centered on the transport buttons.
	// Advanced may be wider/taller to fit Lyrics. Keep its volume controls at the
	// same HUD-scaled dimensions and spacing as Classic, anchored to the right edge.
	const float VolumeLayoutWidth = AdvancedLayout ? 104.0f * Scale * WidthScale : View.m_W;
	const float VolumeLayoutX = View.m_X + View.m_W - VolumeLayoutWidth;
	const float VolumeLayoutHeight = AdvancedLayout ? 35.5f * Scale : View.m_H;
	const float VolumeIconWidth = VolumeLayoutWidth * (9.0f / ReferencePanelWidth);
	const float VolumeIconHeight = VolumeLayoutHeight * (10.0f / ReferencePanelHeight);
	const float VolumeTrackHeight = std::max(PixelWidth, VolumeLayoutHeight * (4.0f / ReferencePanelHeight));
	const float VolumeBarWidth = VolumeLayoutWidth * (49.0f / ReferencePanelWidth);
	const float VolumeIconX = VolumeLayoutX + VolumeLayoutWidth * ((224.0f - 15.0f) / ReferencePanelWidth);
	const float VolumeBarX = VolumeLayoutX + VolumeLayoutWidth * ((239.0f - 15.0f) / ReferencePanelWidth);
	const float VolumeValueWidth = VolumeLayoutWidth * (24.0f / ReferencePanelWidth);
	const float VolumeValueCenterX = VolumeLayoutX + VolumeLayoutWidth * ((309.0f - 15.0f) / ReferencePanelWidth);
	const float VolumeRowY = TransportCenterY - VolumeIconHeight * 0.5f;
	Result.m_Mute = {VolumeIconX, VolumeRowY, VolumeIconWidth, VolumeIconHeight};
	Result.m_MuteHitbox = ExpandRect(Result.m_Mute, 0.6f * Scale, 0.1f * Scale);
	Result.m_VolumeBar = {VolumeBarX, TransportCenterY - VolumeTrackHeight * 0.5f, VolumeBarWidth, VolumeTrackHeight};
	Result.m_VolumeHitbox = ExpandRect(Result.m_VolumeBar, 0.7f * Scale, 1.4f * Scale);
	Result.m_VolumeValue = {VolumeValueCenterX - VolumeValueWidth * 0.5f,
		TransportCenterY - 1.1f * Scale, VolumeValueWidth, 2.2f * Scale};
	const float ViewRight = View.m_X + View.m_W;
	const float ViewBottom = View.m_Y + View.m_H;
	const bool TimeBoundsValid = Result.m_CurrentTime.m_X >= View.m_X && Result.m_TotalTime.m_X >= View.m_X &&
		Result.m_CurrentTime.m_X + Result.m_CurrentTime.m_W <= ViewRight &&
		Result.m_TotalTime.m_X + Result.m_TotalTime.m_W <= ViewRight &&
		Result.m_CurrentTime.m_Y >= View.m_Y && Result.m_CurrentTime.m_Y + Result.m_CurrentTime.m_H <= ViewBottom &&
		Result.m_TotalTime.m_Y >= View.m_Y && Result.m_TotalTime.m_Y + Result.m_TotalTime.m_H <= ViewBottom;
	Result.m_TransportFits = View.m_H >= 25.0f * Scale && Result.m_Previous.m_W > 0.0f &&
		Result.m_Next.m_X + Result.m_Next.m_W <= ViewRight &&
		ButtonBottom <= Result.m_CurrentTime.m_Y - 0.1f * Scale && Result.m_PreviousHitbox.m_H > 0.0f &&
		Result.m_PlayPauseHitbox.m_H > 0.0f && Result.m_NextHitbox.m_H > 0.0f;
	Result.m_VolumeFits = Result.m_VolumeBar.m_W >= VolumeLayoutWidth * (49.0f / ReferencePanelWidth) - 0.001f &&
		Result.m_MuteHitbox.m_X >= View.m_X && Result.m_MuteHitbox.m_Y >= View.m_Y &&
		Result.m_MuteHitbox.m_X + Result.m_MuteHitbox.m_W <= ViewRight &&
		Result.m_MuteHitbox.m_Y + Result.m_MuteHitbox.m_H <= ViewBottom &&
		Result.m_VolumeHitbox.m_X >= View.m_X && Result.m_VolumeHitbox.m_Y >= View.m_Y &&
		Result.m_VolumeHitbox.m_X + Result.m_VolumeHitbox.m_W <= ViewRight &&
		Result.m_VolumeHitbox.m_Y + Result.m_VolumeHitbox.m_H <= ViewBottom &&
		Result.m_VolumeValue.m_X >= View.m_X && Result.m_VolumeValue.m_X + Result.m_VolumeValue.m_W <= ViewRight &&
		!RectanglesOverlap(Result.m_MuteHitbox, Result.m_VolumeHitbox) &&
		!RectanglesOverlap(Result.m_VolumeHitbox, Result.m_PreviousHitbox) &&
		!RectanglesOverlap(Result.m_VolumeHitbox, Result.m_PlayPauseHitbox) &&
		!RectanglesOverlap(Result.m_VolumeHitbox, Result.m_NextHitbox);
	Result.m_SeekFits = TimeBoundsValid && Result.m_SeekBar.m_W > 0.0f &&
		Result.m_SeekHitbox.m_X >= View.m_X && Result.m_SeekHitbox.m_Y >= View.m_Y &&
		Result.m_SeekHitbox.m_X + Result.m_SeekHitbox.m_W <= ViewRight &&
		Result.m_SeekHitbox.m_Y + Result.m_SeekHitbox.m_H <= ViewBottom &&
		Result.m_SeekHitbox.m_Y + Result.m_SeekHitbox.m_H <= Result.m_CurrentTime.m_Y - 0.1f * Scale &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_MuteHitbox) &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_VolumeHitbox) &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_PreviousHitbox) &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_PlayPauseHitbox) &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_NextHitbox) &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_CurrentTime) &&
		!RectanglesOverlap(Result.m_SeekHitbox, Result.m_TotalTime) &&
		Result.m_SeekBar.m_X >= View.m_X + SideInset - 0.001f &&
		Result.m_SeekBar.m_X + Result.m_SeekBar.m_W <= ViewRight - SideInset + 0.001f;
	Result.m_ControlsFit = Result.m_TransportFits && Result.m_SeekFits && Result.m_VolumeFits;
	return Result;
}

inline float LyricsTimerTabX(
	float ViewX,
	float ViewWidth,
	float TabWidth,
	float TextAreaX,
	float TextAreaWidth,
	float FollowTextColumn)
{
	const float PanelCenterX = ViewX + ViewWidth * 0.5f;
	const float TextCenterX = TextAreaX + std::max(0.0f, TextAreaWidth) * 0.5f;
	const float CenterX = PanelCenterX + (TextCenterX - PanelCenterX) * std::clamp(FollowTextColumn, 0.0f, 1.0f);
	const float MaxX = ViewX + std::max(0.0f, ViewWidth - TabWidth);
	return std::clamp(CenterX - TabWidth * 0.5f, ViewX, MaxX);
}
}
