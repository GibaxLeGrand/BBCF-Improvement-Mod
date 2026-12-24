#pragma once

#include "ScriptFormat.h"
#include "SystemRules.h"

#include <map>
#include <memory>
#include <string>

// Swaps a character's scripts and boxes, the common script and the system rules, while a training
// battle runs.
//
// How the game holds a script (BBCF.exe build 11073075, read from its disassembly):
//   - The battle scene (0x011B6AE0) has one 0x18-byte block per loaded script: the character's at
//     +0x48 + i * 0x30, its objects' at +0x60 + i * 0x30. +0x3C + owner * 4 is a side's i; both
//     sides share one in a mirror match.
//       { file, first command, state count, index, state table, subroutine table }
//   - Every character and object points at its block (CBase +0x1318) and looks states up through it.
//     A lookup (0x0058B180) returns `first command + offset`, from a hash table of { name, offset }.
//   - 0x005821F0 (block, file, size) fills a block in: it empties both tables and builds them again
//     from the file. The game calls it when a battle loads; nothing in it depends on being called
//     only then, and its tables grow as needed.
//
// So a swap is that same call on a script of our own. What is running keeps its place in the old
// script, which stays in memory, and takes the new one at its next state. Savestates hold pointers
// into whichever script was in use, and do not hold the blocks, so old states load safely.
//
// The common script (e0) is held the same way, as i = 2.
//
// Boxes: at every sprite change (0x00597DB0) the game looks "<sprite>.jonbin" up by name in the
// character's box archive, one per script index, and keeps pointing into it until the next sprite.
// The game frees that archive itself, so it stays where it is: the swap changes where its directory
// says each file is ("start of the data + offset", in 32 bits, which reaches any address). Sprites
// the loaded archive has no boxes for cannot get any this way.
//
// What a character reads once, when it is created (its stats and its list of moves), only changes
// the next time it is created.
//
// Not run in the game yet: everything above is from reading the code.
namespace ScriptHotSwap
{
	typedef std::shared_ptr<const ScriptFormat::Bytes> SharedBytes;

	struct Scripts
	{
		SharedBytes main, objects;   // null = the one the battle loaded
	};

	// The boxes of each sprite, by file name ("es000_00.jonbin").
	typedef std::map<std::string, ScriptFormat::Bytes> BoxFiles;
	typedef std::shared_ptr<const BoxFiles> SharedBoxFiles;

	enum State { State_Idle, State_Working, State_Swapped, State_Failed };
	struct Status
	{
		State state = State_Idle;
		std::string label;    // what runs now, empty = what the battle loaded
		std::string error;
	};

	// All from the main thread. `owner`: 0 = P1, 1 = P2, 2 = the common script and the rules.
	const int kCommon = 2, kOwners = 3;
	bool Available(std::string* why = nullptr);
	bool SharesScript();   // mirror match: both sides change together
	// What the battle loaded, copied out of the game's memory.
	bool CopyLoaded(int owner, Scripts& out, std::string& error);
	// The boxes that run now, a version's included.
	bool CopyBoxes(int owner, BoxFiles& out, std::string& error);
	// Scripts only: boxes and rules stay as they are. None = back to the loaded ones.
	void Request(int owner, const Scripts& scripts, const std::string& label);
	// Boxes only. Sprites it does not name go back to the loaded ones.
	void RequestBoxes(int owner, const SharedBoxFiles& boxes, const std::string& label);
	// Rules only.
	void RequestRules(const SystemRules::Values& rules, const std::string& label);
	// What runs, or is about to at the next tick (none comes while the game is paused).
	SystemRules::Values CurrentRules();
	// Runs it again whenever the version's files are saved.
	void RequestVersion(int owner, const std::string& tag, const std::string& versionId);
	void RequestLoaded(int owner);
	Status GetStatus(int owner);
	void Update();         // every frame

	// From the game's own frame update, before anything of the battle runs.
	void RunPreTick();

	// For what reads scripts out of memory (ScrStateReader): the running script file of player 1 or
	// 2 when it was swapped, else null.
	char* RunningScript(int playerNum);
	// Changes whenever a script was swapped or its memory is about to go: parsed states are stale.
	unsigned Generation();
}
