#include "test.h"

#include <base/io.h>
#include <base/str.h>

#include <engine/storage.h>

#include <game/client/components/tclient/amf_settings_search_match.h>
#include <game/localization.h>

#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <string>
#include <tuple>

namespace
{
bool WriteCatalog(IStorage *pStorage, const char *pPath, const std::string &Contents)
{
	IOHANDLE File = pStorage->OpenFile(pPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return false;
	const bool Written = io_write(File, Contents.data(), Contents.size()) == Contents.size();
	return io_close(File) == 0 && Written;
}

const char *Lookup(const CLocalizationDatabase &Database, const char *pKey, const char *pContext)
{
	const char *pTranslation = Database.FindString(str_quickhash(pKey), str_quickhash(pContext));
	return pTranslation ? pTranslation : pKey;
}
} // namespace

TEST(LocalizationRuntime, AmfProcessPriorityLabelsResolveFromLoadedCatalogs)
{
	CTestInfo TestInfo;
	auto pStorage = TestInfo.CreateTestStorage();
	ASSERT_NE(pStorage, nullptr);
	ASSERT_TRUE(pStorage->CreateFolder("languages", IStorage::TYPE_SAVE));

	const char *pSpotifyKey = "Low Priority Spotify | SoundCloud";
	const std::string Russian =
		"Low Priority Discord\n== Низкий приоритет Discord\n\n"
		"Low Priority Spotify | SoundCloud\n== Низкий приоритет Spotify | SoundCloud\n";
	ASSERT_TRUE(WriteCatalog(pStorage.get(), "languages/russian.txt", Russian));

	CLocalizationDatabase Database;
	ASSERT_TRUE(Database.Load("languages/russian.txt", pStorage.get(), nullptr));
	EXPECT_STREQ(Lookup(Database, "Low Priority Discord", "AMF Client"), "Низкий приоритет Discord");
	EXPECT_STREQ(Lookup(Database, pSpotifyKey, "AMF Client"), "Низкий приоритет Spotify | SoundCloud");

	const std::string Ukrainian =
		"Low Priority Discord\n== Низький пріоритет Discord\n\n"
		"Low Priority Spotify | SoundCloud\n== Низький пріоритет Spotify | SoundCloud\n";
	ASSERT_TRUE(WriteCatalog(pStorage.get(), "languages/ukrainian.txt", Ukrainian));
	ASSERT_TRUE(Database.Load("languages/ukrainian.txt", pStorage.get(), nullptr));
	EXPECT_STREQ(Lookup(Database, "Low Priority Discord", "AMF Client"), "Низький пріоритет Discord");
	EXPECT_STREQ(Lookup(Database, pSpotifyKey, "AMF Client"), "Низький пріоритет Spotify | SoundCloud");

	CLocalizationDatabase English;
	EXPECT_STREQ(Lookup(English, pSpotifyKey, "AMF Client"), "Low Priority Spotify | SoundCloud");
	TestInfo.m_DeleteTestStorageFilesOnSuccess = true;
}

TEST(LocalizationRuntime, EscapedNewlinesAreUnescapedWhenLoadingCatalog)
{
	CTestInfo TestInfo;
	auto pStorage = TestInfo.CreateTestStorage();
	ASSERT_NE(pStorage, nullptr);
	ASSERT_TRUE(pStorage->CreateFolder("languages", IStorage::TYPE_SAVE));

	const std::string Catalog = "Original\\nline\n== Translated\\nline\n";
	ASSERT_TRUE(WriteCatalog(pStorage.get(), "languages/newlines.txt", Catalog));

	CLocalizationDatabase Database;
	ASSERT_TRUE(Database.Load("languages/newlines.txt", pStorage.get(), nullptr));
	EXPECT_STREQ(Lookup(Database, "Original\nline", ""), "Translated\nline");
	TestInfo.m_DeleteTestStorageFilesOnSuccess = true;
}

TEST(LocalizationRuntime, AmfLabelsResolveFromStagedRuntimeCatalogs)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);

	const char *pSpotifyKey = "Low Priority Spotify | SoundCloud";
	const char *pDiscordKey = "Low Priority Discord";
	const char *pHooksKey = "Custom Hooks";
	const char *pEffectsKey = "Custom Effects";
	const char *pCatStyleKey = "Cat Style";
	const char *pCatClassicKey = "Classic";
	const char *pCatLunarKey = "Lunar";
	const char *pCatFestiveKey = "Festive";

	CLocalizationDatabase English;
	EXPECT_STREQ(Lookup(English, pSpotifyKey, "AMF Client"), "Low Priority Spotify | SoundCloud");
	EXPECT_STREQ(Lookup(English, pHooksKey, "AMF Client"), "Custom Hooks");
	EXPECT_STREQ(Lookup(English, pEffectsKey, "AMF Client"), "Custom Effects");
	EXPECT_STREQ(Lookup(English, pCatStyleKey, "AMF Client"), pCatStyleKey);
	EXPECT_STREQ(Lookup(English, pCatClassicKey, "AMF Client"), pCatClassicKey);
	EXPECT_STREQ(Lookup(English, pCatLunarKey, "AMF Client"), pCatLunarKey);
	EXPECT_STREQ(Lookup(English, pCatFestiveKey, "AMF Client Cat Style"), pCatFestiveKey);

	for(const auto &[pLanguage, pSpotify, pDiscord, pHooks, pEffects] : {
		std::tuple<const char *, const char *, const char *, const char *, const char *>{
			"russian", "Низкий приоритет Spotify | SoundCloud", "Низкий приоритет Discord", "Кастомные хуки", "Кастомные эффекты"},
		{"ukrainian", "Низький пріоритет Spotify | SoundCloud", "Низький пріоритет Discord", "Кастомні хуки", "Кастомні ефекти"}})
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/languages/") + pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		EXPECT_STREQ(Lookup(Database, pSpotifyKey, "AMF Client"), pSpotify);
		EXPECT_STREQ(Lookup(Database, pDiscordKey, "AMF Client"), pDiscord);
		EXPECT_STREQ(Lookup(Database, pHooksKey, "AMF Client"), pHooks);
		EXPECT_STREQ(Lookup(Database, pEffectsKey, "AMF Client"), pEffects);
	}

	for(const auto &[pLanguage, pCatStyle, pCatClassic, pCatLunar] : {
		std::tuple<const char *, const char *, const char *, const char *>{"russian", "Стиль котика", "Обычный", "Лунный"},
		{"ukrainian", "Стиль котика", "Звичайний", "Місячний"}})
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/languages/") + pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		EXPECT_STREQ(Lookup(Database, pCatStyleKey, "AMF Client"), pCatStyle);
		EXPECT_STREQ(Lookup(Database, pCatClassicKey, "AMF Client Cat Style"), pCatClassic);
		EXPECT_STREQ(Lookup(Database, pCatLunarKey, "AMF Client Cat Style"), pCatLunar);
		const char *pCatFestive = pLanguage == std::string("russian") ? "Праздничный" : "Святковий";
		EXPECT_STREQ(Lookup(Database, pCatFestiveKey, "AMF Client Cat Style"), pCatFestive);

		const std::string TClientPath = std::string("data/tclient/languages/") + pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(TClientPath.c_str(), pStorage.get(), nullptr)) << TClientPath;
		EXPECT_STREQ(Lookup(Database, pCatFestiveKey, "AMF Client Cat Style"), pCatFestive);
	}
}

