#include <engine/textrender.h>
#include <game/client/lineinput.h>
#include <game/client/ui.h>
#include <gtest/gtest.h>

#include <cstring>
#if defined(_WIN32)
#include <windows.h>
#endif

#include "test.h"

// CLineInput::Render is linked in the same production translation unit, but
// this isolated test target never renders. These shims only satisfy that path.
STextBoundingBox CTextCursor::BoundingBox() const
{
	return {};
}

void CTextCursor::SetPosition(vec2 Position)
{
	(void)Position;
}

vec2 CUi::CalcAlignedCursorPos(const CUIRect *pRect, vec2 TextSize, int Align, const float *pBiggestCharHeight)
{
	(void)pRect;
	(void)TextSize;
	(void)Align;
	(void)pBiggestCharHeight;
	return {};
}

TEST(DdnetLineInputMigration, ShrinkingSelectionPreservesSuffix)
{
	char aText[] = "abcdefXYZ";
	CLineInput Line(aText, sizeof(aText));
	Line.SetRange("Q", 2, 6);
	EXPECT_STREQ(Line.GetString(), "abQXYZ");
}

#if defined(_WIN32)
TEST(DdnetLineInputMigration, ShrinkingRangeDoesNotReadPastBuffer)
{
	SYSTEM_INFO Info;
	GetSystemInfo(&Info);
	const size_t PageSize = Info.dwPageSize;
	char *pPages = static_cast<char *>(VirtualAlloc(nullptr, 2 * PageSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
	ASSERT_NE(pPages, nullptr);

	char *pGuardPage = pPages + PageSize;
	DWORD OldProtect;
	if(!VirtualProtect(pGuardPage, PageSize, PAGE_NOACCESS, &OldProtect))
	{
		VirtualFree(pPages, 0, MEM_RELEASE);
		FAIL() << "VirtualProtect failed: " << GetLastError();
		return;
	}

	const char aInitialText[] = "abcdef";
	char *pText = pGuardPage - sizeof(aInitialText);
	std::memcpy(pText, aInitialText, sizeof(aInitialText));
	CLineInput Line(pText, sizeof(aInitialText));
	Line.SetRange("", 0, 5);
	EXPECT_STREQ(Line.GetString(), "f");
	EXPECT_NE(VirtualFree(pPages, 0, MEM_RELEASE), 0);
}
#endif
TEST(DdnetLineInputMigration, HiddenCursorOffsetsMapUtf8CharactersToBytes)
{
	char aText[] = "A\xD0\x96\xE7\x8C\xAB";
	CLineInput Line(aText, sizeof(aText));
	Line.SetHidden(true);
	EXPECT_EQ(Line.OffsetFromDisplayToActual(2), 3u);
	EXPECT_EQ(Line.OffsetFromActualToDisplay(3), 2u);
}

TEST(DdnetLineInputMigration, HiddenTextIsUntruncatedAndPerInstance)
{
	char aLongText[201];
	for(size_t i = 0; i < sizeof(aLongText) - 1; ++i)
		aLongText[i] = 'x';
	aLongText[sizeof(aLongText) - 1] = '\0';
	char aShortText[] = "abc";
	CLineInput LongLine(aLongText, sizeof(aLongText));
	CLineInput ShortLine(aShortText, sizeof(aShortText));
	LongLine.SetHidden(true);
	ShortLine.SetHidden(true);
	const char *pLongDisplay = LongLine.GetDisplayedString();
	const char *pShortDisplay = ShortLine.GetDisplayedString();
	EXPECT_EQ(std::string(pLongDisplay), std::string(200, '*'));
	EXPECT_STREQ(pShortDisplay, "***");
	EXPECT_EQ(std::string(pLongDisplay), std::string(200, '*'));
}