// Runs the library, the preload and the live swap against a stand-in for the game: a block of
// memory with the script tables, file slots and command sizes where BBCF.exe has them, and a table
// builder with the game's calling convention. It shows that this code does what it means to on
// real scripts; not that the game's memory is what this code thinks it is. See README.md.
//   sim_tests <opcode_sizes.txt> <folder with char_XX_scr.pac files> <empty work folder> <rule_places.txt>
#include "Core/interfaces.h"
#include "Core/logger.h"
#include "Core/utils.h"
#include "Game/characters.h"
#include "Game/gamestates.h"
#include "Game/ReplayAi/BotFarm.h"
#include "Game/Scripts/BoxEditor.h"
#include "Game/Scripts/MoveCard.h"
#include "Game/Scripts/ScriptHotSwap.h"
#include "Game/Scripts/ScriptLibrary.h"
#include "Game/Scripts/ScriptOnline.h"
#include "Game/Scripts/ScriptPreload.h"
#include "Game/Scripts/ScriptTuner.h"
#include "Game/SnapshotApparatus/SnapshotApparatus.h"
#include "Palette/NativePalettes.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>

using namespace ScriptFormat;

static int g_failed = 0, g_run = 0;
static int g_line = 0;
#define CHECK(x) do { ++g_run; g_line = __LINE__; if (!(x)) { ++g_failed; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

// ---- the stand-in -------------------------------------------------------------------------
static char* g_base;
static std::wstring g_root;
static int g_state = GameState_CharacterSelectionScreen, g_mode = GameMode_Training, g_net = -1;
static bool g_worker = false;
static std::shared_ptr<const ScriptLibrary::Prepared> g_agreed;
static const char* const kTags[] = { "rg", "jn", "es", "ha" };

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