TEST(LocalizationRuntime, ImpactTooltipKeysResolveInRussianAndUkrainian)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);

	CLocalizationDatabase Russian;
	ASSERT_TRUE(Russian.Load("data/tclient/languages/russian.txt", pStorage.get(), nullptr));
	CLocalizationDatabase Ukrainian;
	ASSERT_TRUE(Ukrainian.Load("data/tclient/languages/ukrainian.txt", pStorage.get(), nullptr));

	for(const auto &[pKey, pRussian, pUkrainian] : {
			 std::tuple<const char *, const char *, const char *>{"Impact", "Воздействие", "Вплив"},
			 {"< 0.00% - Terrible", "< 0.00% - Ужасное", "< 0.00% - Жахливий"},
			 {"0.00-3.99% - Normal", "0.00-3.99% - Нормальное", "0.00-3.99% - Нормальний"},
			 {"4.00-5.99% - Good", "4.00-5.99% - Хорошее", "4.00-5.99% - Хороший"},
			 {"6.00-10.00% - Excellent", "6.00-10.00% - Отличное", "6.00-10.00% - Відмінний"},
			 {"> 10.00% - Outstanding", "> 10.00% - Выдающееся", "> 10.00% - Видатний"},
			 {"Rating", "Рейтинг", "Рейтинг"},
			 {"0.00-0.59 - Low", "0.00-0.59 - Низкий", "0.00-0.59 - Низький"},
			 {"0.60-1.00 - Medium", "0.60-1.00 - Средний", "0.60-1.00 - Середній"},
			 {"1.01-1.39 - Good", "1.01-1.39 - Хороший", "1.01-1.39 - Хороший"},
			 {"1.40-1.60 - Excellent", "1.40-1.60 - Отличный", "1.40-1.60 - Відмінний"},
			 {"1.61-1.99 - Outstanding", "1.61-1.99 - Превосходный", "1.61-1.99 - Чудовий"},
			 {"2.00+ - Strong impact", "2.00+ - Сильное воздействие", "2.00+ - Сильний вплив"},
			 {"Stability", "Стабильность", "Стабільність"},
			 {"0-40% - Poor", "0-40% - Плохая", "0-40% - Погана"},
			 {"41-59% - Good", "41-59% - Хорошая", "41-59% - Хороша"},
			 {"60-75% - Excellent", "60-75% - Отличная", "60-75% - Відмінна"},
			 {"76-100% - Outstanding", "76-100% - Выдающаяся", "76-100% - Видатна"}})
	{
		EXPECT_STREQ(Lookup(Russian, pKey, "AMF Client"), pRussian) << pKey;
		EXPECT_STREQ(Lookup(Ukrainian, pKey, "AMF Client"), pUkrainian) << pKey;
	}
}

