// The parts of the script versions that need neither the game nor Windows. See README.md.
//   script_tests <opcode_sizes.txt> [folder with char_XX_scr.pac files]
#include "Game/Scripts/MoveCard.h"
#include "Game/Scripts/ScriptAgreement.h"
#include "Game/Scripts/ScriptFormat.h"
#include "Game/Scripts/ScriptTuner.h"

#define NOMINMAX
#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using namespace ScriptFormat;

static int g_failed = 0, g_run = 0;
#define CHECK(x) do { ++g_run; if (!(x)) { ++g_failed; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static OpcodeSizes g_sizes;

static void Put(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((unsigned char)(v >> (8 * i))); }
static void PutName(Bytes& b, const std::string& s, size_t n = 32) { for (size_t i = 0; i < n; ++i) b.push_back(i < s.size() ? s[i] : 0); }

struct TestBlock { std::string name; bool sub; int damage; };

static Bytes MakeScript(const std::vector<TestBlock>& blocks)
{
	Bytes code, file;
	std::vector<std::pair<std::string, uint32_t>> index;
	for (const TestBlock& b : blocks)
	{
		if (!b.sub) index.push_back({ b.name, (uint32_t)code.size() });
		Put(code, b.sub ? 8 : 0); PutName(code, b.name);
		Put(code, 9003); Put(code, b.damage);
		Put(code, b.sub ? 9 : 1);
	}
	Put(file, (uint32_t)index.size());
	for (auto& e : index) { PutName(file, e.first); Put(file, e.second); }
	file.insert(file.end(), code.begin(), code.end());
	return file;
}

static Bytes MakePac(const std::vector<std::pair<std::string, Bytes>>& files)
{
	Bytes pac = { 'F', 'P', 'A', 'C' };
	const uint32_t start = 0x20 + 0x20 * (uint32_t)files.size();
	Bytes dir, body;
	for (size_t i = 0; i < files.size(); ++i)
	{
		PutName(dir, files[i].first, 16); Put(dir, (uint32_t)i); Put(dir, (uint32_t)body.size()); Put(dir, (uint32_t)files[i].second.size()); Put(dir, 0);
		body.insert(body.end(), files[i].second.begin(), files[i].second.end());
		body.resize((body.size() + 15) & ~(size_t)15);
	}
	Put(pac, start); Put(pac, start + (uint32_t)body.size()); Put(pac, (uint32_t)files.size()); Put(pac, 1); Put(pac, 16); Put(pac, 0); Put(pac, 0);
	pac.insert(pac.end(), dir.begin(), dir.end());
	pac.insert(pac.end(), body.begin(), body.end());
	return pac;
}

static bool Parses(const Bytes& b, std::string* why = nullptr)
{
	Script s; std::string e;
	const bool ok = ParseScript(b.data(), b.size(), g_sizes, s, e);
	if (why) *why = e;
	return ok;
}

static void TestScripts()
{
	const Bytes a = MakeScript({ { "PreInit", false, 0 }, { "Sub", true, 1 }, { "NmlAtk5A", false, 300 } });
	const Bytes b = MakeScript({ { "PreInit", false, 0 }, { "Sub", true, 2 }, { "NmlAtk5A", false, 300 }, { "New", false, 5 } });
	Script sa, sb; std::string e;
	CHECK(ParseScript(a.data(), a.size(), g_sizes, sa, e) && sa.blocks.size() == 3);
	CHECK(ParseScript(b.data(), b.size(), g_sizes, sb, e));
	CHECK(sa.Find("Sub", true) && !sa.Find("Sub", false));
	const Difference d = Compare(a.data(), sa, b.data(), sb);
	CHECK(d.changed == std::vector<std::string>{ "sub:Sub" } && d.added == std::vector<std::string>{ "New" } && d.removed.empty());
	CHECK(Compare(b.data(), sb, a.data(), sa).removed == std::vector<std::string>{ "New" });
	CHECK(Compare(a.data(), sa, a.data(), sa).Empty());

	const Bytes twice = MakeScript({ { "PreInit", false, 0 }, { "Same", false, 1 }, { "Same", false, 2 } });
	Script st; CHECK(ParseScript(twice.data(), twice.size(), g_sizes, st, e) && Compare(twice.data(), st, twice.data(), st).Empty());
	Bytes ends = a; Put(ends, 1); CHECK(Parses(ends));                                   // a second end
	Bytes padded = a; padded.resize(a.size() + 12); CHECK(Parses(padded));
	Bytes bad = a; bad.resize(a.size() - 4); CHECK(!Parses(bad));                      // no end
	bad = a; bad.resize(a.size() - 6); CHECK(!Parses(bad));                             // cut command
	bad = a; bad[4 + 32] = 4; CHECK(!Parses(bad));                                       // index into a state
	bad = a; bad[4 + 32 + 3] = 0xFF; CHECK(!Parses(bad));                                // index past the end
	bad = a; bad[0] = 0xFF; bad[3] = 0xFF; CHECK(!Parses(bad));                          // absurd count
	bad = a; bad[sa.blocks[2].offset + 36 + 1] = 0xFF; CHECK(!Parses(bad, &e) && e.find("unknown command") == 0);
	CHECK(!Parses(Bytes()) && !Parses(Bytes(3)));
	// No input, however damaged, may read out of bounds (run under /fsanitize=address).
	srand(1);
	for (int i = 0; i < 200000; ++i)
	{
		Bytes f = i & 1 ? a : b;
		for (int n = 1 + rand() % 4; n; --n) f[rand() % f.size()] = (unsigned char)rand();
		if (rand() % 4 == 0) f.resize(rand() % f.size());
		Parses(f);
	}
	OpcodeSizes sizes;
	const uint32_t unsorted[] = { 0, 36, 8, 36, 1, 4, 9, 4 }, odd[] = { 0, 36, 1, 4, 8, 36, 9, 5 }, good[] = { 0, 36, 1, 4, 8, 36, 9, 4 };
	CHECK(!sizes.Load(unsorted, 4) && !sizes.Load(odd, 4) && !sizes.IsLoaded() && sizes.Load(good, 4) && sizes.SizeOf(7) == 0);
}

