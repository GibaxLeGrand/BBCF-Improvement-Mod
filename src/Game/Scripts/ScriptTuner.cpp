#include "ScriptTuner.h"

#include "ScriptLibrary.h"

#include <algorithm>
#include <cstring>

namespace ScriptTuner
{
	namespace
	{
		// Names: the community's Command Database and bbscript's bbcf.ron, checked against
		// docs/Decompilation/Invulnerability.md for the 220xx ones. Sorted by opcode.
		const Command kCommands[] = {
			{ 2, "sprite (frames)", 8, 1 },
			{ 1000, "set X position", 0, 1 },
			{ 1002, "add X position", 0, 1 },
			{ 1006, "set Y position", 0, 1 },
			{ 1013, "set X speed", 0, 1 },
			{ 1015, "add X speed", 0, 1 },
			{ 1019, "X speed %", 0, 1 },
			{ 1020, "set Y speed", 0, 1 },
			{ 1035, "gravity", 0, 1 },
			{ 2058, "add heat", 0, 1 },
			{ 9001, "attack type", 0, 1 },
			{ 9002, "attack level", 0, 1 },
			{ 9003, "damage", 0, 1 },
			{ 9070, "air pushback X", 0, 1 },
			{ 9082, "air pushback Y", 0, 1 },
			{ 9094, "gravity on hit", 0, 1 },
			{ 9130, "stagger", 0, 1 },
			{ 9142, "stagger recovery", 0, 1 },
			{ 9154, "hitstun", 0, 1 },
			{ 9166, "untechable time", 0, 1 },
			{ 9178, "wall bounce", 0, 1 },
			{ 9190, "ground bounce", 0, 1 },
			{ 9202, "ground slide", 0, 1 },
			{ 9214, "pushback X", 0, 1 },
			{ 9274, "proration P1", 0, 1 },
			{ 9286, "proration P2", 0, 1 },
			{ 9310, "hard knockdown", 0, 1 },
			{ 9364, "wall stick time", 0, 1 },
			{ 11000, "hitstop", 0, 1 },
			{ 11028, "blockstun", 0, 1 },
			{ 11031, "chip damage %", 0, 1 },
			{ 11035, "hits low (2 = on)", 0, 1 },
			{ 11036, "hits overhead (2 = on)", 0, 1 },
			{ 11042, "force counter hit", 0, 1 },
			{ 11054, "throw range", 0, 1 },
			{ 11088, "fatal counter", 0, 1 },
			{ 11090, "bonus proration", 0, 1 },
			{ 11091, "minimum damage %", 0, 1 },
			{ 12000, "forward walk speed", 0, 1 },
			{ 12001, "backward walk speed", 0, 1 },
			{ 12002, "dash initial speed", 0, 1 },
			{ 12003, "dash acceleration", 0, 1 },
			{ 12004, "dash maximum speed", 0, 1 },
			{ 12005, "jump height", 0, 1 },
			{ 12006, "super jump height", 0, 1 },
			{ 12007, "forward jump speed", 0, 1 },
			{ 12009, "backward jump speed", 0, 1 },
			{ 12011, "fall gravity", 0, 1 },
			{ 12012, "air jumps", 0, 1 },
			{ 12013, "air dashes", 0, 1 },
			{ 12015, "health", 0, 1 },
			{ 12017, "combo rate", 0, 1 },
			{ 12030, "heat gain", 0, 1 },
			{ 12034, "air dash time", 0, 1 },
			{ 12035, "air backdash time", 0, 1 },
			{ 12038, "air dash speed", 0, 1 },
			{ 12039, "air backdash speed", 0, 1 },
			{ 14078, "jump cancel", 0, 1 },
			{ 14079, "special cancel", 0, 1 },
			{ 22004, "landing recovery", 0, 2 },
			{ 22007, "invincible (1 / 0)", 0, 1 },
			{ 22008, "invincible for frames", 0, 1 },
			{ 22019, "invincible to: head, body, foot, projectile, throw", 0, 5 },
			{ 22020, "guard point (1 / 0)", 0, 1 },
		};

		uint32_t ReadU32(const ScriptFormat::Bytes& data, size_t at)
		{
			uint32_t value;
			memcpy(&value, &data[at], sizeof(value));
			return value;
		}

		const ScriptFormat::Bytes& Pick(const ScriptHotSwap::Scripts& scripts, bool objects)
		{
			return objects ? *scripts.objects : *scripts.main;
		}
	}

	const Command* Commands(size_t& count)
	{
		count = sizeof(kCommands) / sizeof(kCommands[0]);
		return kCommands;
	}

	const Command* FindCommand(uint32_t opcode)
	{
		const Command* end = kCommands + sizeof(kCommands) / sizeof(kCommands[0]);
		const Command* it = std::lower_bound(kCommands, end, opcode,
			[](const Command& c, uint32_t op) { return c.opcode < op; });
		return it != end && it->opcode == opcode ? it : nullptr;
	}

	Session g_session;

