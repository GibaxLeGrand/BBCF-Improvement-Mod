#include "SystemRules.h"

#include "Core/logger.h"
#include "Core/utils.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace SystemRules
{
	namespace
	{
		// One number in BBCF.exe: the bytes of its instruction before it, then the number.
		struct Place
		{
			uintptr_t rva;
			std::vector<unsigned char> before;
			int size;        // 4, or 1 for a push of a small number
			int base, sign;  // stored = base + sign * value
			int value;       // which of the rule's numbers
		};

		// A switch: on, the game's instruction at rva becomes a 5-byte JMP to hook (then NOPs), and the
		// hook does that instruction itself before jumping back after it. Off: the game's bytes.
		struct Splice
		{
			uintptr_t rva;
			std::vector<unsigned char> original;   // whole instructions, 5 bytes or more
			void* hook;
		};

		struct Entry
		{
			Rule rule;
			std::vector<Place> places;
			std::vector<Splice> splices;   // on when the rule's number is not 0
		};

		std::vector<Entry> g_entries;
		std::vector<Rule> g_rules;
		Values g_running, g_battle;

		int32_t ReadPlace(const Place& place)
		{
			const char* at = GetBbcfBaseAdress() + place.rva + place.before.size();
			if (place.size == 1)
				return *reinterpret_cast<const signed char*>(at);
			int32_t value;
			memcpy(&value, at, sizeof(value));
			return value;
		}

		bool WritePlace(const Place& place, int value)
		{
			const int32_t stored = place.base + place.sign * value;
			if (ReadPlace(place) == stored)
				return true;
			char* at = GetBbcfBaseAdress() + place.rva + place.before.size();
			DWORD old;
			if (!VirtualProtect(at, place.size, PAGE_EXECUTE_READWRITE, &old))
				return false;
			memcpy(at, &stored, place.size);
			VirtualProtect(at, place.size, old, &old);
			FlushInstructionCache(GetCurrentProcess(), at, place.size);
			return true;
		}

		bool WriteSplice(const Splice& splice, bool on)
		{
			std::vector<unsigned char> bytes = splice.original;
			char* at = GetBbcfBaseAdress() + splice.rva;
			if (on)
			{
				const int32_t jump = (int32_t)(reinterpret_cast<uintptr_t>(splice.hook) - reinterpret_cast<uintptr_t>(at + 5));
				std::fill(bytes.begin(), bytes.end(), (unsigned char)0x90);
				bytes[0] = 0xE9;
				memcpy(&bytes[1], &jump, sizeof(jump));
			}
			if (memcmp(at, bytes.data(), bytes.size()) == 0)
				return true;
			DWORD old;
			if (!VirtualProtect(at, bytes.size(), PAGE_EXECUTE_READWRITE, &old))
				return false;
			memcpy(at, bytes.data(), bytes.size());
			VirtualProtect(at, bytes.size(), old, &old);
			FlushInstructionCache(GetCurrentProcess(), at, bytes.size());
			return true;
		}

		// What ResetAirJumpCount (22000) and ResetAirDashCount (22002) do: +0x227C = +0x51E8 (air
		// jumps left = the most) and +0x2280 = +0x51EC (air dashes).
		void __stdcall GiveBackAirOptions(char* player)
		{
			*reinterpret_cast<int32_t*>(player + 0x227C) = *reinterpret_cast<int32_t*>(player + 0x51E8);
			*reinterpret_cast<int32_t*>(player + 0x2280) = *reinterpret_cast<int32_t*>(player + 0x51EC);
		}

		// air_ib_options. Hit processing (0x00578900) has just found that the defender (edi) instant
		// blocked: the timer from its guard input (+0x5AC4) was 7 or less (0x00578B15). At 0x00578C02
		// the game marks it, or dword ptr [edi+25Ch], 8000000h. In the air, the defender then gets
		// its air options back, as after an air tech. Nothing branches into 0x00578C03..0x00578C0B;
		// the hook jumps back, it never returns.
		const uintptr_t kInstantBlockMark = 0x178C02;
		DWORD g_instantBlockBack = 0;

		void __stdcall AirInstantBlock(char* defender)
		{
			if (*reinterpret_cast<int32_t*>(defender + 0x26C) > 0)   // position_y: in the air
				GiveBackAirOptions(defender);
		}

		__declspec(naked) void AirInstantBlockHook()
		{
			__asm
			{
				pushad
				push edi
				call AirInstantBlock
				popad
				or dword ptr[edi + 25Ch], 8000000h   // the game's instruction
				jmp[g_instantBlockBack]
			}
		}

		// air_tech_options. The tech check (0x005B8EC0, every frame of a character that can tech) has
		// decided on an air tech for ebx; at 0x005B961C the direction pressed (1 to 9) picks the state:
		// dec ecx / cmp ecx, 8 / ja 0x005B96D8 (CmnActUkemiAirN), then a table sends 1 4 7 to AirB,
		// 3 6 9 to AirF, 2 5 8 to AirN. Every way out of here is one of the three, and ebx gets its air
		// options back first, what Extend did by script at the start of the three states. Nothing
		// branches into 0x005B961D..0x005B9625; the hook jumps back, it never returns.
		const uintptr_t kAirTechChoice = 0x1B961C;
		DWORD g_airTechBack = 0, g_airTechNeutral = 0;

		__declspec(naked) void AirTechHook()
		{
			__asm
			{
				pushad
				push ebx
				call GiveBackAirOptions
				popad
				dec ecx                              // the game's three instructions
				cmp ecx, 8
				ja neutral
				jmp[g_airTechBack]
			neutral:
				jmp[g_airTechNeutral]
			}
		}

		// blockstun_burst. The burst check (0x005B6E20) runs every frame in blockstun too, after the Overdrive
		// check (0x005B8380, A+B+C+D, which the game allows in blockstun) and the Counter Assault one. It refuses
		// twice there: while guarding (+0x25C bit 0x800000, set each frame by 0x005B77D0 while back is held) at
		// 0x005B6E5B, and outside hitstun at 0x005B6FE7. Past its first checks (0x005C2610: a burst left, not
		// already bursting...), the hook takes the place of the guard test: in blockstun (+0x2274), with D and
		// exactly two of A, B, C held, it goes straight to the burst (0x005B6FF0, air or ground there), with ebx
		// (what the function returns) at 1 and ebx, edi pushed as 0x005B6E67 does, for the epilogue at
		// 0x005B702C. Otherwise it runs the guard test and goes on to the jne at 0x005B6E65; nothing branches
		// into 0x005B6E5C..0x005B6E64.
		// Buttons: +0x1E738 A, +0x1E73C B, +0x1E740 C, +0x1E744 D of the owner at +0x1E8 (0x005CA9E7..): 1 the frame
		// it is pressed, +1 each frame it stays held, 0 once released. So A+B held for Barrier, then D, bursts:
		// the burst is above Barrier. D must have been pressed 2 to 30 frames ago: the frame after, so that
		// A+B+C+D with C a frame late is still the Overdrive (checked first, every frame), and up to 30 so that
		// a D pressed during the block's hitstop still counts once it ends.
		const uintptr_t kBurstGuardTest = 0x1B6E5B;
		DWORD g_burstGuardBack = 0, g_burstStart = 0;

		int __stdcall BlockstunBurst(const char* player)
		{
			if (*reinterpret_cast<const int32_t*>(player + 0x2274) <= 0 || (*reinterpret_cast<const uint32_t*>(player + 0x25C) & 4))
				return 0;   // not in blockstun, or in hitstun where the game's own burst is
			const char* owner = *reinterpret_cast<const char* const*>(player + 0x1E8);
			if (!owner)
				return 0;
			int32_t frames[4];
			for (int button = 0; button < 4; ++button)
				frames[button] = *reinterpret_cast<const int32_t*>(owner + 0x1E738 + button * 4);
			return frames[3] >= 2 && frames[3] <= 30 && (frames[0] >= 1) + (frames[1] >= 1) + (frames[2] >= 1) == 2;
		}

		__declspec(naked) void BlockstunBurstHook()
		{
			__asm
			{
				pushad
				push esi
				call BlockstunBurst
				test eax, eax
				popad
				jnz burst
				test dword ptr[esi + 25Ch], 800000h   // the game's instruction; its jne follows
				jmp[g_burstGuardBack]
			burst:
				push ebx
				push edi
				mov ebx, 1
				jmp[g_burstStart]
			}
		}

		bool Check(const Entry& entry)
		{
			for (const Splice& splice : entry.splices)
				if (memcmp(GetBbcfBaseAdress() + splice.rva, splice.original.data(), splice.original.size()) != 0)
				{
					LOG(0, "[Scripts] rule %s: BBCF.exe is not as expected at %08X\n", entry.rule.key.c_str(), (unsigned)splice.rva);
					return false;
				}
			for (const Place& place : entry.places)
				if (memcmp(GetBbcfBaseAdress() + place.rva, place.before.data(), place.before.size()) != 0 ||
					ReadPlace(place) != place.base + place.sign * entry.rule.original[place.value])
				{
					LOG(0, "[Scripts] rule %s: BBCF.exe is not as expected at %08X\n", entry.rule.key.c_str(), (unsigned)place.rva);
					return false;
				}
			return true;
		}

		// mov dword ptr [ebp + frame], number
		Place Local(uintptr_t rva, int frame, int value, int base = 0, int sign = 1)
		{
			return { rva, { 0xC7, 0x45, (unsigned char)frame }, 4, base, sign, value };
		}

		// mov dword ptr [ebx, esi or edi + field], number
		Place Field(uintptr_t rva, unsigned char reg, uint32_t field, int value = 0, int sign = 1)
		{
			return { rva, { 0xC7, reg, (unsigned char)field, (unsigned char)(field >> 8), (unsigned char)(field >> 16), (unsigned char)(field >> 24) }, 4, 0, sign, value };
		}

		// The game's table of parameters: 56 bytes each, the number at +4 (getter 0x004D1F30, filled
		// at start by 0x004D1B00). It is data, so there are no instruction bytes to check.
		Place Param(int id, int value)
		{
			return { 0x5E2724u + id * 56, {}, 4, 0, 1, value };
		}

		void Add(const char* key, const char* about, std::vector<int> original, int low, int high, std::vector<Place> places)
		{
			Entry entry;
			entry.rule.key = key;
			entry.rule.about = about;
			entry.rule.original = std::move(original);
			entry.rule.low = low;
			entry.rule.high = high;
			entry.places = std::move(places);
			g_entries.push_back(std::move(entry));
		}

		// Seven bytes each, one after another, into [ebp-1Ch] .. [ebp-8].
		void AddLevels(const char* key, const char* about, std::vector<int> original, int low, int high, uintptr_t rva)
		{
			std::vector<Place> places;
			for (int level = 0; level < 6; ++level)
				places.push_back(Local(rva + level * 7, -0x1C + level * 4, level));
			Add(key, about, std::move(original), low, high, std::move(places));
		}

		void Build()
		{
			// What a hit does when its move does not say (getters 0x005721A0..0x00572BC0 on the
			// attacker's hit fields).
			AddLevels("level_damage", "damage, attack level 0 to 5", { 300, 300, 500, 700, 800, 1000 }, 0, 10000, 0x172429);
			AddLevels("level_hitstop", "hitstop, attack level 0 to 5", { 8, 9, 10, 11, 12, 13 }, 0, 60, 0x172755);
			{
				std::vector<Place> places;
				for (int level = 0; level < 6; ++level)
					places.push_back({ 0x550784u + level * 4, {}, 4, 0, 1, level });
				Add("level_hitstun", "ground hitstun, attack level 0 to 5 (counter hit: x1.2 + 2)",
					{ 10, 12, 14, 17, 19, 21 }, 1, 200, places);
			}
			AddLevels("level_untech", "air untechable time, attack level 0 to 5 (counter hit: x1.6 + 4)", { 10, 12, 14, 17, 19, 21 }, 1, 200, 0x1721B5);
			AddLevels("level_blockstun", "blockstun, attack level 0 to 5", { 9, 11, 13, 16, 18, 20 }, 1, 200, 0x172645);
			AddLevels("level_air_push_x", "air pushback, attack level 0 to 5", { 5000, 5100, 5300, 5400, 5500, 5600 }, -100000, 100000, 0x172AE3);
			AddLevels("level_air_push_y", "air launch height, attack level 0 to 5", { 23000, 24000, 25000, 26000, 27000, 28000 }, -100000, 100000, 0x172B63);
			// 0x0058CD1F: { up to this time, add this, 0 } five times, on the combo time +0x5794.
			Add("decay_time", "combo time (frames) up to which each decay step lasts, steps 1 to 4", { 120, 300, 480, 660 }, 0, 9998,
				{ Local(0x18CD26, -0x40, 0), Local(0x18CD3B, -0x34, 1), Local(0x18CD50, -0x28, 2), Local(0x18CD65, -0x1C, 3) });
			Add("decay_loss", "hitstun and untechable time lost at each decay step, steps 1 to 5", { 0, 2, 5, 10, 9999 }, 0, 9999,
				{ Local(0x18CD2D, -0x3C, 0, 0, -1), Local(0x18CD42, -0x30, 1, 0, -1), Local(0x18CD57, -0x24, 2, 0, -1),
					Local(0x18CD6C, -0x18, 3, 0, -1), Local(0x18CD81, -0x0C, 4, 0, -1) });
			// 0x005C189A: combo time starts at 240 - table[starter].
			Add("starter_time", "combo time a starter begins with: very short, short, normal, long, very long", { 240, 120, 60, 0, 0 }, 0, 9999,
				{ Local(0x1C1849, -0x18, 0, 240, -1), Local(0x1C1850, -0x14, 1, 240, -1), Local(0x1C1857, -0x10, 2, 240, -1),
					Local(0x1C185E, -0x0C, 3, 240, -1), Local(0x1C1865, -0x08, 4, 240, -1) });
			Add("heat_cooldown", "frames of reduced Heat gain after spending 25 or more", { 180 }, 0, 9999, { Field(0x1C1152, 0x83, 0x5ADC) });
			Add("barrier_danger", "frames of Danger after the Barrier runs out", { 900 }, 1, 9999,
				{ Field(0x1C0DE4, 0x86, 0x5B0C), Field(0x1C46C5, 0x83, 0x5B0C), Field(0x1C477E, 0x83, 0x5B0C) });
			Add("barrier_regen", "Barrier regained every 10 frames, out of 10000", { 16 }, 0, 127, { { 0x1C471B, { 0x6A }, 1, 0, 1, 0 } });
			// The table's number wins; the instruction's is what is left when the table says 0.
			Add("overdrive_regen", "Overdrive regained every frame, out of 100000: health above 50%, above 35%, below", { 10, 15, 20 }, 0, 10000,
				{ Param(0x1C5, 0), Param(0x1C6, 1), Param(0x1C7, 2), { 0x1CC781, { 0xBF }, 4, 0, 1, 0 }, { 0x1CC76B, { 0xB8 }, 4, 0, 1, 1 }, { 0x1CC77C, { 0xB8 }, 4, 0, 1, 2 } });
			AddLevels("level_guard_crush", "guard crush time, attack level 0 to 5", { 16, 18, 20, 22, 24, 26 }, 1, 200, 0x1725B5);
			{
				std::vector<Place> places;
				for (int level = 0; level < 6; ++level)
					places.push_back(Field(0x1CEE1C + level * 10, 0x87, 0x5214 + level * 4, level));
				Add("level_proration", "combo proration (%), attack level 0 to 5, from the next round", { 75, 80, 85, 89, 92, 94 }, 0, 200, places);
			}
			Add("heat_gain", "Heat gain: attacker on hit, defender on hit, attacker on block, defender on block", { 360, 200, 90, 50 }, 0, 1000,
				{ Param(0x1BD, 0), Param(0x1BE, 1), Param(0x1BF, 2), Param(0x1C0, 3) });
			Add("heat_low_health", "Heat gained every frame below 30% health, in thousandths of 0.01 Heat", { 1100 }, 0, 40000, { Param(0x1C1, 0) });
			// What it needs, then what it takes.
			Add("rapid_cancel_cost", "Heat a Rapid Cancel needs and takes, out of 10000", { 5000 }, 0, 10000,
				{ { 0x1B8B1E, { 0x3D }, 4, 0, 1, 0 }, { 0x197818, { 0x68 }, 4, 0, -1, 0 } });
			Add("active_flow_time", "how long Active Flow lasts, in seconds", { 10 }, 1, 500,
				{ Param(0x1CE, 0), Field(0x1C36DA, 0x83, 0x200D8, 0, 60), Field(0x1C3C62, 0x83, 0x200D8, 0, 60) });
			Add("active_flow_proration", "added to the proration (%) of hits made in Active Flow", { 10 }, 0, 100, { { 0x1C1C7C, { 0x83, 0x45, 0xC4 }, 1, 0, 1, 0 } });
			Add("active_flow_overdrive", "Overdrive regained in Active Flow, in tenths of the normal speed", { 40 }, 0, 1000,
				{ Param(0x1CC, 0), { 0x1CC72C, { 0xBF }, 4, 0, 1, 0 } });
			g_instantBlockBack = (DWORD)(GetBbcfBaseAdress() + kInstantBlockMark + 10);
			Add("air_ib_options", "1: an instant block in the air gives back the air jumps and air dashes, as an air tech does", { 0 }, 0, 1, {});
			g_entries.back().splices.push_back({ kInstantBlockMark, { 0x81, 0x8F, 0x5C, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08 }, (void*)AirInstantBlockHook });
			g_airTechBack = (DWORD)(GetBbcfBaseAdress() + kAirTechChoice + 10);
			g_airTechNeutral = (DWORD)(GetBbcfBaseAdress() + 0x1B96D8);
			Add("air_tech_options", "1: an air tech gives back the air jumps and air dashes", { 0 }, 0, 1, {});
			g_entries.back().splices.push_back({ kAirTechChoice, { 0x49, 0x83, 0xF9, 0x08, 0x0F, 0x87, 0xB2, 0x00, 0x00, 0x00 }, (void*)AirTechHook });
			g_burstGuardBack = (DWORD)(GetBbcfBaseAdress() + kBurstGuardTest + 10);
			g_burstStart = (DWORD)(GetBbcfBaseAdress() + 0x1B6FF0);
			Add("blockstun_burst", "1: in blockstun, D with two of A, B, C held bursts, above Barrier (A+B+C+D there stays the Overdrive)", { 0 }, 0, 1, {});
			g_entries.back().splices.push_back({ kBurstGuardTest, { 0xF7, 0x86, 0x5C, 0x02, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00 }, (void*)BlockstunBurstHook });
			// Every frame (0x005CC490), an opponent's object with an attack out (+0x254 bit 0x100) nearer than
			// this across (0x005CD9C3) and up (0x005CD9E3) marks the player (+0x260 bit 4), and 0x005C1470
			// reads that for the guard to start, or go on, while holding back. 0 or less: never.
			Add("proximity_guard", "distance at which an attack makes the defender guard, across and up, 1000 = 1 pixel; 0 or less: never", { 400000 }, -10000000, 10000000,
				{ { 0x1CD9C3, { 0x3D }, 4, 0, 1, 0 }, { 0x1CD9E3, { 0x3D }, 4, 0, 1, 0 } });
			g_entries.back().rule.words = { { "extend", { 300000 } }, { "", { 0 } } };
			// A burst (CmnActBurstBegin 0x005BABC0, CmnActAirBurstBegin 0x005B9AF0) resets the Active Flow
			// progress (0x005C3870), then forbids Active Flow for the round: mov dword ptr [ebx+200ECh], 1.
			Add("burst_active_flow", "1: a burst only resets the Active Flow progress, it no longer forbids Active Flow for the round", { 0 }, 0, 1,
				{ { 0x1B9B8F, { 0xC7, 0x83, 0xEC, 0x00, 0x02, 0x00 }, 4, 1, -1, 0 }, { 0x1BAC5F, { 0xC7, 0x83, 0xEC, 0x00, 0x02, 0x00 }, 4, 1, -1, 0 } });
			for (Entry& entry : g_entries)
				if (entry.rule.original.size() == 1 && entry.rule.low == 0 && entry.rule.high == 1)
					entry.rule.words = { { "yes", { 1 } }, { "no", { 0 } } };
		}

		const std::vector<Entry>& Entries()
		{
			// Once, before anything was written.
			static const bool built = []
			{
				Build();
				for (Entry& entry : g_entries)
				{
					entry.rule.available = Check(entry);
					g_rules.push_back(entry.rule);
				}
				return true;
			}();
			(void)built;
			return g_entries;
		}

		std::string Trim(const std::string& text)
		{
			const size_t first = text.find_first_not_of(" \t\r");
			return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
		}

		bool ReadNumber(const std::string& text, int& out)
		{
			char* end = nullptr;
			const long value = strtol(text.c_str(), &end, 10);
			out = (int)value;
			return !text.empty() && *end == 0 && value > INT_MIN && value < INT_MAX;
		}

		// default (the game's own) or one of the rule's words, in place of the numbers.
		bool Named(const std::string& key, std::string value, std::vector<int>& numbers)
		{
			std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return (char)tolower(c); });
			const auto& rules = Rules();
			const auto rule = std::find_if(rules.begin(), rules.end(), [&](const Rule& r) { return r.key == key; });
			if (rule == rules.end())
				return false;
			const auto word = rule->words.find(value);
			if (value != "default" && word == rule->words.end())
				return false;
			numbers = value == "default" ? rule->original : word->second;
			return true;
		}

		// The first thing wrong with a set, or empty.
		std::string Problem(const Values& values)
		{
			const auto& rules = Rules();
			for (const auto& item : values)
			{
				const auto rule = std::find_if(rules.begin(), rules.end(), [&](const Rule& r) { return r.key == item.first; });
				if (rule == rules.end())
					return "there is no rule " + item.first;
				if (!rule->available)
					return item.first + " is not available on this version of the game";
				if (item.second.size() != rule->original.size())
					return item.first + " takes " + std::to_string(rule->original.size()) + " number(s)";
				for (int value : item.second)
					if (value < rule->low || value > rule->high)
						return item.first + " goes from " + std::to_string(rule->low) + " to " + std::to_string(rule->high);
			}
			return std::string();
		}

		bool WriteAll(const Values& values)
		{
			bool ok = true;
			for (const Entry& entry : Entries())
			{
				if (!entry.rule.available)
					continue;
				const auto set = values.find(entry.rule.key);
				const std::vector<int>& numbers = set != values.end() ? set->second : entry.rule.original;
				for (const Place& place : entry.places)
					ok = WritePlace(place, numbers[place.value]) && ok;
				for (const Splice& splice : entry.splices)
					ok = WriteSplice(splice, numbers[0] != 0) && ok;
			}
			return ok;
		}
	}

	const std::vector<Rule>& Rules()
	{
		Entries();
		return g_rules;
	}

	bool Parse(const std::string& text, Values& out, std::string& error)
	{
		out.clear();
		size_t at = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
		while (at < text.size())
		{
			const size_t end = (std::min)(text.find('\n', at), text.size());
			std::string line = text.substr(at, end - at);
			at = end + 1;
			line = Trim(line.substr(0, line.find_first_of(";#")));
			if (line.empty() || line[0] == '[')
				continue;
			const size_t equals = line.find('=');
			const std::string key = Trim(line.substr(0, equals));
			if (equals == std::string::npos || out.count(key))
			{
				error = equals == std::string::npos ? "not a rule: " + line : key + " is there twice";
				return false;
			}
			std::vector<int>& numbers = out[key];
			std::string rest = line.substr(equals + 1);
			if (Named(key, Trim(rest), numbers))
				continue;
			for (size_t from = 0; from <= rest.size();)
			{
				const size_t comma = (std::min)(rest.find(',', from), rest.size());
				int number;
				if (!ReadNumber(Trim(rest.substr(from, comma - from)), number))
				{
					error = key + ": numbers separated by commas are expected";
					return false;
				}
				numbers.push_back(number);
				from = comma + 1;
			}
		}
		error = Problem(out);
		return error.empty();
	}

	std::string Print(const Values& values)
	{
		std::string text;
		for (const auto& item : values)
		{
			text += item.first + " = ";
			for (size_t i = 0; i < item.second.size(); ++i)
				text += (i ? ", " : "") + std::to_string(item.second[i]);
			text += "\r\n";
		}
		return text;
	}

	bool Apply(const Values& values, std::string& error)
	{
		if (values == g_running)
			return true;
		error = Problem(values);
		if (!error.empty())
			return false;
		if (!WriteAll(values))
		{
			WriteAll(g_running);
			error = "Windows refused the change";
			return false;
		}
		g_running = values;
		LOG(1, "[Scripts] system rules: %u changed\n", (unsigned)values.size());
		return true;
	}

	const Values& Running() { return g_running; }

	bool ApplyForBattle(const Values& values, std::string& error)
	{
		const bool ok = Apply(values, error);
		g_battle = ok ? values : g_running;
		return ok;
	}

	const Values& OfBattle() { return g_battle; }
}
