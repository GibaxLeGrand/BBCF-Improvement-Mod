#pragma once

#include "ScriptFormat.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

// Reads one move of a script into frame data: its sprites frame by frame, its hits with their
// values, and where each number comes from. Nothing of the game or of Windows in it.
//
// It follows the commands as the game would for a move that touches nothing. What it cannot know
// (a variable, a button held) is listed as a condition and taken as false, unless the caller says
// otherwise.
namespace MoveCard
{
	struct Source
	{
		const ScriptFormat::Bytes* data = nullptr;
		const ScriptFormat::Script* script = nullptr;
		// The common script, for the subroutines the character's own does not have. May be null.
		const ScriptFormat::Bytes* commonData = nullptr;
		const ScriptFormat::Script* commonScript = nullptr;
		const ScriptFormat::OpcodeSizes* sizes = nullptr;
		// Does this sprite have a hitbox? Empty = unknown: no active frames then.
		std::function<bool(const std::string&)> hasHitbox;
		// The script of the objects it creates, with its own common one. Null = their hits are not read.
		const Source* objects = nullptr;
		bool isObjects = false;   // this is that script: nothing in it stands on the ground
	};

	// The defaults by attack level, 0 to 5: SystemRules holds the running ones.
	struct Levels
	{
		int damage[6] = { 300, 300, 500, 700, 800, 1000 };
		int hitstun[6] = { 10, 12, 14, 17, 19, 21 };
		int untech[6] = { 10, 12, 14, 17, 19, 21 };
		int blockstun[6] = { 9, 11, 13, 16, 18, 20 };
		int hitstop[6] = { 8, 9, 10, 11, 12, 13 };
		int proration[6] = { 75, 80, 85, 89, 92, 94 };
		int guardCrush[6] = { 16, 18, 20, 22, 24, 26 };
	};

	struct Assumptions
	{
		std::map<int, int> slots;     // variable -> its value
		std::set<size_t> checks;      // offset of a check that is not a comparison -> it is true
	};

	enum Origin
	{
		Origin_None,         // nothing sets it and the default is not known, or it does not apply
		Origin_Written,      // by the move, at `offset`
		Origin_AttackKind,   // by the kind of attack (standNormal...)
		Origin_Level,        // the game's table for the attack level
		Origin_Game,         // the game's one default
		Origin_Derived,      // worked out from another value of the card
	};

	struct Value
	{
		int number = 0;
		Origin origin = Origin_None;
		bool common = false;       // written in the common script
		bool combined = false;     // several commands multiplied: no one of them holds this number
		size_t offset = 0;         // of the number, in its script
		std::string subroutine;    // written in it, not in the move itself
		bool Known() const { return origin != Origin_None; }
		bool Editable() const { return origin == Origin_Written && !common && !combined; }
	};

	// A value is named by the opcode that writes it. These are the ones without one of their own.
	enum Pseudo : uint32_t
	{
		Kind_Air = 1,            // in the air when it starts, by its kind of attack
		Extra_GuardHitstop = 2,  // enemyHitstopAddition, on block
	};
	const uint32_t kAttribute = 11058;   // bits: Hits_*
	enum { Hits_Head = 1, Hits_Body = 2, Hits_Foot = 4, Hits_Projectile = 8, Hits_Throw = 16, Hits_All = 31 };

	struct Alternative
	{
		uint32_t opcode;
		Value value;
		std::string when;
	};

	struct Hit
	{
		std::map<uint32_t, Value> values;
		std::vector<std::pair<int, int>> windows;   // first frame, length (0 = until an event)
		int phase = 0;
		bool late = false;      // the same hit as the one before, with other values from here on
		// Where a command can be added so that it counts for this hit. 0 = nowhere safe.
		size_t insertAt = 0;
	};

	struct Segment
	{
		std::string sprite;
		int start = 1, length = 0;   // frames; start counts from 1 in its phase
		bool holds = false;          // until an event: length is then 1
		int phase = 0;
		int hit = -1;                // active: index in hits
		bool repeat = false;         // a loop, once more before landing: the same sprites as before
		bool common = false;
		size_t offset = 0;           // of the length, in its script
		std::string subroutine;
	};

	struct Frame
	{
		int segment = 0;
		int invincible = 0, guardPoint = 0;   // Hits_*
		bool counter = false;                 // a hit taken here is a counter hit
		bool flash = false;                   // of a super flash: the opponent is stopped
	};

	struct Condition
	{
		std::string text;
		std::vector<int> slots;    // the variables it reads
		size_t offset = 0;         // of its check
		bool known = false, result = false;
		bool timing = false;       // frames depend on it
	};

	struct Cancel { std::string state; int from = 0, until = 0; };   // until: the frame it closes on, 0 = never

	struct Phase
	{
		int event = 0;             // what starts it: 0 = the move itself, 2 = landing, else another event
		int at = 0;                // frames of the move before it; -1 = not known
		std::vector<Frame> frames;
		bool holds = false;        // ends on an event, not by itself
		int freeFrom = 0;          // the frame it lets the player act from, before its end; 0 = none
		int Length() const { return freeFrom > 1 ? freeFrom - 1 : (int)frames.size(); }
	};