static void TestArchives()
{
	const Bytes main = MakeScript({ { "PreInit", false, 0 } }), objects = MakeScript({ { "Shot", false, 9 } });
	const Bytes pac = MakePac({ { "scr_rg.bin", main }, { "scr_rgea.bin", objects } });
	Bytes packed, plain, out; std::string e;
	CHECK(PackArchive(pac, packed, e) && UnpackArchive(packed, plain, e) && plain == pac);
	CHECK(UnpackArchive(pac, plain, e) && plain == pac);
	CHECK(ReplaceEntries(pac, {}, out, e) && out == pac);
	const Bytes bigger = MakeScript({ { "PreInit", false, 0 }, { "More", false, 1 }, { "Again", false, 2 } });
	CHECK(ReplaceEntries(pac, { { "scr_rg.bin", bigger } }, out, e));
	std::vector<PacEntry> entries;
	CHECK(ReadEntries(out, entries, e) && entries.size() == 2);
	CHECK(Bytes(out.begin() + entries[0].offset, out.begin() + entries[0].offset + entries[0].size) == bigger);
	CHECK(Bytes(out.begin() + entries[1].offset, out.begin() + entries[1].offset + entries[1].size) == objects);
	CHECK(!ReplaceEntries(pac, { { "scr_jn.bin", bigger } }, out, e));
	Bytes bad = packed; bad[8] ^= 4; CHECK(!UnpackArchive(bad, plain, e));
	bad = packed; bad.resize(bad.size() - 3); CHECK(!UnpackArchive(bad, plain, e));
	srand(2);
	for (int i = 0; i < 50000; ++i)
	{
		Bytes f = i & 1 ? packed : pac;
		f[rand() % 0x60] = (unsigned char)rand();
		if (UnpackArchive(f, plain, e)) { ReadEntries(plain, entries, e); ReplaceEntries(plain, { { "scr_rg.bin", bigger } }, out, e); }
	}
}

static void TestAgreement()
{
	typedef ScriptAgreement::Digest Digest;
	Digest v1 = {}, v2 = {}, none = {}; v1[0] = 1; v2[31] = 1;
	// Two sides, each message taking `delay` ms. Returns when each agreed (0 = never).
	const auto play = [](const Digest& a, const Digest& b, uint64_t delay, uint64_t bStarts, uint64_t at[2])
	{
		ScriptAgreement side[2];
		struct Mail { uint64_t due; int to; ScriptAgreement::Wire wire; };
		std::vector<Mail> mail;
		at[0] = at[1] = 0;
		for (uint64_t now = 1; now < 20000; now += 16)
		{
			if (!side[0].Active()) side[0].Begin(2, a);
			if (now >= bStarts && !side[1].Active()) side[1].Begin(1, b);
			for (size_t i = 0; i < mail.size();)
				if (mail[i].due <= now) { side[mail[i].to].Receive(mail[i].to ? 1 : 2, mail[i].wire, now); mail.erase(mail.begin() + i); }
				else ++i;
			for (int s = 0; s < 2; ++s)
			{
				if (side[s].ShouldSend(now, true)) mail.push_back({ now + delay, 1 - s, side[s].Compose(now) });
				if (!at[s] && side[s].Agreed(now)) at[s] = now;
			}
		}
	};
	uint64_t at[2];
	play(v1, v1, 50, 1, at); CHECK(at[0] && at[1]);
	play(v1, v1, 300, 6000, at); CHECK(at[0] > 6000 && at[1] > 6000 && (at[0] > at[1] ? at[0] - at[1] : at[1] - at[0]) <= 1400);
	play(v1, v2, 50, 1, at); CHECK(!at[0] && !at[1]);
	play(none, none, 50, 1, at); CHECK(!at[0] && !at[1]);
	play(v1, none, 50, 1, at); CHECK(!at[0] && !at[1]);

	ScriptAgreement a; a.Begin(2, v1);
	ScriptAgreement::Wire w = {}; w.protocol = ScriptAgreement::kProtocol;
	memcpy(w.offer, v1.data(), 32);
	CHECK(a.Receive(2, w, 10) && !a.Agreed(100000));       // same offer, but it has not heard ours
	memcpy(w.echo, v1.data(), 32);
	CHECK(!a.Receive(3, w, 20));                             // someone else
	CHECK(a.Receive(2, w, 20) && !a.Agreed(1519) && a.Agreed(1520) && !a.Agreed(9000));  // gone silent
	a.SetLoaded(v1); CHECK(!a.LoadMismatch());
	w.hasLoaded = 1; a.Receive(2, w, 30); CHECK(a.LoadMismatch());
	memcpy(w.loaded, v1.data(), 32); a.Receive(2, w, 40); CHECK(!a.LoadMismatch());
	w.protocol = 9; CHECK(!a.Receive(2, w, 50));
}

