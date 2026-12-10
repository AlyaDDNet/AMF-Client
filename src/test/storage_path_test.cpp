#include <base/io.h>

#include <engine/storage.h>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace
{
class CScopedRemoveAll
{
	std::filesystem::path m_Path;

public:
	explicit CScopedRemoveAll(std::filesystem::path Path) :
		m_Path(std::move(Path))
	{
	}

	~CScopedRemoveAll()
	{
		std::error_code Error;
		std::filesystem::remove_all(m_Path, Error);
	}
};

class CScopedCurrentPath
{
	std::filesystem::path m_Previous;

public:
	explicit CScopedCurrentPath(const std::filesystem::path &Path) :
		m_Previous(std::filesystem::current_path())
	{
		std::filesystem::current_path(Path);
	}

	~CScopedCurrentPath()
	{
		std::error_code Error;
		std::filesystem::current_path(m_Previous, Error);
	}
};
} // namespace

TEST(Storage, ClientInitCreatesMarkedAutoDemoDirectoryForRecorderMove)
{
	const auto UniqueId = std::chrono::steady_clock::now().time_since_epoch().count();
	const std::filesystem::path Root = std::filesystem::temp_directory_path() / ("ddnet-storage-marked-" + std::to_string(UniqueId));
	CScopedRemoveAll Cleanup(Root);

	const std::filesystem::path UserDirectory = Root / "user";
	std::error_code Error;
	std::filesystem::create_directories(UserDirectory, Error);
	ASSERT_FALSE(Error);

	{
		std::ofstream StorageConfig(Root / "storage.cfg", std::ios::binary);
		ASSERT_TRUE(StorageConfig);
		StorageConfig << "add_path " << UserDirectory.generic_string() << "\n";
		ASSERT_TRUE(StorageConfig.good());
	}

	CScopedCurrentPath CurrentDirectory(Root);
	const char *pArguments[] = {"storage-path-test"};
	std::unique_ptr<IStorage> pStorage(CreateStorage(IStorage::EInitializationType::CLIENT, 1, pArguments));
	ASSERT_NE(pStorage, nullptr);
	ASSERT_TRUE(pStorage->FolderExists("demos/auto/marked", IStorage::TYPE_SAVE));

	const char aDemoBytes[] = "marked-demo-test";
	IOHANDLE DemoFile = pStorage->OpenFile("demos/auto/pending.demo", IOFLAG_WRITE, IStorage::TYPE_SAVE);
	ASSERT_NE(DemoFile, nullptr);
	EXPECT_EQ(io_write(DemoFile, aDemoBytes, sizeof(aDemoBytes)), sizeof(aDemoBytes));
	EXPECT_FALSE(io_close(DemoFile));

	EXPECT_TRUE(pStorage->RenameFile(
		"demos/auto/pending.demo",
		"demos/auto/marked/pending.demo",
		IStorage::TYPE_SAVE));
	EXPECT_TRUE(pStorage->FileExists("demos/auto/marked/pending.demo", IStorage::TYPE_SAVE));
	EXPECT_FALSE(pStorage->FileExists("demos/auto/pending.demo", IStorage::TYPE_SAVE));
}
