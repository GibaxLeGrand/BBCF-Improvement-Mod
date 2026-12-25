#include "ScriptFormat.h"

#include "miniz.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <set>

namespace ScriptFormat
{
	namespace
	{
		const size_t kFpacHeader = 0x20;
		const size_t kPackedHeader = 0x10;
		const size_t kMaxArchive = 64u * 1024 * 1024;   // a script archive is a few MB

		uint32_t ReadU32(const unsigned char* p)
		{
			uint32_t v;
			memcpy(&v, p, sizeof(v));
			return v;
		}

		void WriteU32(unsigned char* p, uint32_t v) { memcpy(p, &v, sizeof(v)); }

		std::string ReadName(const unsigned char* p, size_t length)
		{
			size_t n = 0;
			while (n < length && p[n])
				++n;
			return std::string(reinterpret_cast<const char*>(p), n);
		}

		struct FpacHeader
		{
			size_t dataStart, count, nameLength, stride;
		};

		bool ReadHeader(const Bytes& fpac, FpacHeader& h, std::string& error)
		{
			if (fpac.size() < kFpacHeader || memcmp(fpac.data(), "FPAC", 4) != 0)
			{
				error = "not an FPAC archive";
				return false;
			}
			h.dataStart = ReadU32(&fpac[4]);
			h.count = ReadU32(&fpac[0x0C]);
			h.nameLength = ReadU32(&fpac[0x14]);
			if (h.count == 0 || h.dataStart < kFpacHeader || h.dataStart > fpac.size() || h.nameLength > 0x100)
			{
				error = "damaged FPAC header";
				return false;
			}
			h.stride = (h.dataStart - kFpacHeader) / h.count;
			if (h.stride < h.nameLength + 12)
			{
				error = "damaged FPAC directory";
				return false;
			}
			return true;
		}
	}

	bool UnpackArchive(const Bytes& file, Bytes& fpac, std::string& error)
	{
		if (file.size() < kPackedHeader || memcmp(file.data(), "DFASFPAC", 8) != 0)
		{
			fpac = file;
			FpacHeader h;
			return ReadHeader(fpac, h, error);
		}
		const size_t plain = ReadU32(&file[8]);
		// The size field counts the whole file, header included. Some tools write the data's alone.
		const size_t packed = file.size() - kPackedHeader;
		const size_t stated = ReadU32(&file[0x0C]);
		if (plain < kFpacHeader || plain > kMaxArchive || (stated != file.size() && stated != packed))
		{
			error = "damaged DFASFPAC header";
			return false;
		}
		fpac.assign(plain, 0);
		mz_ulong got = (mz_ulong)plain;
		if (mz_uncompress(fpac.data(), &got, &file[kPackedHeader], (mz_ulong)packed) != MZ_OK || got != plain)
		{
			error = "damaged DFASFPAC data";
			return false;
		}
		FpacHeader h;
		return ReadHeader(fpac, h, error);
	}

	bool PackArchive(const Bytes& fpac, Bytes& file, std::string& error)
	{
		if (fpac.empty() || fpac.size() > kMaxArchive)
		{
			error = "archive too large";
			return false;
		}
		mz_ulong packed = mz_compressBound((mz_ulong)fpac.size());
		file.assign(kPackedHeader + packed, 0);
		if (mz_compress(&file[kPackedHeader], &packed, fpac.data(), (mz_ulong)fpac.size()) != MZ_OK)
		{
			error = "could not pack the archive";
			return false;
		}
		memcpy(file.data(), "DFASFPAC", 8);
		WriteU32(&file[8], (uint32_t)fpac.size());
		WriteU32(&file[0x0C], (uint32_t)(kPackedHeader + packed));
		file.resize(kPackedHeader + packed);
		return true;
	}

