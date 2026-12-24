#pragma once

#include <string>

namespace MainMenu
{
	// The move viewer of the character scripts card: one move's frame data, edited in place. Shares
	// the working copy of the number editor (ScriptTuner::g_session). Messages are empty when it went
	// well.
	std::string OpenMoveViewer(int owner, const std::string& tag);
	void DrawMoveViewer();

	// Opens the working copy on a character, or keeps it, edits included, when it already is.
	std::string BeginScriptEdit(int owner, const std::string& tag);
	// Undo, save, close: under both editors. `run`: something changed, make the game use it.
	// Returns true when Close was pressed.
	bool DrawScriptEditBar(bool run);
}