static void TestTuner()
{
	size_t count;
	const ScriptTuner::Command* commands = ScriptTuner::Commands(count);
	for (size_t i = 0; i < count; ++i)
	{
		const auto& c = commands[i];
		if (g_sizes.SizeOf(c.opcode) != 4u + 4 * (c.first + c.count))
			printf("  %u %s: %u bytes in the game's table\n", c.opcode, c.name, g_sizes.SizeOf(c.opcode));
		CHECK(g_sizes.SizeOf(c.opcode) >= 4u + 4 * (c.first + c.count));
		CHECK(i == 0 || commands[i - 1].opcode < c.opcode);
		CHECK(ScriptTuner::FindCommand(c.opcode) == &c);
	}
	CHECK(!ScriptTuner::FindCommand(3));
}

// A state written command by command.
struct Writer
{
	Bytes code;
	Writer& Op(uint32_t op, const std::vector<int>& args = {}) { Put(code, op); for (int a : args) Put(code, (uint32_t)a); return *this; }
	Writer& Named(uint32_t op, const std::string& name, const std::vector<int>& args = {}) { Put(code, op); PutName(code, name); for (int a : args) Put(code, (uint32_t)a); return *this; }
	Writer& Sprite(const std::string& name, int frames) { return Named(2, name, { frames }); }
};

static Bytes OneFile(const std::vector<std::pair<std::string, Writer>>& states, const std::vector<std::pair<std::string, Writer>>& subs = {})
{
	Bytes index, code;
	Put(index, (uint32_t)states.size());
	for (const auto& s : states)
	{
		PutName(index, s.first); Put(index, (uint32_t)code.size());
		Put(code, 0); PutName(code, s.first);
		code.insert(code.end(), s.second.code.begin(), s.second.code.end());
		Put(code, 1);
	}
	for (const auto& s : subs)
	{
		Put(code, 8); PutName(code, s.first);
		code.insert(code.end(), s.second.code.begin(), s.second.code.end());
		Put(code, 9);
	}
	index.insert(index.end(), code.begin(), code.end());
	return index;
}

struct TestMove
{
	Bytes data;
	Script script;
	MoveCard::Source source;
	explicit TestMove(const Bytes& d) : data(d)
	{
		std::string e;
		CHECK(ParseScript(data.data(), data.size(), g_sizes, script, e));
		if (!e.empty()) printf("  %s\n", e.c_str());
		source.data = &data; source.script = &script; source.sizes = &g_sizes;
		// "hit..." sprites have a hitbox.
		source.hasHitbox = [](const std::string& name) { return name.compare(0, 3, "hit") == 0; };
	}
	MoveCard::Card Read(const std::string& state, const MoveCard::Assumptions& a = {}) const { return MoveCard::Read(source, state, a); }
};