	bool Session::Begin(int owner, const std::string& tag, std::string& error)
	{
		Session fresh;
		fresh.m_owner = owner;
		fresh.m_tag = tag;
		if (!ScriptHotSwap::CopyLoaded(owner, fresh.m_loaded, error))
			return false;
		for (int i = 0; i < 2; ++i)
		{
			fresh.m_edited[i] = Pick(fresh.m_loaded, i != 0);
			if (!ScriptFormat::ParseScript(fresh.m_edited[i].data(), fresh.m_edited[i].size(),
				ScriptLibrary::Sizes(), fresh.m_script[i], error))
				return false;
			fresh.m_start[i] = fresh.m_edited[i];
			fresh.m_loadedScript[i] = fresh.m_script[i];
		}
		*this = std::move(fresh);
		return true;
	}

	std::vector<Value> Session::Values(bool objects, const ScriptFormat::Block& block) const
	{
		std::vector<Value> values;
		const ScriptFormat::Bytes& data = m_edited[objects];
		int frame = 1, next = 1;
		for (size_t at = block.offset; at < block.offset + block.size;)
		{
			const uint32_t opcode = ReadU32(data, at);
			const uint32_t size = ScriptLibrary::Sizes().SizeOf(opcode);
			if (!size)
				break;
			const Command* command = FindCommand(opcode);
			if (opcode == 2 && size >= 40)
			{
				// A sprite holds until the next one, so what follows runs on its first frame.
				frame = next;
				const int32_t length = (int32_t)ReadU32(data, at + 4 + 32);
				next += length < 0 || length >= 32767 ? 1 : length;
			}
			if (command && size >= 4 + 4 * (uint32_t)(command->first + command->count))
				values.push_back({ command, at + 4 + 4 * command->first, frame });
			at += size;
		}
		return values;
	}

	int32_t Session::Read(bool objects, size_t offset) const { return (int32_t)ReadU32(m_edited[objects], offset); }
	int32_t Session::ReadLoaded(bool objects, size_t offset) const { return (int32_t)ReadU32(m_start[objects], offset); }
	void Session::Write(bool objects, size_t offset, int32_t value) { memcpy(&m_edited[objects][offset], &value, sizeof(value)); }

	bool Session::Insert(bool objects, size_t at, uint32_t opcode, int32_t value, std::string& error)
	{
		ScriptFormat::Bytes command(8);
		memcpy(&command[0], &opcode, sizeof(opcode));
		memcpy(&command[4], &value, sizeof(value));
		return Insert(objects, at, command, error);
	}

	bool Session::Insert(bool objects, size_t at, const ScriptFormat::Bytes& command, std::string& error)
	{
		const ScriptFormat::OpcodeSizes& sizes = ScriptLibrary::Sizes();
		ScriptFormat::Bytes start, edited;
		ScriptFormat::Script script;
		if (!ScriptFormat::InsertCommand(m_start[objects], m_script[objects], sizes, at, command, start, error) ||
			!ScriptFormat::InsertCommand(m_edited[objects], m_script[objects], sizes, at, command, edited, error) ||
			!ScriptFormat::ParseScript(edited.data(), edited.size(), sizes, script, error))
			return false;
		m_start[objects].swap(start);
		m_edited[objects].swap(edited);
		m_script[objects] = script;
		return true;
	}

	bool Session::Edited() const
	{
		return Active() && (m_edited[0] != *m_loaded.main || m_edited[1] != *m_loaded.objects);
	}

	bool Session::BlockEdited(bool objects, const ScriptFormat::Block& block) const
	{
		// Adding commands keeps the blocks and their order. Not by name: a few are there twice.
		const std::vector<ScriptFormat::Block>& blocks = m_script[objects].blocks;
		for (size_t i = 0; i < blocks.size(); ++i)
			if (blocks[i].offset == block.offset)
			{
				const ScriptFormat::Block& loaded = m_loadedScript[objects].blocks[i];
				return loaded.size != block.size ||
					memcmp(&m_edited[objects][block.offset], &Pick(m_loaded, objects)[loaded.offset], block.size) != 0;
			}
		return false;
	}

	void Session::Reset()
	{
		for (int i = 0; i < 2; ++i)
		{
			m_start[i] = m_edited[i] = Pick(m_loaded, i != 0);
			m_script[i] = m_loadedScript[i];
		}
	}

	void Session::Run() const
	{
		if (!Edited())
		{
			// Not RequestLoaded: boxes may be edited too.
			ScriptHotSwap::Request(m_owner, ScriptHotSwap::Scripts(), std::string());
			return;
		}
		ScriptHotSwap::Scripts scripts;
		scripts.main = std::make_shared<ScriptFormat::Bytes>(m_edited[0]);
		scripts.objects = std::make_shared<ScriptFormat::Bytes>(m_edited[1]);
		ScriptHotSwap::Request(m_owner, scripts, "live edit");
	}

	bool Session::SaveAs(const std::string& version, std::string& error) const
	{
		if (!ScriptLibrary::IsFolderName(version))
		{
			error = "that name cannot be a folder";
			return false;
		}
		const std::wstring base = ScriptLibrary::Folder() + L"\\" + ScriptLibrary::ToWide(version) + L"\\scr_" + ScriptLibrary::ToWide(m_tag);
		if (!ScriptLibrary::EnsureFolder() || !ScriptLibrary::WriteWholeFile(base + L".bin", m_edited[0], false) ||
			!ScriptLibrary::WriteWholeFile(base + L"ea.bin", m_edited[1], false))
		{
			error = "could not save: this version may already have this character";
			return false;
		}
		return true;
	}
}
