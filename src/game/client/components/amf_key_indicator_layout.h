#ifndef GAME_CLIENT_COMPONENTS_AMF_KEY_INDICATOR_LAYOUT_H
#define GAME_CLIENT_COMPONENTS_AMF_KEY_INDICATOR_LAYOUT_H

#include <array>

namespace AmfKeyIndicatorLayout
{
	enum EKey { W, A, S, D, LMB, RMB, SPACE, NUM_KEYS };

	struct SCell
	{
		float m_X = 0.0f;
		float m_Y = 0.0f;
		float m_Width = 0.0f;
		bool m_Visible = false;
	};

	struct SLayout
	{
		std::array<SCell, NUM_KEYS> m_aCells{};
		float m_Width = 0.0f;
		float m_Height = 0.0f;
	};

	inline SLayout Calculate(bool ShowAD, bool ShowWS, bool ShowSpace, bool ShowMouse, float KeySize, float Gap)
	{
		SLayout Result;
		const float DirectionWidth = ShowAD && ShowWS ? 3.0f * KeySize + 2.0f * Gap :
			ShowAD ? 2.0f * KeySize + Gap : ShowWS ? KeySize : 0.0f;
		const float WideRow = ShowSpace || ShowMouse ? 2.0f * KeySize + Gap : 0.0f;
		Result.m_Width = DirectionWidth > WideRow ? DirectionWidth : WideRow;
		if(Result.m_Width == 0.0f)
			Result.m_Width = KeySize;
		auto Place = [&](EKey Key, float X, float Y, float Width) {
			Result.m_aCells[Key] = {X, Y, Width, true};
		};
		float Y = 0.0f;
		if(ShowAD && ShowWS)
		{
			Place(W, KeySize + Gap, Y, KeySize);
			Y += KeySize + Gap;
			Place(A, 0.0f, Y, KeySize);
			Place(S, KeySize + Gap, Y, KeySize);
			Place(D, 2.0f * (KeySize + Gap), Y, KeySize);
			Y += KeySize + Gap;
		}
		else if(ShowAD)
		{
			const float X = (Result.m_Width - DirectionWidth) * 0.5f;
			Place(A, X, Y, KeySize);
			Place(D, X + KeySize + Gap, Y, KeySize);
			Y += KeySize + Gap;
		}
		else if(ShowWS)
		{
			const float X = (Result.m_Width - KeySize) * 0.5f;
			Place(W, X, Y, KeySize);
			Y += KeySize + Gap;
			Place(S, X, Y, KeySize);
			Y += KeySize + Gap;
		}
		if(ShowMouse)
		{
			const float Half = (Result.m_Width - Gap) * 0.5f;
			Place(LMB, 0.0f, Y, Half);
			Place(RMB, Half + Gap, Y, Half);
			Y += KeySize + Gap;
		}
		if(ShowSpace)
		{
			Place(SPACE, 0.0f, Y, Result.m_Width);
			Y += KeySize + Gap;
		}
		Result.m_Height = Y > 0.0f ? Y - Gap : KeySize;
		return Result;
	}
}

#endif
