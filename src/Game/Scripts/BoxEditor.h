#pragma once

#include "ScriptHotSwap.h"

#include <set>
#include <string>
#include <vector>

// Edits the hurtboxes and hitboxes of a character's sprites and runs the result: the working copy
// behind the live editor.
namespace BoxEditor
{
	using ScriptFormat::Box;

	const int kHurtbox = 0, kHitbox = 1;
	const size_t kMaxBoxes = 64;   // per sprite; the game's own have 24 at most

	class Session
	{
	public:
		// Starts from the boxes that run now, a swapped version's included.
		bool Begin(int owner, const std::string& tag, std::string& error);
		void End() { *this = Session(); }
		bool Active() const { return !m_start.empty(); }
		int Owner() const { return m_owner; }
		const std::string& Tag() const { return m_tag; }

		const std::vector<std::string>& Sprites() const { return m_sprites; }
		bool Has(const std::string& sprite) const { return m_now.count(sprite + ".jonbin") != 0; }
		// Hurtboxes, then hitboxes. The other kinds (attachment points) are left alone.
		std::vector<Box> Boxes(const std::string& sprite) const;
		bool Set(const std::string& sprite, const std::vector<Box>& boxes);
		bool Edited() const { return !m_changed.empty(); }
		bool SpriteEdited(const std::string& sprite) const { return m_changed.count(sprite + ".jonbin") != 0; }
		void Reset(const std::string& sprite);
		void Reset();

		void Run() const;
		// Every sprite that differs from the game's own file, as col_XX\*.jonbin in
		// ScriptVersions\<version>. Not into a version that has boxes for this character.
		bool SaveAs(const std::string& version, std::string& error) const;

	private:
		int m_owner = 0;
		std::string m_tag, m_label;
		ScriptHotSwap::BoxFiles m_start, m_now;
		std::set<std::string> m_changed;
		std::vector<std::string> m_sprites;
	};

	// The one on screen, for the hitbox overlay too. Main thread only.
	extern Session g_session;
	extern std::string g_sprite;   // the sprite being edited
	extern int g_box;              // and its selected box, -1 = none

	// The boxes to draw for a sprite in place of the game's: an edit shows at once, also while the
	// game is paused. False = nothing edited there.
	bool Preview(const char* sprite, std::vector<Box>& boxes, int& selected);
}
