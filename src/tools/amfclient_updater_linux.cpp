#include <base/hash.h>
#include <base/hash_ctxt.h>
#include <engine/client/updater_archive_policy.h>

#include <zlib.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <climits>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace
{
constexpr uint64_t MAX_ARCHIVE_BYTES = 512ull * 1024 * 1024;
constexpr uint64_t MAX_ENTRY_BYTES = 512ull * 1024 * 1024;
constexpr uint64_t MAX_TOTAL_BYTES = 2ull * 1024 * 1024 * 1024;
constexpr size_t MAX_ENTRIES = 100000;

struct SStagedFile
{
	fs::path m_Path;
	mode_t m_Mode = 0644;
};

struct SChangedFile
{
	fs::path m_Destination;
	fs::path m_Backup;
	bool m_Existed = false;
};

bool Fail(const char *pMessage)
{
	std::cerr << "AMF updater: " << pMessage << '\n';
	return false;
}

bool ReadOctal(const unsigned char *pField, size_t Length, uint64_t &Value)
{
	Value = 0;
	size_t Index = 0;
	while(Index < Length && (pField[Index] == ' ' || pField[Index] == '\0'))
		++Index;
	if(Index < Length && (pField[Index] & 0x80))
		return false; // Reject base-256 GNU numeric fields.
	bool HasDigit = false;
	for(; Index < Length && pField[Index] != '\0' && pField[Index] != ' '; ++Index)
	{
		if(pField[Index] < '0' || pField[Index] > '7' || Value > (UINT64_MAX >> 3))
			return false;
		Value = (Value << 3) | (pField[Index] - '0');
		HasDigit = true;
	}
	return HasDigit || Value == 0;
}

std::string FieldString(const unsigned char *pField, size_t Length)
{
	const auto *pEnd = static_cast<const unsigned char *>(std::memchr(pField, '\0', Length));
	return std::string(reinterpret_cast<const char *>(pField), pEnd ? static_cast<size_t>(pEnd - pField) : Length);
}

bool ReadExact(gzFile File, void *pBuffer, size_t Size)
{
	auto *pBytes = static_cast<unsigned char *>(pBuffer);
	size_t Read = 0;
	while(Read < Size)
	{
		const unsigned Chunk = static_cast<unsigned>(std::min<size_t>(Size - Read, 1u << 20));
		const int Result = gzread(File, pBytes + Read, Chunk);
		if(Result <= 0)
			return false;
		Read += static_cast<size_t>(Result);
	}
	return true;
}

bool SkipExact(gzFile File, uint64_t Size)
{
	std::array<unsigned char, 8192> Buffer{};
	while(Size > 0)
	{
		const size_t Chunk = static_cast<size_t>(std::min<uint64_t>(Size, Buffer.size()));
		if(!ReadExact(File, Buffer.data(), Chunk))
			return false;
		Size -= Chunk;
	}
	return true;
}

bool IsAllZero(const std::array<unsigned char, 512> &Header)
{
	return std::all_of(Header.begin(), Header.end(), [](unsigned char Byte) { return Byte == 0; });
}

bool ReadTarMetadata(gzFile Input, uint64_t Size, std::string &Payload)
{
	if(Size > 64 * 1024)
		return false;
	Payload.resize(static_cast<size_t>(Size));
	if(Size > 0 && !ReadExact(Input, Payload.data(), static_cast<size_t>(Size)))
		return false;
	const uint64_t Padding = (512 - (Size % 512)) % 512;
	return Padding == 0 || SkipExact(Input, Padding);
}

bool ParsePaxMetadata(std::string_view Payload, std::string &Name, bool &HasName, uint64_t &Size, bool &HasSize)
{
	size_t Position = 0;
	while(Position < Payload.size())
	{
		const size_t Space = Payload.find(' ', Position);
		if(Space == std::string_view::npos || Space == Position)
			return false;
		uint64_t RecordSize = 0;
		const auto Parsed = std::from_chars(Payload.data() + Position, Payload.data() + Space, RecordSize);
		if(Parsed.ec != std::errc{} || Parsed.ptr != Payload.data() + Space || RecordSize > Payload.size() - Position || RecordSize <= Space - Position + 2)
			return false;
		const size_t End = Position + static_cast<size_t>(RecordSize);
		if(Payload[End - 1] != '\n')
			return false;
		const std::string_view Record = Payload.substr(Space + 1, End - Space - 2);
		const size_t Equal = Record.find('=');
		if(Equal == std::string_view::npos || Equal == 0)
			return false;
		const std::string_view Key = Record.substr(0, Equal);
		const std::string_view Value = Record.substr(Equal + 1);
		if(Key == "path")
		{
			Name.assign(Value);
			HasName = true;
		}
		else if(Key == "size")
		{
			const auto ParsedSize = std::from_chars(Value.data(), Value.data() + Value.size(), Size);
			if(ParsedSize.ec != std::errc{} || ParsedSize.ptr != Value.data() + Value.size())
				return false;
			HasSize = true;
		}
		Position = End;
	}
	return Position == Payload.size();
}

bool IsSafeRelativePath(const std::string &Name)
{
	if(Name.empty() || Name.size() > 512 || Name.front() == '/' || Name.find('\\') != std::string::npos)
		return false;
	if(Name.find('\0') != std::string::npos)
		return false;
	size_t Begin = 0;
	while(Begin < Name.size())
	{
		const size_t End = Name.find('/', Begin);
		const std::string Component = Name.substr(Begin, End == std::string::npos ? std::string::npos : End - Begin);
		if(Component.empty() || Component == "." || Component == ".." || Component.size() > 255)
			return false;
		for(const unsigned char Character : Component)
			if(Character < 32 || Character == 127 || Character == ':')
				return false;
		if(End == std::string::npos)
			break;
		Begin = End + 1;
	}
	return true;
}

bool IsValidSha256(const std::string &Digest)
{
	return Digest.size() == 64 && std::all_of(Digest.begin(), Digest.end(), [](unsigned char Character) {
		return (Character >= '0' && Character <= '9') || (Character >= 'a' && Character <= 'f') || (Character >= 'A' && Character <= 'F');
	});
}

bool CalculateSha256(const fs::path &Path, std::string &Out)
{
	std::ifstream Input(Path, std::ios::binary);
	if(!Input)
		return false;
	SHA256_CTX Context;
	sha256_init(&Context);
	std::array<char, 1024 * 1024> Buffer{};
	uint64_t Total = 0;
	while(Input)
	{
		Input.read(Buffer.data(), Buffer.size());
		const std::streamsize Read = Input.gcount();
		if(Read < 0 || Total > MAX_ARCHIVE_BYTES - static_cast<uint64_t>(Read))
			return false;
		Total += static_cast<uint64_t>(Read);
		if(Read > 0)
			sha256_update(&Context, Buffer.data(), static_cast<size_t>(Read));
	}
	if(!Input.eof() || Total == 0)
		return false;
	const SHA256_DIGEST Digest = sha256_finish(&Context);
	static constexpr char HEX[] = "0123456789abcdef";
	Out.resize(64);
	for(size_t i = 0; i < sizeof(Digest.data); ++i)
	{
		Out[2 * i] = HEX[Digest.data[i] >> 4];
		Out[2 * i + 1] = HEX[Digest.data[i] & 0x0f];
	}
	return true;
}

bool EnsureDirectories(const fs::path &Path)
{
	std::error_code Error;
	fs::create_directories(Path, Error);
	return !Error && fs::is_directory(Path, Error) && !Error;
}

bool ExtractTarGz(const fs::path &Archive, const fs::path &Destination, std::string &TopLevel,
	std::unordered_map<std::string, SStagedFile> &Files)
{
	gzFile Input = gzopen(Archive.string().c_str(), "rb");
	if(!Input)
		return Fail("could not open the downloaded Linux archive");
	bool Success = false;
	uint64_t TotalBytes = 0;
	size_t EntryCount = 0;
	std::string NextName;
	bool HasNextName = false;
	uint64_t NextSize = 0;
	bool HasNextSize = false;
	std::string GlobalName;
	bool HasGlobalName = false;
	uint64_t GlobalSize = 0;
	bool HasGlobalSize = false;
	std::array<unsigned char, 512> Header{};
	while(true)
	{
		if(!ReadExact(Input, Header.data(), Header.size()))
		{
			Fail("truncated tar header in the Linux archive");
			break;
		}
		if(IsAllZero(Header))
		{
			if(!ReadExact(Input, Header.data(), Header.size()) || !IsAllZero(Header))
				Fail("invalid tar end marker");
			else if(TopLevel.empty() || Files.empty())
				Fail("Linux archive contains no package files");
			else
				Success = true;
			break;
		}

		uint64_t ExpectedChecksum = 0;
		if(!ReadOctal(Header.data() + 148, 8, ExpectedChecksum))
		{
			Fail("invalid tar header checksum field");
			break;
		}
		uint64_t ActualChecksum = 0;
		for(size_t i = 0; i < Header.size(); ++i)
			ActualChecksum += (i >= 148 && i < 156) ? static_cast<unsigned char>(' ') : Header[i];
		if(ActualChecksum != ExpectedChecksum)
		{
			Fail("tar header checksum mismatch");
			break;
		}

		uint64_t Size = 0;
		uint64_t Mode = 0;
		if(!ReadOctal(Header.data() + 124, 12, Size) || !ReadOctal(Header.data() + 100, 8, Mode) || Size > MAX_ENTRY_BYTES || ++EntryCount > MAX_ENTRIES)
		{
			Fail("Linux archive entry exceeds safety limits");
			break;
		}
		std::string Name = FieldString(Header.data(), 100);
		const std::string Prefix = FieldString(Header.data() + 345, 155);
		if(!Prefix.empty())
			Name = Prefix + "/" + Name;
		const unsigned char Type = Header[156];
		if(Type == 'x' || Type == 'g' || Type == 'L')
		{
			if(TotalBytes > MAX_TOTAL_BYTES - Size)
			{
				Fail("Linux archive metadata exceeds the extraction limit");
				break;
			}
			std::string Metadata;
			if(!ReadTarMetadata(Input, Size, Metadata))
			{
				Fail("invalid extended path/size metadata in the Linux archive");
				break;
			}
			if(Type == 'L')
			{
				while(!Metadata.empty() && (Metadata.back() == '\0' || Metadata.back() == '\n'))
					Metadata.pop_back();
				if(Metadata.empty() || Metadata.size() > 4096)
				{
					Fail("invalid GNU long pathname in the Linux archive");
					break;
				}
				NextName = std::move(Metadata);
				HasNextName = true;
			}
			else
			{
				std::string ParsedName;
				bool ParsedHasName = false;
				uint64_t ParsedSize = 0;
				bool ParsedHasSize = false;
				if(!ParsePaxMetadata(Metadata, ParsedName, ParsedHasName, ParsedSize, ParsedHasSize))
				{
					Fail("malformed PAX metadata in the Linux archive");
					break;
				}
				auto &TargetName = Type == 'g' ? GlobalName : NextName;
				auto &TargetHasName = Type == 'g' ? HasGlobalName : HasNextName;
				auto &TargetSize = Type == 'g' ? GlobalSize : NextSize;
				auto &TargetHasSize = Type == 'g' ? HasGlobalSize : HasNextSize;
				if(ParsedHasName)
				{
					TargetName = std::move(ParsedName);
					TargetHasName = true;
				}
				if(ParsedHasSize)
				{
					TargetSize = ParsedSize;
					TargetHasSize = true;
				}
			}
			TotalBytes += Size;
			continue;
		}
		if(HasNextName)
			Name = std::move(NextName);
		else if(HasGlobalName)
			Name = GlobalName;
		HasNextName = false;
		if(HasNextSize)
			Size = NextSize;
		else if(HasGlobalSize)
			Size = GlobalSize;
		HasNextSize = false;
		NextSize = 0;
		while(Name.size() > 1 && Name.back() == '/')
			Name.pop_back();
		if(Size > MAX_ENTRY_BYTES || TotalBytes > MAX_TOTAL_BYTES - Size || Name.empty() || !IsSafeRelativePath(Name) || (Type != '\0' && Type != '0' && Type != '5'))
		{
			Fail("Linux archive contains an oversized entry, unsafe path, or link/special file");
			break;
		}
		const size_t Slash = Name.find('/');
		const std::string Root = Name.substr(0, Slash);
		if(Root.empty())
		{
			Fail("Linux archive has an invalid top-level directory");
			break;
		}
		if(TopLevel.empty())
			TopLevel = Root;
		else if(TopLevel != Root)
		{
			Fail("Linux archive contains multiple top-level roots");
			break;
		}
		if(Slash == std::string::npos)
		{
			if(Type != '5' || Size != 0)
			{
				Fail("Linux archive root is not a directory");
				break;
			}
			continue;
		}
		const std::string Relative = Name.substr(Slash + 1);
		if(Relative.empty() || !IsSafeRelativePath(Relative))
		{
			Fail("Linux archive entry is outside its package root");
			break;
		}
		const fs::path Target = Destination / fs::path(Relative);
		if(Type == '5')
		{
			if(Size != 0 || !EnsureDirectories(Target))
			{
				Fail("could not create a package directory");
				break;
			}
			continue;
		}
		if(Files.find(Relative) != Files.end() || TotalBytes > MAX_TOTAL_BYTES - Size || !EnsureDirectories(Target.parent_path()))
		{
			Fail("duplicate file, extraction limit, or invalid package directory");
			break;
		}
		const int Output = open(Target.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
		if(Output < 0)
		{
			Fail("could not create a staged package file");
			break;
		}
		uint64_t Remaining = Size;
		std::array<unsigned char, 1024 * 1024> Buffer{};
		bool FileOk = true;
		while(Remaining > 0)
		{
			const size_t Chunk = static_cast<size_t>(std::min<uint64_t>(Remaining, Buffer.size()));
			if(!ReadExact(Input, Buffer.data(), Chunk))
			{
				FileOk = false;
				break;
			}
			size_t Written = 0;
			while(Written < Chunk)
			{
				const ssize_t Result = write(Output, Buffer.data() + Written, Chunk - Written);
				if(Result <= 0)
				{
					FileOk = false;
					break;
				}
				Written += static_cast<size_t>(Result);
			}
			if(!FileOk)
				break;
			Remaining -= Chunk;
		}
		const uint64_t Padding = (512 - (Size % 512)) % 512;
		if(FileOk && Padding > 0)
			FileOk = SkipExact(Input, Padding);
		const mode_t SafeMode = static_cast<mode_t>(Mode & 0777);
		if(FileOk && fchmod(Output, SafeMode) != 0)
			FileOk = false;
		if(FileOk && fsync(Output) != 0)
			FileOk = false;
		close(Output);
		if(!FileOk)
		{
			Fail("failed while extracting a Linux package file");
			break;
		}
		TotalBytes += Size;
		Files.emplace(Relative, SStagedFile{Target, SafeMode});
	}
	if(Success)
	{
		std::array<unsigned char, 8192> Trailing{};
		uint64_t TrailingBytes = 0;
		while(true)
		{
			const int Read = gzread(Input, Trailing.data(), static_cast<unsigned>(Trailing.size()));
			if(Read == 0)
				break;
			if(Read < 0 || TrailingBytes > 1024 * 1024 - static_cast<uint64_t>(Read) ||
				!std::all_of(Trailing.begin(), Trailing.begin() + std::max(Read, 0), [](unsigned char Byte) { return Byte == 0; }))
			{
				Success = Fail("invalid or excessive trailing data in the Linux archive");
				break;
			}
			TrailingBytes += static_cast<uint64_t>(Read);
		}
	}
	int ZlibError = Z_OK;
	gzerror(Input, &ZlibError);
	gzclose(Input);
	if(ZlibError != Z_OK && ZlibError != Z_STREAM_END)
		return Fail("compressed Linux archive is corrupt");
	return Success;
}

bool IsRegularFileNoSymlink(const fs::path &Path)
{
	std::error_code Error;
	const fs::file_status Status = fs::symlink_status(Path, Error);
	return !Error && fs::is_regular_file(Status);
}

bool EnsureSafeParentDirectories(const fs::path &Root, const fs::path &RelativeParent)
{
	fs::path Current = Root;
	for(const fs::path &Component : RelativeParent)
	{
		if(Component.empty() || Component == ".")
			continue;
		Current /= Component;
		std::error_code Error;
		const fs::file_status Status = fs::symlink_status(Current, Error);
		if(Error == std::errc::no_such_file_or_directory)
		{
			Error.clear();
			if(!fs::create_directory(Current, Error) || Error)
				return false;
		}
		else if(Error || !fs::is_directory(Status) || fs::is_symlink(Status))
			return false;
	}
	return true;
}

bool HaveSafeExistingParentDirectories(const fs::path &Root, const fs::path &RelativeParent)
{
	fs::path Current = Root;
	for(const fs::path &Component : RelativeParent)
	{
		if(Component.empty() || Component == ".")
			continue;
		Current /= Component;
		std::error_code Error;
		const fs::file_status Status = fs::symlink_status(Current, Error);
		if(Error == std::errc::no_such_file_or_directory || (!Error && Status.type() == fs::file_type::not_found))
			return true;
		if(Error || !fs::is_directory(Status) || fs::is_symlink(Status))
			return false;
	}
	return true;
}

bool ReadManifest(const fs::path &PackageRoot, const std::unordered_map<std::string, SStagedFile> &Files, std::vector<std::string> &Out)
{
	const fs::path ManifestPath = PackageRoot / "amf_distribution_manifest.txt";
	if(!IsRegularFileNoSymlink(ManifestPath))
		return Fail("distribution manifest is missing or is not a regular file");
	std::ifstream Manifest(ManifestPath);
	if(!Manifest)
		return Fail("could not read the distribution manifest");
	std::string Line;
	std::unordered_map<std::string, bool> Seen;
	while(std::getline(Manifest, Line))
	{
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		if(Line.empty() || Line[0] == '#')
			continue;
		if(!IsSafeRelativePath(Line) || Files.find(Line) == Files.end() || !Seen.emplace(Line, true).second)
			return Fail("distribution manifest contains an unsafe, duplicate, or missing file");
		Out.push_back(Line);
	}
	return !Out.empty() && Manifest.eof();
}

bool ReadInstalledManifest(const fs::path &Root, std::vector<std::string> &Out)
{
	const fs::path ManifestPath = Root / "amf_distribution_manifest.txt";
	std::error_code Error;
	const fs::file_status Status = fs::symlink_status(ManifestPath, Error);
	if(Error == std::errc::no_such_file_or_directory || (!Error && Status.type() == fs::file_type::not_found))
		return true; // Older or user-managed installs may not have an ownership manifest.
	if(Error || !fs::is_regular_file(Status) || fs::is_symlink(Status))
		return Fail("installed distribution manifest is not a regular file");
	const uintmax_t Size = fs::file_size(ManifestPath, Error);
	if(Error || Size > MAX_ENTRIES * 513ull)
		return Fail("installed distribution manifest is too large");
	std::ifstream Manifest(ManifestPath);
	if(!Manifest)
		return Fail("could not read the installed distribution manifest");
	std::string Line;
	std::unordered_map<std::string, bool> Seen;
	while(std::getline(Manifest, Line))
	{
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		if(Line.empty() || Line[0] == '#')
			continue;
		if(!IsSafeRelativePath(Line) || !Seen.emplace(Line, true).second || Out.size() >= MAX_ENTRIES)
			return Fail("installed distribution manifest contains an unsafe or duplicate path");
		Out.push_back(Line);
	}
	return !Manifest.bad();
}

bool CopyFileWithMode(const fs::path &Source, const fs::path &Destination, mode_t Mode)
{
	const int SourceFd = open(Source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if(SourceFd < 0)
		return false;
	struct stat SourceStat{};
	if(fstat(SourceFd, &SourceStat) != 0 || !S_ISREG(SourceStat.st_mode))
	{
		close(SourceFd);
		return false;
	}
	const int DestinationFd = open(Destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if(DestinationFd < 0)
	{
		close(SourceFd);
		return false;
	}
	std::array<unsigned char, 1024 * 1024> Buffer{};
	bool Success = true;
	while(true)
	{
		const ssize_t Read = read(SourceFd, Buffer.data(), Buffer.size());
		if(Read == 0)
			break;
		if(Read < 0)
		{
			if(errno == EINTR)
				continue;
			Success = false;
			break;
		}
		size_t Written = 0;
		while(Written < static_cast<size_t>(Read))
		{
			const ssize_t Result = write(DestinationFd, Buffer.data() + Written, static_cast<size_t>(Read) - Written);
			if(Result < 0 && errno == EINTR)
				continue;
			if(Result <= 0)
			{
				Success = false;
				break;
			}
			Written += static_cast<size_t>(Result);
		}
		if(!Success)
			break;
	}
	if(Success && fchmod(DestinationFd, Mode & 0777) != 0)
		Success = false;
	if(Success && fsync(DestinationFd) != 0)
		Success = false;
	close(SourceFd);
	close(DestinationFd);
	if(!Success)
	{
		std::error_code Error;
		fs::remove(Destination, Error);
	}
	return Success;
}

bool IsUserDataConfigFile(const std::string &Relative)
{
	static constexpr const char *USER_DATA_FILES[] = {
		"settings.cfg", "settings_ddnet.cfg", "settings_tclient.cfg", "settings_amfclient.cfg",
		"amf_hud_layout.cfg", "amf_asset_layout.cfg", "tclient_profiles.cfg", "tclient_chatbinds.cfg",
		"tclient_warlist.cfg", "autoexec.cfg", "autoexec_client.cfg", "storage.cfg",
	};
	for(const char *pFile : USER_DATA_FILES)
		if(Relative == pFile)
			return true;
	return false;
}

bool Rollback(const std::vector<SChangedFile> &Changes)
{
	bool Success = true;
	for(auto Iterator = Changes.rbegin(); Iterator != Changes.rend(); ++Iterator)
	{
		std::error_code Error;
		fs::remove(Iterator->m_Destination, Error);
		if(Error)
		{
			Success = false;
			continue;
		}
		if(Iterator->m_Existed)
		{
			Error.clear();
			fs::rename(Iterator->m_Backup, Iterator->m_Destination, Error);
			if(Error)
				Success = false;
		}
	}
	return Success;
}

bool ApplyFiles(const fs::path &Root, const fs::path &PackageRoot, const fs::path &BackupRoot,
	const std::unordered_map<std::string, SStagedFile> &Files, const std::vector<std::string> &Manifest,
	const std::vector<std::string> &InstalledManifest,
	std::vector<SChangedFile> &Changes)
{
	const auto ReplaceFile = [&](const std::string &Relative, const fs::path &Source, mode_t Mode) -> bool {
		const fs::path RelativePath(Relative);
		const fs::path Destination = Root / RelativePath;
		if(!IsRegularFileNoSymlink(Source) || !EnsureSafeParentDirectories(Root, RelativePath.parent_path()) ||
			!EnsureSafeParentDirectories(BackupRoot, RelativePath.parent_path()))
			return Fail("package file or destination path failed safety checks");

		std::error_code Error;
		const fs::file_status Existing = fs::symlink_status(Destination, Error);
		const bool Missing = Error == std::errc::no_such_file_or_directory || (!Error && Existing.type() == fs::file_type::not_found);
		const bool Existed = !Missing;
		if(Missing)
			Error.clear();
		else if(Error || (Existed && (!fs::is_regular_file(Existing) || fs::is_symlink(Existing))))
			return Fail("refusing to replace a symlink or non-file in the installation");
		if(Existed && IsUserDataConfigFile(Relative))
			return true;

		const fs::path Backup = BackupRoot / RelativePath;
		struct stat ExistingStat{};
		if(Existed && (lstat(Destination.c_str(), &ExistingStat) != 0 || !S_ISREG(ExistingStat.st_mode) ||
			!CopyFileWithMode(Destination, Backup, ExistingStat.st_mode & 0777)))
			return Fail("could not back up an existing installation file");
		Changes.push_back({Destination, Backup, Existed});

		const fs::path Temporary = Destination.string() + ".amf-update-new-" + std::to_string(getpid());
		if(!CopyFileWithMode(Source, Temporary, Mode))
			return Fail("could not stage a replacement installation file");
		if(std::rename(Temporary.c_str(), Destination.c_str()) != 0)
		{
			fs::remove(Temporary, Error);
			return Fail("atomic replacement of an installation file failed");
		}
		return true;
	};
	std::unordered_map<std::string, bool> TargetFiles;
	for(const std::string &Relative : Manifest)
		TargetFiles.emplace(Relative, true);

	for(const std::string &Relative : Manifest)
	{
		const fs::path RelativePath(Relative);
		const fs::path Source = PackageRoot / RelativePath;
		if(!ReplaceFile(Relative, Source, Files.at(Relative).m_Mode))
			return false;
	}

	for(const std::string &Relative : InstalledManifest)
	{
		if(TargetFiles.find(Relative) != TargetFiles.end() || IsUserDataConfigFile(Relative) || Relative == "amf_distribution_manifest.txt")
			continue;
		const fs::path RelativePath(Relative);
		const fs::path Destination = Root / RelativePath;
		if(!HaveSafeExistingParentDirectories(Root, RelativePath.parent_path()))
			return Fail("obsolete file has an unsafe parent directory");
		std::error_code Error;
		const fs::file_status Existing = fs::symlink_status(Destination, Error);
		if(Error == std::errc::no_such_file_or_directory || (!Error && Existing.type() == fs::file_type::not_found))
			continue;
		if(Error || !fs::is_regular_file(Existing) || fs::is_symlink(Existing))
			return Fail("refusing to remove an obsolete symlink or non-file");
		const fs::path Backup = BackupRoot / RelativePath;
		if(!EnsureSafeParentDirectories(BackupRoot, RelativePath.parent_path()))
			return Fail("could not prepare rollback storage for an obsolete file");
		struct stat ExistingStat{};
		if(lstat(Destination.c_str(), &ExistingStat) != 0 || !S_ISREG(ExistingStat.st_mode) ||
			!CopyFileWithMode(Destination, Backup, ExistingStat.st_mode & 0777))
			return Fail("could not back up an obsolete distribution file");
		Changes.push_back({Destination, Backup, true});
		if(!fs::remove(Destination, Error) || Error)
			return Fail("could not remove an obsolete distribution file");
	}

	const std::string ManifestName = "amf_distribution_manifest.txt";
	const auto ManifestFile = Files.find(ManifestName);
	if(ManifestFile == Files.end() || !ReplaceFile(ManifestName, PackageRoot / ManifestName, ManifestFile->second.m_Mode))
		return Fail("could not update the installed distribution manifest");
	return true;
}

bool WaitForClientExit(pid_t Pid, const fs::path &Client)
{
	const fs::path ProcExe = fs::path("/proc") / std::to_string(Pid) / "exe";
	for(int Attempt = 0; Attempt < 1200; ++Attempt)
	{
		std::error_code Error;
		const fs::path Running = fs::canonical(ProcExe, Error);
		if(Error || Running != Client)
			return true; // The original process exited or the PID was reused.
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	return false;
}

bool LaunchClient(const fs::path &Root, const fs::path &Client)
{
	int ErrorPipe[2];
	if(pipe2(ErrorPipe, O_CLOEXEC) != 0)
		return false;
	const pid_t Child = fork();
	if(Child < 0)
	{
		close(ErrorPipe[0]);
		close(ErrorPipe[1]);
		return false;
	}
	if(Child == 0)
	{
		close(ErrorPipe[0]);
		if(chdir(Root.c_str()) != 0)
		{
			const int Error = errno;
			(void)write(ErrorPipe[1], &Error, sizeof(Error));
			_exit(127);
		}
		const std::string ClientString = Client.string();
		char *const Arguments[] = {const_cast<char *>(ClientString.c_str()), nullptr};
		execv(ClientString.c_str(), Arguments);
		const int Error = errno;
		(void)write(ErrorPipe[1], &Error, sizeof(Error));
		_exit(127);
	}
	close(ErrorPipe[1]);
	int Error = 0;
	const ssize_t Read = read(ErrorPipe[0], &Error, sizeof(Error));
	close(ErrorPipe[0]);
	int Status = 0;
	(void)waitpid(Child, &Status, WNOHANG);
	return Read == 0;
}

int ApplyUpdate(int argc, char **argv)
{
	if(argc != 7 || std::strcmp(argv[1], "--apply") != 0)
		return 2;
	char *pPidEnd = nullptr;
	const long ParsedPid = std::strtol(argv[2], &pPidEnd, 10);
	if(!pPidEnd || *pPidEnd != '\0' || ParsedPid <= 1 || ParsedPid > INT32_MAX)
		return 2;
	const fs::path ArchiveArg(argv[3]);
	const fs::path RootArg(argv[4]);
	const fs::path ClientArg(argv[5]);
	const std::string ExpectedDigest(argv[6]);
	if(!IsValidSha256(ExpectedDigest))
		return Fail("release digest argument is invalid") ? 0 : 1;

	std::error_code Error;
	const fs::path Root = fs::canonical(RootArg, Error);
	if(Error || !fs::is_directory(Root))
		return Fail("installation directory is unavailable") ? 0 : 1;
	const fs::path Client = fs::canonical(ClientArg, Error);
	if(Error || Client.parent_path() != Root || Client.filename() != "DDNet")
		return Fail("client executable is not the expected file in the installation directory") ? 0 : 1;
	const fs::path Helper = fs::canonical(argv[0], Error);
	if(Error || Helper.parent_path() != Root || Helper.filename() != "amfclient-updater-v2")
		return Fail("protected updater is not in the client installation directory") ? 0 : 1;
	const fs::path Archive = fs::canonical(ArchiveArg, Error);
	if(Error || Archive.parent_path() != Root / "update" || Archive.filename() != "amfclient-release.tar.gz" || !IsRegularFileNoSymlink(Archive))
		return Fail("downloaded archive is outside the private update directory") ? 0 : 1;
	struct stat ArchiveStat{};
	if(stat(Archive.c_str(), &ArchiveStat) != 0 || ArchiveStat.st_size <= 0 || static_cast<uint64_t>(ArchiveStat.st_size) > MAX_ARCHIVE_BYTES)
		return Fail("downloaded archive has an invalid size") ? 0 : 1;

	if(!WaitForClientExit(static_cast<pid_t>(ParsedPid), Client))
		return Fail("client did not exit; the existing installation was not changed") ? 0 : 1;
	auto FailAndRestart = [&](const char *pMessage) {
		Fail(pMessage);
		if(!LaunchClient(Root, Client))
			std::cerr << "AMF updater: failed to restart the unchanged client after update validation failed\n";
		return 1;
	};

	std::string ActualDigest;
	if(!CalculateSha256(Archive, ActualDigest) || !UpdaterArchivePolicy::MatchesSha256Hex(ExpectedDigest, ActualDigest))
		return FailAndRestart("downloaded Linux archive failed SHA-256 verification");

	std::string TempTemplate = (Root / ".amf-update-transaction-XXXXXX").string();
	std::vector<char> TempBuffer(TempTemplate.begin(), TempTemplate.end());
	TempBuffer.push_back('\0');
	char *pTemp = mkdtemp(TempBuffer.data());
	if(!pTemp)
		return FailAndRestart("could not create an update staging directory next to the installation");
	const fs::path Transaction(pTemp);
	const fs::path Payload = Transaction / "payload";
	const fs::path Backup = Transaction / "backup";
	if(!EnsureDirectories(Payload) || !EnsureDirectories(Backup))
	{
		fs::remove_all(Transaction, Error);
		return FailAndRestart("could not create safe update staging directories");
	}

	std::string TopLevel;
	std::unordered_map<std::string, SStagedFile> Files;
	if(!ExtractTarGz(Archive, Payload, TopLevel, Files))
	{
		fs::remove_all(Transaction, Error);
		(void)LaunchClient(Root, Client);
		return 1;
	}
	// ExtractTarGz validates the single top-level directory, then strips that
	// directory from staged paths so manifest entries remain package-relative.
	const fs::path PackageRoot = Payload;
	std::vector<std::string> Manifest;
	std::vector<std::string> InstalledManifest;
	if(!ReadManifest(PackageRoot, Files, Manifest) || !ReadInstalledManifest(Root, InstalledManifest))
	{
		fs::remove_all(Transaction, Error);
		(void)LaunchClient(Root, Client);
		return 1;
	}

	std::vector<SChangedFile> Changes;
	if(!ApplyFiles(Root, PackageRoot, Backup, Files, Manifest, InstalledManifest, Changes))
	{
		const bool RolledBack = Rollback(Changes);
		if(RolledBack)
			fs::remove_all(Transaction, Error);
		else
			std::cerr << "AMF updater: rollback was incomplete; recovery files remain at " << Transaction << '\n';
		(void)LaunchClient(Root, Client);
		return 1;
	}

	if(!LaunchClient(Root, Client))
	{
		const bool RolledBack = Rollback(Changes);
		if(RolledBack)
		{
			fs::remove_all(Transaction, Error);
			(void)LaunchClient(Root, Client);
		}
		else
			std::cerr << "AMF updater: client launch failed and rollback was incomplete; recovery files remain at " << Transaction << '\n';
		return 1;
	}

	fs::remove_all(Transaction, Error);
	fs::remove(Archive, Error);
	return 0;
}
} // namespace

int main(int argc, char **argv)
{
	return ApplyUpdate(argc, argv);
}
