#pragma once

#include "ScriptAgreement.h"
#include "ScriptFormat.h"
#include "SystemRules.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

// The script versions on disk: BBCF_IM\ScriptVersions\<version>\, each holding any of
//   scr_XX.bin, scr_XXea.bin     a script on its own, as bbscript rebuilds it
//   char_XX_scr.pac              the character's whole script archive
//   char_XX_col.pac              its boxes
//   col_XX\*.jonbin              the boxes of some sprites only
//   extend.ini                   battle rules for both sides (SystemRules)
//   version.ini                  name=, author=, notes= (optional)
// XX is the character's tag (rg, jn, ...), or e0 for the common script: bursts, Barrier, freezing
// and the other objects every character shares.
//
// A version is prepared before it can be used: its scripts are put in a copy of the game's own
// archive, checked, and written to BBCF_IM\cache\scripts under the hash of their contents. The
// game's files are only ever read. All disk work is on a worker thread.
namespace ScriptLibrary
{
	// What is nobody's in particular: the common script, its boxes, the rules.
	const char* const kCommonTag = "e0";

	struct Version
	{
		std::string id;    // folder name, UTF-8
		std::string name, author, notes;
		std::vector<std::string> tags;   // characters it changes
	};

	struct Prepared
	{
		std::string id;
		unsigned long long stamp = 0;                    // of the folder's files
		std::map<std::string, std::wstring> files;       // "rg_scr" -> ready archive
		SystemRules::Values rules;
		std::vector<std::string> errors;                 // one line per character left out
		ScriptAgreement::Digest digest = {};             // of everything it loads; zero with errors
	};

	struct Selection
	{
		std::map<std::string, std::string> byCharacter;  // tag -> version id, offline
		std::string online;                              // version id offered online
		bool onlineEnabled = false;
	};

	// Main thread, every frame.
	void Update();

	std::vector<Version> Versions();
	// Null until it is ready. Asking for it is what gets it prepared.
	std::shared_ptr<const Prepared> Get(const std::string& id);

	const Selection& GetSelection();
	void SetSelection(const Selection& selection);

	std::wstring Folder();
	bool EnsureFolder();

	// Any thread.
	const ScriptFormat::OpcodeSizes& Sizes();
	bool ReadWholeFile(const std::wstring& path, ScriptFormat::Bytes& out);
	// Never leaves a half-written file; refuses to replace one unless told to.
	bool WriteWholeFile(const std::wstring& path, const ScriptFormat::Bytes& data, bool replace);
	std::string ToUtf8(const std::wstring& text);
	std::wstring ToWide(const std::string& text);
	// A name that can be one folder: no path, no reserved character.
	bool IsFolderName(const std::string& name);
}