static void TestMoveCard()
{
	using namespace MoveCard;
	const Levels levels;
	const auto number = [&](const Hit& hit, uint32_t op) { return Get(hit, op, levels).number; };

	// A plain normal: 6 / 3 / 10, the numbers of Bang's 5A.
	Writer normal;
	normal.Op(15, { 0 }).Op(17000).Op(9002, { 1 }).Op(9286, { 82 }).Op(11037, { 0 }).Op(16)
		.Sprite("a", 2).Sprite("a", 3).Sprite("hit", 3).Sprite("b", 5).Op(2060).Sprite("c", 5);
	const TestMove plain(OneFile({ { "NmlAtk5A", normal } }));
	Card card = plain.Read("NmlAtk5A");
	CHECK(card.found && !card.TimingUncertain() && card.hits.size() == 1);
	CHECK(card.Startup() == 6 && card.StartupText() == "6" && card.Active() == "3" && card.Recovery() == 10 && card.Total() == 18);
	int block = 0;
	CHECK(OnBlock(card, levels, block) && block == -1);
	CHECK(GuardOf(card.hits[0]) == Guard_All && card.hits[0].values.at(kAttribute).number == Hits_Body);
	CHECK(number(card.hits[0], 9003) == 300 && Get(card.hits[0], 9003, levels).origin == Origin_Level);
	CHECK(number(card.hits[0], 9286) == 82 && Get(card.hits[0], 9286, levels).Editable());
	CHECK(number(card.hits[0], 9154) == 12 && number(card.hits[0], 9156) == 16 && number(card.hits[0], 9168) == 23);
	CHECK(CrouchHitstun(card.hits[0], levels).number == 14 && AirBlockstun(card.hits[0], levels).number == 13);
	CHECK(!Get(card.hits[0], 12051, levels).Known());
	CHECK(card.phases[0].frames[7].counter && !card.phases[0].frames[8].counter);
	CHECK(card.LongestSegment(0) == 1 && card.LongestSegment(1) == 2 && card.LongestSegment(2) == 3);

	// Every written number is where the card says.
	for (const auto& value : card.hits[0].values)
		if (value.second.Editable() && value.first != kAttribute)
		{
			int32_t there; memcpy(&there, &plain.data[value.second.offset], 4);
			CHECK(there == value.second.number);
		}
	for (const Segment& segment : card.segments)
	{
		int32_t there; memcpy(&there, &plain.data[segment.offset], 4);
		CHECK(there == segment.length);
	}

	// Adding what it leaves to the default: hitstun.
	Bytes command, more; std::string error;
	Put(command, 9154); Put(command, 30);
	CHECK(card.hits[0].insertAt && InsertCommand(plain.data, plain.script, g_sizes, card.hits[0].insertAt, command, more, error));
	const TestMove added(more);
	card = added.Read("NmlAtk5A");
	CHECK(more.size() == plain.data.size() + 8 && card.hits.size() == 1 && card.Startup() == 6 && card.Recovery() == 10);
	CHECK(number(card.hits[0], 9154) == 30 && Get(card.hits[0], 9154, levels).Editable() && number(card.hits[0], 9156) == 38);

	// Two hits, held in the air until landing, invincible at first: the shape of Ragna's 623C.
	Writer uppercut;
	uppercut.Op(15, { 0 }).Op(17002).Op(9002, { 4 }).Op(9003, { 600 }).Op(11037, { 3 }).Op(22007, { 1 })
		.Op(15, { 12 }).Op(9003, { 777 }).Op(16).Op(29, { 2, 1 }).Op(16)
		.Sprite("a", 8).Sprite("hit1", 5).Op(1020, { 28000 }).Sprite("hit2", 8).Op(2000).Op(22007, { 0 }).Op(11037, { 0 }).Named(14080, "Next")
		.Sprite("b", 12).Sprite("c", 3).Named(14085, "Next").Op(6, { 0 }).Sprite("fall", 4).Op(3).Op(7, { 0 })
		.Op(6, { 1 }).Sprite("land", 19);
	const TestMove rising(OneFile({ { "First", normal }, { "Up", uppercut } }));
	card = rising.Read("Up");
	CHECK(card.hits.size() == 2 && !card.hits[1].late && card.Startup() == 9 && card.Active() == "5, 8");
	CHECK(card.Recovery() == -1 && card.Landing() == 19 && card.phases.size() == 2 && card.phases[1].event == 2);
	CHECK(!OnBlock(card, levels, block) && !card.TimingUncertain());
	CHECK(GuardOf(card.hits[0]) == Guard_Mid && GuardOf(card.hits[1]) == Guard_All);
	CHECK(RangesText(card.phases[0], false) == "1~13 All" && RangesText(card.phases[0], true).empty());
	CHECK(card.leavesGround == 9 && card.cancels.size() == 1 && card.cancels[0].from == 14 && card.cancels[0].until == 34);
	CHECK(card.alternatives.size() == 1 && card.alternatives[0].value.number == 777 && number(card.hits[0], 9003) == 600);
	// The second hit's own place: after the command that starts it.
	Put(command = Bytes(), 9003); Put(command, 100);
	CHECK(InsertCommand(rising.data, rising.script, g_sizes, card.hits[1].insertAt, command, more, error));
	card = TestMove(more).Read("Up");
	CHECK(card.hits.size() == 2 && number(card.hits[0], 9003) == 600 && number(card.hits[1], 9003) == 100);

	// Two multipliers: their product, which neither command holds.
	Writer twice;
	twice.Op(17000).Op(10000, { 80 }).Sprite("a", 4).Sprite("hit", 2).Sprite("a", 3);
	card = TestMove(OneFile({ { "S", twice } })).Read("S");
	CHECK(number(card.hits[0], 10000) == 80 && Get(card.hits[0], 10000, levels).Editable());
	twice = Writer();
	twice.Op(17000).Op(10000, { 80 }).Op(10000, { 50 }).Sprite("a", 4).Sprite("hit", 2).Sprite("a", 3);
	card = TestMove(OneFile({ { "S", twice } })).Read("S");
	CHECK(number(card.hits[0], 10000) == 40 && !Get(card.hits[0], 10000, levels).Editable());

	// Gaps, one hit that changes, and one that is off.
	Writer gaps;
	gaps.Op(17001).Sprite("a", 4).Sprite("hit", 2).Sprite("a", 4).Sprite("hit", 2).Sprite("hit", 1).Op(9003, { 50 })
		.Sprite("a", 1).Sprite("hit", 3).Op(2001).Sprite("a", 6);
	card = TestMove(OneFile({ { "S", gaps } })).Read("S");
	CHECK(card.Startup() == 5 && card.Active() == "2(4)3" && card.hits.size() == 2 && card.hits[1].late && !card.hits[1].insertAt);
	CHECK(card.Recovery() == 10 && GuardOf(card.hits[0]) == Guard_High);

	// Conditions: unknown = not taken and said so; known = followed; the other value kept.
	Writer checks;
	checks.Op(17000).Op(40, { 10, 2, 11, 0, 7 }).Op(4, { 2, 0 }).Op(9003, { 600 }).Op(5).Op(56).Op(9003, { 550 }).Op(57)
		.Sprite("a", 5).Op(4, { 2, 60 }).Sprite("a", 7).Op(5).Sprite("hit", 2).Op(43, { 28 }).Op(4, { 2, 0 }).Sprite("a", 9).Op(5).Sprite("a", 3);
	const TestMove branches(OneFile({ { "S", checks } }));
	card = branches.Read("S");
	CHECK(number(card.hits[0], 9003) == 550 && card.alternatives.size() == 1 && card.alternatives[0].value.number == 600);
	CHECK(card.Startup() == 6 && card.Recovery() == 3 && card.TimingUncertain() && card.conditions.size() == 3);
	CHECK(!card.conditions[0].timing && card.conditions[1].timing && card.conditions[2].timing && card.conditions[2].slots.empty());
	Assumptions assumed;
	assumed.slots[11] = 9; assumed.slots[60] = 1; assumed.checks.insert(card.conditions[2].offset);
	card = branches.Read("S", assumed);
	CHECK(number(card.hits[0], 9003) == 600 && card.Startup() == 13 && card.Recovery() == 12 && !card.TimingUncertain());

	// Sent on at once, a super flash, a guard point, free before the end, a subroutine.
	Writer sent, target, sub, unknown;
	sent.Named(21, "Real");
	sub.Op(17004).Op(9003, { 2000 });
	target.Named(10, "Setup").Sprite("a", 4).Sprite("a", 1).Op(2036, { 28, -1, 0 }).Op(22007, { 1 }).Op(22020, { 1 }).Op(22019, { 1, 1, 0, 0, 0 })
		.Sprite("a", 29).Sprite("hit", 3).Op(22007, { 0 }).Sprite("a", 10).Sprite("a", 8).Op(13014, { 1 });
	unknown.Named(21, "CmnActStand");
	const TestMove super(OneFile({ { "Sent", sent }, { "Real", target }, { "End", unknown } }, { { "Setup", sub } }));
	card = super.Read("Sent");
	CHECK(card.state == "Real" && card.StartupText() == "5+(28)+2" && card.Startup() == 35 && card.Recovery() == 10);
	CHECK(RangesText(card.phases[0], true) == "5~34 HB" && RangesText(card.phases[0], false).empty());
	CHECK(number(card.hits[0], 9003) == 2000 && Get(card.hits[0], 9003, levels).subroutine == "Setup" && !card.hits[0].insertAt);
	CHECK(super.Read("End").next == "CmnActStand" && !super.Read("Nothing").found);
	CHECK(!InsertCommand(super.data, super.script, g_sizes, super.script.blocks[1].offset, command, more, error));
	CHECK(!InsertCommand(super.data, super.script, g_sizes, super.script.blocks[1].offset + 5, command, more, error));

	// It always ends.
	Writer forever, back;
	forever.Op(6, { 0 }).Op(49, { 0, 2, 5, 0, 1 }).Op(7, { 0 });
	back.Named(21, "Back");
	Assumptions counting; counting.slots[5] = 0;
	const TestMove loops(OneFile({ { "Forever", forever }, { "Back", back } }));
	CHECK(loops.Read("Forever", counting).incomplete && !loops.Read("Back").next.empty());

	// ---- landing ----
	const auto from = [](const std::string& state, int where) { Writer list; list.Named(14001, state, { 2 }).Op(14003, { where }).Op(14002); return list; };
	// Speed 100, gravity 100: 100, 200, 200, 100 then the ground on the fifth frame, the ninth of the move.
	const auto hop = [](const Writer& start, const Writer& last)
	{
		Writer w = start;
		w.Op(17000).Op(29, { 2, 1 }).Sprite("a", 4).Sprite("hit", 2).Op(1020, { 100 }).Op(1035, { 100 });
		w.code.insert(w.code.end(), last.code.begin(), last.code.end());
		return w.Sprite("fall", 32767).Op(6, { 1 }).Sprite("land", 6).Op(1084, { 1 }).Sprite("land", 4);
	};
	const auto readHop = [&](const Writer& start, const Writer& last, int where = 0x2000)
	{
		return TestMove(OneFile({ { "Hop", hop(start, last) } }, { { "Init", from("Hop", where) } })).Read("Hop");
	};
	const Writer nothing;
	card = readHop(nothing, nothing);
	CHECK(card.air == Air_Landed && card.phases.size() == 2 && !card.phases[0].holds && card.phases[1].at == 9 && card.End() == 19);
	CHECK(card.Recovery() == 13 && card.Landing() == 10 && card.Total() == 19 && OnBlock(card, levels, block) && block == -5);
	CHECK(card.segments[2].holds && card.segments[2].length == 3);

	// The same in a loop, cut in the middle of a sprite.
	Writer loop;
	loop.Op(17000).Op(29, { 2, 1 }).Sprite("a", 4).Sprite("hit", 1).Op(1020, { 100 }).Op(1035, { 100 }).Op(6, { 0 }).Sprite("fall", 1).Sprite("fall", 2)
		.Op(7, { 0 }).Op(6, { 1 }).Sprite("land", 10);
	card = TestMove(OneFile({ { "Hop", loop } }, { { "Init", from("Hop", 0x2000) } })).Read("Hop");
	CHECK(card.air == Air_Landed && card.End() == 19 && card.Recovery() == 14 && card.segments.size() == 6);
	CHECK(!card.segments[3].repeat && card.segments[4].repeat && card.segments[4].length == 1 && card.LongestSegment(2) == 5);

	// Falling is an event too: seen when the script runs, on the eighth frame; the landing part comes after it.
	Writer falling;
	falling.Op(17000).Op(29, { 2, 1 }).Op(15, { 4 }).Op(17, { 4 }).Op(11, { 0 }).Op(16).Sprite("a", 4).Sprite("hit", 32767).Op(1020, { 100 }).Op(1035, { 100 })
		.Op(6, { 0 }).Sprite("fall", 32767).Op(6, { 1 }).Sprite("land", 10);
	card = TestMove(OneFile({ { "Hop", falling } }, { { "Init", from("Hop", 0x2000) } })).Read("Hop");
	CHECK(card.phases.size() == 3 && card.phases[1].event == 4 && card.phases[1].at == 8 && card.phases[2].at == 9 && card.Active() == "4" && card.Recovery() == 11);

	// Another speed on the way, the character's gravity, a stop, a landing height.
	Writer some;
	some.Op(1024, { 200 });
	CHECK(readHop(nothing, some).End() == 21);   // 200, 400, 500, 500, 400, 200, 0
	some = Writer(); some.Op(1044);
	CHECK(readHop(nothing, some).End() == 17);   // 100, 200, then down by 1700
	some = Writer(); some.Op(23026, { 100 });
	CHECK(readHop(nothing, some).End() == 18);
	some = Writer(); some.Op(1082, { 1 });
	card = readHop(nothing, some);               // stopped before it has moved
	CHECK(card.air != Air_Landed && card.Recovery() == -1 && card.Landing() == 10);

	// What is not known gives no number: from the air, no word of where from, a jump by chance, another event,
	// what another state left, a check that would move it. Blocked: a contact that changes the jump.
	const auto unknownLanding = [&](const Card& c, Air why)
	{
		CHECK(c.air == why && c.End() < 0 && c.Recovery() == -1 && c.Landing() == 10 && !OnBlock(c, levels, block));
	};
	unknownLanding(readHop(nothing, nothing, 0x2001), Air_Start);
	unknownLanding(readHop(nothing, nothing, 0x2002), Air_Start);
	some = Writer(); some.Op(1026, { 0, 100 });
	unknownLanding(readHop(nothing, some), Air_Motion);
	some = Writer(); some.Op(15, { 3 }).Op(1021, { 5 }).Op(16);
	unknownLanding(readHop(some, nothing), Air_Motion);
	some = Writer(); some.Op(4, { 2, 60 }).Op(1020, { 900 }).Op(5);
	unknownLanding(readHop(nothing, some), Air_Motion);
	some = Writer(); some.Op(29, { 7, 1 });
	unknownLanding(readHop(some, nothing), Air_Event);
	some = Writer(); some.Op(15, { 10 }).Op(1020, { 50 }).Op(16);
	card = readHop(some, nothing);
	CHECK(card.End() == 19 && card.touchMoves && !OnBlock(card, levels, block));

	// Ragna's 623C, sprite by sprite: 9 / 5, 8 / 39, -28 on block.
	Writer ragna;
	ragna.Op(17002).Op(9002, { 4 }).Op(1020, { 0 }).Op(1035, { 0 }).Op(17, { 2 }).Op(29, { 2, 1 }).Sprite("a", 8).Sprite("hit", 3)
		.Sprite("hit", 2).Op(1020, { 28000 }).Op(1035, { 2100 }).Sprite("hit", 8).Op(2000).Sprite("a", 24).Op(6, { 0 }).Sprite("a", 4).Sprite("a", 4).Op(3).Op(7, { 0 })
		.Op(6, { 1 }).Sprite("a", 4).Op(1084, { 1 }).Sprite("a", 15);
	card = TestMove(OneFile({ { "Up", ragna } }, { { "Init", from("Up", 0x2000) } })).Read("Up");
	CHECK(card.Startup() == 9 && card.Active() == "5, 8" && card.Recovery() == 39 && OnBlock(card, levels, block) && block == -28);

	// ---- what a move creates ----
	Writer shot, maker, self, seeker, twoHits;
	shot.Op(2010).Op(9002, { 3 }).Op(9003, { 444 }).Sprite("a", 3).Sprite("hit", 4).Sprite("a", 9);
	maker.Sprite("a", 2).Sprite("a", 5).Named(4000, "Shot", { 0 });
	self.Op(2010).Sprite("hit", 2).Named(4000, "Self", { 0 });
	seeker.Op(2010).Op(29, { 32, 9 }).Op(29, { 3, 9 }).Sprite("a", 3).Sprite("hit", 4).Op(6, { 9 }).Sprite("a", 9);
	const TestMove things(OneFile({ { "Shot", shot }, { "Maker", maker }, { "Self", self }, { "Seeker", seeker }, { "Smoke", nothing } }));
	Source objects = things.source;
	objects.isObjects = true;
	const auto create = [&](const Writer& commands, const Writer& own = Writer())
	{
		Writer w = own;
		w.Sprite("a", 5).Sprite("a", 10);
		w.code.insert(w.code.end(), commands.code.begin(), commands.code.end());
		w.Sprite("a", 5);
		TestMove move(OneFile({ { "S", w } }, { { "Init", from("S", 0x2000) } }));
		move.source.objects = &objects;
		return move.Read("S");
	};
	some = Writer(); some.Named(4000, "Shot", { 0 }).Named(4000, "Smoke", { 0 }).Named(4000, "Missing", { 0 });
	card = create(some);
	CHECK(card.hits.empty() && card.objects.size() == 3 && card.objects[0].frame == 6 && card.projectiles.size() == 1);
	CHECK(card.projectiles[0].name == "Shot" && card.projectiles[0].active == "4" && StartupOf(card, card.projectiles[0]) == 9);
	CHECK(card.LongestSegment(0) == 0 && card.LongestSegment(2) == -1);   // not the longer one it is created on
	CHECK(card.Startup() == 9 && card.StartupText() == "9" && card.Total() == 20 && !OnBlock(card, levels, block));
	// 11 of hitstop the attacker does not have, 16 of blockstun, 11 frames left.
	CHECK(OnBlockPointBlank(card, levels, block) && block == 16);
	const Value written = Get(card.projectiles[0].hits[0], 9003, levels);
	int32_t there; memcpy(&there, &things.data[written.offset], 4);
	CHECK(written.Editable() && written.number == 444 && there == 444);
	Put(command = Bytes(), 9154); Put(command, 40);
	CHECK(card.projectiles[0].hits[0].insertAt && InsertCommand(things.data, things.script, g_sizes, card.projectiles[0].hits[0].insertAt, command, more, error));
	// By another object, itself, twice, changed once made, sent on by a signal, only if.
	some = Writer(); some.Named(4000, "Maker", { 0 });
	card = create(some);
	CHECK(card.projectiles.size() == 1 && card.projectiles[0].from == "Maker" && card.projectiles[0].frames[0] == 8 && card.Startup() == 11);
	some = Writer(); some.Named(4000, "Self", { 0 });
	CHECK(create(some).projectiles.size() == 1);
	some = Writer(); some.Named(4000, "Shot", { 0 }).Named(4000, "Shot", { 0 });
	card = create(some);
	CHECK(card.projectiles.size() == 1 && card.projectiles[0].frames.size() == 2 && card.Startup() == 9 && !OnBlockPointBlank(card, levels, block));
	some = Writer(); some.Named(4000, "Shot", { 0 }).Op(36, { 1 }).Op(9003, { 1 }).Op(35);
	card = create(some);
	CHECK(card.projectiles.size() == 1 && card.projectiles[0].uncertain && !card.Startup() && card.StartupText().empty());
	some = Writer(); some.Named(4000, "Seeker", { 0 });
	CHECK(create(some).projectiles[0].uncertain);
	some = Writer(); some.Named(4004, "Shot", { 0 });      // the common script's, whatever its name
	card = create(some);
	CHECK(card.projectiles.empty() && card.objects.size() == 1 && card.objects[0].shared);
	some = Writer(); some.Op(4, { 2, 60 }).Named(4000, "Shot", { 0 }).Op(5);
	card = create(some);
	CHECK(card.projectiles.empty() && card.objects.size() == 1 && !card.objects[0].when.empty() && !card.objects[0].frame && !card.Startup());
	// A flash stops it on its way; a hit of the move's own comes first.
	some = Writer(); some.Named(4000, "Shot", { 0 }).Op(2036, { 5, -1, 0 });
	CHECK(!create(some).Startup());
	twoHits.Op(17000).Sprite("hit", 1);
	some = Writer(); some.Named(4000, "Shot", { 0 });
	card = create(some, twoHits);
	CHECK(card.Startup() == 1 && card.projectiles.size() == 1 && StartupOf(card, card.projectiles[0]) == 10 && !OnBlockPointBlank(card, levels, block));

	// The move list.
	Writer list;
	const auto move = [&](const std::string& state, int type, const std::vector<int>& inputs, const std::vector<int>& conditions)
	{
		list.Named(14001, state, { type });
		for (int c : conditions) list.Op(14003, { c });
		for (int i : inputs) list.Op(14012, { i });
		list.Op(14002);
	};
	move("A", 260, {}, {}); move("B", 778, {}, {}); move("C", 2, { 173, 22 }, { 0x2000 }); move("D", 2, { 173, 22 }, { 0x2001 });
	move("E", 2, { 174, 4, 31 }, {}); move("F", 2, { 900 }, {}); move("T", 0x602, {}, {}); move("Gone", 260, {}, {});
	const Writer empty;
	const std::vector<Move> moves = ListMoves(TestMove(OneFile({ { "A", empty }, { "B", empty }, { "C", empty }, { "D", empty },
		{ "E", empty }, { "F", empty }, { "T", empty }, { "Z", empty } }, { { "MatchInit", list } })).source);
	CHECK(moves.size() == 8);
	const char* const inputs[] = { "5A", "j.2C", "623C", "j.623C", "214A+D", "", "Taunt", "" };
	for (size_t i = 0; i < moves.size() && i < 8; ++i)
		CHECK(moves[i].input == inputs[i]);
	CHECK(moves.size() == 8 && moves[7].state == "Z");
}