// The instructions the rules are in, as disassembled: "<rva> <bytes>" per line.
static void PlaceRules(const char* path)
{
	std::ifstream in(path);
	std::string rva, bytes;
	int count = 0;
	for (; in >> rva >> bytes; ++count)
		for (size_t i = 0; i < bytes.size(); i += 2)
			g_base[strtoul(rva.c_str(), nullptr, 16) + i / 2] = (char)strtoul(bytes.substr(i, 2).c_str(), nullptr, 16);
	CHECK(count == 99);
	const int hitstun[6] = { 10, 12, 14, 17, 19, 21 };   // a table of the game's data, not in the disassembly
	memcpy(g_base + 0x550784, hitstun, sizeof(hitstun));
}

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
static bool GameLoad(const std::string& tag, Bytes& fpac, std::function<void()> between = nullptr, const std::string& kind = "_scr.pac")
{
	const std::string name = "data/Char/char_" + tag + kind;
	const std::wstring own = GamePathW(L"data\\Char\\char_" + ScriptLibrary::ToWide(tag + kind));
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

static Bytes g_archive[3], g_boxArchive[3];
static bool g_keepBoxes = false;   // the game does not load the box archives again
static char** SlotAt(int slot) { return (char**)(g_base + 0x88E4C8) + slot * 2; }
static void Fill(int slot, Bytes& data) { SlotAt(slot)[0] = (char*)data.data(); SlotAt(slot)[1] = (char*)data.size(); }

// 0x00457B50 and 0x00457AD0: the boxes of a sprite, by name, as the game finds them.
static unsigned char* FindBoxes(int slot, const std::string& name)
{
	unsigned char* pac = (unsigned char*)SlotAt(slot)[0];
	const uint32_t* header = (uint32_t*)pac;
	const uint32_t names = header[5], stride = names + 12 - ((names + 12) & 15) + 16;
	for (uint32_t i = 0; i < header[3]; ++i)
		if (name == (char*)pac + 32 + i * stride)
			return pac + header[1] + *(uint32_t*)(pac + 32 + i * stride + names + 4);
	return nullptr;
}
static int RuleAt(uint32_t rva) { return *(int*)(g_base + rva); }
static char* g_players[2];
static CharData* g_playerSlots[2];

static void StartBattle(int p1, int p2, bool expectVersion = false)
{
	g_state = GameState_CharacterSelectionScreen;
	ScriptLibrary::Update(); ScriptPreload::Update(); ScriptHotSwap::Update();
	g_state = GameState_VersusScreen;
	ScriptPreload::Update();
	const int chars[2] = { p1, p2 };
	static const int kSlots[3] = { 0x45, 0x51, 0x60 }, kBoxes[3] = { 0x47, 0x53, 0x62 };
	for (int i = 0; i < 3; ++i)
	{
		if (i == 1 && p1 == p2)
			continue;
		const std::string tag = i == 2 ? "e0" : kTags[chars[i]];
		SlotAt(kSlots[i])[0] = SlotAt(kSlots[i])[1] = nullptr;
		const bool version = GameLoad(tag, g_archive[i]);
		CHECK(i == 2 || version == expectVersion);
		Fill(kSlots[i], g_archive[i]);
		char** slot = SlotAt(kSlots[i]);
		if (!g_keepBoxes)
		{
			SlotAt(kBoxes[i])[0] = SlotAt(kBoxes[i])[1] = nullptr;
			Bytes boxes;
			GameLoad(tag, boxes, nullptr, "_col.pac");
			g_boxArchive[i].swap(boxes);
			Fill(kBoxes[i], g_boxArchive[i]);
		}
		std::vector<PacEntry> entries; std::string error;
		CHECK(ReadEntries(g_archive[i], entries, error));
		for (int k = 0; k < 2; ++k)
			Build(BlockAt(i, k != 0), slot[0] + entries[k].offset, entries[k].size);
	}
	int* owners = (int*)(g_base + 0xDB6AE0 + 0x3C);
	owners[0] = 0; owners[1] = p1 == p2 ? 0 : 1; owners[2] = 2;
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

// Boxes, the common script and the rules.
static void SystemTests()
{
	const auto own = [](const wchar_t* file)
	{
		Bytes raw, archive; std::string error;
		CHECK(ScriptLibrary::ReadWholeFile(GamePathW(std::wstring(L"data\\Char\\char_") + file + L".pac"), raw) && UnpackArchive(raw, archive, error));
		return archive;
	};
	const auto file = [](const Bytes& archive, const std::string& name)
	{
		std::vector<PacEntry> entries; std::string error;
		CHECK(ReadEntries(archive, entries, error));
		for (const PacEntry& e : entries)
			if (e.name == name) return Bytes(archive.begin() + e.offset, archive.begin() + e.offset + e.size);
		CHECK(!"no such entry");
		return Bytes();
	};
	const auto version = [](const char* id) { return L"BBCF_IM\\ScriptVersions\\" + ScriptLibrary::ToWide(id) + L"\\"; };
	const auto text = [](const std::string& s) { return Bytes(s.begin(), s.end()); };
	const auto prepared = [](const char* id)
	{
		CHECK(Until([=] { return ScriptLibrary::Get(id) != nullptr; }));
		return ScriptLibrary::Get(id);
	};
	std::string error;

	// One hitbox-less sprite gets a bigger hurtbox and one more box: the file grows.
	const Bytes esBoxes = own(L"es_col");
	const std::string sprite = "es000_00.jonbin", other = "es000_01.jonbin";
	const Bytes before = file(esBoxes, sprite);
	CHECK(CheckBoxes(before.data(), before.size(), error));
	Bytes bigger = before;
	const Bytes box(before.end() - 0x14, before.end());
	bigger.insert(bigger.end(), box.begin(), box.end());
	++*(uint16_t*)&bigger[6 + 32 + 7];
	CHECK(CheckBoxes(bigger.data(), bigger.size(), error) && !CheckBoxes(bigger.data(), bigger.size() - 1, error));
	Write(version("Boxes") + L"col_es\\ES000_00.jonbin", bigger);
	Write(version("BadBoxes") + L"col_es\\es000_00.jonbin", Bytes(bigger.begin(), bigger.end() - 3));
	Write(version("NoSprite") + L"col_es\\es999_99.jonbin", bigger);
	Bytes whole, packed;
	CHECK(ReplaceEntries(esBoxes, { { other, bigger } }, whole, error) && PackArchive(whole, packed, error));
	Write(version("Archive") + L"char_es_col.pac", packed);
	CHECK(prepared("Boxes")->errors.empty() && prepared("Boxes")->files.count("es_col") && !ScriptAgreement::IsZero(prepared("Boxes")->digest));
	for (const char* id : { "BadBoxes", "NoSprite" })
	{
		CHECK(prepared(id)->files.empty() && prepared(id)->errors.size() == 1 && ScriptAgreement::IsZero(prepared(id)->digest));
		for (const std::string& line : prepared(id)->errors) printf("  refused as it should: %s\n", line.c_str());
	}

	StartBattle(2, 3); Frame();
	const Bytes archive = g_boxArchive[0];
	unsigned char* const loaded = FindBoxes(0x47, sprite);
	CHECK(loaded && !memcmp(loaded, before.data(), before.size()));
	char* const script = BlockAt(0, false)->file;
	const unsigned generation = ScriptHotSwap::Generation();
	ScriptHotSwap::RequestVersion(0, "es", "Boxes");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped);
	unsigned char* const mine = FindBoxes(0x47, sprite);
	CHECK(mine != loaded && !memcmp(mine, bigger.data(), bigger.size()));
	CHECK(FindBoxes(0x47, other) > g_boxArchive[0].data() && FindBoxes(0x47, other) < g_boxArchive[0].data() + g_boxArchive[0].size());
	CHECK(SlotAt(0x47)[0] == (char*)g_boxArchive[0].data());            // the game frees it itself
	CHECK(!memcmp(loaded, before.data(), before.size()));               // a sprite on screen still reads it
	CHECK(BlockAt(0, false)->file == script && ScriptHotSwap::Generation() != generation);
	CHECK(ScriptPreload::LastBattleWasModified());
	ScriptHotSwap::RequestVersion(0, "es", "Archive");                  // from one version to another
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped);
	CHECK(FindBoxes(0x47, sprite) == loaded && !memcmp(FindBoxes(0x47, other), bigger.data(), bigger.size()));
	CHECK(!memcmp(mine, bigger.data(), bigger.size()));
	ScriptHotSwap::RequestVersion(0, "es", "BadBoxes");
	CHECK(Settle(0) == ScriptHotSwap::State_Failed && FindBoxes(0x47, sprite) == loaded);
	ScriptHotSwap::RequestLoaded(0);
	CHECK(Settle(0) == ScriptHotSwap::State_Idle && g_boxArchive[0] == archive);

	// Boxes and script in one version, the script fails: the boxes do not stay
	Bytes scripts = own(L"es_scr"), es = file(scripts, "scr_es.bin");
	Script parsed; CHECK(ParseScript(es.data(), es.size(), ScriptLibrary::Sizes(), parsed, error));
	Write(version("Both") + L"col_es\\es000_00.jonbin", bigger);
	Write(version("Both") + L"scr_es.bin", es);
	CHECK(prepared("Both")->errors.empty() && prepared("Both")->files.size() == 2);
	g_failBuild = 2;
	ScriptHotSwap::RequestVersion(0, "es", "Both");
	CHECK(Settle(0) == ScriptHotSwap::State_Failed && g_failBuild == 0 && g_boxArchive[0] == archive && BlockAt(0, false)->file == script);
	ScriptHotSwap::RequestVersion(0, "es", "Both");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped && !memcmp(FindBoxes(0x47, sprite), bigger.data(), bigger.size()) && BlockAt(0, false)->file != script);

	// The game keeps the box archive for the next battle: what was changed in it goes
	g_keepBoxes = true; StartBattle(2, 3); Frame(); g_keepBoxes = false;
	CHECK(g_boxArchive[0] == archive && ScriptHotSwap::GetStatus(0).label.empty());
	// The same, with only boxes changed and nothing loaded again
	ScriptHotSwap::RequestVersion(0, "es", "Boxes");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped && g_boxArchive[0] != archive);
	g_state = GameState_CharacterSelectionScreen; Frame();
	g_state = GameState_InMatch; Frame();
	CHECK(g_boxArchive[0] == archive);
	// ... or it loads another at once
	ScriptHotSwap::RequestVersion(0, "es", "Boxes");
	CHECK(Settle(0) == ScriptHotSwap::State_Swapped);
	StartBattle(3, 2); Frame();
	const Bytes ha = own(L"ha_col");
	CHECK(g_boxArchive[0] == ha && g_boxArchive[1] == archive);

	// Boxes with a battle load
	const auto choose = [](const char* tag, const char* id) { ScriptLibrary::Selection s; if (*id) s.byCharacter[tag] = id; ScriptLibrary::SetSelection(s); };
	choose("es", "Archive");
	StartBattle(2, 3); Frame();
	CHECK(g_boxArchive[0] == whole);
	choose("", "");

	// The box editor
	{
		using BoxEditor::Box;
		StartBattle(2, 3); Frame();
		BoxEditor::Session& editor = BoxEditor::g_session;
		CHECK(editor.Begin(0, "es", error) && editor.Sprites().size() > 100 && editor.Has("es000_00") && !editor.Has("nothing") && !editor.Edited());
		std::vector<Box> boxes = editor.Boxes("es000_00");
		CHECK(!boxes.empty() && editor.Set("es000_00", boxes) && !editor.Edited());       // written back the same
		boxes.push_back({ BoxEditor::kHitbox, -300, -200, 150, 80 });
		CHECK(editor.Set("es000_00", boxes) && editor.SpriteEdited("es000_00") && editor.Boxes("es000_00").size() == boxes.size());
		const std::vector<Box> many(BoxEditor::kMaxBoxes + 1);
		CHECK(!editor.Set("es000_00", many) && !editor.Set("nothing", boxes));
		std::vector<Box> shown; int selected;
		BoxEditor::g_sprite = "es000_01"; BoxEditor::g_box = 0;
		CHECK(BoxEditor::Preview("es000_00", shown, selected) && shown.size() == boxes.size() && selected == -1);
		CHECK(BoxEditor::Preview("es000_01", shown, selected) && selected == 0 && !BoxEditor::Preview("es000_02", shown, selected));
		editor.Run();
		CHECK(g_boxArchive[0] == archive);                                               // at the next tick
		Frame();
		CHECK(ScriptHotSwap::GetStatus(0).state == ScriptHotSwap::State_Swapped && ScriptHotSwap::GetStatus(0).label == "live edit");
		std::vector<Box> read;
		const auto inGame = [&](const char* name, size_t size) { const unsigned char* at = FindBoxes(0x47, name); return Bytes(at, at + size); };
		const size_t grown = before.size() + sizeof(Box);
		CHECK(ReadBoxes(inGame("es000_00.jonbin", grown), read, error) && std::any_of(read.begin(), read.end(),
			[](const Box& b) { return b.kind == 1 && b.x == -300 && b.y == -200 && b.width == 150 && b.height == 80; }));
		for (size_t i = 1; i < read.size(); ++i) CHECK(read[i - 1].kind <= read[i].kind);

		// The same file again is not another copy
		const unsigned char* const first = FindBoxes(0x47, "es000_00.jonbin");
		std::vector<Box> second = editor.Boxes("es000_01");
		second.push_back({ BoxEditor::kHurtbox, 1, 2, 3, 4 });
		CHECK(editor.Set("es000_01", second)); editor.Run(); Frame();
		CHECK(FindBoxes(0x47, "es000_00.jonbin") == first);

		// With numbers edited too: undoing those leaves the boxes, and the other way round
		ScriptHotSwap::Scripts loadedScripts, edit;
		CHECK(ScriptHotSwap::CopyLoaded(0, loadedScripts, error));
		edit.main = std::make_shared<Bytes>(*loadedScripts.main);
		char* const gameScript = BlockAt(0, false)->file;
		ScriptHotSwap::Request(0, edit, "live edit");
		CHECK(Settle(0) == ScriptHotSwap::State_Swapped && BlockAt(0, false)->file != gameScript && FindBoxes(0x47, "es000_00.jonbin") == first);
		ScriptHotSwap::Request(0, ScriptHotSwap::Scripts(), "");
		CHECK(Settle(0) == ScriptHotSwap::State_Swapped && BlockAt(0, false)->file == gameScript && FindBoxes(0x47, "es000_00.jonbin") == first);

		// Saved, it is a version with those two sprites only
		CHECK(!editor.SaveAs("a/b", error));
		CHECK(editor.SaveAs("Edited", error) && !editor.SaveAs("Edited", error));
		// Its folder may have been seen before its files
		CHECK(Until([&] { const auto p = ScriptLibrary::Get("Edited"); return p && p->files.count("es_col"); }));
		CHECK(prepared("Edited")->errors.empty());
		Bytes raw, savedArchive;
		CHECK(ScriptLibrary::ReadWholeFile(prepared("Edited")->files.at("es_col"), raw) && UnpackArchive(raw, savedArchive, error));
		std::vector<PacEntry> savedEntries; int differ = 0;
		CHECK(ReadEntries(savedArchive, savedEntries, error));
		for (const PacEntry& e : savedEntries)
			differ += file(savedArchive, e.name) != file(esBoxes, e.name);
		CHECK(differ == 2 && file(savedArchive, "es000_00.jonbin") == inGame("es000_00.jonbin", grown));

		editor.Reset("es000_00"); CHECK(editor.Edited());
		editor.Reset(); CHECK(!editor.Edited()); editor.Run(); Frame();
		CHECK(g_boxArchive[0] == archive && ScriptHotSwap::GetStatus(0).state == ScriptHotSwap::State_Idle);

		// From a version that runs: its boxes are where the edit starts, and what undoing gives back
		ScriptHotSwap::RequestVersion(0, "es", "Edited");
		CHECK(Settle(0) == ScriptHotSwap::State_Swapped && editor.Begin(0, "es", error) && editor.Boxes("es000_00").size() == boxes.size());
		CHECK(editor.Set("es000_00", {})); editor.Run(); Frame();
		CHECK(ScriptHotSwap::GetStatus(0).label == "live edit" && ReadBoxes(inGame("es000_00.jonbin", before.size() - (boxes.size() - 1) * sizeof(Box)), read, error));
		CHECK(std::none_of(read.begin(), read.end(), [](const Box& b) { return b.kind <= 1; }));
		editor.Reset(); editor.Run(); Frame();
		CHECK(ScriptHotSwap::GetStatus(0).label == "Edited" && inGame("es000_00.jonbin", grown) == file(savedArchive, "es000_00.jonbin"));

		// Everything asked for while paused counts at the next tick
		ScriptHotSwap::RequestLoaded(0);
		CHECK(editor.Set("es000_01", {})); editor.Run(); Frame();
		CHECK(ScriptHotSwap::GetStatus(0).state == ScriptHotSwap::State_Swapped && g_boxArchive[0] != archive);
		ScriptHotSwap::RequestLoaded(0); Frame();
		CHECK(ScriptHotSwap::GetStatus(0).state == ScriptHotSwap::State_Idle && g_boxArchive[0] == archive);

		// The common ones, then a battle without any
		CHECK(editor.Begin(ScriptHotSwap::kCommon, "e0", error) && !editor.Sprites().empty());
		char* const slot = SlotAt(0x47)[0];
		SlotAt(0x47)[0] = nullptr;
		CHECK(!editor.Begin(0, "es", error) && !error.empty());
		SlotAt(0x47)[0] = slot;
		editor.End(); BoxEditor::g_sprite.clear(); BoxEditor::g_box = -1;
		CHECK(!BoxEditor::Preview("es000_00", shown, selected));
		g_state = GameState_CharacterSelectionScreen; Frame();
	}

	// The move viewer: real moves with real boxes against their known frame data, then edited live
	{
		using BoxEditor::Box;
		StartBattle(2, 3); Frame();
		ScriptTuner::Session& session = ScriptTuner::g_session;
		MoveCard::Assumptions version; version.slots[11] = 9;   // what this mod's scripts call the current game
		const MoveCard::Levels levels;
		struct Known { const char* tag; const char* state; int damage, startup; const char* active; int recovery, block; MoveCard::Guard guard; };
		const Known known[] = {
			{ "es", "NmlAtk5A", 300, 6, "3", 10, -1, MoveCard::Guard_All }, { "es", "NmlAtk5B", 600, 8, "5", 18, -9, MoveCard::Guard_Mid },
			{ "es", "NmlAtk5C", 750, 12, "3", 21, -7, MoveCard::Guard_Mid }, { "ha", "NmlAtk5A", 300, 5, "3", 6, 3, MoveCard::Guard_Mid },
			{ "ha", "NmlAtk5B", 730, 10, "2", 15, 0, MoveCard::Guard_Mid }, { "ha", "NmlAtk5C", 1100, 14, "2", 20, -3, MoveCard::Guard_Mid },
		};
		ScriptHotSwap::BoxFiles files;
		const auto read = [&](const char* state)
		{
			MoveCard::Source source;
			static MoveCard::Source objects;
			source.data = &session.Data(false); source.script = &session.Parsed(false); source.sizes = &ScriptLibrary::Sizes();
			source.hasHitbox = [&](const std::string& sprite)
			{
				std::vector<Box> boxes; std::string bad;
				const auto it = files.find(sprite + ".jonbin");
				return it != files.end() && ReadBoxes(it->second, boxes, bad) && std::any_of(boxes.begin(), boxes.end(), [](const Box& b) { return b.kind == 1; });
			};
			objects = source;
			objects.data = &session.Data(true); objects.script = &session.Parsed(true); objects.isObjects = true;
			source.objects = &objects;
			return MoveCard::Read(source, state, version);
		};
		for (const Known& k : known)
		{
			const int owner = std::string(k.tag) == "ha";
			CHECK(session.Begin(owner, k.tag, error) && ScriptHotSwap::CopyBoxes(owner, files, error));
			const MoveCard::Card card = read(k.state);
			int block = 0;
			const bool right = card.hits.size() == 1 && card.Startup() == k.startup && card.Active() == k.active && card.Recovery() == k.recovery &&
				MoveCard::OnBlock(card, levels, block) && block == k.block && MoveCard::GuardOf(card.hits[0]) == k.guard &&
				MoveCard::Get(card.hits[0], 9003, levels).number == k.damage;
			if (!right) printf("  %s %s: %d / %s / %d / %d\n", k.tag, k.state, card.Startup(), card.Active().c_str(), card.Recovery(), block);
			CHECK(right);
		}

		// A fireball, all of whose numbers are its object's; a jump that lands: both against their known frame data
		CHECK(session.Begin(0, "es", error) && ScriptHotSwap::CopyBoxes(0, files, error));
		{
			int block = 0;
			MoveCard::Card shot = read("ShotA");
			CHECK(shot.hits.empty() && shot.projectiles.size() == 1 && shot.Startup() == 15 && shot.projectiles[0].active == "30" && shot.Total() == 44);
			CHECK(MoveCard::OnBlockPointBlank(shot, levels, block) && block == -8);
			const MoveCard::Card jump = read("SpecialThrow");
			CHECK(jump.air == MoveCard::Air_Landed && jump.Startup() == 31 && jump.Active() == "9" && jump.Landing() == 24 && jump.Recovery() > 40);

			// Its damage and an added hitstun go to the script of the objects, and only there.
			const Bytes before = session.Data(false);
			const size_t size = session.Data(true).size();
			const MoveCard::Value damage = MoveCard::Get(shot.projectiles[0].hits[0], 9003, levels);
			CHECK(damage.Editable() && session.ReadLoaded(true, damage.offset) == damage.number);
			session.Write(true, damage.offset, damage.number + 11);
			shot = read("ShotA");
			CHECK(MoveCard::Get(shot.projectiles[0].hits[0], 9003, levels).number == damage.number + 11 && shot.Startup() == 15);
			CHECK(!shot.projectiles[0].hits[0].insertAt);   // its attack starts in a subroutine others use
			MoveCard::Card stamp = read("AntiAir_2nd");
			CHECK(stamp.projectiles.size() == 1 && stamp.projectiles[0].hits.size() == 1);
			CHECK(session.Insert(true, stamp.projectiles[0].hits[0].insertAt, 9154, 40, error) && session.Data(true).size() == size + 8);
			stamp = read("AntiAir_2nd");
			CHECK(MoveCard::Get(stamp.projectiles[0].hits[0], 9154, levels).number == 40 && stamp.Startup() == 22 && session.Data(false) == before);
			char* const loadedObjects = BlockAt(0, true)->file;
			session.Run();
			CHECK(Settle(0) == ScriptHotSwap::State_Swapped && BlockAt(0, true)->file != loadedObjects);
			CHECK(memcmp(BlockAt(0, true)->file, session.Data(true).data(), session.Data(true).size()) == 0);
			session.Reset();
			session.Run();
			CHECK(Settle(0) == ScriptHotSwap::State_Idle && BlockAt(0, true)->file == loadedObjects);
		}

		// A sprite made longer, a hitstun the move did not write: both run, and both go away
		CHECK(session.Begin(0, "es", error) && ScriptHotSwap::CopyBoxes(0, files, error));
		MoveCard::Card card = read("NmlAtk5C");
		const MoveCard::Segment& longest = card.segments[card.LongestSegment(0)];
		const size_t size = session.Data(false).size();
		session.Write(false, longest.offset, longest.length + 4);
		const auto edited = [&](bool own)
		{
			int count = 0;
			for (const ScriptFormat::Block& block : session.Blocks(false))
				count += session.BlockEdited(false, block) && (!own || block.name == "NmlAtk5C");
			return count;
		};
		CHECK(edited(false) == 1 && edited(true) == 1);
		CHECK(!session.Insert(false, card.hits[0].insertAt + 1, 9154, 40, error) && !session.Insert(false, card.hits[0].insertAt, 11087, 40, error));
		CHECK(session.Insert(false, card.hits[0].insertAt, 9154, 40, error) && session.Data(false).size() == size + 8);
		card = read("NmlAtk5C");
		CHECK(card.Startup() == 16 && card.Recovery() == 21 && MoveCard::Get(card.hits[0], 9154, levels).number == 40);
		CHECK(edited(false) == 1 && edited(true) == 1);
		CHECK(session.ReadLoaded(false, card.segments[card.LongestSegment(0)].offset) + 4 == card.segments[card.LongestSegment(0)].length);
		char* const loadedScript = BlockAt(0, false)->file;
		session.Run();
		CHECK(Settle(0) == ScriptHotSwap::State_Swapped && BlockAt(0, false)->file != loadedScript);
		CHECK(memcmp(BlockAt(0, false)->file, session.Data(false).data(), session.Data(false).size()) == 0);
		CHECK(session.SaveAs("Longer", error));
		CHECK(Until([] { const auto p = ScriptLibrary::Get("Longer"); return p && p->errors.empty() && p->files.size() == 1; }));
		session.Reset();
		CHECK(!session.Edited() && session.Data(false).size() == size && edited(false) == 0 && read("NmlAtk5C").Startup() == 12);
		session.Run();
		CHECK(Settle(0) == ScriptHotSwap::State_Idle && BlockAt(0, false)->file == loadedScript);
		session.End();
		g_state = GameState_CharacterSelectionScreen; Frame();
	}

	// Rules
	std::vector<std::string> off;
	for (const SystemRules::Rule& rule : SystemRules::Rules())
		if (!rule.available) off.push_back(rule.key);
	CHECK(off.empty() && SystemRules::Rules().size() == 27);
	const auto memory = [] { return std::string(g_base + 0x172000, g_base + 0x1CF000) + std::string(g_base + 0x5E2720, g_base + 0x5E9000); };
	const std::string pristine = memory();
	SystemRules::Values values;
	CHECK(SystemRules::Parse("; a comment\r\n[rules]\r\nheat_cooldown = 60 ; less\r\ndecay_loss=0,1,2,3,4\nstarter_time = 100,90,80,70,60\nbarrier_regen=32\nlevel_hitstun=1,2,3,4,5,6", values, error) && values.size() == 5);
	SystemRules::Values again;
	CHECK(SystemRules::Parse(SystemRules::Print(values), again, error) && again == values);
	for (const char* bad : { "nothing = 1", "heat_cooldown = 1, 2", "heat_cooldown = fast", "heat_cooldown =", "heat_cooldown", "heat_cooldown = 1\nheat_cooldown = 2",
		"barrier_regen = 128", "heat_cooldown = 99999999999", "level_hitstop = 1,2,3,4,5,-6", "heat_cooldown = 5x", "heat_cooldown = 1," })
		CHECK(!SystemRules::Parse(bad, again, error) && !error.empty());
	SystemRules::Values named;   // default, the rule's own words, yes / no for a switch
	CHECK(SystemRules::Parse("proximity_guard = Extend\nburst_active_flow = yes\nblockstun_burst = no\nheat_cooldown = default", named, error) &&
		named.at("proximity_guard") == std::vector<int>{ 300000 } && named.at("burst_active_flow") == std::vector<int>{ 1 } &&
		named.at("blockstun_burst") == std::vector<int>{ 0 } && named.at("heat_cooldown") == std::vector<int>{ 180 });
	CHECK(SystemRules::Parse("proximity_guard =\nair_ib_options = 1", named, error) && named.at("proximity_guard") == std::vector<int>{ 0 });
	CHECK(!SystemRules::Parse("heat_cooldown = extend", named, error) && !SystemRules::Parse("heat_cooldown = yes", named, error));
	Write(version("Rules") + L"extend.ini", text("heat_cooldown = 60\ndecay_loss = 0,1,2,3,4\nstarter_time = 100,90,80,70,60\nbarrier_danger = 300\nbarrier_regen = 32\n"));
	Write(version("Rules2") + L"extend.ini", text("heat_cooldown = 61\n"));
	Write(version("BadRules") + L"extend.ini", text("heat_cooldown = 1\nnothing = 1\n"));
	CHECK(prepared("Rules")->errors.empty() && prepared("Rules")->files.empty() && !ScriptAgreement::IsZero(prepared("Rules")->digest));
	CHECK(prepared("Rules")->digest != prepared("Rules2")->digest);
	CHECK(prepared("BadRules")->errors.size() == 1 && prepared("BadRules")->rules.empty() && ScriptAgreement::IsZero(prepared("BadRules")->digest));
	const auto changed = [&] { return RuleAt(0x1C1152 + 6) == 60 && RuleAt(0x18CD57 + 3) == -2 && RuleAt(0x1C1849 + 3) == 140 && RuleAt(0x1C0DE4 + 6) == 300 &&
		RuleAt(0x1C46C5 + 6) == 300 && RuleAt(0x1C477E + 6) == 300 && g_base[0x1C471B + 1] == 32; };
	const auto original = [&] { return pristine == memory(); };

	choose("e0", "Rules");
	CHECK(original());                                   // nothing before a battle loads
	StartBattle(2, 3); Frame();
	CHECK(changed() && ScriptPreload::LastBattleWasModified());
	ScriptHotSwap::RequestVersion(ScriptHotSwap::kCommon, "e0", "Rules2");
	CHECK(Settle(2) == ScriptHotSwap::State_Swapped && RuleAt(0x1C1152 + 6) == 61 && RuleAt(0x1C0DE4 + 6) == 900);
	ScriptHotSwap::RequestLoaded(ScriptHotSwap::kCommon);
	CHECK(Settle(2) == ScriptHotSwap::State_Idle && changed());
	g_state = GameState_CharacterSelectionScreen; Frame();
	CHECK(original());
	choose("", "");
	Sleep(3100);   // sooner, it counts as the same load
	StartBattle(2, 3); Frame();
	CHECK(original());
	CHECK(!ScriptPreload::LastBattleWasModified());
	ScriptHotSwap::RequestRules({ { "level_damage", { 1, 2, 3, 4, 5, 6 } } }, "live edit");
	CHECK(ScriptHotSwap::CurrentRules().size() == 1 && original());     // at the next tick
	Frame();
	CHECK(RuleAt(0x172429 + 3) == 1 && RuleAt(0x17244C + 3) == 6 && ScriptHotSwap::GetStatus(2).label == "live edit");
	ScriptHotSwap::RequestRules({ { "level_damage", { 1, 2, 3 } } }, "live edit"); Frame();
	CHECK(ScriptHotSwap::GetStatus(2).state == ScriptHotSwap::State_Failed && RuleAt(0x172429 + 3) == 1);
	ScriptHotSwap::RequestRules({ { "rapid_cancel_cost", { 2500 } }, { "heat_gain", { 361, 201, 91, 51 } }, { "overdrive_regen", { 0, 1, 2 } },
		{ "active_flow_time", { 20 } }, { "active_flow_proration", { 15 } }, { "level_proration", { 76, 81, 86, 90, 93, 95 } }, { "level_guard_crush", { 1, 2, 3, 4, 5, 6 } } }, "live edit");
	Frame();
	const auto param = [](int id) { return *(int*)(g_base + 0x5E2720 + id * 56 + 4); };
	CHECK(RuleAt(0x1B8B1E + 1) == 2500 && RuleAt(0x197818 + 1) == -2500);                       // needed, taken
	CHECK(param(0x1BD) == 361 && param(0x1BE) == 201 && param(0x1BF) == 91 && param(0x1C0) == 51 && param(0x1C1) == 1100);
	CHECK(param(0x1C5) == 0 && RuleAt(0x1CC781 + 1) == 0 && param(0x1C7) == 2 && RuleAt(0x1CC77C + 1) == 2);   // a 0 in the table falls back on the code's
	CHECK(param(0x1CE) == 20 && RuleAt(0x1C36DA + 6) == 1200 && RuleAt(0x1C3C62 + 6) == 1200 && g_base[0x1C1C7C + 3] == 15);
	CHECK(RuleAt(0x1CEE1C + 6) == 76 && RuleAt(0x1CEE4E + 6) == 95 && RuleAt(0x1725B5 + 3) == 1 && RuleAt(0x172429 + 3) == 300);
	g_state = GameState_CharacterSelectionScreen; Frame(); Frame();
	CHECK(original() && ScriptHotSwap::GetStatus(2).label.empty() && ScriptHotSwap::GetStatus(2).state == ScriptHotSwap::State_Idle);

	// A switch: a JMP over the game's whole instruction while on, the game's bytes again when off
	StartBattle(2, 3); Frame();
	CHECK(!SystemRules::Parse("air_ib_options = 2", again, error));
	ScriptHotSwap::RequestRules({ { "air_ib_options", { 1 } }, { "air_tech_options", { 1 } } }, "live edit"); Frame();
	CHECK((unsigned char)g_base[0x178C02] == 0xE9 && memcmp(g_base + 0x178C07, "\x90\x90\x90\x90\x90", 5) == 0);
	CHECK((unsigned char)g_base[0x1B961C] == 0xE9 && memcmp(g_base + 0x1B9621, "\x90\x90\x90\x90\x90", 5) == 0);
	ScriptHotSwap::RequestRules({ { "air_tech_options", { 1 } } }, "live edit"); Frame();
	CHECK((unsigned char)g_base[0x178C02] == 0x81 && (unsigned char)g_base[0x1B961C] == 0xE9);
	ScriptHotSwap::RequestRules({ { "blockstun_burst", { 1 } }, { "proximity_guard", { -1 } }, { "burst_active_flow", { 1 } } }, "live edit"); Frame();
	CHECK((unsigned char)g_base[0x1B961C] == 0x49 && (unsigned char)g_base[0x1B6E5B] == 0xE9 && memcmp(g_base + 0x1B6E60, "\x90\x90\x90\x90\x90", 5) == 0);
	CHECK(RuleAt(0x1CD9C3 + 1) == -1 && RuleAt(0x1CD9E3 + 1) == -1 && RuleAt(0x1B9B8F + 6) == 0 && RuleAt(0x1BAC5F + 6) == 0);
	g_state = GameState_CharacterSelectionScreen; Frame(); Frame();
	CHECK(original());

	// Online: only what was agreed, in the digest, and never in another mode
	g_mode = GameMode_Online; g_agreed = prepared("Rules");
	StartBattle(2, 3); Frame();
	CHECK(changed() && ScriptPreload::LoadedOnlineDigest() == prepared("Rules")->digest);
	g_agreed = nullptr; choose("e0", "Rules");
	StartBattle(2, 3); Frame();
	CHECK(original() && ScriptAgreement::IsZero(ScriptPreload::LoadedOnlineDigest()));
	g_mode = GameMode_ReplayTheater; StartBattle(2, 3); Frame(); CHECK(original());
	g_mode = GameMode_Training;
	g_state = GameState_CharacterSelectionScreen; Frame();
	g_net = 3; g_state = GameState_VersusScreen; ScriptPreload::Update(); CHECK(original());   // a lobby opened since
	g_net = -1; g_state = GameState_CharacterSelectionScreen; Frame();
	choose("", "");

	// The common script, live, then a mirror match
	Bytes objects = file(own(L"e0_scr"), "scr_e0ea.bin");
	int32_t* burst = Damage((char*)objects.data(), objects.size(), "BurstObj");
	CHECK(burst != nullptr);
	if (burst) *burst = 1234;
	Write(version("Burst") + L"scr_e0ea.bin", objects);
	StartBattle(2, 3); Frame();
	char* const common = BlockAt(2, true)->file;
	ScriptHotSwap::RequestVersion(ScriptHotSwap::kCommon, "e0", "Burst");
	CHECK(Settle(2) == ScriptHotSwap::State_Swapped && BlockAt(2, true)->file != common);
	CHECK(*Damage(BlockAt(2, true)->file, objects.size(), "BurstObj") == 1234 && BlockAt(0, false)->file != BlockAt(2, false)->file);
	CHECK(ScriptHotSwap::GetStatus(0).state == ScriptHotSwap::State_Idle && ScriptHotSwap::GetStatus(1).label.empty());
	StartBattle(2, 2); Frame();
	CHECK(ScriptHotSwap::GetStatus(2).label.empty());
	ScriptHotSwap::RequestVersion(ScriptHotSwap::kCommon, "e0", "Burst");
	CHECK(Settle(2) == ScriptHotSwap::State_Swapped);
	Frame();
	CHECK(ScriptHotSwap::GetStatus(2).label == "Burst");
	ScriptTuner::Session session;
	CHECK(session.Begin(ScriptHotSwap::kCommon, "e0", error) && !session.Blocks(true).empty());
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);   // a crash must not take the failures with it
	std::set_terminate([] { printf("FAILED: an exception, in or after the check of line %d\n", g_line); _exit(1); });
	if (argc < 5) return 2;
	MakeGame(argv[1]);
	PlaceRules(argv[4]);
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
	for (const char* file : { "es_scr", "ha_scr", "e0_scr", "es_col", "ha_col", "e0_col" })
	{
		Bytes data;
		const std::wstring name = L"char_" + ScriptLibrary::ToWide(file) + L".pac";
		CHECK(ScriptLibrary::ReadWholeFile(source + L"\\" + name, data));
		Write(L"data\\Char\\" + name, data);
		if (std::string(file) == "es_col")   // rg and jn have none in the test data
			for (const wchar_t* other : { L"rg", L"jn" })
				Write(L"data\\Char\\char_" + std::wstring(other) + L"_col.pac", data);
	}
	CHECK(UnpackArchive(original[0], fpac, error) && ReadEntries(fpac, entries, error));
	script.assign(fpac.begin() + entries[0].offset, fpac.begin() + entries[0].offset + entries[0].size);
	// The game's own 5A takes its damage from its attack level: then its 5B.
	const std::string move = Damage((char*)script.data(), script.size(), "NmlAtk5A") ? "NmlAtk5A" : "NmlAtk5B";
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
	CHECK(GameLoad("rg", got) && ScriptAgreement::IsZero(ScriptPreload::LoadedOnlineDigest()));   // nor the rules set
	g_state = GameState_VersusScreen; ScriptPreload::Update();
	CHECK(ScriptPreload::LoadedOnlineDigest() == edited->digest);
	g_state = GameState_CharacterSelectionScreen;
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

	SystemTests();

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
