// Runs the library, the preload and the live swap against a stand-in for the game: a block of
// memory with the script tables, file slots and command sizes where BBCF.exe has them, and a table
// builder with the game's calling convention. It shows that this code does what it means to on
// real scripts; not that the game's memory is what this code thinks it is. See README.md.
//   sim_tests <opcode_sizes.txt> <folder with char_XX_scr.pac files> <empty work folder>
#include "Core/interfaces.h"
#include "Core/logger.h"
#include "Core/utils.h"
#include "Game/characters.h"
#include "Game/gamestates.h"
#include "Game/ReplayAi/BotFarm.h"
#include "Game/Scripts/ScriptHotSwap.h"
#include "Game/Scripts/ScriptLibrary.h"
#include "Game/Scripts/ScriptOnline.h"
#include "Game/Scripts/ScriptPreload.h"
#include "Game/Scripts/ScriptTuner.h"
#include "Game/SnapshotApparatus/SnapshotApparatus.h"
#include "Palette/NativePalettes.h"

#include <cstdio>
#include <fstream>
#include <functional>

using namespace ScriptFormat;

static int g_failed = 0, g_run = 0;
#define CHECK(x) do { ++g_run; if (!(x)) { ++g_failed; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

// ---- the stand-in -------------------------------------------------------------------------
static char* g_base;
static std::wstring g_root;
static int g_state = GameState_CharacterSelectionScreen, g_mode = GameMode_Training, g_net = -1;
static bool g_worker = false;
static std::shared_ptr<const ScriptLibrary::Prepared> g_agreed;
static const char* const kTags[] = { "rg", "jn", "no", "rc" };

interfaces_t g_interfaces;
gameVals_t g_gameVals;
char* GetBbcfBaseAdress() { return g_base; }
std::wstring GamePathW(const std::wstring& path) { return g_root + L"\\" + path; }
int getCharactersCount() { return 4; }
const char* NativePalettes::CharTag(int i) { return i >= 0 && i < 4 ? kTags[i] : nullptr; }
bool BotFarm::IsWorker() { return g_worker; }
int SnapshotApparatus::GetNetSessionKind() { return g_net; }
bool IsLoggingEnabled() { return false; }
void logger_with_level(int, const char*, ...) {}
std::shared_ptr<const ScriptLibrary::Prepared> ScriptOnline::AgreedVersion() { return g_agreed; }

struct GameBlock { char* file; char* commands; int count; char* index; void* states; void* subs; };
static int g_built = 0, g_failBuild = 0;   // g_failBuild: the nth build from now faults
static void __cdecl Build(GameBlock* block, char* file, int size)
{
	if (g_failBuild && --g_failBuild == 0)
		RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
	Script script; std::string error;
	CHECK(ParseScript((const unsigned char*)file, size, ScriptLibrary::Sizes(), script, error));
	block->file = file;
	block->count = *(int*)file;
	block->index = file + 4;
	block->commands = block->index + block->count * 36;
	block->states = block->subs = block;
	++g_built;
}

static GameBlock* BlockAt(int index, bool objects) { return (GameBlock*)(g_base + 0xDB6AE0 + 0x48 + index * 0x30 + (objects ? 0x18 : 0)); }

