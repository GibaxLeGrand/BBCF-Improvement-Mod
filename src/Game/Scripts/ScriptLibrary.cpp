#include "ScriptLibrary.h"

#include "Core/interfaces.h"
#include "Core/logger.h"
#include "Core/utils.h"
#include "Game/characters.h"
#include "Game/gamestates.h"
#include "Palette/NativePalettes.h"

#include <Windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>

#pragma comment(lib, "advapi32.lib")

namespace ScriptLibrary
{
	using ScriptFormat::Bytes;

	namespace
	{
		// BBCF.exe's command-size table: 0x41A sorted { opcode, size } pairs, read by
		// Scr_CommandSize (0x0058B250).
		constexpr uintptr_t kSizeTableRva = 0x551D88;
		constexpr size_t kSizeTableCount = 0x41A;
		constexpr DWORD kScanEveryMs = 1000;
		constexpr size_t kMaxFile = 64u * 1024 * 1024;

		std::mutex g_lock;
		std::vector<Version> g_versions;
		std::map<std::string, std::shared_ptr<const Prepared>> g_prepared;
		std::set<std::string> g_wanted;
		std::atomic<bool> g_working{ false };
		DWORD g_lastScan = 0;

		// Main thread only.
		Selection g_selection;
		bool g_selectionLoaded = false;

		std::wstring CacheFolder() { return GamePathW(L"BBCF_IM\\cache\\scripts"); }
		std::wstring SelectionPath() { return Folder() + L"\\selection.ini"; }

		bool Sha256(const void* data, size_t size, ScriptAgreement::Digest& out)
		{
			HCRYPTPROV provider = 0;
			HCRYPTHASH hash = 0;
			DWORD length = (DWORD)out.size();
			const bool ok = CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
				CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash) &&
				CryptHashData(hash, static_cast<const BYTE*>(data), (DWORD)size, 0) &&
				CryptGetHashParam(hash, HP_HASHVAL, out.data(), &length, 0) && length == out.size();
			if (hash)
				CryptDestroyHash(hash);
			if (provider)
				CryptReleaseContext(provider, 0);
			return ok;
		}

		std::wstring Hex(const ScriptAgreement::Digest& digest)
		{
			static const wchar_t kDigits[] = L"0123456789abcdef";
			std::wstring text;
			for (uint8_t b : digest)
			{
				text += kDigits[b >> 4];
				text += kDigits[b & 15];
			}
			return text;
		}

		std::map<std::string, std::string> ReadIni(const std::wstring& path)
		{
			std::map<std::string, std::string> values;
			Bytes data;
			if (!ReadWholeFile(path, data) || data.size() > 256 * 1024)
				return values;
			std::string text(data.begin(), data.end());
			if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
				text.erase(0, 3);
			size_t at = 0;
			while (at < text.size())
			{
				size_t end = text.find('\n', at);
				if (end == std::string::npos)
					end = text.size();
				std::string line = text.substr(at, end - at);
				at = end + 1;
				while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
					line.pop_back();
				const size_t eq = line.find('=');
				if (eq != std::string::npos && line[0] != ';' && line[0] != '#')
					values[line.substr(0, eq)] = line.substr(eq + 1);
			}
			return values;
		}

		bool IsTag(const std::string& tag)
		{
			if (tag == kCommonTag)
				return true;
			for (int i = 0; i < getCharactersCount(); ++i)
			{
				const char* known = NativePalettes::CharTag(i);
				if (known && tag == known)
					return true;
			}
			return false;
		}

		std::string Lower(std::string text)
		{
			for (char& c : text)
				if (c >= 'A' && c <= 'Z')
					c += 'a' - 'A';
			return text;
		}

		enum FileKind { File_None, File_Scr, File_Col, File_Main, File_Objects, File_Rules };

