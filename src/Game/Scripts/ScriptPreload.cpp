#include "ScriptPreload.h"

#include "ScriptLibrary.h"
#include "ScriptOnline.h"

#include "Core/interfaces.h"
#include "Core/logger.h"
#include "Core/utils.h"
#include "Game/gamestates.h"
#include "Game/ReplayAi/BotFarm.h"
#include "Game/SnapshotApparatus/SnapshotApparatus.h"

#include <map>
#include <mutex>
#include <string>

namespace ScriptPreload
{
	namespace
	{
		constexpr uintptr_t kSizeOpenReturn = 0x5045E;   // the file reader's size query
		constexpr uintptr_t kReadOpenReturn = 0x4FC96;   // FileReaderThread
		constexpr DWORD kSameLoadMs = 3000;

		struct Plan
		{
			int mode = -1;
			bool online = false;
			ScriptAgreement::Digest digest = {};
			std::map<std::string, std::wstring> files;
			SystemRules::Values rules;
		};

		std::mutex g_lock;
		Plan g_plan;
		// What the size query decided per file, held open until the next one.
		struct Decided { std::wstring path; HANDLE hold; };
		std::map<std::string, Decided> g_decided;
		std::map<std::string, bool> g_loaded;   // per file of the last battle: true = a version
		bool g_newLoad = true, g_swapped = false, g_failed = false;
		// The rules are set once per battle, when it starts to load.
		bool g_rulesSet = false, g_rulesChanged = false, g_rulesFailed = false;
		DWORD g_lastQuery = 0;

		bool Loading()
		{
			const int state = g_gameVals.pGameState ? *g_gameVals.pGameState : -1;
			return state == GameState_VersusScreen || state == GameState_InMatch;
		}

		int Mode() { return g_gameVals.pGameMode ? *g_gameVals.pGameMode : -1; }

		// "rg_scr" for ...char_rg_scr.pac, empty for any other file.
		std::string KeyOf(const char* name)
		{
			const size_t length = name ? strlen(name) : 0;
			if (length < 15)
				return std::string();
			const char* file = name + length - 15;
			if (file != name && file[-1] != '/' && file[-1] != '\\')
				return std::string();
			if (_strnicmp(file, "char_", 5) != 0 ||
				(_stricmp(file + 7, "_scr.pac") != 0 && _stricmp(file + 7, "_col.pac") != 0))
				return std::string();
			std::string key(file + 5, 6);
			for (char& c : key)
				c = (char)tolower((unsigned char)c);
			return key;
		}

		HANDLE OpenShared(const std::wstring& path)
		{
			return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		}

		// The file this load gets, or empty. The plan is a frame old at most, so what it rests on
		// is checked again here.
		std::wstring Choose(const std::string& key)
		{
			const auto file = g_plan.files.find(key);
			if (file == g_plan.files.end() || Mode() != g_plan.mode)
				return std::wstring();
			if (!g_plan.online && SnapshotApparatus::GetNetSessionKind() != -1)
				return std::wstring();
			return file->second;
		}
	}