TEST(LocalizationRuntime, AmfSettingsSearchMatchesLocalizedVisibleLabels)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);
	const char *pRunStatisticsKey = "Run Statistics";
	const char *pFocusModeKey = "Focus Mode";
	const char *pMusicPlayerKey = "Music Player";
	const char *pScoreboardFriendKey = "Show friend icon in scoreboard";
	const char *pImpactAttributionKey = "Impact System by AMF Client";

	CLocalizationDatabase English;
	EXPECT_TRUE(AmfSettingsSearch::MatchesText(Lookup(English, pMusicPlayerKey, "AMF Client"), "Music"));
	EXPECT_TRUE(AmfSettingsSearch::MatchesText(Lookup(English, pScoreboardFriendKey, "AMF Client"), "friend"));
	EXPECT_STREQ(Lookup(English, pImpactAttributionKey, "AMF Client"), pImpactAttributionKey);

	for(const auto &[pLanguage, pExpectedRunStatistics, pExpectedFocusMode, pExpectedMusicPlayer, pExpectedAttribution, pExpectedScoreboardFriend] : {
		std::tuple<const char *, const char *, const char *, const char *, const char *, const char *>{
			"russian", "Статистика забегов", "Режим фокуса", "Музыкальный проигрыватель", "Система Impact от AMF Client", "Показывать иконку друга в таблице очков"},
		{"ukrainian", "Статистика забігів", "Режим фокусу", "Музичний програвач", "Система Impact від AMF Client", "Показувати іконку друга в таблиці очок"}})
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/languages/") + pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		const char *pRunStatistics = Lookup(Database, pRunStatisticsKey, "AMF Client");
		const char *pFocusMode = Lookup(Database, pFocusModeKey, "AMF Client");
		const char *pMusicPlayer = Lookup(Database, pMusicPlayerKey, "AMF Client");
		const char *pAttribution = Lookup(Database, pImpactAttributionKey, "AMF Client");
		const char *pScoreboardFriend = Lookup(Database, pScoreboardFriendKey, "AMF Client");
		EXPECT_STREQ(pRunStatistics, pExpectedRunStatistics);
		EXPECT_STREQ(pFocusMode, pExpectedFocusMode);
		EXPECT_STREQ(pMusicPlayer, pExpectedMusicPlayer);
		EXPECT_STREQ(pAttribution, pExpectedAttribution);
		EXPECT_STREQ(pScoreboardFriend, pExpectedScoreboardFriend);
		// Exact runtime-resolved visible labels must be searchable.
		EXPECT_TRUE(AmfSettingsSearch::MatchesText(pRunStatistics, "статистика"));
		EXPECT_TRUE(AmfSettingsSearch::MatchesText(pFocusMode, "фокус"));
		EXPECT_TRUE(AmfSettingsSearch::MatchesText(pMusicPlayer, pLanguage == std::string("russian") ? "музык" : "музич"));
		EXPECT_TRUE(AmfSettingsSearch::MatchesText(pScoreboardFriend, "друга"));
	}
}