		FileKind Recognise(const std::wstring& fileName, std::string& tag)
		{
			const std::string name = Lower(ToUtf8(fileName));
			if (name == "system.ini")
			{
				tag = kCommonTag;
				return File_Rules;
			}
			FileKind kind = File_None;
			if (name.size() == 15 && name.compare(0, 5, "char_") == 0)
			{
				tag = name.substr(5, 2);
				const std::string rest = name.substr(7);
				kind = rest == "_scr.pac" ? File_Scr : rest == "_col.pac" ? File_Col : File_None;
			}
			else if (name.compare(0, 4, "scr_") == 0 && name.size() >= 10)
			{
				tag = name.substr(4, 2);
				const std::string rest = name.substr(6);
				kind = rest == ".bin" ? File_Main : rest == "ea.bin" ? File_Objects : File_None;
			}
			return kind != File_None && IsTag(tag) ? kind : File_None;
		}

		struct FolderContents
		{
			std::map<std::string, std::map<int, std::wstring>> files;   // tag -> kind -> path
			std::map<std::string, std::map<std::string, std::wstring>> boxes;   // tag -> name.jonbin -> path
			unsigned long long stamp = 14695981039346656037ull;
		};

		void Mix(unsigned long long& stamp, const void* data, size_t size)
		{
			const unsigned char* p = static_cast<const unsigned char*>(data);
			for (size_t i = 0; i < size; ++i)
				stamp = (stamp ^ p[i]) * 1099511628211ull;
		}

