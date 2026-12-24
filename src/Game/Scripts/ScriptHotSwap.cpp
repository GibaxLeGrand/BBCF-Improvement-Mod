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

#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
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
		constexpr int kScriptSlots[2] = { 0x45, 0x51 };  // the script archives of index 0 and 1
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

		// One of the two loaded scripts (not a side: a mirror match uses only the first).
		struct Loaded
		{
			char* file[2] = {};      // the game's own: character, objects
			size_t size[2] = {};
			char* ours[2] = {};      // what runs now, null = the game's own
			std::string label;
		};

		struct Pending
		{
			bool set = false, restore = false;
			Scripts scripts;
			std::string label;
		};

		struct Held { std::unique_ptr<char[]> memory; size_t size; };

		std::mutex g_lock;
		Loaded g_loaded[2];
		Pending g_pending[2];
		Status g_status[2];
		unsigned g_jobs[2] = {};   // the newest request per side; an older worker's answer is dropped
		// The version a side runs, to run it again when its files change. Main thread only.
		struct Follow { std::string tag, id; std::shared_ptr<const ScriptLibrary::Prepared> prepared; };
		Follow g_follow[2];
		std::vector<Held> g_held;
		std::vector<Held> g_leaving;
		DWORD g_leavingSince = 0;
		bool g_leftMatch = false;   // since the last frame of a match
		std::atomic<unsigned> g_generation{ 0 };

		char* Scene() { return GetBbcfBaseAdress() + kSceneRva; }

		Block* BlockOf(int index, bool objects)
		{
			return reinterpret_cast<Block*>(Scene() + kFirstBlock + index * kBlockStride + (objects ? kObjectsBlock : 0));
		}

		int IndexOf(int owner)
		{
			return *reinterpret_cast<int*>(Scene() + kOwnerIndex + owner * 4);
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
			const Slot& slot = reinterpret_cast<const Slot*>(GetBbcfBaseAdress() + kFileSlotsRva)[kScriptSlots[index]];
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

		// Forgets the battle once the match is left, and its scripts once the game has let go of
		// them. Needs g_lock.
		void DropFinished()
		{
			const bool inMatch = g_gameVals.pGameState && *g_gameVals.pGameState == GameState_InMatch;
			const bool left = !inMatch && !g_leftMatch;
			const bool back = inMatch && g_leftMatch;
			g_leftMatch = !inMatch;
			bool gone = false;
			for (int index = 0; index < 2; ++index)
			{
				Loaded& loaded = g_loaded[index];
				if (!loaded.file[0])
					continue;
				bool same = true;
				for (int i = 0; i < 2; ++i)
					same = same && BlockOf(index, i != 0)->file == (loaded.ours[i] ? loaded.ours[i] : loaded.file[i]);
				// A mirror match builds the first script only: the second block keeps the last
				// battle's, and nobody runs it.
				const bool unused = back && IndexOf(0) != index && IndexOf(1) != index;
				// Out of the match, ours stay until the game has let go of them.
				if (same && !unused && (inMatch || loaded.ours[0] || loaded.ours[1]))
					continue;
				loaded = Loaded();
				gone = true;
			}
			if (gone || left)
			{
				// What was asked for in that battle ends with it.
				for (int owner = 0; owner < 2; ++owner)
				{
					g_status[owner] = Status();
					g_pending[owner] = Pending();
					g_follow[owner] = Follow();
					++g_jobs[owner];
				}
				++g_generation;
			}
			bool inUse = false;
			for (const Loaded& loaded : g_loaded)
				inUse = inUse || loaded.ours[0] || loaded.ours[1];
			const DWORD now = GetTickCount();
			// A savestate of this battle may still point into a script that was swapped out, so
			// nothing goes before the battle does; and then a little later, for whatever still
			// holds parsed states to see the new generation.
			if ((gone || !inMatch) && !inUse && !g_held.empty())
			{
				for (Held& held : g_held)
					g_leaving.push_back(std::move(held));
				g_held.clear();
				g_leavingSince = now;
			}
			if (!g_leaving.empty() && now - g_leavingSince > kFreeAfterMs)
				g_leaving.clear();
		}

		// False when nothing was ever swapped or asked for: no game memory is read then.
		bool InUse()
		{
			return g_loaded[0].file[0] || g_loaded[1].file[0] || g_pending[0].set || g_pending[1].set ||
				!g_held.empty() || !g_leaving.empty();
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

		// Needs g_lock.
		bool Apply(int index, const Pending& pending, std::string& error)
		{
			if (!FindLoaded(index, error))
				return false;
			Loaded& loaded = g_loaded[index];
			char* next[2] = {};
			size_t size[2] = { loaded.size[0], loaded.size[1] };
			if (!pending.restore)
			{
				const SharedBytes scripts[2] = { pending.scripts.main, pending.scripts.objects };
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
			}
			for (int i = 0; i < 2; ++i)
			{
				Block* block = BlockOf(index, i != 0);
				char* file = next[i] ? next[i] : loaded.file[i];
				if (block->file == file)
					continue;
				if (!CallBuild(block, file, (int)size[i]) || !Consistent(block) || block->file != file)
				{
					error = "the game could not take the script: go back to character select";
					LOG(0, "[Scripts] building the tables failed (index %d, %s)\n", index, i ? "objects" : "character");
					// Both back to the game's own: a character on one version and its objects on
					// another is worse than no swap.
					for (int k = 0; k < 2; ++k)
					{
						CallBuild(BlockOf(index, k != 0), loaded.file[k], (int)loaded.size[k]);
						loaded.ours[k] = nullptr;
					}
					loaded.label.clear();
					++g_generation;
					return false;
				}
				loaded.ours[i] = next[i];
			}
			loaded.label = pending.restore ? std::string() : pending.label;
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

		// Worker thread: checks, then hands the scripts to the next pre-tick.
		void Finish(int owner, unsigned job, const Scripts& loaded, const Scripts& scripts, const std::string& label, std::string error)
		{
			if (error.empty() && scripts.main)
				Check(*loaded.main, *scripts.main, "character", error);
			if (error.empty() && scripts.objects)
				Check(*loaded.objects, *scripts.objects, "objects", error);
			std::lock_guard<std::mutex> guard(g_lock);
			if (g_jobs[owner] != job)
				return;
			if (!error.empty())
			{
				g_status[owner].state = State_Failed;
				g_status[owner].error = error;
				LOG(1, "[Scripts] swap refused for P%d: %s\n", owner + 1, error.c_str());
				return;
			}
			g_pending[owner].set = true;
			g_pending[owner].restore = false;
			g_pending[owner].scripts = scripts;
			g_pending[owner].label = label;
		}

		bool Start(int owner, Scripts& loaded, unsigned& job)
		{
			std::string error;
			const bool ok = Available(&error) && CopyLoaded(owner, loaded, error);
			std::lock_guard<std::mutex> guard(g_lock);
			job = ++g_jobs[owner];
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
		if (index < 0 || index > 1)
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

	void Request(int owner, const Scripts& scripts, const std::string& label)
	{
		g_follow[owner] = Follow();
		Scripts loaded;
		unsigned job;
		if (Start(owner, loaded, job))
			std::thread([=] { Finish(owner, job, loaded, scripts, label, std::string()); }).detach();
	}

	void RequestVersion(int owner, const std::string& tag, const std::string& versionId)
	{
		Scripts loaded;
		unsigned job;
		if (!Start(owner, loaded, job))
			return;
		const auto prepared = ScriptLibrary::Get(versionId);
		g_follow[owner].tag = tag;
		g_follow[owner].id = versionId;
		g_follow[owner].prepared = prepared;
		if (!prepared)
			return;   // Update() comes back once it is ready
		const auto file = prepared->files.find(tag + "_scr");
		if (file == prepared->files.end())
		{
			std::lock_guard<std::mutex> guard(g_lock);
			g_status[owner].state = State_Failed;
			g_status[owner].error = "this version has no usable script for this character";
			for (const std::string& line : prepared->errors)
				if (line.compare(0, tag.size() + 4, tag + "_scr") == 0)
					g_status[owner].error = line;
			return;
		}
		const std::wstring path = file->second;
		std::thread([=]
		{
			std::string error;
			Bytes raw, archive;
			std::vector<ScriptFormat::PacEntry> entries;
			Scripts scripts;
			if (!ScriptLibrary::ReadWholeFile(path, raw))
				error = "the prepared file is gone";
			else if (ScriptFormat::UnpackArchive(raw, archive, error) && ScriptFormat::ReadEntries(archive, entries, error))
			{
				for (const auto& entry : entries)
				{
					const auto begin = archive.begin() + entry.offset;
					if (entry.name == "scr_" + tag + ".bin")
						scripts.main = std::make_shared<Bytes>(begin, begin + entry.size);
					else if (entry.name == "scr_" + tag + "ea.bin")
						scripts.objects = std::make_shared<Bytes>(begin, begin + entry.size);
				}
				if (!scripts.main || !scripts.objects)
					error = "its archive is incomplete";
			}
			Finish(owner, job, loaded, scripts, versionId, error);
		}).detach();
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
		for (int owner = 0; owner < 2; ++owner)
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
		for (int owner = 0; owner < 2; ++owner)
		{
			if (!g_pending[owner].set)
				continue;
			std::string error;
			const bool ready = BattleReady(&error);
			const Pending pending = g_pending[owner];
			g_pending[owner] = Pending();
			const int index = IndexOf(owner);
			const bool ok = ready && index >= 0 && index <= 1 && Apply(index, pending, error);
			for (int side = 0; side < 2; ++side)
			{
				if (side != owner && IndexOf(side) != index)
					continue;
				g_status[side].state = !ok ? State_Failed : pending.restore ? State_Idle : State_Swapped;
				g_status[side].error = ok ? std::string() : error;
				if (index >= 0 && index <= 1)
					g_status[side].label = g_loaded[index].label;   // also after a failure
			}
			if (!ok)
				continue;
			++g_generation;
			if (!pending.restore)
				ScriptPreload::NoteSwapped();
			LOG(1, "[Scripts] P%d: %s\n", owner + 1, pending.restore ? "back to the loaded script" : pending.label.c_str());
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