TEST(LocalizationRuntime, DonorSettingsSearchLabelsHaveLocalizedWeatherAndUiTerms)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);
	const std::array<const char *, 9> aWeatherKeys = {"Snow size", "Snow speed", "Rain size", "Rain speed", "Rain tilt", "Firefly size", "Firefly speed", "Dust size", "Dust speed"};
	for(const auto &[pLanguage, aWeatherExpected, pDisplayFps, pElementSpeed, pCursorMode] : {
			 std::tuple<const char *, std::array<const char *, 9>, const char *, const char *, const char *>{
				 "russian", {"Размер снежинок", "Скорость снега", "Размер дождя", "Скорость дождя", "Наклон дождя", "Размер светлячков", "Скорость светлячков", "Размер пыли", "Скорость пыли"}, "Показывать максимальный FPS", "Скорость элемента (-1 = общая)", "Курсор без растяжения"},
			 {"ukrainian", {"Розмір сніжинок", "Швидкість снігу", "Розмір дощу", "Швидкість дощу", "Нахил дощу", "Розмір світлячків", "Швидкість світлячків", "Розмір пилу", "Швидкість пилу"}, "Показувати максимальний FPS", "Швидкість елемента (-1 = загальна)", "Курсор без розтягування"}})
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/tclient/languages/") + pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		for(size_t i = 0; i < aWeatherKeys.size(); ++i)
			EXPECT_STREQ(Lookup(Database, aWeatherKeys[i], "AMF Client"), aWeatherExpected[i]) << aWeatherKeys[i];
		EXPECT_STREQ(Lookup(Database, "Display max FPS", "AMF Client"), pDisplayFps);
		EXPECT_STREQ(Lookup(Database, "Element speed (-1 = global)", "AMF Client"), pElementSpeed);
		EXPECT_STREQ(Lookup(Database, "Cursor as without stretch", "AMF Client"), pCursorMode);
		EXPECT_TRUE(AmfSettingsSearch::MatchesText(pDisplayFps, "fps"));
	}

	CLocalizationDatabase Russian;
	ASSERT_TRUE(Russian.Load("data/languages/russian.txt", pStorage.get(), nullptr));
	EXPECT_STREQ(Lookup(Russian, "Display max FPS", "AMF Client"), "Показывать максимальный FPS");
	EXPECT_STREQ(Lookup(Russian, "Style the tip", "AMF Client"), "Стилизовать кончик");

	CLocalizationDatabase Ukrainian;
	ASSERT_TRUE(Ukrainian.Load("data/languages/ukrainian.txt", pStorage.get(), nullptr));
	EXPECT_STREQ(Lookup(Ukrainian, "Display max FPS", "AMF Client"), "Показувати максимальну кількість кадрів/с");
	EXPECT_STREQ(Lookup(Ukrainian, "Style the tip", "AMF Client"), "Стилізувати кінчик");

	CLocalizationDatabase English;
	EXPECT_STREQ(Lookup(English, "Style the tip", "AMF Client"), "Style the tip");
}

