// The parts of the script versions that need neither the game nor Windows. See README.md.
//   script_tests <opcode_sizes.txt> [folder with char_XX_scr.pac files]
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
	TestBoxWriting();
	if (argc > 2) { TestFolder(argv[2]); TestBoxes(argv[2]); }
	printf("%d checks, %d failed\n", g_run, g_failed);
	return g_failed ? 1 : 0;
}