static bool ReadFile(const std::string& path, Bytes& out)
{
	std::ifstream in(path, std::ios::binary);
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return !out.empty();
}

// Real files, from a mod or an install.
// Every real box file passes, and none does once cut or with a count changed.
static void TestBoxes(const std::string& folder)
{
	WIN32_FIND_DATAA found;
	HANDLE find = FindFirstFileA((folder + "/char_*_col.pac").c_str(), &found);
	size_t archives = 0, files = 0, refused = 0, damaged = 0, missed = 0;
	std::string error;
	if (find != INVALID_HANDLE_VALUE)
	{
		do
		{
			Bytes file, fpac;
			std::vector<PacEntry> entries;
			CHECK(ReadFile(folder + "/" + found.cFileName, file) && UnpackArchive(file, fpac, error) && ReadEntries(fpac, entries, error));
			++archives;
			for (const PacEntry& entry : entries)
			{
				++files;
				Bytes one(fpac.begin() + entry.offset, fpac.begin() + entry.offset + entry.size);
				if (!CheckBoxes(one.data(), one.size(), error)) { ++refused; continue; }
				std::vector<Box> boxes;
				Bytes again;
				CHECK(ReadBoxes(one, boxes, error) && WriteBoxes(one, boxes, again, error) && again == one);
				for (size_t size : { one.size() - 1, one.size() / 2, (size_t)5, (size_t)0 })
				{
					const Bytes cut(one.begin(), one.begin() + size);   // its own memory, for AddressSanitizer
					++damaged;
					missed += CheckBoxes(cut.data(), cut.size(), error);
				}
				++one[6 + 32 * (one[4] | one[5] << 8) + 7];
				++damaged;
				missed += CheckBoxes(one.data(), one.size(), error);
			}
		} while (FindNextFileA(find, &found));
		FindClose(find);
	}
	CHECK(refused == 0 && missed == 0);
	printf("%zu box archives, %zu files (%zu refused), %zu damaged (%zu missed)\n", archives, files, refused, damaged, missed);
}