	// Where the landing of a move is worked out from: its own speeds and gravity.
	enum Air
	{
		Air_None,       // it does not land in a part of its own, or nothing asked
		Air_Landed,     // worked out: the landing part starts on a known frame
		Air_Start,      // it does not start on the ground, or the script does not say so
		Air_Motion,     // a command moves it in a way that cannot be followed
		Air_Event,      // another event may send it elsewhere first
	};

	struct Created
	{
		std::string name;
		int frame = 0;             // of the move, 0 = not known
		std::string when;          // only then; empty = always
		bool common = false;       // of the common script
		bool shared = false;       // an object of the common script: its hits are not read
		size_t offset = 0;
	};

	// Something the move creates, with hits of its own. They are written in the script of the objects.
	struct Projectile
	{
		std::string name;
		std::vector<int> frames;   // of the move, one for each time it is created; 0 = not known
		bool loops = false;        // created again and again, until an event
		bool uncertain = false;    // its frames depend on conditions, on a signal, or the move changes it afterwards
		bool manyHits = false;     // see Card
		std::string from;          // the object that creates it; empty = the move
		std::vector<Hit> hits;     // their windows count from its own first frame
		std::string active;
		int first = 0;             // first active frame, of its own; 0 = not known
	};

	struct Card
	{
		bool found = false;
		std::string state;                 // the one read: a move may send to another at once
		std::vector<Phase> phases;
		std::vector<Segment> segments;
		std::vector<Hit> hits;
		std::vector<Alternative> alternatives;
		std::vector<Condition> conditions;
		std::vector<Cancel> cancels;
		std::vector<Created> objects;      // what it creates, once for each time
		std::vector<Projectile> projectiles;   // those of them that hit
		std::string next;                  // the state it ends in, when it sends to one
		int leavesGround = 0;              // first frame with an upward speed, 0 = none
		int landingRecovery = 0;           // landingStiffTime
		Air air = Air_None;
		bool touchMoves = false;           // touching the opponent changes how it moves, or where it goes
		bool elsewhere = false;            // an object: a check at each frame may send it elsewhere before it hits
		std::set<int> signals;             // an object: the signals that would
		bool manyHits = false;             // an object: one hit of the card may touch several times
		bool incomplete = false;           // given up on: too long or not readable

		bool TimingUncertain() const;
		// 0 = no hit, or it is not known. Without a hit of its own: the first one of what it creates.
		int Startup() const;
		// "7", "5+(28)+2" around a super flash, "10...+9" when it holds until an event.
		std::string StartupText() const;
		// "3", "5, 8", "2(4)2"; empty = no hit.
		std::string Active() const;
		// Frames after the last active one: to the end of the move when that is known, landing included,
		// else to the end of its phase. -1 = until an event.
		int Recovery() const;
		// Frames of the whole move, landing included. -1 = not known.
		int End() const;
		// Frames of the landing part, 0 = none.
		int Landing() const;
		int Total() const;
		// The longest sprite of the startup (0), active frames (1) or recovery (2) of the first part
		// with a hit: the one to change to make that part longer. -1 = none.
		// Where only an object hits, the startup is what comes before it is created; once the landing
		// is known, the recovery is what comes after it.
		int LongestSegment(int part) const;
	};

	Card Read(const Source& source, const std::string& state, const Assumptions& assumptions);

	// The value a hit has once the defaults are in. `opcode`: the command that writes it.
	Value Get(const Hit& hit, uint32_t opcode, const Levels& levels);
	Value CrouchHitstun(const Hit& hit, const Levels& levels);
	Value AirBlockstun(const Hit& hit, const Levels& levels);
	// Attacker's advantage when the last hit is blocked on the ground, on its first active frame.
	bool OnBlock(const Card& card, const Levels& levels, int& frames);
	// The move's frame a projectile first hits on, touching as soon as it can. 0 = not known.
	int StartupOf(const Card& card, const Projectile& projectile);
	// The same advantage for a move whose only hit is one projectile, blocked on that frame.
	bool OnBlockPointBlank(const Card& card, const Levels& levels, int& frames);

	enum Guard { Guard_All, Guard_Mid, Guard_Low, Guard_High, Guard_Throw, Guard_Unblockable, Guard_Other };
	Guard GuardOf(const Hit& hit);
	bool Launches(int hitAction);
	std::string AttributeText(int bits);   // "HBFPT"
	// "1~13 All, 14~20 P": the invincible frames of a part, or its guard point.
	std::string RangesText(const Phase& phase, bool guardPoint);

	struct Move
	{
		std::string state;
		std::string input;   // "623C", "j.2C"; empty = the script does not say, or not in a known way
	};
	// The moves of the character's move list first, then every other state.
	std::vector<Move> ListMoves(const Source& source);
}