	bool ReadEntries(const Bytes& fpac, std::vector<PacEntry>& out, std::string& error)
	{
		out.clear();
		FpacHeader h;
		if (!ReadHeader(fpac, h, error))
			return false;
		for (size_t i = 0; i < h.count; ++i)
		{
			const unsigned char* at = &fpac[kFpacHeader + i * h.stride];
			PacEntry entry;
			entry.name = ReadName(at, h.nameLength);
			const size_t offset = ReadU32(at + h.nameLength + 4);
			entry.size = ReadU32(at + h.nameLength + 8);
			const size_t room = fpac.size() - h.dataStart;
			if (offset > room || entry.size > room - offset)
			{
				error = entry.name + " runs past the end of the archive";
				return false;
			}
			entry.offset = h.dataStart + offset;
			entry.record = kFpacHeader + i * h.stride + h.nameLength + 4;
			out.push_back(entry);
		}
		return true;
	}

	bool ReplaceEntries(const Bytes& fpac, const std::map<std::string, Bytes>& contents, Bytes& out, std::string& error)
	{
		FpacHeader h;
		std::vector<PacEntry> entries;
		if (!ReadHeader(fpac, h, error) || !ReadEntries(fpac, entries, error))
			return false;
		for (const auto& item : contents)
		{
			const auto matches = std::count_if(entries.begin(), entries.end(),
				[&](const PacEntry& e) { return e.name == item.first; });
			if (matches != 1)
			{
				error = item.first + " is not in the game's archive";
				return false;
			}
		}
		out.assign(fpac.begin(), fpac.begin() + h.dataStart);
		for (size_t i = 0; i < entries.size(); ++i)
		{
			const auto found = contents.find(entries[i].name);
			const unsigned char* data = found != contents.end() ? found->second.data() : fpac.data() + entries[i].offset;
			const size_t size = found != contents.end() ? found->second.size() : entries[i].size;
			const size_t at = kFpacHeader + i * h.stride + h.nameLength;
			WriteU32(&out[at + 4], (uint32_t)(out.size() - h.dataStart));
			WriteU32(&out[at + 8], (uint32_t)size);
			out.insert(out.end(), data, data + size);
			out.resize((out.size() + 15) & ~(size_t)15);
		}
		WriteU32(&out[8], (uint32_t)out.size());
		return true;
	}

	namespace
	{
		const size_t kKinds = 43, kCounts = 7, kHeader = kCounts + kKinds * 2, kPiece = 0x50;
	}

	bool CheckBoxes(const unsigned char* data, size_t size, std::string& error)
	{
		error = "damaged box file";
		if (!data || size < 6 || memcmp(data, "JONB", 4) != 0)
			return false;
		const size_t names = 6 + kNameSize * (data[4] | data[5] << 8);
		if (names > size || size - names < kHeader)
			return false;
		const unsigned char* header = data + names;
		const size_t pieces = ReadU32(header + 3);
		size_t boxes = 0;
		for (size_t i = 0; i < kKinds; ++i)
			boxes += header[kCounts + i * 2] | header[kCounts + i * 2 + 1] << 8;
		const size_t room = size - names - kHeader;
		if (pieces > room / kPiece || pieces * kPiece + boxes * sizeof(Box) != room)
			return false;
		error.clear();
		return true;
	}

	bool ReadBoxes(const Bytes& file, std::vector<Box>& out, std::string& error)
	{
		out.clear();
		if (!CheckBoxes(file.data(), file.size(), error))
			return false;
		const size_t header = 6 + kNameSize * (file[4] | file[5] << 8);
		const size_t first = header + kHeader + ReadU32(&file[header + 3]) * kPiece;
		out.resize((file.size() - first) / sizeof(Box));
		if (!out.empty())
			memcpy(out.data(), &file[first], out.size() * sizeof(Box));
		return true;
	}

