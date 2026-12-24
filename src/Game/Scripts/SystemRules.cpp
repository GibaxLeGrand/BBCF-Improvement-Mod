#include "SystemRules.h"

#include "Core/logger.h"
#include "Core/utils.h"

#include <Windows.h>

#include <algorithm>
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

		struct Entry
		{
			Rule rule;
			std::vector<Place> places;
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

		bool Check(const Entry& entry)
		{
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