	void Update()
	{
		// Fixed from the versus screen until the match is over.
		std::string error;
		if (Loading())
		{
			std::lock_guard<std::mutex> guard(g_lock);
			if (g_rulesSet)
				return;
			g_rulesSet = true;
			const bool allowed = Mode() == g_plan.mode && (g_plan.online || SnapshotApparatus::GetNetSessionKind() == -1);
			const SystemRules::Values rules = allowed ? g_plan.rules : SystemRules::Values();
			g_rulesFailed = !SystemRules::ApplyForBattle(rules, error) || !allowed;
			g_rulesChanged = !SystemRules::Running().empty();
			if (!error.empty())
				LOG(0, "[Scripts] the rules were not set: %s\n", error.c_str());
			return;
		}
		g_rulesSet = false;
		SystemRules::ApplyForBattle(SystemRules::Values(), error);
		Plan plan;
		plan.mode = Mode();
		if (!BotFarm::IsWorker())
		{
			const ScriptLibrary::Selection& selection = ScriptLibrary::GetSelection();
			if ((plan.mode == GameMode_Training || plan.mode == GameMode_Versus) &&
				SnapshotApparatus::GetNetSessionKind() == -1)
			{
				for (const auto& item : selection.byCharacter)
				{
					const auto prepared = ScriptLibrary::Get(item.second);
					if (!prepared)
						continue;
					if (item.first == ScriptLibrary::kCommonTag)
						plan.rules = prepared->rules;
					for (const char* kind : { "_scr", "_col" })
					{
						const auto file = prepared->files.find(item.first + kind);
						if (file != prepared->files.end())
							plan.files.insert(*file);
					}
				}
			}
			else if (plan.mode == GameMode_Online)
			{
				if (const auto prepared = ScriptOnline::AgreedVersion())
				{
					plan.online = true;
					plan.digest = prepared->digest;
					plan.files = prepared->files;
					plan.rules = prepared->rules;
				}
			}
		}
		std::lock_guard<std::mutex> guard(g_lock);
		g_plan = plan;
		g_newLoad = true;
	}

	bool Open(const char* name, const void* returnAddress, HANDLE& out)
	{
		const std::string key = KeyOf(name);
		if (key.empty())
			return false;
		const uintptr_t from = reinterpret_cast<uintptr_t>(returnAddress) - reinterpret_cast<uintptr_t>(GetBbcfBaseAdress());
		std::lock_guard<std::mutex> guard(g_lock);
		if (from == kSizeOpenReturn)
		{
			const DWORD now = GetTickCount();
			if (g_newLoad && now - g_lastQuery > kSameLoadMs)
			{
				g_loaded.clear();
				g_swapped = g_failed = false;
			}
			g_newLoad = false;
			g_lastQuery = now;

			const auto old = g_decided.find(key);
			if (old != g_decided.end())
			{
				CloseHandle(old->second.hold);
				g_decided.erase(old);
			}
			g_loaded[key] = false;
			const std::wstring path = Choose(key);
			if (path.empty())
				return false;
			const HANDLE hold = OpenShared(path);
			out = hold != INVALID_HANDLE_VALUE ? OpenShared(path) : INVALID_HANDLE_VALUE;
			if (out == INVALID_HANDLE_VALUE)
			{
				// Nothing decided yet, so the game's own file is still a safe answer.
				if (hold != INVALID_HANDLE_VALUE)
					CloseHandle(hold);
				g_failed = true;
				LOG(0, "[Scripts] %s: the prepared file is gone, loading the game's own\n", key.c_str());
				return false;
			}
			g_decided[key] = { path, hold };
			g_loaded[key] = true;
			LOG(1, "[Scripts] loading a version for %s%s\n", key.c_str(), g_plan.online ? " (online, agreed)" : "");
			return true;
		}
		if (from == kReadOpenReturn)
		{
			const auto decided = g_decided.find(key);
			if (decided == g_decided.end())
				return false;
			// The buffer has this file's size: no other file will do, even if this fails.
			out = OpenShared(decided->second.path);
			return true;
		}
		return false;
	}

	bool LastBattleWasModified()
	{
		std::lock_guard<std::mutex> guard(g_lock);
		for (const auto& item : g_loaded)
			if (item.second)
				return true;
		return g_swapped || g_rulesChanged;
	}

	void NoteSwapped()
	{
		std::lock_guard<std::mutex> guard(g_lock);
		g_swapped = true;
	}

	ScriptAgreement::Digest LoadedOnlineDigest()
	{
		std::lock_guard<std::mutex> guard(g_lock);
		return g_plan.online && !g_failed && !g_newLoad && g_rulesSet && !g_rulesFailed ? g_plan.digest : ScriptAgreement::Digest{};
	}

	bool LastBattleUsed(const char* tag)
	{
		if (!tag)
			return false;
		std::lock_guard<std::mutex> guard(g_lock);
		for (const char* kind : { "_scr", "_col" })
		{
			const auto it = g_loaded.find(std::string(tag) + kind);
			if (it != g_loaded.end() && it->second)
				return true;
		}
		return false;
	}
}
