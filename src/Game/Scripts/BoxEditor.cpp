#include "BoxEditor.h"

#include "ScriptLibrary.h"

#include "Core/utils.h"

#include <Windows.h>

#include <algorithm>

namespace BoxEditor
{
	using ScriptFormat::Bytes;

	Session g_session;
	std::string g_sprite;
	int g_box = -1;

	namespace
	{
		const char kExtension[] = ".jonbin";

		bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

		bool ReadGameBoxes(const std::string& tag, ScriptHotSwap::BoxFiles& out)
		{
			Bytes raw, archive;
			std::vector<ScriptFormat::PacEntry> entries;
			std::string ignored;
			if (!ScriptLibrary::ReadWholeFile(GamePathW(L"data\\Char\\char_" + ScriptLibrary::ToWide(tag) + L"_col.pac"), raw) ||
				!ScriptFormat::UnpackArchive(raw, archive, ignored) || !ScriptFormat::ReadEntries(archive, entries, ignored))
				return false;
			for (const auto& entry : entries)
				out.emplace(entry.name, Bytes(archive.begin() + entry.offset, archive.begin() + entry.offset + entry.size));
			return true;
		}
	}

	bool Session::Begin(int owner, const std::string& tag, std::string& error)
	{
		Session fresh;
		fresh.m_owner = owner;
		fresh.m_tag = tag;
		fresh.m_label = ScriptHotSwap::GetStatus(owner).label;
		if (!ScriptHotSwap::CopyBoxes(owner, fresh.m_start, error))
			return false;
		const size_t extension = sizeof(kExtension) - 1;
		for (const auto& file : fresh.m_start)
			if (file.first.size() > extension && file.first.compare(file.first.size() - extension, extension, kExtension) == 0)
				fresh.m_sprites.push_back(file.first.substr(0, file.first.size() - extension));
		fresh.m_now = fresh.m_start;
		*this = std::move(fresh);
		return true;
	}

	std::vector<Box> Session::Boxes(const std::string& sprite) const
	{
		std::vector<Box> boxes;
		std::string ignored;
		const auto file = m_now.find(sprite + kExtension);
		if (file == m_now.end() || !ScriptFormat::ReadBoxes(file->second, boxes, ignored))
			return std::vector<Box>();
		boxes.erase(std::remove_if(boxes.begin(), boxes.end(), [](const Box& b) { return b.kind > kHitbox; }), boxes.end());
		return boxes;
	}

	bool Session::Set(const std::string& sprite, const std::vector<Box>& boxes)
	{
		const auto file = m_now.find(sprite + kExtension);
		std::vector<Box> all;
		std::string ignored;
		if (file == m_now.end() || boxes.size() > kMaxBoxes || !ScriptFormat::ReadBoxes(file->second, all, ignored))
			return false;
		all.erase(std::remove_if(all.begin(), all.end(), [](const Box& b) { return b.kind <= kHitbox; }), all.end());
		all.insert(all.begin(), boxes.begin(), boxes.end());
		Bytes changed;
		if (!ScriptFormat::WriteBoxes(file->second, all, changed, ignored))
			return false;
		file->second = std::move(changed);
		if (file->second == m_start.at(file->first))
			m_changed.erase(file->first);
		else
			m_changed.insert(file->first);
		return true;
	}

	void Session::Reset(const std::string& sprite)
	{
		const auto file = m_now.find(sprite + kExtension);
		if (file == m_now.end())
			return;
		file->second = m_start.at(file->first);
		m_changed.erase(file->first);
	}

	void Session::Reset()
	{
		m_now = m_start;
		m_changed.clear();
	}

	void Session::Run() const
	{
		ScriptHotSwap::RequestBoxes(m_owner, std::make_shared<ScriptHotSwap::BoxFiles>(m_now), Edited() ? "live edit" : m_label);
	}

	bool Session::SaveAs(const std::string& version, std::string& error) const
	{
		if (!ScriptLibrary::IsFolderName(version))
		{
			error = "that name cannot be a folder";
			return false;
		}
		const std::wstring folder = ScriptLibrary::Folder() + L"\\" + ScriptLibrary::ToWide(version) + L"\\";
		const std::wstring tag = ScriptLibrary::ToWide(m_tag);
		if (Exists(folder + L"col_" + tag) || Exists(folder + L"char_" + tag + L"_col.pac"))
		{
			error = "this version already has boxes for this character";
			return false;
		}
		ScriptHotSwap::BoxFiles own;
		if (!ReadGameBoxes(m_tag, own))
		{
			error = "could not read the game's file";
			return false;
		}
		// Under another name until it is complete: the library reads versions as they appear.
		const std::wstring temporary = folder + L"col_" + tag + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount());
		std::vector<std::wstring> written;
		bool saved = ScriptLibrary::EnsureFolder();
		for (const auto& file : m_now)
		{
			const auto before = own.find(file.first);
			if (!saved || before == own.end() || before->second == file.second)
				continue;
			written.push_back(temporary + L"\\" + ScriptLibrary::ToWide(file.first));
			saved = ScriptLibrary::WriteWholeFile(written.back(), file.second, false);
		}
		if (saved && written.empty())
		{
			error = "these are the game's own boxes";
			return false;
		}
		if (saved && MoveFileW(temporary.c_str(), (folder + L"col_" + tag).c_str()))
			return true;
		for (const std::wstring& file : written)
			DeleteFileW(file.c_str());
		RemoveDirectoryW(temporary.c_str());
		error = "could not save";
		return false;
	}

	bool Preview(const char* sprite, std::vector<Box>& boxes, int& selected)
	{
		if (!g_session.Active())
			return false;
		const std::string name(sprite, strnlen(sprite, 32));
		const bool open = name == g_sprite;
		if (!g_session.Has(name) || !(open || g_session.SpriteEdited(name)))
			return false;
		boxes = g_session.Boxes(name);
		selected = open ? g_box : -1;
		return true;
	}
}
