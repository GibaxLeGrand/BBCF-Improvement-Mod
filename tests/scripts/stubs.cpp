// What ScriptTuner.cpp needs from the game side; the tests only use its command table.
#include "Game/Scripts/ScriptHotSwap.h"
#include "Game/Scripts/ScriptLibrary.h"

namespace ScriptHotSwap
{
	bool CopyLoaded(int, Scripts&, std::string&) { return false; }
	void Request(int, const Scripts&, const std::string&) {}
	void RequestLoaded(int) {}
}
namespace ScriptLibrary
{
	const ScriptFormat::OpcodeSizes& Sizes() { static ScriptFormat::OpcodeSizes s; return s; }
	bool IsFolderName(const std::string&) { return false; }
	std::wstring Folder() { return std::wstring(); }
	std::wstring ToWide(const std::string&) { return std::wstring(); }
	bool EnsureFolder() { return false; }
	bool WriteWholeFile(const std::wstring&, const ScriptFormat::Bytes&, bool) { return false; }
}
