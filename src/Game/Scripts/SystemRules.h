#pragma once

#include <map>
#include <string>
#include <vector>

// The battle rules that are neither in a character's script nor in the common one: numbers written
// into BBCF.exe's code (build 11073075), and switches that splice a few lines of ours into it (on:
// a JMP to them, off: the game's own bytes again). A version sets them in its extend.ini, for both
// players.
//
// Every place is checked once, before anything is written: the instruction must be the one read in
// the disassembly and hold the game's own number. A rule that does not check out is not offered.
namespace SystemRules
{
	typedef std::map<std::string, std::vector<int>> Values;   // key -> its numbers; absent = the game's

	struct Rule
	{
		std::string key;
		std::string about;            // what each number is, in order
		std::vector<int> original;
		int low = 0, high = 0;
		std::map<std::string, std::vector<int>> words;   // names for some numbers, besides "default" (the game's)
		bool available = false;
	};
	const std::vector<Rule>& Rules();

	// "key = 1, 2, 3" per line, ; or # starts a comment; in place of the numbers, default or one of the
	// rule's words. Any thread.
	bool Parse(const std::string& text, Values& out, std::string& error);
	std::string Print(const Values& values);

	// Main thread, between two game ticks. The whole set: every rule not in it goes back to the
	// game's own. All or nothing.
	bool Apply(const Values& values, std::string& error);
	const Values& Running();

	// What the battle was loaded with, for a live swap to go back to.
	bool ApplyForBattle(const Values& values, std::string& error);
	const Values& OfBattle();
}
