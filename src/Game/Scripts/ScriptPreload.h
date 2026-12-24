#pragma once

#include "ScriptAgreement.h"

#include <Windows.h>

// Loads the chosen script versions instead of the game's own files, when a battle loads.
//
// The game opens a file twice: once to learn its unpacked size (0x00450458), once on its reader
// thread to read it (0x0044FC90) into a buffer of that size. Both opens must get the same file,
// or the read overruns the buffer. So the choice is made at the first open only, the file is held
// open from then on, and the second open can get nothing else.
//
// Only training, local versus, and an online match both players agreed on (ScriptOnline). Never a
// ranked match, a replay, a tutorial or a score mode.
namespace ScriptPreload
{
	// Main thread, every frame.
	void Update();

	// From the game's CreateFileA. True when `out` is the answer; false to open the file as asked.
	bool Open(const char* name, const void* returnAddress, HANDLE& out);

	// The last battle that loaded ran on anything but the game's own scripts, or had them swapped.
	bool LastBattleWasModified();
	void NoteSwapped();
	// What an online match loaded, for the other side to compare. Zero = the game's own.
	ScriptAgreement::Digest LoadedOnlineDigest();
	bool LastBattleUsed(const char* tag);
}