	bool WriteBoxes(const Bytes& file, std::vector<Box> boxes, Bytes& out, std::string& error)
	{
		if (!CheckBoxes(file.data(), file.size(), error))
			return false;
		size_t counts[kKinds] = {};
		for (const Box& box : boxes)
		{
			if (box.kind < 0 || box.kind >= (int)kKinds || ++counts[box.kind] > 0xFFFF)
			{
				error = "not a kind of box";
				return false;
			}
		}
		std::stable_sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.kind < b.kind; });
		const size_t header = 6 + kNameSize * (file[4] | file[5] << 8);
		const size_t first = header + kHeader + ReadU32(&file[header + 3]) * kPiece;
		out.assign(file.begin(), file.begin() + first);
		for (size_t kind = 0; kind < kKinds; ++kind)
		{
			out[header + kCounts + kind * 2] = (unsigned char)counts[kind];
			out[header + kCounts + kind * 2 + 1] = (unsigned char)(counts[kind] >> 8);
		}
		const unsigned char* data = reinterpret_cast<const unsigned char*>(boxes.data());
		out.insert(out.end(), data, data + boxes.size() * sizeof(Box));
		return true;
	}

	bool OpcodeSizes::Load(const uint32_t* pairs, size_t count)
	{
		m_pairs.clear();
		if (!pairs || !count)
			return false;
		std::vector<std::pair<uint32_t, uint32_t>> read;
		for (size_t i = 0; i < count; ++i)
		{
			const uint32_t opcode = pairs[i * 2], size = pairs[i * 2 + 1];
			if (!read.empty() && opcode < read.back().first)
				return false;
			// A size that cannot be one leaves the command unknown: scripts using it are refused.
			if (size >= 4 && size <= 0x400 && !(size & 3) && (read.empty() || opcode != read.back().first))
				read.push_back({ opcode, size });
		}
		m_pairs.swap(read);
		// The four commands this code reads itself.
		if (SizeOf(Op_StartState) != 36 || SizeOf(Op_EndState) != 4 ||
			SizeOf(Op_StartSubroutine) != 36 || SizeOf(Op_EndSubroutine) != 4)
		{
			m_pairs.clear();
			return false;
		}
		return true;
	}

	uint32_t OpcodeSizes::SizeOf(uint32_t opcode) const
	{
		const auto it = std::lower_bound(m_pairs.begin(), m_pairs.end(), std::make_pair(opcode, 0u));
		return it != m_pairs.end() && it->first == opcode ? it->second : 0;
	}

	const Block* Script::Find(const std::string& name, bool subroutine) const
	{
		for (const Block& block : blocks)
			if (block.subroutine == subroutine && block.name == name)
				return &block;
		return nullptr;
	}

	bool ParseScript(const unsigned char* data, size_t size, const OpcodeSizes& sizes, Script& out, std::string& error)
	{
		out = Script();
		if (!sizes.IsLoaded())
		{
			error = "the game's command table is not available";
			return false;
		}
		if (!data || size < 4)
		{
			error = "the script is empty";
			return false;
		}
		const size_t count = ReadU32(data);
		if (count == 0 || count > (size - 4) / kIndexEntrySize)
		{
			error = "damaged script index";
			return false;
		}
		out.codeOffset = 4 + count * kIndexEntrySize;

		std::set<size_t> stateStarts;
		size_t at = out.codeOffset;
		bool open = false;
		while (at < size)
		{
			// The archive pads its files; the padding is not commands.
			if (!open && size - at < 36 && std::all_of(data + at, data + size, [](unsigned char c) { return c == 0; }))
				break;
			if (size - at < 4)
			{
				error = "the script stops in the middle of a command";
				return false;
			}
			const uint32_t opcode = ReadU32(data + at);
			const uint32_t length = sizes.SizeOf(opcode);
			const std::string where = open ? " in " + out.blocks.back().name : std::string();
			if (length == 0)
			{
				error = "unknown command " + std::to_string(opcode) + where;
				return false;
			}
			if (length > size - at)
			{
				error = "the script stops in the middle of a command" + where;
				return false;
			}
			if (opcode == Op_StartState || opcode == Op_StartSubroutine)
			{
				// A few shipped blocks (scr_tb, scr_esea, scr_area) go straight on to the next one. The game takes
				// its states from the index and never looks for an end (0x5821F0), so the next start ends them.
				if (open)
					out.blocks.back().size = at - out.blocks.back().offset;
				Block block;
				block.subroutine = opcode == Op_StartSubroutine;
				block.name = ReadName(data + at + 4, kNameSize);
				block.offset = at;
				if (!block.subroutine)
					stateStarts.insert(at);
				out.blocks.push_back(block);
				open = true;
			}
			else if (opcode == Op_EndState || opcode == Op_EndSubroutine)
			{
				// A few shipped scripts end a state twice; the second end belongs to nothing.
				if (!open)
				{
					at += length;
					continue;
				}
				if (out.blocks.back().subroutine != (opcode == Op_EndSubroutine))
				{
					error = "an end command does not match its start" + where;
					return false;
				}
				out.blocks.back().size = at + length - out.blocks.back().offset;
				open = false;
			}
			at += length;
		}
		if (open)
		{
			error = out.blocks.back().name + " has no end";
			return false;
		}

		for (size_t i = 0; i < count; ++i)
		{
			const unsigned char* entry = data + 4 + i * kIndexEntrySize;
			const std::string name = ReadName(entry, kNameSize);
			const size_t offset = ReadU32(entry + kNameSize);
			if (offset >= size - out.codeOffset || !stateStarts.count(out.codeOffset + offset))
			{
				error = "the index entry " + name + " does not point at a state";
				return false;
			}
		}
		return true;
	}

	bool InsertCommand(const Bytes& data, const Script& script, const OpcodeSizes& sizes, size_t at,
		const Bytes& command, Bytes& out, std::string& error)
	{
		if (command.size() < 4 || sizes.SizeOf(ReadU32(command.data())) != command.size())
		{
			error = "not a whole command";
			return false;
		}
		bool fits = false;
		for (const Block& block : script.blocks)
			if (at > block.offset && at < block.offset + block.size)
				for (size_t in = block.offset; in <= at && !fits; in += sizes.SizeOf(ReadU32(&data[in])))
					fits = in == at;
		if (!fits)
		{
			error = "no command starts there";
			return false;
		}
		out = data;
		const size_t count = ReadU32(data.data());
		for (size_t i = 0; i < count; ++i)
		{
			const size_t where = 4 + i * kIndexEntrySize + kNameSize;
			const uint32_t offset = ReadU32(&data[where]);
			// Only blocks that start past it: it goes inside one.
			if (script.codeOffset + offset > at)
			{
				const uint32_t moved = offset + (uint32_t)command.size();
				memcpy(&out[where], &moved, sizeof(moved));
			}
		}
		out.insert(out.begin() + at, command.begin(), command.end());
		Script check;
		return ParseScript(out.data(), out.size(), sizes, check, error);
	}

	Difference Compare(const unsigned char* before, const Script& beforeScript,
		const unsigned char* after, const Script& afterScript)
	{
		Difference result;
		// Shipped scripts have a few states twice under one name: "Name", "Name #2".
		std::map<std::string, int> seen;
		const auto label = [&seen](const Block& b)
		{
			const std::string name = b.subroutine ? "sub:" + b.name : b.name;
			const int n = ++seen[name];
			return n == 1 ? name : name + " #" + std::to_string(n);
		};
		std::map<std::string, const Block*> old;
		for (const Block& block : beforeScript.blocks)
			old[label(block)] = &block;
		seen.clear();
		for (const Block& block : afterScript.blocks)
		{
			const std::string name = label(block);
			const auto found = old.find(name);
			if (found == old.end())
			{
				result.added.push_back(name);
				continue;
			}
			if (found->second->size != block.size ||
				memcmp(before + found->second->offset, after + block.offset, block.size) != 0)
				result.changed.push_back(name);
			old.erase(found);
		}
		for (const auto& item : old)
			result.removed.push_back(item.first);
		return result;
	}
}
