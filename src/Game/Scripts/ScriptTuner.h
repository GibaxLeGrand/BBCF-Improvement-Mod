#pragma once

#include "ScriptHotSwap.h"

#include <string>
#include <vector>

// Edits numbers in a script and runs the result: the working copy behind the live editor.
namespace ScriptTuner
{
	// A command whose numbers make sense to edit. `first` and `count` are in 32-bit words after the
	// opcode.
	struct Command { uint32_t opcode; const char* name; int first, count; };
	const Command* FindCommand(uint32_t opcode);
	const Command* Commands(size_t& count);

	struct Value
	{
		const Command* command;
		size_t offset;    // of the first number, in the file
		int frame;        // the frame of the move it runs on
	};

	class Session
	{
	public:
		bool Begin(int owner, const std::string& tag, std::string& error);
		void End() { *this = Session(); }
		bool Active() const { return m_loaded.main != nullptr; }
		int Owner() const { return m_owner; }
		const std::string& Tag() const { return m_tag; }

		const std::vector<ScriptFormat::Block>& Blocks(bool objects) const { return m_script[objects].blocks; }
		std::vector<Value> Values(bool objects, const ScriptFormat::Block& block) const;
		int32_t Read(bool objects, size_t offset) const;
		int32_t ReadLoaded(bool objects, size_t offset) const;
		void Write(bool objects, size_t offset, int32_t value);
		// Adds a command with one number, for what the script leaves to the game's default. `at`: where
		// a command starts. Every offset from there on moves by its 8 bytes.
		bool Insert(bool objects, size_t at, uint32_t opcode, int32_t value, std::string& error);
		// Any one whole command: every offset from `at` on moves by its size.
		bool Insert(bool objects, size_t at, const ScriptFormat::Bytes& command, std::string& error);
		const ScriptFormat::Bytes& Data(bool objects) const { return m_edited[objects]; }
		const ScriptFormat::Script& Parsed(bool objects) const { return m_script[objects]; }
		bool Edited() const;
		bool BlockEdited(bool objects, const ScriptFormat::Block& block) const;
		void Reset();

		void Run() const;
		// As scr_XX.bin / scr_XXea.bin in ScriptVersions\<version>. Never replaces a file.
		bool SaveAs(const std::string& version, std::string& error) const;

	private:
		int m_owner = 0;
		std::string m_tag;
		ScriptHotSwap::Scripts m_loaded;
		ScriptFormat::Script m_loadedScript[2];
		// The loaded one with the commands added since, so that its offsets are those of m_edited.
		ScriptFormat::Bytes m_start[2];
		ScriptFormat::Bytes m_edited[2];
		ScriptFormat::Script m_script[2];
	};

	// The one on screen: the number editor and the move viewer share it. Main thread only.
	extern Session g_session;
}