static void TestBoxWriting()
{
	Bytes empty(6 + 93, 0), out;
	memcpy(empty.data(), "JONB", 4);
	std::vector<Box> read;
	std::string error;
	CHECK(ReadBoxes(empty, read, error) && read.empty());
	const Box hit = { 1, 1, 2, 3, 4 }, hurt = { 0, 5, 6, 7, 8 }, last = { 42, 0, 0, 0, 0 };
	CHECK(WriteBoxes(empty, { last, hit, hurt, hit }, out, error) && CheckBoxes(out.data(), out.size(), error) && ReadBoxes(out, read, error));
	CHECK(read.size() == 4 && read[0].kind == 0 && read[1].kind == 1 && read[2].kind == 1 && read[3].kind == 42 && read[0].height == 8);
	Bytes none;
	CHECK(WriteBoxes(out, {}, none, error) && none == empty);
	Box bad = hit;
	for (int kind : { -1, 43 }) { bad.kind = kind; CHECK(!WriteBoxes(empty, { bad }, out, error)); }
	CHECK(!WriteBoxes(Bytes(), { hit }, out, error));
}

// Any real state can be read, and what the card would edit is what it shows.
static void TestCards(const Bytes& data, const Script& script)
{
	MoveCard::Source source;
	source.data = &data; source.script = &script; source.sizes = &g_sizes;
	source.hasHitbox = [](const std::string& name) { return !name.empty() && (name.back() & 1); };
	int wrong = 0, inserted = 0;
	for (const MoveCard::Move& move : MoveCard::ListMoves(source))
	{
		const MoveCard::Card card = MoveCard::Read(source, move.state, MoveCard::Assumptions());
		bool right = card.found && !card.phases.empty();
		for (const MoveCard::Segment& segment : card.segments)
		{
			right = right && segment.offset + 4 <= data.size() && segment.start >= 1 && segment.start <= (int)card.phases[segment.phase].frames.size();
		}
		for (const MoveCard::Hit& hit : card.hits)
		{
			for (const auto& value : hit.values)
				if (value.second.Editable() && value.first != MoveCard::kAttribute)
				{
					int32_t there; memcpy(&there, &data[value.second.offset], 4);
					right = right && there == value.second.number;
				}
			// Slow: one in a while is enough.
			if (hit.insertAt && inserted < 3 && !hit.values.count(9154))
			{
				Bytes command, more; std::string error;
				Put(command, 9154); Put(command, 33);
				Script again;
				right = right && InsertCommand(data, script, g_sizes, hit.insertAt, command, more, error) &&
					ParseScript(more.data(), more.size(), g_sizes, again, error) && again.blocks.size() == script.blocks.size();
				if (right)
				{
					MoveCard::Source changed = source;
					changed.data = &more; changed.script = &again;
					const MoveCard::Card after = MoveCard::Read(changed, move.state, MoveCard::Assumptions());
					right = after.hits.size() == card.hits.size() && after.StartupText() == card.StartupText() && after.Active() == card.Active();
					const Difference difference = Compare(data.data(), script, more.data(), again);
					right = right && difference.changed.size() == 1 && difference.added.empty() && difference.removed.empty();
				}
				++inserted;
			}
		}
		if (!right && ++wrong <= 5)
			printf("  %s: %zu segments, %zu hits, %zu frames, found %d\n", move.state.c_str(), card.segments.size(), card.hits.size(), card.phases.empty() ? 0 : card.phases[0].frames.size(), card.found);
	}
	CHECK(!wrong);
}

