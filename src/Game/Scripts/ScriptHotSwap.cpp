#include "ScriptHotSwap.h"

#include "ScriptLibrary.h"
#include "ScriptPreload.h"

#include "Core/interfaces.h"
#include "Core/logger.h"
#include "Core/utils.h"
#include "Game/gamestates.h"
#include "Game/ReplayAi/BotFarm.h"
#include "Game/SnapshotApparatus/SnapshotApparatus.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ScriptHotSwap
{
	using ScriptFormat::Bytes;

	namespace
	{
		constexpr uintptr_t kSceneRva = 0xDB6AE0;
		constexpr uintptr_t kOwnerIndex = 0x3C;
		constexpr uintptr_t kFirstBlock = 0x48;
		constexpr uintptr_t kBlockStride = 0x30;
		constexpr uintptr_t kObjectsBlock = 0x18;
		constexpr uintptr_t kBuildRva = 0x1821F0;
		constexpr uintptr_t kFileSlotsRva = 0x88E4C8;    // { data, size } per slot (0x0047CA50)
		constexpr int kIndexes = 3;                      // the characters' and the common one
		constexpr int kScriptSlots[kIndexes] = { 0x45, 0x51, 0x60 };
		constexpr int kBoxSlots[kIndexes] = { 0x47, 0x53, 0x62 };
		constexpr size_t kMaxHeld = 96u * 1024 * 1024;   // the game has 2 GB for everything
		constexpr size_t kTail = 0x400;                  // zeroes after a script, as in an archive
		constexpr DWORD kFreeAfterMs = 10000;

		struct Block
		{
			char* file;
			char* commands;
			int count;
			char* index;
			void* states;
			void* subroutines;
		};
		static_assert(sizeof(Block) == 0x18, "the game's layout");

		typedef void(__thiscall* Build_t)(Block* block, const void* file, int size);

		struct Slot { char* data; uint32_t size; };

		// One of the loaded scripts (not a side: a mirror match uses only the first).
		struct Loaded
		{
			char* file[2] = {};      // the game's own: character, objects
			size_t size[2] = {};
			char* ours[2] = {};      // what runs now, null = the game's own
			std::string label;
		};

		// A box archive whose directory was changed.
		struct LoadedBoxes
		{
			char* data = nullptr;    // the game's own; null = nothing changed
			uint32_t size = 0;
			Bytes directory, ours;   // its first bytes, before and after
		};

		struct Swap
		{
			Scripts scripts;
			SharedBoxFiles boxes;       // null = the ones the battle loaded
			SystemRules::Values rules;
			bool withScripts = false, withBoxes = false, withRules = false;   // what this one is about
			std::string label;
		};

		struct Pending
		{
			bool set = false, restore = false;   // restore: everything as loaded first
			Swap swap;
		};

		// A box file of ours in g_held.
		struct KeptBoxes { const char* data; size_t size; };

		struct Held { std::unique_ptr<char[]> memory; size_t size; };

		std::mutex g_lock;
		Loaded g_loaded[kIndexes];
		LoadedBoxes g_boxes[kIndexes];
		std::map<std::string, KeptBoxes> g_keptBoxes[kIndexes];
		Pending g_pending[kOwners];
		Status g_status[kOwners];
		unsigned g_jobs[kOwners] = {};   // the newest request per side; an older worker's answer is dropped
		// The version a side runs, to run it again when its files change. Main thread only.
		struct Follow { std::string tag, id; std::shared_ptr<const ScriptLibrary::Prepared> prepared; };
		Follow g_follow[kOwners];
		std::vector<Held> g_held;
		std::vector<Held> g_leaving;
		DWORD g_leavingSince = 0;
		bool g_leftMatch = false;   // since the last frame of a match
		std::atomic<unsigned> g_generation{ 0 };

		const char* OwnerName(int owner) { return owner == kCommon ? "system" : owner ? "P2" : "P1"; }

		char* Scene() { return GetBbcfBaseAdress() + kSceneRva; }

		Block* BlockOf(int index, bool objects)
		{
			return reinterpret_cast<Block*>(Scene() + kFirstBlock + index * kBlockStride + (objects ? kObjectsBlock : 0));
		}

		int IndexOf(int owner)
		{
			return *reinterpret_cast<int*>(Scene() + kOwnerIndex + owner * 4);
		}

		const Slot& SlotOf(int slot)
		{
			return reinterpret_cast<const Slot*>(GetBbcfBaseAdress() + kFileSlotsRva)[slot];
		}

		bool BuilderLooksRight()
		{
			static const unsigned char kStart[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28, 0x53, 0x8B, 0xD9, 0x8B, 0x4D, 0x08 };
			static const bool ok = memcmp(GetBbcfBaseAdress() + kBuildRva, kStart, sizeof(kStart)) == 0;
			return ok;
		}

		// The block describes the file it points at, as the builder leaves it.
		bool Consistent(const Block* block)
		{
			if (!block->file || !block->states || !block->subroutines || block->count <= 0 || block->count > 20000)
				return false;
			return block->index == block->file + 4 &&
				block->commands == block->index + block->count * ScriptFormat::kIndexEntrySize &&
				*reinterpret_cast<const int*>(block->file) == block->count;
		}

		// No C++ objects in here: __try.
		bool CallBuild(Block* block, const char* file, int size)
		{
			__try
			{
				reinterpret_cast<Build_t>(GetBbcfBaseAdress() + kBuildRva)(block, file, size);
				return true;
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				return false;
			}
		}

		bool BattleReady(std::string* why)
		{
			const char* reason = nullptr;
			if (!g_gameVals.pGameMode || *g_gameVals.pGameMode != GameMode_Training ||
				!g_gameVals.pGameState || *g_gameVals.pGameState != GameState_InMatch)
				reason = "training mode only";
			else if (BotFarm::IsWorker() || SnapshotApparatus::GetNetSessionKind() != -1)
				reason = "not while an online search or lobby is open";
			else if (!BuilderLooksRight() || !ScriptLibrary::Sizes().IsLoaded())
				reason = "not available on this version of the game";
			else if (g_interfaces.player1.IsCharDataNullPtr() || g_interfaces.player2.IsCharDataNullPtr())
				reason = "the characters are not loaded yet";
			if (reason && why)
				*why = reason;
			return reason == nullptr;
		}

		// The two scripts of `index` in the game's archive, checked against the blocks. Needs g_lock.
		bool FindLoaded(int index, std::string& error)
		{
			// Checked against the archive every time: the next battle can load another character at
			// the same address.
			Loaded& loaded = g_loaded[index];
			Block* blocks[2] = { BlockOf(index, false), BlockOf(index, true) };
			if (!Consistent(blocks[0]) || !Consistent(blocks[1]))
			{
				error = "the game's script tables are not laid out as expected";
				return false;
			}
			const Slot& slot = SlotOf(kScriptSlots[index]);
			if (!slot.data || slot.size < 0x60 || slot.size > 64u * 1024 * 1024)
			{
				error = "the script archive is not loaded";
				return false;
			}
			const Bytes archive(slot.data, slot.data + slot.size);
			std::vector<ScriptFormat::PacEntry> entries;
			if (!ScriptFormat::ReadEntries(archive, entries, error))
				return false;
			Loaded found;
			for (const auto& entry : entries)
				for (int i = 0; i < 2; ++i)
				{
					char* const own = loaded.ours[i] ? loaded.file[i] : blocks[i]->file;
					if (slot.data + entry.offset != own)
						continue;
					found.file[i] = own;
					found.size[i] = entry.size;
				}
			if (!found.file[0] || !found.file[1])
			{
				error = "the running scripts are not the archive's";
				return false;
			}
			for (int i = 0; i < 2; ++i)
			{
				loaded.file[i] = found.file[i];
				loaded.size[i] = found.size[i];
			}
			return true;
		}

		// No C++ objects in here: __try.
		bool SameBytes(const char* memory, const unsigned char* expected, size_t size)
		{
			__try { return memcmp(memory, expected, size) == 0; }
			__except (EXCEPTION_EXECUTE_HANDLER) { return false; }
		}

		// The game still has the archive we changed. It clears the slot when it frees one, and
		// another archive at the same address has another directory.
		bool BoxesChanged(int index)
		{
			const LoadedBoxes& boxes = g_boxes[index];
			const Slot& slot = SlotOf(kBoxSlots[index]);
			return boxes.data && slot.data == boxes.data && slot.size == boxes.size &&
				SameBytes(boxes.data, boxes.ours.data(), boxes.ours.size());
		}

		void RestoreBoxes(int index)
		{
			if (BoxesChanged(index))
				memcpy(g_boxes[index].data, g_boxes[index].directory.data(), g_boxes[index].directory.size());
			g_boxes[index] = LoadedBoxes();
		}

		// Forgets the battle once the match is left, and its scripts once the game has let go of
		// them. Needs g_lock.
		void DropFinished()
		{
			const bool inMatch = g_gameVals.pGameState && *g_gameVals.pGameState == GameState_InMatch;
			const bool left = !inMatch && !g_leftMatch;
			const bool back = inMatch && g_leftMatch;
			g_leftMatch = !inMatch;
			bool gone = false;
			for (int index = 0; index < kIndexes; ++index)
			{
				// A new battle may get the box archive of the last one, without a new load.
				if (back)
					RestoreBoxes(index);
				Loaded& loaded = g_loaded[index];
				if (!loaded.file[0])
					continue;
				bool same = true;
				for (int i = 0; i < 2; ++i)
					same = same && BlockOf(index, i != 0)->file == (loaded.ours[i] ? loaded.ours[i] : loaded.file[i]);
				// A mirror match builds the first script only: the second block keeps the last
				// battle's, and nobody runs it.
				const bool unused = back && IndexOf(0) != index && IndexOf(1) != index && IndexOf(kCommon) != index;
				// Out of the match, ours stay until the game has let go of them.
				if (same && !unused && (inMatch || loaded.ours[0] || loaded.ours[1] || BoxesChanged(index)))
					continue;
				RestoreBoxes(index);
				loaded = Loaded();
				gone = true;
			}
			if (gone || left)
			{
				// What was asked for in that battle ends with it.
				g_loaded[kCommon].label.clear();
				for (int owner = 0; owner < kOwners; ++owner)
				{
					g_status[owner] = Status();
					g_pending[owner] = Pending();
					g_follow[owner] = Follow();
					++g_jobs[owner];
				}
				++g_generation;
			}
			bool inUse = false;
			for (int index = 0; index < kIndexes; ++index)
				inUse = inUse || g_loaded[index].ours[0] || g_loaded[index].ours[1] || BoxesChanged(index);
			const DWORD now = GetTickCount();
			// A savestate of this battle may still point into a script that was swapped out, so
			// nothing goes before the battle does; and then a little later, for whatever still
			// holds parsed states to see the new generation.
			if ((gone || !inMatch) && !inUse && !g_held.empty())
			{
				for (Held& held : g_held)
					g_leaving.push_back(std::move(held));
				g_held.clear();
				for (auto& kept : g_keptBoxes)
					kept.clear();
				g_leavingSince = now;
			}
			if (!g_leaving.empty() && now - g_leavingSince > kFreeAfterMs)
				g_leaving.clear();
		}

		// False when nothing was ever swapped or asked for: no game memory is read then.
		bool InUse()
		{
			for (const Loaded& loaded : g_loaded)
				if (loaded.file[0])
					return true;
			for (int owner = 0; owner < kOwners; ++owner)
				if (g_pending[owner].set || g_status[owner].state != State_Idle)
					return true;
			return !g_held.empty() || !g_leaving.empty();
		}

		char* Keep(const Bytes& script)
		{
			size_t total = script.size() + kTail;
			for (const Held& held : g_held)
				total += held.size;
			for (const Held& held : g_leaving)
				total += held.size;
			if (total > kMaxHeld)
				return nullptr;
			Held held;
			held.size = script.size() + kTail;
			held.memory.reset(new (std::nothrow) char[held.size]());
			if (!held.memory)
				return nullptr;
			memcpy(held.memory.get(), script.data(), script.size());
			g_held.push_back(std::move(held));
			return g_held.back().memory.get();
		}

		// The box archive the game loaded, with its directory as it was. Needs g_lock.
		bool ReadLoadedBoxes(int index, Bytes& own, std::vector<ScriptFormat::PacEntry>& entries, std::string& error)
		{
			const Slot& slot = SlotOf(kBoxSlots[index]);
			if (!slot.data || slot.size < 0x60 || slot.size > 64u * 1024 * 1024)
			{
				error = "the box archive is not loaded";
				return false;
			}
			own.assign(slot.data, slot.data + slot.size);
			if (BoxesChanged(index))
				std::copy(g_boxes[index].directory.begin(), g_boxes[index].directory.end(), own.begin());
			return ScriptFormat::ReadEntries(own, entries, error);
		}

		// Points the loaded archive at `wanted`'s files, those that differ. Needs g_lock.
		bool ApplyBoxes(int index, const SharedBoxFiles& wanted, std::string& error)
		{
			RestoreBoxes(index);
			if (!wanted)
				return true;
			Bytes own;
			std::vector<ScriptFormat::PacEntry> entries;
			if (!ReadLoadedBoxes(index, own, entries, error))
				return false;

			// A file that was swapped in before in this battle is still there: only new ones are
			// copied, or each edit would keep the whole version again.
			std::map<std::string, KeptBoxes>& kept = g_keptBoxes[index];
			struct Move { const ScriptFormat::PacEntry* entry; const Bytes* file; size_t at; bool copy; };
			std::vector<Move> moves;
			Bytes files;
			size_t dataStart = own.size();
			for (const auto& entry : entries)
			{
				dataStart = (std::min)(dataStart, entry.offset);
				const auto found = wanted->find(entry.name);
				if (found == wanted->end())
					continue;
				const Bytes& file = found->second;
				if (file.size() == entry.size && std::equal(file.begin(), file.end(), own.begin() + entry.offset))
					continue;
				if (!ScriptFormat::CheckBoxes(file.data(), file.size(), error))
				{
					error = entry.name + ": " + error;
					return false;
				}
				const auto old = kept.find(entry.name);
				const bool copy = old == kept.end() || old->second.size != file.size() || memcmp(old->second.data, file.data(), file.size()) != 0;
				moves.push_back({ &entry, &file, files.size(), copy });
				if (!copy)
					continue;
				files.insert(files.end(), file.begin(), file.end());
				files.resize((files.size() + 15) & ~(size_t)15);
			}
			if (moves.empty())
				return true;
			const char* memory = files.empty() ? nullptr : Keep(files);
			if (!files.empty() && !memory)
			{
				error = "too many swaps in this battle: go back to character select";
				return false;
			}
			uint32_t header;   // where the offsets count from
			memcpy(&header, &own[4], sizeof(header));
			LoadedBoxes boxes;
			boxes.data = SlotOf(kBoxSlots[index]).data;
			boxes.size = SlotOf(kBoxSlots[index]).size;
			boxes.directory.assign(own.begin(), own.begin() + (std::min)(dataStart, (size_t)header));
			boxes.ours = boxes.directory;
			for (const Move& move : moves)
			{
				KeptBoxes& file = kept[move.entry->name];
				if (move.copy)
					file = { memory + move.at, move.file->size() };
				const uint32_t record[2] = {
					(uint32_t)(reinterpret_cast<uintptr_t>(file.data) - reinterpret_cast<uintptr_t>(boxes.data) - header),
					(uint32_t)file.size };
				memcpy(&boxes.ours[move.entry->record], record, sizeof(record));
			}
			memcpy(boxes.data, boxes.ours.data(), boxes.ours.size());
			g_boxes[index] = std::move(boxes);
			return true;
		}

		// Everything of `index` as the battle loaded it. Needs g_lock and a FindLoaded.
		void RestoreAll(int index)
		{
			Loaded& loaded = g_loaded[index];
			for (int i = 0; i < 2; ++i)
			{
				if (BlockOf(index, i != 0)->file != loaded.file[i])
					CallBuild(BlockOf(index, i != 0), loaded.file[i], (int)loaded.size[i]);
				loaded.ours[i] = nullptr;
			}
			loaded.label.clear();
			RestoreBoxes(index);
			std::string ignored;
			if (index == kCommon)
				SystemRules::Apply(SystemRules::OfBattle(), ignored);
			++g_generation;
		}

		// Needs g_lock.
		bool ApplyScripts(int index, const Scripts& wanted, std::string& error)
		{
			Loaded& loaded = g_loaded[index];
			char* next[2] = {};
			size_t size[2] = { loaded.size[0], loaded.size[1] };
			const SharedBytes scripts[2] = { wanted.main, wanted.objects };
			for (int i = 0; i < 2; ++i)
			{
				if (!scripts[i])
					continue;
				next[i] = Keep(*scripts[i]);
				if (!next[i])
				{
					error = "too many swaps in this battle: go back to character select";
					return false;
				}
				size[i] = scripts[i]->size();
			}
			for (int i = 0; i < 2; ++i)
			{
				Block* block = BlockOf(index, i != 0);
				char* file = next[i] ? next[i] : loaded.file[i];
				if (block->file != file &&
					(!CallBuild(block, file, (int)size[i]) || !Consistent(block) || block->file != file))
				{
					error = "the game could not take the script: go back to character select";
					LOG(0, "[Scripts] building the tables failed (index %d, %s)\n", index, i ? "objects" : "character");
					return false;
				}
				loaded.ours[i] = next[i];
			}
			return true;
		}

		// Adds to what waits for the next tick: parts it is not about stay. Needs g_lock.
		void Merge(int owner, const Swap& swap)
		{
			Pending& pending = g_pending[owner];
			pending.set = true;
			if (swap.withScripts)
			{
				pending.swap.withScripts = true;
				pending.swap.scripts = swap.scripts;
			}
			if (swap.withBoxes)
			{
				pending.swap.withBoxes = true;
				pending.swap.boxes = swap.boxes;
			}
			if (swap.withRules)
			{
				pending.swap.withRules = true;
				pending.swap.rules = swap.rules;
			}
			pending.swap.label = swap.label;
			g_status[owner].state = State_Working;
			g_status[owner].error.clear();
		}

		// Needs g_lock.
		bool Apply(int index, const Pending& pending, std::string& error)
		{
			const Swap& swap = pending.swap;
			Loaded& loaded = g_loaded[index];
			// The rules are in the game's code, whatever became of the common script.
			const bool rulesOnly = index == kCommon && !loaded.file[0] && !swap.withScripts && !swap.withBoxes;
			if (!rulesOnly && !FindLoaded(index, error))
				return false;
			if (pending.restore)
			{
				if (!rulesOnly)
					RestoreAll(index);
				loaded.label.clear();
				if (index == kCommon && !SystemRules::Apply(SystemRules::OfBattle(), error))
					return false;
			}
			// All of it or none: a script on one version and its boxes or objects on another is
			// worse than no swap.
			if ((swap.withScripts && !ApplyScripts(index, swap.scripts, error)) ||
				(swap.withBoxes && !ApplyBoxes(index, swap.boxes, error)) ||
				(swap.withRules && !SystemRules::Apply(swap.rules, error)))
			{
				if (!rulesOnly)
					RestoreAll(index);
				return false;
			}
			if (swap.withScripts || swap.withBoxes || swap.withRules)
				loaded.label = swap.label;
			// One part went back to the loaded one, another did not.
			if (loaded.label.empty() && (loaded.ours[0] || loaded.ours[1] || BoxesChanged(index)))
				loaded.label = "live edit";
			return true;
		}

		bool Check(const Bytes& loaded, const Bytes& script, const char* what, std::string& error)
		{
			ScriptFormat::Script before, after;
			if (!ScriptFormat::ParseScript(loaded.data(), loaded.size(), ScriptLibrary::Sizes(), before, error) ||
				!ScriptFormat::ParseScript(script.data(), script.size(), ScriptLibrary::Sizes(), after, error))
			{
				error = std::string(what) + ": " + error;
				return false;
			}
			const auto difference = ScriptFormat::Compare(loaded.data(), before, script.data(), after);
			if (!difference.removed.empty())
			{
				error = std::string(what) + ": " + difference.removed[0] + " is missing";
				return false;
			}
			if (before.blocks.empty() || after.blocks.empty() || before.blocks[0].name != after.blocks[0].name)
			{
				error = std::string(what) + ": it must start with the same block";
				return false;
			}
			return true;
		}

		// Worker thread: checks, then hands the swap to the next pre-tick.
		void Finish(int owner, unsigned job, const Scripts& loaded, const Swap& swap, std::string error)
		{
			if (error.empty() && swap.scripts.main)
				Check(*loaded.main, *swap.scripts.main, "character", error);
			if (error.empty() && swap.scripts.objects)
				Check(*loaded.objects, *swap.scripts.objects, "objects", error);
			std::lock_guard<std::mutex> guard(g_lock);
			if (g_jobs[owner] != job)
				return;
			if (!error.empty())
			{
				g_status[owner].state = State_Failed;
				g_status[owner].error = error;
				LOG(1, "[Scripts] swap refused for %s: %s\n", OwnerName(owner), error.c_str());
				return;
			}
			Merge(owner, swap);
		}

		bool ReadPrepared(const std::wstring& path, Bytes& archive, std::string& error)
		{
			Bytes raw;
			if (ScriptLibrary::ReadWholeFile(path, raw))
				return ScriptFormat::UnpackArchive(raw, archive, error);
			error = "the prepared file is gone";
			return false;
		}

		// `replace`: what waits for the next tick no longer counts.
		bool Start(int owner, Scripts& loaded, unsigned& job, bool replace)
		{
			std::string error;
			const bool ok = Available(&error) && CopyLoaded(owner, loaded, error);
			std::lock_guard<std::mutex> guard(g_lock);
			job = ++g_jobs[owner];
			if (replace)
				g_pending[owner] = Pending();
			g_status[owner].state = ok ? State_Working : State_Failed;
			g_status[owner].error = error;
			return ok;
		}
	}

	bool Available(std::string* why) { return BattleReady(why); }

	bool SharesScript() { return IndexOf(0) == IndexOf(1); }

	bool CopyLoaded(int owner, Scripts& out, std::string& error)
	{
		if (!BattleReady(&error))
			return false;
		std::lock_guard<std::mutex> guard(g_lock);
		DropFinished();
		const int index = IndexOf(owner);
		if (index < 0 || index >= kIndexes)
		{
			error = "this character's script is not a player's";
			return false;
		}
		if (!FindLoaded(index, error))
			return false;
		const Loaded& loaded = g_loaded[index];
		out.main = std::make_shared<Bytes>(loaded.file[0], loaded.file[0] + loaded.size[0]);
		out.objects = std::make_shared<Bytes>(loaded.file[1], loaded.file[1] + loaded.size[1]);
		return true;
	}

	bool CopyBoxes(int owner, BoxFiles& out, std::string& error)
	{
		if (!BattleReady(&error))
			return false;
		std::lock_guard<std::mutex> guard(g_lock);
		DropFinished();
		error.clear();
		const int index = IndexOf(owner);
		Bytes own;
		std::vector<ScriptFormat::PacEntry> entries;
		if (index < 0 || index >= kIndexes)
			error = "this character's script is not a player's";
		if (!error.empty() || !ReadLoadedBoxes(index, own, entries, error))
			return false;
		const bool changed = BoxesChanged(index);
		uint32_t header;
		memcpy(&header, &own[4], sizeof(header));
		out.clear();
		for (const auto& entry : entries)
		{
			const unsigned char* file = own.data() + entry.offset;
			size_t size = entry.size;
			const Bytes& ours = g_boxes[index].ours;
			if (changed && memcmp(&ours[entry.record], &own[entry.record], 8) != 0)
			{
				uint32_t record[2];
				memcpy(record, &ours[entry.record], sizeof(record));
				file = reinterpret_cast<const unsigned char*>((uintptr_t)(uint32_t)(reinterpret_cast<uintptr_t>(g_boxes[index].data) + header + record[0]));
				size = record[1];
			}
			out.emplace(entry.name, Bytes(file, file + size));
		}
		return true;
	}

	void Request(int owner, const Scripts& scripts, const std::string& label)
	{
		g_follow[owner] = Follow();
		Scripts loaded;
		unsigned job;
		if (!Start(owner, loaded, job, false))
			return;
		Swap swap;
		swap.scripts = scripts;
		swap.withScripts = true;
		swap.label = label;
		std::thread([=] { Finish(owner, job, loaded, swap, std::string()); }).detach();
	}

	void RequestVersion(int owner, const std::string& tag, const std::string& versionId)
	{
		Scripts loaded;
		unsigned job;
		if (!Start(owner, loaded, job, true))
			return;
		const auto prepared = ScriptLibrary::Get(versionId);
		g_follow[owner].tag = tag;
		g_follow[owner].id = versionId;
		g_follow[owner].prepared = prepared;
		if (!prepared)
			return;   // Update() comes back once it is ready
		const auto scriptFile = prepared->files.find(tag + "_scr");
		const auto boxFile = prepared->files.find(tag + "_col");
		std::string refused;
		for (const std::string& line : prepared->errors)
			if (line.compare(0, tag.size() + 1, tag + "_") == 0 || (owner == kCommon && line.compare(0, 10, "extend.ini") == 0))
				refused = line;
		if (refused.empty() && scriptFile == prepared->files.end() && boxFile == prepared->files.end() &&
			(owner != kCommon || prepared->rules.empty()))
			refused = "this version has nothing for this one";
		if (!refused.empty())
		{
			std::lock_guard<std::mutex> guard(g_lock);
			g_status[owner].state = State_Failed;
			g_status[owner].error = refused;
			return;
		}
		Swap swap;
		swap.label = versionId;
		swap.withScripts = swap.withBoxes = true;
		swap.withRules = owner == kCommon;
		// Like the files, what a version does not have is what the battle loaded.
		swap.rules = prepared->rules.empty() ? SystemRules::OfBattle() : prepared->rules;
		const std::wstring scriptPath = scriptFile != prepared->files.end() ? scriptFile->second : std::wstring();
		const std::wstring boxPath = boxFile != prepared->files.end() ? boxFile->second : std::wstring();
		std::thread([=]() mutable
		{
			std::string error;
			Bytes archive;
			std::vector<ScriptFormat::PacEntry> entries;
			if (!scriptPath.empty() && ReadPrepared(scriptPath, archive, error) && ScriptFormat::ReadEntries(archive, entries, error))
			{
				for (const auto& entry : entries)
				{
					const auto begin = archive.begin() + entry.offset;
					if (entry.name == "scr_" + tag + ".bin")
						swap.scripts.main = std::make_shared<Bytes>(begin, begin + entry.size);
					else if (entry.name == "scr_" + tag + "ea.bin")
						swap.scripts.objects = std::make_shared<Bytes>(begin, begin + entry.size);
				}
				if (!swap.scripts.main || !swap.scripts.objects)
					error = "its archive is incomplete";
			}
			if (error.empty() && !boxPath.empty() && ReadPrepared(boxPath, archive, error) && ScriptFormat::ReadEntries(archive, entries, error))
			{
				const auto boxes = std::make_shared<BoxFiles>();
				for (const auto& entry : entries)
					boxes->emplace(entry.name, Bytes(archive.begin() + entry.offset, archive.begin() + entry.offset + entry.size));
				swap.boxes = boxes;
			}
			Finish(owner, job, loaded, swap, error);
		}).detach();
	}

	void RequestRules(const SystemRules::Values& rules, const std::string& label)
	{
		g_follow[kCommon] = Follow();
		std::lock_guard<std::mutex> guard(g_lock);
		Swap swap;
		swap.withRules = true;
		swap.rules = rules;
		swap.label = label;
		Merge(kCommon, swap);
	}

	void RequestBoxes(int owner, const SharedBoxFiles& boxes, const std::string& label)
	{
		g_follow[owner] = Follow();
		std::lock_guard<std::mutex> guard(g_lock);
		Swap swap;
		swap.withBoxes = true;
		swap.boxes = boxes;
		swap.label = label;
		Merge(owner, swap);
	}

	SystemRules::Values CurrentRules()
	{
		std::lock_guard<std::mutex> guard(g_lock);
		const Pending& pending = g_pending[kCommon];
		return pending.swap.withRules ? pending.swap.rules : pending.restore ? SystemRules::OfBattle() : SystemRules::Running();
	}

	void RequestLoaded(int owner)
	{
		g_follow[owner] = Follow();
		std::lock_guard<std::mutex> guard(g_lock);
		++g_jobs[owner];
		g_pending[owner] = Pending();
		g_pending[owner].set = g_pending[owner].restore = true;
		g_status[owner].state = State_Working;
		g_status[owner].error.clear();
	}

	Status GetStatus(int owner)
	{
		std::lock_guard<std::mutex> guard(g_lock);
		return g_status[owner];
	}

	void Update()
	{
		for (int owner = 0; owner < kOwners; ++owner)
		{
			const Follow follow = g_follow[owner];
			if (follow.id.empty())
				continue;
			const auto prepared = ScriptLibrary::Get(follow.id);
			if (prepared && prepared != follow.prepared)
				RequestVersion(owner, follow.tag, follow.id);
		}
		std::lock_guard<std::mutex> guard(g_lock);
		if (InUse())
			DropFinished();
	}

	void RunPreTick()
	{
		std::lock_guard<std::mutex> guard(g_lock);
		if (!InUse())
			return;
		DropFinished();
		for (int owner = 0; owner < kOwners; ++owner)
		{
			if (!g_pending[owner].set)
				continue;
			std::string error;
			const bool ready = BattleReady(&error);
			const Pending pending = g_pending[owner];
			g_pending[owner] = Pending();
			const int index = IndexOf(owner);
			const bool ok = ready && index >= 0 && index < kIndexes && Apply(index, pending, error);
			for (int side = 0; side < kOwners; ++side)
			{
				if (side != owner && IndexOf(side) != index)
					continue;
				g_status[side].state = !ok ? State_Failed : g_loaded[index].label.empty() ? State_Idle : State_Swapped;
				g_status[side].error = ok ? std::string() : error;
				if (index >= 0 && index < kIndexes)
					g_status[side].label = g_loaded[index].label;   // also after a failure
			}
			if (!ok)
				continue;
			++g_generation;
			const std::string& label = g_loaded[index].label;
			if (!label.empty())
				ScriptPreload::NoteSwapped();
			LOG(1, "[Scripts] %s: %s\n", OwnerName(owner), label.empty() ? "back to what was loaded" : label.c_str());
		}
	}

	char* RunningScript(int playerNum)
	{
		if (playerNum < 1 || playerNum > 2)
			return nullptr;
		std::lock_guard<std::mutex> guard(g_lock);
		// parse_scr's player numbers are the two loaded scripts, not the sides.
		char* ours = g_loaded[playerNum - 1].ours[0];
		return ours && BlockOf(playerNum - 1, false)->file == ours ? ours : nullptr;
	}

	unsigned Generation() { return g_generation; }
}