		// Sorted, so the stamp is stable.
		std::map<std::wstring, WIN32_FIND_DATAW> List(const std::wstring& folder)
		{
			std::map<std::wstring, WIN32_FIND_DATAW> found;
			WIN32_FIND_DATAW data;
			HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &data);
			if (find == INVALID_HANDLE_VALUE)
				return found;
			do
				found[data.cFileName] = data;
			while (FindNextFileW(find, &data));
			FindClose(find);
			return found;
		}

		void MixFile(unsigned long long& stamp, const std::wstring& name, const WIN32_FIND_DATAW& data)
		{
			Mix(stamp, name.data(), name.size() * sizeof(wchar_t));
			Mix(stamp, &data.ftLastWriteTime, sizeof(FILETIME));
			Mix(stamp, &data.nFileSizeLow, sizeof(DWORD));
		}

		// col_XX\*.jonbin
		void ListBoxes(const std::wstring& folder, const std::wstring& name, FolderContents& contents)
		{
			const std::string lower = Lower(ToUtf8(name));
			if (lower.size() != 6 || lower.compare(0, 4, "col_") != 0 || !IsTag(lower.substr(4)))
				return;
			const std::string tag = lower.substr(4);
			for (const auto& item : List(folder + L"\\" + name))
			{
				const std::string file = Lower(ToUtf8(item.first));
				if (item.second.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY || file.size() < 8 ||
					file.compare(file.size() - 7, 7, ".jonbin") != 0)
					continue;
				contents.boxes[tag][file] = folder + L"\\" + name + L"\\" + item.first;
				contents.files[tag];
				MixFile(contents.stamp, name + item.first, item.second);
			}
		}

		FolderContents ListFolder(const std::wstring& folder)
		{
			FolderContents contents;
			for (const auto& item : List(folder))
			{
				if (item.second.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				{
					ListBoxes(folder, item.first, contents);
					continue;
				}
				std::string tag;
				const FileKind kind = Recognise(item.first, tag);
				if (kind == File_None)
					continue;
				contents.files[tag][kind] = folder + L"\\" + item.first;
				MixFile(contents.stamp, item.first, item.second);
			}
			return contents;
		}

		const ScriptFormat::PacEntry* FindEntry(const std::vector<ScriptFormat::PacEntry>& entries, const std::string& name)
		{
			for (const auto& entry : entries)
				if (entry.name == name)
					return &entry;
			return nullptr;
		}

		std::string Join(const std::vector<std::string>& names)
		{
			std::string text;
			for (size_t i = 0; i < names.size() && i < 5; ++i)
				text += (i ? ", " : "") + names[i];
			if (names.size() > 5)
				text += ", ...";
			return text;
		}

		// The game looks states up by name from other scripts, from its own code and from the other
		// character. A missing one is a null command pointer, so a version may empty a state or stop
		// registering the move, but not take the state out.
		bool CheckScript(const Bytes& original, const ScriptFormat::PacEntry& before,
			const Bytes& archive, const ScriptFormat::PacEntry& after, std::string& error)
		{
			ScriptFormat::Script oldScript, newScript;
			if (!ScriptFormat::ParseScript(&original[before.offset], before.size, Sizes(), oldScript, error))
			{
				error = "the game's own " + before.name + ": " + error;
				return false;
			}
			if (!ScriptFormat::ParseScript(&archive[after.offset], after.size, Sizes(), newScript, error))
			{
				error = after.name + ": " + error;
				return false;
			}
			const ScriptFormat::Difference difference = ScriptFormat::Compare(
				&original[before.offset], oldScript, &archive[after.offset], newScript);
			if (!difference.removed.empty())
			{
				error = after.name + " no longer has " + Join(difference.removed) +
					" (keep the state and stop registering the move instead)";
				return false;
			}
			// A character starts on the first command of its script.
			if (oldScript.blocks.empty() || newScript.blocks.empty() ||
				oldScript.blocks[0].name != newScript.blocks[0].name)
			{
				error = after.name + " must start with the same block as the game's";
				return false;
			}
			return true;
		}

		bool BuildArchive(const std::string& tag, bool boxes, const std::map<int, std::wstring>& sources,
			const std::map<std::string, std::wstring>& looseBoxes, Bytes& fpac, std::string& error)
		{
			const std::wstring gameFile = GamePathW(L"data\\Char\\char_" + ToWide(tag) + (boxes ? L"_col.pac" : L"_scr.pac"));
			Bytes raw, original;
			std::vector<ScriptFormat::PacEntry> before, after;
			if (!ReadWholeFile(gameFile, raw))
			{
				error = "could not read the game's file";
				return false;
			}
			if (!ScriptFormat::UnpackArchive(raw, original, error) || !ScriptFormat::ReadEntries(original, before, error))
			{
				error = "the game's file: " + error;
				return false;
			}
			fpac = original;
			const auto archive = sources.find(boxes ? File_Col : File_Scr);
			if (archive != sources.end())
			{
				if (!ReadWholeFile(archive->second, raw))
				{
					error = "could not read its archive";
					return false;
				}
				if (!ScriptFormat::UnpackArchive(raw, fpac, error))
					return false;
			}
			std::map<std::string, Bytes> loose;
			if (!boxes)
			{
				for (const auto& item : { std::make_pair((int)File_Main, "scr_" + tag + ".bin"),
					std::make_pair((int)File_Objects, "scr_" + tag + "ea.bin") })
				{
					const auto source = sources.find(item.first);
					if (source == sources.end())
						continue;
					if (!ReadWholeFile(source->second, loose[item.second]))
					{
						error = "could not read " + item.second;
						return false;
					}
				}
			}
			else if (!looseBoxes.empty())
			{
				if (!ScriptFormat::ReadEntries(fpac, after, error))
					return false;
				for (const auto& source : looseBoxes)
				{
					const auto entry = std::find_if(after.begin(), after.end(),
						[&](const ScriptFormat::PacEntry& e) { return Lower(e.name) == source.first; });
					if (entry == after.end())
					{
						error = "no sprite has boxes named " + source.first;
						return false;
					}
					if (!ReadWholeFile(source.second, loose[entry->name]))
					{
						error = "could not read " + source.first;
						return false;
					}
				}
			}
			if (!loose.empty())
			{
				Bytes replaced;
				if (!ScriptFormat::ReplaceEntries(fpac, loose, replaced, error))
					return false;
				fpac.swap(replaced);
			}
			if (!ScriptFormat::ReadEntries(fpac, after, error))
				return false;
			std::map<std::string, const ScriptFormat::PacEntry*> own, now;
			for (const auto& entry : after)
				now[entry.name] = &entry;
			for (const auto& entry : before)
			{
				own[entry.name] = &entry;
				if (!now.count(entry.name))
				{
					error = "its archive lacks " + entry.name;
					return false;
				}
			}
			if (boxes)
			{
				// What the game itself ships is not for this check to judge.
				for (const auto& entry : after)
				{
					const auto old = own.find(entry.name);
					if (old != own.end() && old->second->size == entry.size &&
						std::equal(fpac.begin() + entry.offset, fpac.begin() + entry.offset + entry.size, original.begin() + old->second->offset))
						continue;
					if (!ScriptFormat::CheckBoxes(fpac.data() + entry.offset, entry.size, error))
					{
						error = entry.name + ": " + error;
						return false;
					}
				}
				return true;
			}
			// The rest of the mod reads the character's script right after a two-entry directory.
			if (after[0].name != before[0].name || after[0].offset != before[0].offset)
			{
				error = "its archive is not laid out like the game's";
				return false;
			}
			for (const std::string& name : { "scr_" + tag + ".bin", "scr_" + tag + "ea.bin" })
			{
				const auto* oldEntry = FindEntry(before, name);
				const auto* newEntry = FindEntry(after, name);
				if (!oldEntry || !newEntry)
				{
					error = name + " is missing";
					return false;
				}
				if (!CheckScript(original, *oldEntry, fpac, *newEntry, error))
					return false;
			}
			return true;
		}

		std::shared_ptr<Prepared> Prepare(const std::string& id, const FolderContents& contents)
		{
			auto prepared = std::make_shared<Prepared>();
			prepared->id = id;
			prepared->stamp = contents.stamp;
			Bytes identity;   // what the digest is taken over
			for (const auto& character : contents.files)
			{
				const auto& kinds = character.second;
				const auto found = contents.boxes.find(character.first);
				const std::map<std::string, std::wstring> looseBoxes =
					found != contents.boxes.end() ? found->second : std::map<std::string, std::wstring>();
				if (kinds.count(File_Rules))
				{
					Bytes text;
					std::string error = "could not read it";
					if (!ReadWholeFile(kinds.at(File_Rules), text) ||
						!SystemRules::Parse(std::string(text.begin(), text.end()), prepared->rules, error))
					{
						prepared->rules.clear();
						prepared->errors.push_back("system.ini: " + error);
						LOG(1, "[Scripts] %s / system.ini refused: %s\n", id.c_str(), error.c_str());
					}
					const std::string same = "system " + SystemRules::Print(prepared->rules);
					identity.insert(identity.end(), same.begin(), same.end());
				}
				for (int boxes = 0; boxes < 2; ++boxes)
				{
					const bool has = boxes ? kinds.count(File_Col) || !looseBoxes.empty()
						: kinds.count(File_Scr) || kinds.count(File_Main) || kinds.count(File_Objects);
					if (!has)
						continue;
					const std::string key = character.first + (boxes ? "_col" : "_scr");
					Bytes fpac, packed, existing;
					ScriptAgreement::Digest plainHash, fileHash;
					std::string error;
					bool ok = BuildArchive(character.first, boxes != 0, kinds, looseBoxes, fpac, error);
					if (ok && (!ScriptFormat::PackArchive(fpac, packed, error) ||
						!Sha256(fpac.data(), fpac.size(), plainHash) || !Sha256(packed.data(), packed.size(), fileHash)))
					{
						ok = false;
						if (error.empty())
							error = "could not hash it";
					}
					if (ok)
					{
						const std::wstring path = CacheFolder() + L"\\" + Hex(fileHash) + L".pac";
						if (!(ReadWholeFile(path, existing) && existing == packed) && !WriteWholeFile(path, packed, true))
						{
							ok = false;
							error = "could not write the cache";
						}
						else
						{
							prepared->files[key] = path;
							identity.insert(identity.end(), key.begin(), key.end());
							identity.insert(identity.end(), plainHash.begin(), plainHash.end());
						}
					}
					if (!ok)
					{
						prepared->errors.push_back(key + ": " + error);
						LOG(1, "[Scripts] %s / %s refused: %s\n", id.c_str(), key.c_str(), error.c_str());
					}
				}
			}
			if (!prepared->errors.empty() || identity.empty() ||
				!Sha256(identity.data(), identity.size(), prepared->digest))
				prepared->digest = {};
			LOG(1, "[Scripts] prepared '%s': %u file(s), %u refused\n", id.c_str(),
				(unsigned)prepared->files.size(), (unsigned)prepared->errors.size());
			return prepared;
		}

		void Work()
		{
			std::vector<Version> versions;
			WIN32_FIND_DATAW data;
			HANDLE find = FindFirstFileW((Folder() + L"\\*").c_str(), &data);
			if (find != INVALID_HANDLE_VALUE)
			{
				do
				{
					if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || data.cFileName[0] == L'.')
						continue;
					const std::wstring folder = Folder() + L"\\" + data.cFileName;
					const FolderContents contents = ListFolder(folder);
					if (contents.files.empty())
						continue;
					Version version;
					version.id = ToUtf8(data.cFileName);
					auto info = ReadIni(folder + L"\\version.ini");
					version.name = info["name"].empty() ? version.id : info["name"];
					version.author = info["author"];
					version.notes = info["notes"];
					for (const auto& character : contents.files)
						version.tags.push_back(character.first);
					versions.push_back(version);

					std::shared_ptr<const Prepared> current;
					bool wanted;
					{
						std::lock_guard<std::mutex> guard(g_lock);
						wanted = g_wanted.count(version.id) != 0;
						const auto it = g_prepared.find(version.id);
						if (it != g_prepared.end())
							current = it->second;
					}
					if (!wanted || (current && current->stamp == contents.stamp))
						continue;
					std::shared_ptr<const Prepared> fresh = Prepare(version.id, contents);
					// A file saved while it was being read: this one is half old, the next pass does it.
					if (ListFolder(folder).stamp != contents.stamp)
						continue;
					std::lock_guard<std::mutex> guard(g_lock);
					g_prepared[version.id] = fresh;
				} while (FindNextFileW(find, &data));
				FindClose(find);
			}
			std::lock_guard<std::mutex> guard(g_lock);
			for (auto it = g_prepared.begin(); it != g_prepared.end();)
			{
				const bool exists = std::any_of(versions.begin(), versions.end(),
					[&](const Version& v) { return v.id == it->first; });
				it = exists ? std::next(it) : g_prepared.erase(it);
			}
			g_versions.swap(versions);
		}

		void LoadSelection()
		{
			g_selectionLoaded = true;
			for (const auto& item : ReadIni(SelectionPath()))
			{
				if (item.first == "online")
					g_selection.online = item.second;
				else if (item.first == "onlineEnabled")
					g_selection.onlineEnabled = item.second == "1";
				else if (IsTag(item.first) && !item.second.empty())
					g_selection.byCharacter[item.first] = item.second;
			}
		}
	}

	std::string ToUtf8(const std::wstring& text)
	{
		if (text.empty())
			return std::string();
		const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
		std::string out(size, '\0');
		WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), &out[0], size, nullptr, nullptr);
		return out;
	}

	std::wstring ToWide(const std::string& text)
	{
		if (text.empty())
			return std::wstring();
		const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
		std::wstring out(size, L'\0');
		MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), &out[0], size);
		return out;
	}

	bool IsFolderName(const std::string& name)
	{
		if (name.empty() || name.size() > 60 || name.front() == ' ' || name.front() == '.' ||
			name.back() == ' ' || name.back() == '.')
			return false;
		for (unsigned char c : name)
			if (c < 32 || strchr("<>:\"/\\|?*", c))
				return false;
		return true;
	}

	bool ReadWholeFile(const std::wstring& path, Bytes& out)
	{
		out.clear();
		HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		LARGE_INTEGER size = {};
		bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= (LONGLONG)kMaxFile;
		if (ok)
		{
			out.resize((size_t)size.QuadPart);
			DWORD got = 0;
			ok = ReadFile(file, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
		}
		CloseHandle(file);
		if (!ok)
			out.clear();
		return ok;
	}

	bool WriteWholeFile(const std::wstring& path, const Bytes& data, bool replace)
	{
		for (size_t slash = path.find(L'\\', 3); slash != std::wstring::npos; slash = path.find(L'\\', slash + 1))
			CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);
		const std::wstring temporary = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
		HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		DWORD wrote = 0;
		bool ok = WriteFile(file, data.data(), (DWORD)data.size(), &wrote, nullptr) && wrote == data.size();
		CloseHandle(file);
		ok = ok && MoveFileExW(temporary.c_str(), path.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0);
		if (!ok)
			DeleteFileW(temporary.c_str());
		return ok;
	}

	const ScriptFormat::OpcodeSizes& Sizes()
	{
		static const ScriptFormat::OpcodeSizes sizes = []
		{
			ScriptFormat::OpcodeSizes table;
			if (!table.Load(reinterpret_cast<const uint32_t*>(GetBbcfBaseAdress() + kSizeTableRva), kSizeTableCount))
				LOG(0, "[Scripts] BBCF.exe's command table is not where it should be; script versions stay off\n");
			return table;
		}();
		return sizes;
	}

	std::wstring Folder() { return GamePathW(L"BBCF_IM\\ScriptVersions"); }

	bool EnsureFolder()
	{
		CreateDirectoryW(GamePathW(L"BBCF_IM").c_str(), nullptr);
		return CreateDirectoryW(Folder().c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
	}

	void Update()
	{
		if (!g_selectionLoaded)
			LoadSelection();
		const DWORD now = GetTickCount();
		if (g_working || now - g_lastScan < kScanEveryMs)
			return;
		// No disk work while an online match loads or runs.
		const int state = g_gameVals.pGameState ? *g_gameVals.pGameState : -1;
		if (g_gameVals.pGameMode && *g_gameVals.pGameMode == GameMode_Online &&
			(state == GameState_VersusScreen || state == GameState_InMatch))
			return;
		g_lastScan = now;
		if (GetFileAttributesW(Folder().c_str()) == INVALID_FILE_ATTRIBUTES || !Sizes().IsLoaded())
			return;
		{
			std::lock_guard<std::mutex> guard(g_lock);
			for (const auto& item : g_selection.byCharacter)
				g_wanted.insert(item.second);
			if (g_selection.onlineEnabled && !g_selection.online.empty())
				g_wanted.insert(g_selection.online);
		}
		g_working = true;
		std::thread([] { Work(); g_working = false; }).detach();
	}

	std::vector<Version> Versions()
	{
		std::lock_guard<std::mutex> guard(g_lock);
		return g_versions;
	}

	std::shared_ptr<const Prepared> Get(const std::string& id)
	{
		std::lock_guard<std::mutex> guard(g_lock);
		g_wanted.insert(id);
		const auto it = g_prepared.find(id);
		return it != g_prepared.end() ? it->second : nullptr;
	}

	const Selection& GetSelection() { return g_selection; }

	void SetSelection(const Selection& selection)
	{
		g_selection = selection;
		std::string text = "; Script version per character (offline), and the one offered online.\r\n";
		for (const auto& item : selection.byCharacter)
			if (!item.second.empty())
				text += item.first + "=" + item.second + "\r\n";
		text += "online=" + selection.online + "\r\n";
		text += std::string("onlineEnabled=") + (selection.onlineEnabled ? "1" : "0") + "\r\n";
		if (!EnsureFolder() || !WriteWholeFile(SelectionPath(), Bytes(text.begin(), text.end()), true))
			LOG(1, "[Scripts] could not save the selection\n");
	}
}