static void TestFolder(const std::string& folder)
{
	static const char* kTags[] = { "rg", "jn", "no", "rc", "tk", "tg", "lc", "ar", "bn", "ca", "ha", "ny", "tb", "hz", "mu", "mk", "vh", "pt",
		"rl", "iz", "am", "bl", "az", "kg", "kk", "tm", "ce", "rm", "hb", "ph", "nt", "mi", "su", "es", "ma", "jb" };
	int found = 0; size_t states = 0, subs = 0;
	for (const std::string tag : kTags)
	{
		Bytes file, fpac, again, packed, plain; std::string e;
		if (!ReadFile(folder + "/char_" + tag + "_scr.pac", file)) { printf("  %s: no file\n", tag.c_str()); continue; }
		++found;
		std::vector<PacEntry> entries;
		const bool read = UnpackArchive(file, fpac, e) && ReadEntries(fpac, entries, e);
		if (!read) printf("  %s: %s\n", tag.c_str(), e.c_str());
		CHECK(read);
		if (!read) continue;
		CHECK(entries.size() == 2 && entries[0].name == "scr_" + tag + ".bin" && entries[0].offset == 0x60 && entries[1].name == "scr_" + tag + "ea.bin");
		CHECK(ReplaceEntries(fpac, {}, again, e));
		if (again != fpac) printf("  %s: rebuilt archive differs (%zu / %zu bytes)\n", tag.c_str(), again.size(), fpac.size());
		CHECK(PackArchive(fpac, packed, e) && UnpackArchive(packed, plain, e) && plain == fpac);
		for (const PacEntry& entry : entries)
		{
			Script s;
			const bool ok = ParseScript(&fpac[entry.offset], entry.size, g_sizes, s, e);
			if (!ok) printf("  %s: %s\n", entry.name.c_str(), e.c_str());
			CHECK(ok);
			CHECK(Compare(&fpac[entry.offset], s, &fpac[entry.offset], s).Empty());
			for (const Block& b : s.blocks) ++(b.subroutine ? subs : states);
			TestCards(Bytes(&fpac[entry.offset], &fpac[entry.offset] + entry.size), s);
		}
	}
	printf("%d archives, %zu states, %zu subroutines\n", found, states, subs);
}

int main(int argc, char** argv)
{
	std::vector<uint32_t> pairs;
	if (argc > 1) { std::ifstream in(argv[1]); uint32_t v; while (in >> v) pairs.push_back(v); }
	if (!g_sizes.Load(pairs.data(), pairs.size() / 2)) { printf("could not read the opcode sizes\n"); return 2; }
	TestScripts();
	TestArchives();
	TestAgreement();
	TestTuner();
	TestMoveCard();
	TestBoxWriting();
	if (argc > 2) { TestFolder(argv[2]); TestBoxes(argv[2]); }
	printf("%d checks, %d failed\n", g_run, g_failed);
	return g_failed ? 1 : 0;
}