TEST(LocalizationRuntime, MiscWeatherScaleAndBestClientBindsResolveInRuUaAndEnglish)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);
	for(const auto &[pLanguage, pConveniences, pInterface, pUiScale, pThunderstorm, pLightningIntensity, pThunderSound, pTilt, pDummyPseudo, pResetOnSwitch, pLeftJump, pRightJump] : {
			 std::tuple<const char *, const char *, const char *, const char *, const char *, const char *, const char *, const char *, const char *, const char *, const char *, const char *>{
				 "russian", "Удобства", "Интерфейс", "Масштаб UI", "Гроза", "Интенсивность молний", "Звук грома", "Наклон", "Псевдонажатие Dummy", "Сброс при переключении", "Прыжок влево", "Прыжок вправо"},
				 {"ukrainian", "Зручності", "Інтерфейс", "Масштаб UI", "Гроза", "Інтенсивність блискавок", "Звук грому", "Нахил", "Імітація натискання Dummy", "Скидання при перемиканні", "Стрибок ліворуч", "Стрибок праворуч"}})
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/languages/") + pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		EXPECT_STREQ(Lookup(Database, "Conveniences", "AMF Client"), pConveniences);
		EXPECT_STREQ(Lookup(Database, "Interface", "AMF Client"), pInterface);
		EXPECT_STREQ(Lookup(Database, "UI scale", "AMF Client"), pUiScale);
		EXPECT_STREQ(Lookup(Database, "Thunderstorm", "AMF Client"), pThunderstorm);
		EXPECT_STREQ(Lookup(Database, "Lightning intensity", "AMF Client"), pLightningIntensity);
		EXPECT_STREQ(Lookup(Database, "Thunder sound", "AMF Client"), pThunderSound);
		EXPECT_STREQ(Lookup(Database, "Tilt", "AMF Client"), pTilt);
		EXPECT_STREQ(Lookup(Database, "Smart AFK", "AMF Client"), pLanguage == std::string("russian") ? "Умный AFK" : "Розумний AFK");
		EXPECT_STREQ(Lookup(Database, "Show real hitbox", "AMF Client"), pLanguage == std::string("russian") ? "Показывать реальный хитбокс" : "Показувати реальний хітбокс");
		EXPECT_STREQ(Lookup(Database, "Dummy pseudo", "BestClient"), pDummyPseudo);
		EXPECT_STREQ(Lookup(Database, "Reset on switch", "BestClient"), pResetOnSwitch);
		EXPECT_STREQ(Lookup(Database, "Left jump", "BestClient"), pLeftJump);
		EXPECT_STREQ(Lookup(Database, "Right jump", "BestClient"), pRightJump);
	}

	CLocalizationDatabase English;
	EXPECT_STREQ(Lookup(English, "Conveniences", "AMF Client"), "Conveniences");
	EXPECT_STREQ(Lookup(English, "Interface", "AMF Client"), "Interface");
	EXPECT_STREQ(Lookup(English, "UI scale", "AMF Client"), "UI scale");
	EXPECT_STREQ(Lookup(English, "Thunderstorm", "AMF Client"), "Thunderstorm");
	EXPECT_STREQ(Lookup(English, "Lightning intensity", "AMF Client"), "Lightning intensity");
	EXPECT_STREQ(Lookup(English, "Thunder sound", "AMF Client"), "Thunder sound");
	EXPECT_STREQ(Lookup(English, "Tilt", "AMF Client"), "Tilt");
	EXPECT_STREQ(Lookup(English, "Dummy pseudo", "BestClient"), "Dummy pseudo");
}

TEST(LocalizationRuntime, RussianAndUkrainianRemainSelectableAfterCountryCodeValidation)
{
	CTestInfo TestInfo;
	auto pStorage = TestInfo.CreateTestStorage();
	ASSERT_NE(pStorage, nullptr);
	TestInfo.m_DeleteTestStorageFilesOnSuccess = true;
	ASSERT_TRUE(pStorage->CreateFolder("languages", IStorage::TYPE_SAVE));

	auto pSourceStorage = CreateLocalStorage();
	ASSERT_NE(pSourceStorage, nullptr);
	IOHANDLE pSourceIndex = pSourceStorage->OpenFile("data/languages/index.txt", IOFLAG_READ, IStorage::TYPE_ALL);
	ASSERT_NE(pSourceIndex, nullptr);
	const int64_t IndexLength = io_length(pSourceIndex);
	ASSERT_GT(IndexLength, 0);
	std::string Index(static_cast<size_t>(IndexLength), '\0');
	const unsigned BytesRead = io_read(pSourceIndex, Index.data(), static_cast<unsigned>(Index.size()));
	const int CloseResult = io_close(pSourceIndex);
	ASSERT_EQ(BytesRead, Index.size());
	ASSERT_EQ(CloseResult, 0);
	ASSERT_TRUE(WriteCatalog(pStorage.get(), "languages/index.txt", Index));

	CLocalizationDatabase Database;
	Database.LoadIndexfile(pStorage.get(), nullptr);
	bool RussianFound = false;
	bool UkrainianFound = false;
	for(const CLanguage &Language : Database.Languages())
	{
		if(Language.m_Filename == "languages/russian.txt")
		{
			RussianFound = true;
			EXPECT_EQ(Language.m_CountryCode, 643);
		}
		else if(Language.m_Filename == "languages/ukrainian.txt")
		{
			UkrainianFound = true;
			EXPECT_EQ(Language.m_CountryCode, 804);
		}
	}
	EXPECT_TRUE(RussianFound);
	EXPECT_TRUE(UkrainianFound);
}