static void MakeGame(const char* sizes)
{
	g_base = (char*)VirtualAlloc(nullptr, 0x1000000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	std::ifstream in(sizes);
	uint32_t v; uint32_t* table = (uint32_t*)(g_base + 0x551D88); int n = 0;
	while (in >> v) table[n++] = v;
	for (; n < 0x41A * 2; n += 2) { table[n] = 0x7FFFFFFF; table[n + 1] = 4; }
	unsigned char code[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28, 0x53, 0x8B, 0xD9, 0x8B, 0x4D, 0x08,   // as the game's
		0xFF, 0x75, 0x0C, 0xFF, 0x75, 0x08, 0x53, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0,                         // Build(ebx, a, b)
		0x83, 0xC4, 0x0C, 0x5B, 0x8B, 0xE5, 0x5D, 0xC2, 0x08, 0x00 };
	void* target = (void*)&Build;
	memcpy(code + 20, &target, 4);
	memcpy(g_base + 0x1821F0, code, sizeof(code));
	g_gameVals.pGameState = &g_state;
	g_gameVals.pGameMode = &g_mode;
}

static void* const kSizeQuery() { return g_base + 0x5045E; }
static void* const kReader() { return g_base + 0x4FC96; }

static Bytes ReadAll(HANDLE file)
{
	Bytes data(GetFileSize(file, nullptr)); DWORD got = 0;
	ReadFile(file, data.data(), (DWORD)data.size(), &got, nullptr);
	CloseHandle(file);
	return data;
}

// What the game does for one file: a size query, a buffer, then the read. `between` runs in the middle.
static bool GameLoad(const std::string& tag, Bytes& fpac, std::function<void()> between = nullptr)
{
	const std::string name = "data/Char/char_" + tag + "_scr.pac";
	const std::wstring own = GamePathW(L"data\\Char\\char_" + ScriptLibrary::ToWide(tag) + L"_scr.pac");
	HANDLE first, second;
	const bool version = ScriptPreload::Open(name.c_str(), kSizeQuery(), first);
	Bytes a, b;
	if (version) a = ReadAll(first); else ScriptLibrary::ReadWholeFile(own, a);
	if (between) between();
	const bool again = ScriptPreload::Open(name.c_str(), kReader(), second);
	CHECK(again == version);
	if (again) { CHECK(second != INVALID_HANDLE_VALUE); b = ReadAll(second); } else ScriptLibrary::ReadWholeFile(own, b);
	CHECK(a == b);   // a different file here is a buffer overrun in the game
	std::string error;
	CHECK(UnpackArchive(b, fpac, error));
	return version;
}

static Bytes g_archive[2];
static char* g_players[2];
static CharData* g_playerSlots[2];

static void StartBattle(int p1, int p2, bool expectVersion = false)
{
	g_state = GameState_CharacterSelectionScreen;
	ScriptLibrary::Update(); ScriptPreload::Update(); ScriptHotSwap::Update();
	g_state = GameState_VersusScreen;
	ScriptPreload::Update();
	const int chars[2] = { p1, p2 };
	for (int i = 0; i < (p1 == p2 ? 1 : 2); ++i)
	{
		CHECK(GameLoad(kTags[chars[i]], g_archive[i]) == expectVersion);
		char** slot = (char**)(g_base + 0x88E4C8) + (i ? 0x51 : 0x45) * 2;
		slot[0] = (char*)g_archive[i].data();
		slot[1] = (char*)g_archive[i].size();
		std::vector<PacEntry> entries; std::string error;
		CHECK(ReadEntries(g_archive[i], entries, error));
		for (int k = 0; k < 2; ++k)
			Build(BlockAt(i, k != 0), slot[0] + entries[k].offset, entries[k].size);
	}
	int* owners = (int*)(g_base + 0xDB6AE0 + 0x3C);
	owners[0] = 0; owners[1] = p1 == p2 ? 0 : 1;
	for (int i = 0; i < 2; ++i)
	{
		if (!g_players[i]) g_players[i] = (char*)calloc(1, sizeof(CharData));
		g_playerSlots[i] = (CharData*)g_players[i];
		g_playerSlots[i]->charIndex = chars[i];
	}
	g_interfaces.player1.SetCharDataPtr(&g_playerSlots[0]);
	g_interfaces.player2.SetCharDataPtr(&g_playerSlots[1]);
	g_state = GameState_InMatch;
}

static void Frame() { ScriptLibrary::Update(); ScriptPreload::Update(); ScriptHotSwap::Update(); ScriptHotSwap::RunPreTick(); }

static bool Until(std::function<bool()> done, int ms = 20000)
{
	for (const DWORD start = GetTickCount(); GetTickCount() - start < (DWORD)ms; Sleep(5))
	{
		Frame();
		if (done()) return true;
	}
	return false;
}

static ScriptHotSwap::State Settle(int owner)
{
	Until([=] { return ScriptHotSwap::GetStatus(owner).state != ScriptHotSwap::State_Working; });
	return ScriptHotSwap::GetStatus(owner).state;
}

// The first damage value of a block, in whatever runs.
static int32_t* Damage(char* file, size_t size, const std::string& name)
{
	Script script; std::string error;
	ParseScript((unsigned char*)file, size, ScriptLibrary::Sizes(), script, error);
	const ScriptFormat::Block* block = script.Find(name, false);
	if (!block) return nullptr;
	for (size_t at = block->offset; at < block->offset + block->size;)
	{
		const uint32_t op = *(uint32_t*)(file + at);
		if (op == 9003) return (int32_t*)(file + at + 4);
		at += ScriptLibrary::Sizes().SizeOf(op);
	}
	return nullptr;
}

static void Write(const std::wstring& path, const Bytes& data) { CHECK(ScriptLibrary::WriteWholeFile(GamePathW(path), data, true)); }
static void Put(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((unsigned char)(v >> (8 * i))); }

int main(int argc, char** argv)
{
	if (argc < 4) return 2;
	MakeGame(argv[1]);
	g_root = ScriptLibrary::ToWide(argv[3]);
	const std::wstring source = ScriptLibrary::ToWide(argv[2]);
	CHECK(ScriptLibrary::Sizes().IsLoaded());

	// The "game's own" files, and versions made from them.
	Bytes original[2], fpac, script, objects; std::string error; std::vector<PacEntry> entries;
	for (int i = 0; i < 2; ++i)
	{
		const std::wstring name = L"char_" + ScriptLibrary::ToWide(kTags[i]) + L"_scr.pac";
		CHECK(ScriptLibrary::ReadWholeFile(source + L"\\" + name, original[i]));
		Write(L"data\\Char\\" + name, original[i]);
	}
	CHECK(UnpackArchive(original[0], fpac, error) && ReadEntries(fpac, entries, error));
	script.assign(fpac.begin() + entries[0].offset, fpac.begin() + entries[0].offset + entries[0].size);
	const std::string move = "NmlAtk5A";
	int32_t* damage = Damage((char*)script.data(), script.size(), move);
	CHECK(damage != nullptr);
	if (!damage) return 1;
	const int32_t before = *damage;
	*damage = 4321;
	Write(L"BBCF_IM\\ScriptVersions\\Edited\\scr_rg.bin", script);
	*damage = before;

	Bytes bigger = script;   // a new state at the end, and its index entry
	{
		const uint32_t count = *(uint32_t*)bigger.data();
		while (bigger.size() > 4 && *(uint32_t*)&bigger[bigger.size() - 4] == 0) bigger.resize(bigger.size() - 4);
		const uint32_t offset = (uint32_t)(bigger.size() - 4 - count * 36);
		Bytes name(32), entry;
		memcpy(name.data(), "BrandNew", 8);
		Put(bigger, 0); bigger.insert(bigger.end(), name.begin(), name.end()); Put(bigger, 1);
		entry = name; Put(entry, offset);
		bigger.insert(bigger.begin() + 4 + count * 36, entry.begin(), entry.end());
		*(uint32_t*)bigger.data() = count + 1;
	}
	Bytes whole, packed;
	CHECK(ReplaceEntries(fpac, { { entries[0].name, bigger } }, whole, error) && PackArchive(whole, packed, error));
	Write(L"BBCF_IM\\ScriptVersions\\Bigger\\char_rg_scr.pac", packed);
	Bytes missing = script;   // the last state renamed: the old name is gone
	{
		Script parsed; ParseScript(missing.data(), missing.size(), ScriptLibrary::Sizes(), parsed, error);
		const ScriptFormat::Block& last = parsed.blocks.back();
		missing[last.offset + 4] ^= 1;
	}
	Write(L"BBCF_IM\\ScriptVersions\\Missing\\scr_rg.bin", missing);
	Bytes cut(script.begin(), script.begin() + script.size() / 2);
	Write(L"BBCF_IM\\ScriptVersions\\Cut\\scr_rg.bin", cut);
	Write(L"BBCF_IM\\ScriptVersions\\Cut\\readme.txt", cut);

	// Library
	for (const char* id : { "Edited", "Bigger", "Missing", "Cut" }) ScriptLibrary::Get(id);
	CHECK(Until([] { return ScriptLibrary::Get("Edited") && ScriptLibrary::Get("Bigger") && ScriptLibrary::Get("Missing") && ScriptLibrary::Get("Cut"); }));
	CHECK(ScriptLibrary::Versions().size() == 4);
	const auto edited = ScriptLibrary::Get("Edited");
	CHECK(edited->errors.empty() && edited->files.count("rg_scr") == 1 && !ScriptAgreement::IsZero(edited->digest));
	CHECK(ScriptLibrary::Get("Bigger")->errors.empty());
	CHECK(ScriptLibrary::Get("Missing")->files.empty() && ScriptLibrary::Get("Missing")->errors.size() == 1);
	CHECK(ScriptLibrary::Get("Cut")->files.empty() && ScriptAgreement::IsZero(ScriptLibrary::Get("Cut")->digest));
	for (const char* id : { "Missing", "Cut" })
		for (const std::string& line : ScriptLibrary::Get(id)->errors) printf("  refused as it should: %s\n", line.c_str());

	// Preload
	const auto choose = [](const char* id) { ScriptLibrary::Selection s; if (*id) s.byCharacter["rg"] = id; ScriptLibrary::SetSelection(s); };
	Bytes got; HANDLE handle;
	ScriptPreload::Update();
	CHECK(!GameLoad("rg", got) && got == fpac && !ScriptPreload::LastBattleWasModified());
	choose("Bigger"); ScriptPreload::Update();
	CHECK(GameLoad("rg", got, [&] { choose("Edited"); ScriptPreload::Update(); }) && got == whole);   // changed mid-load
	CHECK(ScriptPreload::LastBattleWasModified() && ScriptPreload::LastBattleUsed("rg") && !ScriptPreload::LastBattleUsed("jn"));
	CHECK(!GameLoad("jn", got));
	CHECK(!ScriptPreload::Open("data/Char/char_rg_scr.pac", g_base + 0x1234, handle));
	CHECK(!ScriptPreload::Open("data/Char/char_boss_rg_scr.pac", kSizeQuery(), handle));
	CHECK(!ScriptPreload::Open("data/Char/char_rg_img.pac", kSizeQuery(), handle));
	CHECK(!ScriptPreload::Open(nullptr, kSizeQuery(), handle));
	for (int mode : { (int)GameMode_Online, (int)GameMode_ReplayTheater, (int)GameMode_Arcade })
	{
		g_mode = mode; ScriptPreload::Update(); CHECK(!GameLoad("rg", got) && got == fpac);
	}
	g_mode = GameMode_Training; ScriptPreload::Update();
	g_mode = GameMode_Online; CHECK(!GameLoad("rg", got));                       // the plan is for training
	g_mode = GameMode_Training; g_net = 3; CHECK(!GameLoad("rg", got)); g_net = -1;   // a lobby opened since
	g_worker = true; ScriptPreload::Update(); CHECK(!GameLoad("rg", got)); g_worker = false;
	ScriptPreload::Update();
	g_state = GameState_VersusScreen; choose(""); ScriptPreload::Update();
	CHECK(GameLoad("rg", got) && got != fpac);                                    // fixed once loading
	g_state = GameState_CharacterSelectionScreen; ScriptPreload::Update();
	g_mode = GameMode_Online; g_agreed = edited; ScriptPreload::Update();
	CHECK(ScriptAgreement::IsZero(ScriptPreload::LoadedOnlineDigest()));          // nothing loaded yet
	CHECK(GameLoad("rg", got) && ScriptPreload::LoadedOnlineDigest() == edited->digest);
	g_agreed = nullptr; g_mode = GameMode_Training; ScriptPreload::Update();

	// Live swap
	StartBattle(0, 1);
	char* const own = BlockAt(0, false)->file;
	const size_t ownSize = entries[0].size;
	CHECK(ScriptHotSwap::Available() && !ScriptHotSwap::SharesScript() && !ScriptHotSwap::RunningScript(1));
	unsigned generation = ScriptHotSwap::Generation();
	ScriptHotSwap::RequestVersion(0, "rg", "Edited");
	CHECK(BlockAt(0, false)->file == own);   // only ever from the pre-tick
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped);
	char* const first = BlockAt(0, false)->file;
	CHECK(first != own && ScriptHotSwap::RunningScript(1) == first && !ScriptHotSwap::RunningScript(2));
	CHECK(*Damage(first, ownSize, move) == 4321 && *Damage(own, ownSize, move) == before);
	CHECK(ScriptHotSwap::Generation() != generation && ScriptPreload::LastBattleWasModified());
	ScriptHotSwap::RequestVersion(0, "rg", "Bigger");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped && BlockAt(0, false)->count == *(int*)own + 1);
	CHECK(*Damage(first, ownSize, move) == 4321);   // still there for whatever runs in it
	ScriptHotSwap::RequestVersion(0, "rg", "Missing");
	char* const kept = BlockAt(0, false)->file;
	CHECK(Settle(0) == ScriptHotSwap::State_Failed && BlockAt(0, false)->file == kept);
	ScriptHotSwap::RequestLoaded(0);
	CHECK(Settle(0) == ScriptHotSwap::State_Idle && BlockAt(0, false)->file == own && !ScriptHotSwap::RunningScript(1));

	// The character's script is taken and its objects' fails: neither stays
	char* const ownObjects = BlockAt(0, true)->file;
	generation = ScriptHotSwap::Generation();
	g_failBuild = 2;
	ScriptHotSwap::RequestVersion(0, "rg", "Edited");
	CHECK(Settle(0) == ScriptHotSwap::State_Failed && g_failBuild == 0);
	CHECK(BlockAt(0, false)->file == own && BlockAt(0, true)->file == ownObjects && !ScriptHotSwap::RunningScript(1));
	CHECK(ScriptHotSwap::GetStatus(0).label.empty() && ScriptHotSwap::Generation() != generation);

	// Saving the file runs it again
	ScriptHotSwap::RequestVersion(0, "rg", "Edited");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped);
	*damage = 777; Write(L"BBCF_IM\\ScriptVersions\\Edited\\scr_rg.bin", script); *damage = before;
	CHECK(Until([&] { return *Damage(BlockAt(0, false)->file, ownSize, move) == 777; }));

	// Not outside training, not with a lobby open
	std::string why;
	g_mode = GameMode_Versus; CHECK(!ScriptHotSwap::Available(&why)); g_mode = GameMode_Training;
	g_net = 3; CHECK(!ScriptHotSwap::Available(&why)); g_net = -1;

	// The editor, from the loaded script
	ScriptTuner::Session session;
	CHECK(session.Begin(0, "rg", error) && !session.Edited());
	for (const ScriptFormat::Block& block : session.Blocks(false))
		if (block.name == move)
			for (const ScriptTuner::Value& value : session.Values(false, block))
				if (value.command->opcode == 9003) { CHECK(session.Read(false, value.offset) == before); session.Write(false, value.offset, 55); break; }
	CHECK(session.Edited());
	session.Run();
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped && *Damage(BlockAt(0, false)->file, ownSize, move) == 55);
	CHECK(session.SaveAs("Mine", error) && !session.SaveAs("Mine", error) && !session.SaveAs("..\\up", error) && !session.SaveAs("a:b", error));
	CHECK(Until([] { const auto p = ScriptLibrary::Get("Mine"); return p && p->errors.empty() && p->files.size() == 1; }));
	session.Reset(); session.Run();
	CHECK(Settle(0) == ScriptHotSwap::State_Idle && BlockAt(0, false)->file == own);

	// Leaving with a swap in place, then a mirror match
	ScriptHotSwap::RequestVersion(0, "rg", "Edited");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped);
	char* const last = BlockAt(0, false)->file;
	generation = ScriptHotSwap::Generation();
	g_state = GameState_CharacterSelectionScreen; Frame();
	CHECK(*Damage(last, ownSize, move) == 777);          // the game still points at it
	StartBattle(0, 0);
	Frame();
	CHECK(ScriptHotSwap::Generation() != generation && ScriptHotSwap::GetStatus(0).label.empty() && ScriptHotSwap::SharesScript());
	CHECK(*Damage(last, ownSize, move) == 777);          // and it stays a while longer
	ScriptHotSwap::RequestVersion(1, "rg", "Bigger");
	CHECK(Settle(1) == ScriptHotSwap::State_Swapped && ScriptHotSwap::GetStatus(0).label == "Bigger" && ScriptHotSwap::RunningScript(1));

	// P2 swapped, then a mirror match: it only builds the first script, P2's old one stays behind
	StartBattle(1, 0); Frame();
	ScriptHotSwap::RequestVersion(1, "rg", "Edited");
	CHECK(Settle(1) == ScriptHotSwap::State_Swapped && ScriptHotSwap::RunningScript(2));
	StartBattle(0, 0); Frame();
	CHECK(ScriptHotSwap::GetStatus(1).label.empty() && ScriptHotSwap::GetStatus(1).state == ScriptHotSwap::State_Idle);
	CHECK(!ScriptHotSwap::RunningScript(2));
	char* const mirror = BlockAt(0, false)->file;
	const auto stale = ScriptLibrary::Get("Edited");
	*damage = 888; Write(L"BBCF_IM\\ScriptVersions\\Edited\\scr_rg.bin", script); *damage = before;
	CHECK(Until([&] { return ScriptLibrary::Get("Edited") != stale; }));
	Settle(1); Until([] { return false; }, 300);
	CHECK(BlockAt(0, false)->file == mirror);            // the last battle's choice is not this one's

	// Battles, one after another, with everything released in between
	for (int i = 0; i < 6; ++i)
	{
		StartBattle(i & 1, 1 - (i & 1)); Frame();
		CHECK(ScriptHotSwap::GetStatus(0).state == ScriptHotSwap::State_Idle);
		ScriptHotSwap::RequestVersion(i & 1, "rg", i & 2 ? "Bigger" : "Edited");
		CHECK(Settle(i & 1) == ScriptHotSwap::State_Swapped);
	}
	g_state = GameState_CharacterSelectionScreen;
	memset(g_base + 0xDB6AE0, 0, 0x200);
	const DWORD start = GetTickCount();
	while (GetTickCount() - start < 10500) { Frame(); Sleep(20); }
	Frame();
	for (int i = 0; i < 2; ++i)   // the game's files were only read
	{
		Bytes now;
		CHECK(ScriptLibrary::ReadWholeFile(GamePathW(L"data\\Char\\char_" + ScriptLibrary::ToWide(kTags[i]) + L"_scr.pac"), now) && now == original[i]);
	}
	printf("%d tables built, %d checks, %d failed\n", g_built, g_run, g_failed);
	fflush(stdout);
	TerminateProcess(GetCurrentProcess(), g_failed ? 1 : 0);   // workers may still be waiting
}
