#pragma once

#include <string>

namespace MainMenu
{
	// The hitbox and hurtbox editor of the character scripts card. OpenBoxEditor's message is empty
	// when it opened.
	std::string OpenBoxEditor(int owner, const std::string& tag);
	// On this sprite, keeping the edits when it is already open on this character.
	std::string OpenBoxEditor(int owner, const std::string& tag, const std::string& sprite);
	void DrawBoxEditor();
}