TEST(LocalizationRuntime, BestClient301RussianVirtualJoystickLabelLoads)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);

	CLocalizationDatabase Database;
	ASSERT_TRUE(Database.Load("data/languages/russian.txt", pStorage.get(), nullptr));
	EXPECT_STREQ(
		Lookup(Database, "Virtual joystick which only aims and moves the mouse pointer relatively.", ""),
		"Виртуальный джойстик, который служит только для наведения и относительного перемещения указателя мыши.");
}

TEST(LocalizationRuntime, BestClient301CorrectedTranslationsSurviveDdnet202Merge)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);

	struct CExpectedTranslation
	{
		const char *m_pLanguage;
		const char *m_pKey;
		const char *m_pContext;
		const char *m_pTranslation;
	};
	const std::array<CExpectedTranslation, 9> aTranslations = {{
		{"catalan", "Connected", "", "Conectat"},
		{"catalan", "Press Ctrl+Shift+G to disable debug graphs.", "", "Prem Ctrl+Maj+G per desactivar els gràfics de depuració."},
		{"catalan", "Out of VRAM. Try setting 'cl_skins_loaded_max' to a lower value or remove custom assets (skins, entities, etc.), especially those with high resolution.", "Graphics error", "S'ha exhaurit la VRAM. Prova d'establir 'cl_skins_loaded_max' a un valor inferior o elimina els elements personalitzats (skins, entities, etc.), especialment les d'alta resolució."},
		{"romanian", "Team save in progress. You'll be able to load with '/load %s'", "", "Salvarea echipei este în curs. Vei putea încărca folosind '/load %s'"},
		{"romanian", "Press Ctrl+Shift+G to disable debug graphs.", "", "Apăsați Ctrl+Shift+G pentru a dezactiva graficele de depanare."},
		{"turkish", "All", "AntiPing: predict other players", "Herkes"},
		{"turkish", "Virtual joystick which only aims and moves the mouse pointer relatively.", "", "Yalnızca nişan alan ve fare imlecini göreceli olarak hareket ettiren sanal joystick."},
		{"spanish", "Password incorrect", "", "Contraseña incorrecta"},
		{"spanish", "English translation by the DDNet Team", "Translation credits: Add your own name here when you update translations", "Traducción al español por ReGnuM, Ninja Style, Alexandre, GaBOr, HeroiAmarelo, Mortcheck, FeaRZ, Ryozuki, Headshot, Deëivid y paproninja!"},
	}};

	for(const CExpectedTranslation &Translation : aTranslations)
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/languages/") + Translation.m_pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		EXPECT_STREQ(Lookup(Database, Translation.m_pKey, Translation.m_pContext), Translation.m_pTranslation) << Translation.m_pLanguage << ": " << Translation.m_pKey;
	}
}

TEST(LocalizationRuntime, DDNet2011TranslationBackfillSurvivesDdnet202Merge)
{
	auto pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);

	struct CExpectedTranslation
	{
		const char *m_pLanguage;
		const char *m_pKey;
		const char *m_pContext;
		const char *m_pTranslation;
	};
	const std::array<CExpectedTranslation, 11> aTranslations = {{
		{"korean", "Credits", "", "기여"},
		{"korean", "Join", "", "참가"},
		{"korean", "Initializing layers", "", "레이어 초기화 중"},
		{"korean", "Tap to dismiss…", "Important alert message", "눌러서 닫기…"},
		{"polish", "Join", "", "Dołącz"},
		{"polish", "Initializing layers", "", "Wczytywanie warstw"},
		{"polish", "Tap to dismiss…", "Important alert message", "Stuknij, aby odrzucić…"},
		{"turkish", "Credits", "", "Emeği geçenler"},
		{"turkish", "Join", "", "Katıl"},
		{"turkish", "Initializing layers", "", "Katmanlar başlatılıyor"},
		{"turkish", "Tap to dismiss…", "Important alert message", "Kapatmak için dokun…"},
	}};

	for(const CExpectedTranslation &Translation : aTranslations)
	{
		CLocalizationDatabase Database;
		const std::string Path = std::string("data/languages/") + Translation.m_pLanguage + ".txt";
		ASSERT_TRUE(Database.Load(Path.c_str(), pStorage.get(), nullptr)) << Path;
		EXPECT_STREQ(Lookup(Database, Translation.m_pKey, Translation.m_pContext), Translation.m_pTranslation) << Translation.m_pLanguage << ": " << Translation.m_pKey;
	}
}
