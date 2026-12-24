#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// The character script files, without anything of the game or of Windows in it, so
// tests/scripts can run this code on its own.
//
//   char_XX_scr.pac   "DFASFPAC", u32 unpacked size, u32 packed size, one zlib stream over an
//                     FPAC directory holding scr_XX.bin (the character) and scr_XXea.bin (its
//                     objects). A plain FPAC is read too.
//   scr_*.bin         u32 N, N x { char name[32]; u32 offset }, then the commands. Offsets count
//                     from the first command. A command is a u32 opcode and its arguments, at one
//                     fixed size per opcode.
namespace ScriptFormat
{
	typedef std::vector<unsigned char> Bytes;

	// ---- archives ----
	struct PacEntry
	{
		std::string name;
		size_t offset = 0;   // from the start of the FPAC
		size_t size = 0;
		size_t record = 0;   // where its { offset, size } is: u32s, the offset from the data
	};

	// The FPAC inside a .pac file, unpacked if it was packed.
	bool UnpackArchive(const Bytes& file, Bytes& fpac, std::string& error);
	// A .pac file the game reads, packed as its own are.
	bool PackArchive(const Bytes& fpac, Bytes& file, std::string& error);
	bool ReadEntries(const Bytes& fpac, std::vector<PacEntry>& out, std::string& error);
	// The same archive with some entries' contents replaced. Every name must already be there.
	bool ReplaceEntries(const Bytes& fpac, const std::map<std::string, Bytes>& contents, Bytes& out, std::string& error);

	// ---- boxes ----
	// XXnnn_nn.jonbin, the boxes of one sprite: "JONB", u16 N, N image names of 32 bytes, 3 bytes,
	// u32 pieces, one u16 count per kind of box (43; the first is hurtboxes, the second hitboxes),
	// then the pieces (0x50 bytes each) and the boxes (0x14: id, x, y, width, height).
	bool CheckBoxes(const unsigned char* data, size_t size, std::string& error);

	// From the character's feet; x grows towards its back, y downwards. The game stores whole numbers.
	struct Box
	{
		int32_t kind = 0;
		float x = 0, y = 0, width = 0, height = 0;
	};
	static_assert(sizeof(Box) == 0x14, "the game's layout");
	bool ReadBoxes(const Bytes& file, std::vector<Box>& out, std::string& error);
	// The same file with these boxes, in the order the game wants: by kind.
	bool WriteBoxes(const Bytes& file, std::vector<Box> boxes, Bytes& out, std::string& error);

	// ---- scripts ----
	const size_t kIndexEntrySize = 0x24;
	const size_t kNameSize = 32;

	enum Opcode : uint32_t
	{
		Op_StartState = 0,
		Op_EndState = 1,
		Op_StartSubroutine = 8,
		Op_EndSubroutine = 9,
	};

	// Total size of each opcode. In the game this comes from BBCF.exe's own table.
	class OpcodeSizes
	{
	public:
		// `pairs`: count x { opcode, total size }, sorted by opcode. False (and empty) when that is
		// not what it looks like.
		bool Load(const uint32_t* pairs, size_t count);
		bool IsLoaded() const { return !m_pairs.empty(); }
		// 0 for an opcode the game does not have.
		uint32_t SizeOf(uint32_t opcode) const;

	private:
		std::vector<std::pair<uint32_t, uint32_t>> m_pairs;
	};

	struct Block
	{
		std::string name;
		size_t offset = 0;   // from the start of the file, at its start command
		size_t size = 0;     // through its end command
		bool subroutine = false;
	};

	struct Script
	{
		size_t codeOffset = 0;
		std::vector<Block> blocks;   // in file order
		const Block* Find(const std::string& name, bool subroutine) const;
	};

	// Walks the whole file the way the game's own table builder and interpreter do. Anything they
	// could trip over is an error: an unknown opcode, a command past the end, a block that never
	// ends, an index entry that does not point at a state.
	bool ParseScript(const unsigned char* data, size_t size, const OpcodeSizes& sizes, Script& out, std::string& error);

	// The same script with one more command, `at` being where a command of a state or subroutine
	// starts (its end command included). Everything after moves; the index follows.
	bool InsertCommand(const Bytes& data, const Script& script, const OpcodeSizes& sizes, size_t at,
		const Bytes& command, Bytes& out, std::string& error);

	struct Difference
	{
		std::vector<std::string> changed, added, removed;   // subroutines are listed as "sub:<name>"
		bool Empty() const { return changed.empty() && added.empty() && removed.empty(); }
	};
	Difference Compare(const unsigned char* before, const Script& beforeScript,
		const unsigned char* after, const Script& afterScript);
}
