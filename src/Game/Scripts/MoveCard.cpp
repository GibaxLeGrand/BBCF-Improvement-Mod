#include "MoveCard.h"

#include <algorithm>
#include <cstring>

namespace MoveCard
{
	namespace
	{
		using ScriptFormat::Block;
		using ScriptFormat::Bytes;
		using ScriptFormat::Script;

		const int kHold = 32767;
		const size_t kMaxCommands = 40000;
		const size_t kMaxFrames = 3000;

		enum Op : uint32_t
		{
			Op_Sprite = 2, Op_If = 4, Op_EndIf = 5, Op_Label = 6, Op_Goto = 7, Op_CallSubroutine = 10, Op_UponGoto = 11,
			Op_ExitState = 12, Op_Upon = 15, Op_EndUpon = 16, Op_ClearUpon = 17, Op_GotoIf = 18, Op_GotoIfNot = 19,
			Op_SpriteTimeIf = 20, Op_JumpToState = 21, Op_GotoUpon = 29, Op_EndRunOnObject = 35, Op_RunOnObject = 36,
			Op_Check1 = 39, Op_Check2 = 40, Op_Store = 41, Op_Modify = 49, Op_IfNot = 54, Op_EndIfNot = 55, Op_Else = 56,
			Op_EndElse = 57, Op_SpeedY = 1020, Op_StateUpon = 28, Op_Flash = 2036, Op_NewHit = 2000, Op_NoHit = 2001, Op_NoHitForSprite = 2002, Op_NoHitboxes = 2003,
			Op_Recovery = 2060, Op_CreateObject = 4000, Op_CreateShared = 4004, Op_ResetAttack = 9000, Op_ResetDamage = 9004, Op_Multiplier = 10000,
			Op_ExtraHitstop = 11001, Op_WhiffCancel = 14068, Op_HitCancel = 14069, Op_Cancel = 14080, Op_NoCancel = 14085,
			Op_LandingStiff = 22004, Op_Invincible = 22007, Op_InvincibleFor = 22008, Op_InvincibleTo = 22019,
			Op_GuardPoint = 22020, Op_NoHitForState = 23027, Op_SpriteIf = 23183, Op_EnableNormals = 13014,
			Op_DeadAngle = 17010,
		};
		const int kLanding = 2, kFalling = 4;
		const int kWorldGravity = 1800, kDamageGravity = 2000;   // defaultGravity and 1055, in the game's code
		const int kLongestJump = 600;   // frames: past that, it does not come down

		// Commands that change the height, the vertical speed or the gravity.
		bool MovesVertically(uint32_t op)
		{
			static const uint32_t kMoves[] = { 1006, 1007, 1009, 1011, 1020, 1021, 1023, 1024, 1026, 1035, 1036, 1038, 1039, 1041,
				1043, 1044, 1055, 1082, 1083, 1084, 1085, 1086, 1087, 1109, 1110, 1111, 23013, 23026 };
			return std::binary_search(std::begin(kMoves), std::end(kMoves), op);
		}

		// The character's height as the game moves it: each frame, once the script has run, it moves by the
		// speed, and the gravity comes off that speed for the next frame if it was off the ground. It has
		// landed when that brings it to the ground with a speed that goes down.
		struct Motion
		{
			bool known = false, gravityKnown = false;
			int height = 0, speed = 0, gravity = 0, ground = 0;
			int stopIn = 0;            // frames until everything stops (1082), 0 = no
			int savedSpeed = 0, savedGravity = 0;
			bool speedSaved = false, gravitySaved = false;

			void Stop()
			{
				speed = gravity = 0;
				gravityKnown = true;
			}
			// False: it cannot be followed.
			bool Step()
			{
				if (stopIn && --stopIn == 0)
					Stop();
				const int moved = speed;
				if (height > 0)
				{
					if (!gravityKnown)
						return false;
					speed -= gravity;
				}
				height = (std::max)(0, height + moved);
				return true;
			}
			bool Landed() const { return height <= ground && speed < 0; }
		};

		// Checks other than comparisons: what they find out goes to variable 0 too.
		bool IsOtherCheck(uint32_t op)
		{
			static const uint32_t kChecks[] = { 42, 43, 44, 45, 46, 47, 48, 58, 23030, 23145, 23146, 23148 };
			return std::binary_search(std::begin(kChecks), std::end(kChecks), op);
		}

		// Written, reset, written for counter hits, reset for counter hits: four opcodes in a row.
		const uint32_t kFamilies[] = { 9070, 9082, 9094, 9106, 9118, 9130, 9142, 9154, 9166, 9178, 9190, 9202, 9214, 9238,
			9250, 9262, 9274, 9286, 9310, 9322, 9334, 9346, 9358 };
		const uint32_t kSingles[] = { 9001, 9002, 9003, 9218, 9362, 9363, 9364, 9365, 10000, 11000, 11023, 11028, 11029, 11030,
			11031, 11035, 11036, 11037, 11042, 11045, 11046, 11061, 11065, 11087, 11088, 11090, 11091, 11097, 12051 };

		// The opcode a command writes (reset = false) or puts back to its default; 0 = neither.
		uint32_t Target(uint32_t op, bool& reset)
		{
			reset = false;
			if (std::binary_search(std::begin(kSingles), std::end(kSingles), op))
				return op;
			if (op == Op_ResetDamage)
			{
				reset = true;
				return 9003;
			}
			for (const uint32_t family : kFamilies)
				if (op >= family && op < family + 4)
				{
					reset = ((op - family) & 1) != 0;
					return reset ? op - 1 : op;
				}
			return 0;
		}

		// What each kind of attack starts from (17000...: read in the game's code). Each begins with
		// resetAttack.
		struct KindValue { uint32_t kind, opcode; int number; };
		const KindValue kKinds[] = {
			{ 17000, 9001, 1 }, { 17000, 11037, 3 }, { 17000, kAttribute, Hits_Body },
			{ 17001, 9001, 1 }, { 17001, 11036, 2 }, { 17001, kAttribute, Hits_Head }, { 17001, Kind_Air, 1 },
			{ 17002, 9001, 2 }, { 17002, kAttribute, Hits_Body },
			{ 17003, 9001, 2 }, { 17003, kAttribute, Hits_Head }, { 17003, Kind_Air, 1 },
			{ 17004, 9001, 3 }, { 17004, kAttribute, Hits_Body }, { 17004, 11091, 20 },
			{ 17005, 9001, 3 }, { 17005, kAttribute, Hits_Head }, { 17005, 11091, 20 }, { 17005, Kind_Air, 1 },
			{ 17006, 9001, 1 }, { 17006, 11037, 3 }, { 17006, kAttribute, Hits_Foot },
			{ 17010, 9001, 1 }, { 17010, 9002, 4 }, { 17010, 9003, 0 }, { 17010, 9274, 50 }, { 17010, kAttribute, Hits_Body },
			{ 17011, 9003, 0 }, { 17011, 11000, 0 }, { 17011, 11035, 99 }, { 17011, 11036, 99 }, { 17011, 11037, 99 },
			{ 17011, 9274, 100 }, { 17011, 9286, 100 }, { 17011, kAttribute, Hits_Throw },
			{ 17012, 9003, 0 }, { 17012, 11000, 0 }, { 17012, 11035, 99 }, { 17012, 11036, 99 }, { 17012, 11037, 99 },
			{ 17012, 9274, 100 }, { 17012, 9286, 100 }, { 17012, kAttribute, Hits_Throw }, { 17012, Kind_Air, 1 },
			{ 17016, 9001, 1 }, { 17016, 11037, 3 }, { 17016, 11035, 2 }, { 17016, kAttribute, Hits_Foot }, { 17016, 9166, 40 },
			{ 17016, 9310, 3 }, { 17016, 9286, 60 },
			{ 17017, 9001, 5 }, { 17017, kAttribute, Hits_Body },
			{ 17018, 9001, 5 }, { 17018, kAttribute, Hits_Head }, { 17018, Kind_Air, 1 },
			{ 17020, 9001, 2 }, { 17020, 9002, 3 }, { 17020, 9003, 1000 }, { 17020, 11087, 100 }, { 17020, 11030, 60 },
			{ 17020, 9274, 80 }, { 17020, 9286, 100 }, { 17020, kAttribute, Hits_Body }, { 17020, 12051, 2 },
			{ 17021, 9286, 100 }, { 17021, kAttribute, Hits_Body },
			{ 17022, 9002, 4 }, { 17022, 9003, 600 }, { 17022, 9274, 125 }, { 17022, 9286, 80 }, { 17022, 11000, 30 },
			{ 17022, 11042, 1 }, { 17022, kAttribute, Hits_Body },
		};
		bool IsKind(uint32_t op) { return (op >= 17000 && op <= 17022) || (op >= 2009 && op <= 2012); }

		struct Check
		{
			bool known = false, result = false;
			std::string text;
			std::vector<int> slots;
			size_t offset = 0;
		};

		struct Code
		{
			const Bytes* data = nullptr;
			const Block* block = nullptr;
			bool common = false;
			size_t Begin(const ScriptFormat::OpcodeSizes& sizes) const { return block->offset + sizes.SizeOf(block->subroutine ? 8 : 0); }
			size_t End() const { return block->offset + block->size; }
		};

		class Walker
		{
		public:
			Walker(const Source& source, const Assumptions& assumptions, Card& card)
				: m_source(source), m_assumptions(assumptions), m_card(card), m_slots(assumptions.slots) {}

			void Run(const std::string& state)
			{
				std::string name = state;
				m_card.phases.emplace_back();
				m_motion.known = !m_source.isObjects && StartsOnGround(state);
				m_card.air = m_motion.known ? Air_None : Air_Start;
				for (int jumps = 0;; ++jumps)
				{
					Code code;
					code.data = m_source.data;
					// Standing, crouching... : the move is over.
					if (!jumps || (jumps < 8 && name.compare(0, 6, "CmnAct") != 0))
						code.block = m_source.script->Find(name, false);
					if (!code.block)
					{
						if (jumps)
							m_card.next = name;
						break;
					}
					m_card.found = true;
					if (m_card.segments.empty())
						m_card.state = name;
					m_stop = Stop_None;
					// What a state keeps of the one before is not known in the air.
					if (jumps && (m_motion.height > 0 || m_motion.speed))
						Lose(Air_Motion);
					Enter();
					Walk(code);
					if (m_stop != Stop_State)
						break;
					name = m_jump;
				}
				for (Cancel& cancel : m_card.cancels)
					if (cancel.until < 0)
						cancel.until = 0;
				// Free to act, then a hit: it was not the end.
				for (const Segment& segment : m_card.segments)
					if (segment.hit >= 0 && segment.start + segment.length > m_card.phases[segment.phase].freeFrom)
						m_card.phases[segment.phase].freeFrom = 0;
			}

			std::set<std::string> m_loops, m_changed;    // objects: made in a loop, changed once made
			std::set<int> m_signals;                     // what it sends to them

		private:
			enum Stop { Stop_None, Stop_End, Stop_State, Stop_Label, Stop_Event };

			uint32_t U32(const Code& code, size_t at) const
			{
				uint32_t value;
				memcpy(&value, &(*code.data)[at], sizeof(value));
				return value;
			}
			int Arg(const Code& code, size_t at, int n) const { return (int)U32(code, at + 4 + 4 * n); }
			std::string Name(const Code& code, size_t at, int n = 0) const
			{
				const char* text = (const char*)&(*code.data)[at + 4 + 4 * n];
				return std::string(text, strnlen(text, ScriptFormat::kNameSize));
			}
			uint32_t SizeAt(const Code& code, size_t at) const { return m_source.sizes->SizeOf(U32(code, at)); }

			// ---- the walk ----
			// Runs a block from its start; follows its labels. A subroutine's walk returns to the caller.
			void Walk(const Code& code)
			{
				size_t at = code.Begin(*m_source.sizes);
				if (!code.block->subroutine)
					m_root = code;
				for (;;)
				{
					while (at < code.End() && m_stop == Stop_None)
						at = Step(code, at);
					if (m_stop == Stop_None && at >= code.End() && !code.block->subroutine)
						m_stop = Stop_End;
					if (m_stop == Stop_Label)
					{
						const size_t label = FindLabel(code, m_label);
						if (label)
						{
							m_stop = Stop_None;
							at = label;
							continue;
						}
						if (code.block->subroutine)
							return;   // the caller's label
						m_card.incomplete = true;
						m_stop = Stop_End;
					}
					if (code.block->subroutine)
						return;
					const Stop stop = m_stop;
					Flush();
					// The end, or held until an event: go on from where that event sends it.
					const bool timed = m_stop == Stop_Event;
					const int event = timed ? m_event : stop == Stop_End ? NextEvent(code) : 0;
					if (!event)
						return;
					const Phase& before = m_card.phases.back();
					const int since = timed && before.at >= 0 ? before.at + (int)before.frames.size() : -1;
					m_label = m_targets[event];
					if (event == kLanding)
					{
						if (timed)
							m_card.air = Air_Landed;
						m_motion.height = m_motion.speed = m_motion.stopIn = 0;
						m_motion.gravityKnown = false;
						if (m_landingMoves)
							Lose(Air_Motion);
					}
					else if (!timed)
						Lose(Air_Event);
					if (timed && event == kFalling)
						m_targets.erase(event);   // still to land
					else
						m_targets.clear();
					m_seen.clear();
					m_holding = m_repeat = false;
					m_rounds = 0;
					m_card.phases.emplace_back();
					m_card.phases.back().event = event;
					m_card.phases.back().at = since;
					m_stop = Stop_Label;
				}
			}

			// What ends the part just read. Landing also counts when the move ends by itself.
			int NextEvent(const Code& code)
			{
				if (m_card.phases.size() > 6)
					return 0;
				const auto landing = m_targets.find(kLanding);
				if (landing != m_targets.end() && !m_passed.count(landing->second) && FindLabel(code, landing->second))
					return kLanding;
				if (!m_holding)
					return 0;
				int event = 0;
				for (const auto& target : m_targets)
				{
					if (m_passed.count(target.second) || !FindLabel(code, target.second))
						continue;
					if (event && m_targets[event] != target.second)
						return 0;   // more than one way on
					event = target.first;
				}
				return event;
			}

			size_t FindLabel(const Code& code, int label) const
			{
				for (size_t at = code.Begin(*m_source.sizes); at < code.End(); at += SizeAt(code, at))
					if (U32(code, at) == Op_Label && Arg(code, at, 0) == label)
						return at;
				return 0;
			}

			// Past the end of the part a command opens.
			size_t Skip(const Code& code, size_t at, uint32_t open, uint32_t close) const
			{
				int depth = 0;
				for (; at < code.End(); at += SizeAt(code, at))
				{
					const uint32_t op = U32(code, at);
					if (op == open)
						++depth;
					else if (op == close && --depth == 0)
						return at + SizeAt(code, at);
				}
				return code.End();
			}

			void Goto(const Code& code, int label, size_t at)
			{
				m_stop = Stop_Label;
				m_label = label;
				const int now = (int)m_card.phases.back().frames.size() + (m_open ? m_segment.length : 0);
				// Back to the same place with nothing changed: it goes round until an event.
				const auto seen = m_seen.find(label);
				if (seen != m_seen.end() && seen->second.first == m_slots)
				{
					// An event with a known frame: round and round until then.
					if (now > seen->second.second && m_rounds < kLongestJump && NextCut())
					{
						++m_rounds;
						m_repeat = true;
					}
					else
					{
						m_holding = true;
						const size_t from = FindLabel(code, label);
						for (Created& created : m_card.objects)
							if (from && created.offset > from && created.offset < at && !created.common)
								m_loops.insert(created.name);
						for (size_t in = from; in && in < at; in += SizeAt(code, in))
							m_card.manyHits = m_card.manyHits || U32(code, in) == Op_NewHit;
						Flush();
						if (m_stop == Stop_Event)
							return;
						m_card.phases.back().holds = true;
						m_stop = Stop_End;
					}
				}
				m_seen[label] = { m_slots, now };
			}

			size_t Step(const Code& code, size_t at)
			{
				const uint32_t op = U32(code, at);
				const uint32_t size = SizeAt(code, at);
				const size_t next = at + size;
				if (!size || ++m_commands > kMaxCommands || m_card.phases.back().frames.size() > kMaxFrames)
				{
					m_card.incomplete = true;
					m_stop = Stop_End;
					return code.End();
				}
				bool reset = false;
				switch (op)
				{
				case Op_SpriteIf:
				{
					const Check check = Test(code, at, 9);
					Note(check, true);
					if (!check.known || !check.result)
						return next;
				}
				// A sprite like any other from here.
				case Op_Sprite:
					Flush();
					if (m_stop != Stop_None)
						return next;
					m_segment = Segment();
					m_segment.repeat = m_repeat;
					m_segment.sprite = Name(code, at);
					m_segment.length = Arg(code, at, 8);
					m_segment.offset = at + 4 + 32;
					m_segment.common = code.common;
					m_segment.subroutine = code.block->subroutine ? code.block->name : std::string();
					m_segment.holds = m_segment.length >= kHold || m_segment.length < 0;
					m_segment.start = 1 + (int)m_card.phases.back().frames.size();
					m_segment.phase = (int)m_card.phases.size() - 1;
					m_open = true;
					m_noHitForSprite = false;
					// Its commands run first, then it waits.
					if (m_segment.holds)
					{
						m_segment.length = 1;
						size_t rest = next;
						while (rest < code.End() && m_stop == Stop_None && U32(code, rest) != Op_Sprite && U32(code, rest) != 3 &&
							U32(code, rest) != Op_Label && U32(code, rest) != Op_Goto)
							rest = Step(code, rest);
						if (const int frames = NextCut())
							m_segment.length = frames;
						Flush();
						if (m_stop != Stop_None)
							return rest;
						m_holding = true;
						m_card.phases.back().holds = true;
						m_stop = Stop_End;
						return rest;
					}
					return next;

				case Op_Label:
					m_passed.insert(Arg(code, at, 0));
					m_seen[Arg(code, at, 0)] = { m_slots, (int)m_card.phases.back().frames.size() + (m_open ? m_segment.length : 0) };
					return next;
				case Op_Goto:
					Goto(code, Arg(code, at, 0), at);
					return next;
				case Op_GotoIf:
				case Op_GotoIfNot:
				{
					const Check check = Test(code, at, 1);
					const bool jump = check.known && check.result == (op == Op_GotoIf);
					Note(check, true);
					if (jump)
						Goto(code, Arg(code, at, 0), at);
					return next;
				}
				case Op_SpriteTimeIf:
				{
					const Check check = Test(code, at, 1);
					Note(check, true);
					if (check.known && check.result && m_open)
						m_segment.length = (std::max)(0, (std::min)(Arg(code, at, 0), kHold));
					return next;
				}
				case Op_JumpToState:
					m_jump = Name(code, at);
					m_stop = Stop_State;
					return next;
				case Op_ExitState:
					m_stop = Stop_End;
					return next;

				case Op_If:
				case Op_IfNot:
				{
					const Check check = Test(code, at, 0);
					const uint32_t close = op == Op_If ? Op_EndIf : Op_EndIfNot;
					const bool taken = check.result == (op == Op_If);
					const size_t end = Skip(code, at, op, close);
					Note(check, !check.known && Timed(code, next, end));
					m_lastKnown = check.known;
					if (!check.known && Vertical(code, next, end))
						Lose(Air_Motion);
					if (taken)
					{
						m_ifs.push_back(true);
						return next;
					}
					CollectSkipped(code, next, end, (op == Op_If ? "" : "not ") + check.text);
					m_lastIf = false;
					return end;
				}
				case Op_EndIf:
				case Op_EndIfNot:
					m_lastIf = true;
					if (!m_ifs.empty())
						m_ifs.pop_back();
					return next;
				case Op_Else:
					if (!m_lastIf)
					{
						if (!m_lastKnown && Vertical(code, next, Skip(code, at, Op_Else, Op_EndElse)))
							Lose(Air_Motion);
						return next;
					}
					{
						const size_t end = Skip(code, at, Op_Else, Op_EndElse);
						CollectSkipped(code, next, end, "otherwise");
						return end;
					}
				case Op_EndElse:
					return next;

				case Op_Upon:
				{
					const int event = Arg(code, at, 0);
					if (event == 0)
						return next;   // at once
					const size_t end = Skip(code, at, Op_Upon, Op_EndUpon);
					m_unsure.erase(event);
					bool checks = false;
					for (size_t in = next; in < end; in += SizeAt(code, in))
					{
						const uint32_t inner = U32(code, in);
						checks = checks || inner == Op_If || inner == Op_IfNot;
						if (inner == Op_UponGoto)
						{
							m_targets[event] = Arg(code, in, 0);
							if (checks)
								m_unsure.insert(event);
						}
						else if (inner == Op_JumpToState || inner == Op_ExitState)
							m_unsure.insert(event);
					}
					Expect(event);
					if (event == kLanding)
						m_landingMoves = Rises(code, next, end);
					else if (Vertical(code, next, end))
					{
						if (IsTouch(event))
							m_card.touchMoves = true;
						else if (event != 1)
							Lose(Air_Motion);
					}
					CollectSkipped(code, next, end, EventText(event));
					return end;
				}
				case Op_ClearUpon:
					m_targets.erase(Arg(code, at, 0));
					m_unsure.erase(Arg(code, at, 0));
					return next;
				case Op_GotoUpon:
					m_targets[Arg(code, at, 0)] = Arg(code, at, 1);
					m_unsure.erase(Arg(code, at, 0));
					Expect(Arg(code, at, 0));
					if (Arg(code, at, 0) == kLanding)
						m_landingMoves = false;
					return next;
				case Op_StateUpon:
					m_unsure.insert(Arg(code, at, 0));
					return next;
				case Op_RunOnObject:
				{
					const size_t end = Skip(code, at, Op_RunOnObject, Op_EndRunOnObject);
					for (size_t in = next; in < end; in += SizeAt(code, in))
						if (Steers(U32(code, in)))
							for (const Created& created : m_card.objects)
								m_changed.insert(created.name);
					return end;
				}

				case Op_CallSubroutine:
				{
					Code sub;
					const std::string name = Name(code, at);
					sub.data = code.data;
					sub.common = code.common;
					sub.block = (code.common ? m_source.commonScript : m_source.script)->Find(name, true);
					if (!sub.block && !code.common && m_source.commonScript && m_source.commonData)
					{
						sub.data = m_source.commonData;
						sub.common = true;
						sub.block = m_source.commonScript->Find(name, true);
					}
					if (!sub.block || m_depth > 8)
						return next;
					++m_depth;
					const std::vector<bool> ifs = m_ifs;
					Walk(sub);
					m_ifs = ifs;
					--m_depth;
					return next;
				}

				case Op_Check1:
				case Op_Check2:
					m_check = Compare(code, at);
					return next;
				case Op_Store:
					if (Arg(code, at, 0) == 2)
						Assign(Arg(code, at, 1), Access(code, at, 2));
					return next;
				case Op_Modify:
					if (Arg(code, at, 1) == 2)
					{
						int result = 0;
						const Operand left = Access(code, at, 1), right = Access(code, at, 3);
						Operand value;
						value.known = left.known && right.known && Compute(Arg(code, at, 0), left.number, right.number, result);
						value.number = result;
						Assign(Arg(code, at, 2), value);
					}
					return next;

				case Op_EnableNormals:
					// Free to act before its sprites are over.
					if (Arg(code, at, 0) && m_open && !m_card.phases.back().freeFrom)
						m_card.phases.back().freeFrom = m_segment.start;
					return next;

				case Op_NewHit:
					m_canHit = m_newHit = true;
					m_never = false;
					m_newHitAt = m_depth || code.common ? 0 : next;
					return next;
				case Op_NoHit:
					m_canHit = false;
					return next;
				case Op_NoHitForSprite:
					m_noHitForSprite = true;
					return next;
				case Op_NoHitboxes:
					m_noHitboxes = Arg(code, at, 0) != 0;
					return next;
				case Op_NoHitForState:
					m_never = true;
					return next;

				case Op_Flash:
					m_flash = (std::max)(0, Arg(code, at, 0));
					return next;
				case Op_Recovery:
					m_counter = false;
					return next;
				case Op_CreateObject:
				case Op_CreateShared:
				{
					Create(code, at, m_card.phases.back().at < 0 ? 0 : m_card.phases.back().at + Now(), std::string());
					return next;
				}
				case Op_SpeedY:
					if (Arg(code, at, 0) > 0 && !m_card.leavesGround && m_open && m_card.phases.size() == 1 && !m_attack.count(Kind_Air))
						m_card.leavesGround = m_segment.start;
					break;
				case Op_LandingStiff:
					m_card.landingRecovery = (std::max)(0, Arg(code, at, 0) - 1);   // counted so on every known move
					return next;

				case Op_WhiffCancel:
				case Op_HitCancel:
				case Op_Cancel:
				{
					Cancel cancel;
					cancel.state = Name(code, at);
					cancel.from = Now();
					cancel.until = -1;
					for (const Cancel& open : m_card.cancels)
						if (open.until < 0 && open.state == cancel.state)
							return next;
					m_card.cancels.push_back(cancel);
					return next;
				}
				case Op_NoCancel:
					for (Cancel& open : m_card.cancels)
						if (open.until < 0 && open.state == Name(code, at))
							open.until = Now();
					return next;

				case Op_Invincible:
					m_invincible = Arg(code, at, 0) != 0;
					return next;
				case Op_InvincibleFor:
					m_timer = Arg(code, at, 0);
					return next;
				case Op_InvincibleTo:
					m_to = Bits(code, at);
					return next;
				case Op_GuardPoint:
					m_guardPoint = Arg(code, at, 0) != 0;
					return next;

				case Op_ResetAttack:
					m_attack.clear();
					return next;
				case Op_ExtraHitstop:
				{
					Value value = Written(code, at);
					m_attack[Extra_GuardHitstop] = value;
					return next;
				}
				case kAttribute:
				{
					Value value = Written(code, at);
					value.number = Bits(code, at);
					m_attack[kAttribute] = value;
					return next;
				}
				default:
					break;
				}
				if (op == 21007 || op == 21012)
					m_signals.insert(Arg(code, at, op == 21007 ? 1 : 8));
				// How often an object touches, by several counts.
				if ((op == 11089 || op == 12052 || op == 23089 || op == 23182) && Arg(code, at, 0) != 1)
					m_card.manyHits = true;
				if (MovesVertically(op) || op == 1022 || op == 1037)
					Move(op, size > 4 ? Arg(code, at, 0) : 0);
				else if (IsOtherCheck(op))
				{
					m_check = Check();
					m_check.offset = at;
					m_check.known = m_check.result = m_assumptions.checks.count(at) != 0;
					m_check.text = "check " + std::to_string(op);
					for (uint32_t n = 0; 4 + 4 * n < size && n < 4 && size < 36; ++n)
						m_check.text += (n ? ", " : " ") + std::to_string(Arg(code, at, n));
					if (size >= 36)
						m_check.text += " " + Name(code, at);
				}
				else if (IsKind(op))
				{
					m_attack.clear();
					m_isAttack = true;
					if (op == Op_DeadAngle)
						m_timer = 20;
					m_kindAt = m_depth || code.common ? 0 : next;
					for (const KindValue& kind : kKinds)
						if (kind.kind == op)
						{
							Value value = Written(code, at);
							value.origin = Origin_AttackKind;
							value.number = kind.number;
							m_attack[kind.opcode] = value;
						}
				}
				else if (const uint32_t target = Target(op, reset))
				{
					if (reset)
						m_attack.erase(target);
					else if (target == Op_Multiplier && m_attack.count(target))
					{
						m_attack[target].number = m_attack[target].number * Arg(code, at, 0) / 100;
						m_attack[target].combined = true;
					}
					else
						m_attack[target] = Written(code, at);
				}
				return next;
			}

			// ---- sprites ----
			int Now() const { return m_open ? m_segment.start : 1; }

			void Create(const Code& code, size_t at, int frame, const std::string& when)
			{
				Created created;
				created.name = Name(code, at);
				created.frame = frame;
				created.when = when;
				created.common = code.common;
				created.shared = U32(code, at) == Op_CreateShared;
				created.offset = at;
				if (when.empty() || std::none_of(m_card.objects.begin(), m_card.objects.end(), [&](const Created& other)
					{ return other.offset == at && other.common == code.common; }))
					m_card.objects.push_back(created);
			}

			// What a move does to an object it has just created, beyond placing it.
			static bool Steers(uint32_t op)
			{
				bool reset;
				return Target(op, reset) || IsKind(op) || op == Op_UponGoto || op == Op_JumpToState || op == Op_Store || op == Op_Modify ||
					op == 51 || op == 21007 || (op >= Op_NewHit && op <= Op_NoHitboxes) || op == Op_NoHitForState;
			}

			// ---- the height ----
			// Does the character's move list have this state from the ground, and only from there?
			bool StartsOnGround(const std::string& state) const
			{
				bool ground = false;
				for (const Block& block : m_source.script->blocks)
				{
					if (!block.subroutine)
						continue;
					Code code;
					code.data = m_source.data;
					code.block = &block;
					bool open = false;
					for (size_t at = block.offset; at < code.End() && SizeAt(code, at); at += SizeAt(code, at))
					{
						const uint32_t op = U32(code, at);
						if (op == 14001)
						{
							open = Name(code, at) == state;
							const int type = Arg(code, at, 8), button = type >> 8, way = type & 0xFF;
							if (!open)
								continue;
							if (type == 0x601 || (button >= 1 && button <= 4 && way >= 9 && way <= 14))
								return false;
							ground = ground || (type >= 0x600 && type <= 0x605) || (button >= 1 && button <= 4 && way <= 5);
						}
						else if (op == 14002)
							open = false;
						else if (open && op == 14003)
						{
							if (Arg(code, at, 0) == 0x2001)
								return false;
							ground = ground || Arg(code, at, 0) == 0x2000;
						}
					}
				}
				return ground;
			}

			// The character's own gravity: the one every initGravity of its script agrees on.
			bool OwnGravity(int& gravity) const
			{
				bool found = false;
				gravity = kWorldGravity;
				for (const Block& block : m_source.script->blocks)
				{
					Code code;
					code.data = m_source.data;
					code.block = &block;
					for (size_t in = block.offset; in < code.End() && SizeAt(code, in); in += SizeAt(code, in))
						if (U32(code, in) == 12011)
						{
							if (found && Arg(code, in, 0) != gravity)
								return false;
							found = true;
							gravity = Arg(code, in, 0);
						}
				}
				return true;
			}

			void Lose(Air why)
			{
				if (m_motion.known && m_card.air != Air_Landed)
					m_card.air = why;
				m_motion.known = false;
			}

			bool Vertical(const Code& code, size_t at, size_t end) const
			{
				for (; at < end; at += SizeAt(code, at))
					if (MovesVertically(U32(code, at)))
						return true;
				return false;
			}
			// More than stopping there.
			bool Rises(const Code& code, size_t at, size_t end) const
			{
				for (; at < end; at += SizeAt(code, at))
				{
					const uint32_t op = U32(code, at);
					if (MovesVertically(op) && op != 1084 && op != 1035 && op != 1043 && op != 1044 && !(op == Op_SpeedY && Arg(code, at, 0) <= 0) &&
						!(op == 1006 && Arg(code, at, 0) == 0))
						return true;
				}
				return false;
			}

			void Move(uint32_t op, int number)
			{
				Motion& m = m_motion;
				const auto percent = [&](int value) { return (int)((long long)value * number / 100); };
				switch (op)
				{
				case 1006: m.height = number; break;
				case 1007: m.height += number; break;
				case 1020: m.speed = number; break;
				case 1021: m.speed += number; break;
				case 1022: m.savedSpeed = m.speed; m.speedSaved = true; break;
				case 1023: if (!m.speedSaved) Lose(Air_Motion); m.speed = m.savedSpeed; break;
				case 1024: m.speed = percent(m.speed); break;
				case 1035: m.gravity = number; m.gravityKnown = true; break;
				case 1036: m.gravity += number; break;
				case 1037: m.savedGravity = m.gravity; m.gravitySaved = m.gravityKnown; break;
				case 1038: m.gravity = m.savedGravity; m.gravityKnown = m.gravitySaved; break;
				case 1039: m.gravity = percent(m.gravity); break;
				case 1043: m.gravityKnown = OwnGravity(m.gravity); break;
				case 1044: m.gravity = kWorldGravity; m.gravityKnown = true; break;
				case 1055: m.gravity = kDamageGravity; m.gravityKnown = true; break;
				case 1082: m.stopIn = (std::max)(0, number); break;
				case 1084: m.Stop(); break;
				case 23026: m.ground = number; break;
				default: Lose(Air_Motion); break;   // random, relative to something else, or no ground
				}
			}

			// Something else than touching, landing or its own end sends an object on: each frame, or a signal.
			void Expect(int event)
			{
				if (!m_card.hits.empty() || !m_targets.count(event))
					return;
				if (event >= 32 && event <= 52)
					m_card.signals.insert(event);
				else if (event == 3 || event == 58)
					m_card.elsewhere = true;
			}

			static bool IsTouch(int event) { return event >= 10 && event <= 12; }

			// Can the frame of an event be told from the height? Not if another may come first.
			int EventAfter(const Motion& motion, bool falling) const
			{
				const auto leads = [&](int event)
				{
					const auto target = m_targets.find(event);
					return target != m_targets.end() && m_root.block && FindLabel(m_root, target->second);
				};
				if (m_card.phases.size() > 6)
					return 0;
				if (motion.Landed() && leads(kLanding))
					return kLanding;
				return falling && leads(kFalling) ? kFalling : 0;
			}

			bool Follows()
			{
				if (!m_motion.known)
					return false;
				if (!m_targets.count(kLanding) && !m_targets.count(kFalling))
					return true;
				bool sure = m_unsure.empty();
				for (const auto& target : m_targets)
					sure = sure && (target.first == kLanding || target.first == kFalling || target.first == 1 || IsTouch(target.first));
				if (!sure && (m_motion.height > 0 || m_motion.speed > 0))
					Lose(Air_Event);
				return sure;
			}

			// Frames from here to the next event the height leads to, if nothing changes; 0 = none.
			int NextCut()
			{
				if (!Follows())
					return 0;
				Motion motion = m_motion;
				for (int frame = 1; frame <= kLongestJump; ++frame)
				{
					const bool falling = motion.speed < 0;
					if (!motion.Step())
						return 0;
					if (EventAfter(motion, falling))
						return frame;
				}
				return 0;
			}

			// The frames of a sprite: how many are shown before an event cuts it, and which.
			int Advance(int& length)
			{
				if (!Follows())
					return 0;
				for (int frame = 1; frame <= length; ++frame)
				{
					const bool falling = m_motion.speed < 0;
					if (!m_motion.Step())
					{
						Lose(Air_Motion);
						return 0;
					}
					if (const int event = EventAfter(m_motion, falling))
					{
						length = frame;
						return event;
					}
				}
				return 0;
			}

			// What every state starts from.
			void Enter()
			{
				m_unsure.clear();
				m_landingMoves = false;
				m_rounds = 0;
				m_repeat = false;
				m_targets.clear();
				m_passed.clear();
				m_seen.clear();
				m_ifs.clear();
				m_attack.clear();
				m_isAttack = m_never = m_noHitForSprite = m_noHitboxes = m_invincible = m_guardPoint = false;
				m_canHit = m_newHit = m_counter = true;
				m_timer = 0;
				m_to = Hits_All;
				m_kindAt = m_newHitAt = 0;
			}

			// A sprite's own commands have run: its frames are known.
			void Flush()
			{
				if (!m_open)
					return;
				m_open = false;
				if (m_segment.length <= 0)
					return;
				m_event = Advance(m_segment.length);
				if (m_event)
					m_stop = Stop_Event;
				Phase& phase = m_card.phases.back();
				if (phase.frames.size() > kMaxFrames)
				{
					m_card.incomplete = true;
					return;
				}
				// "keep" leaves the picture, and its boxes, as they were.
				if (m_segment.sprite != "keep")
					m_shown = m_segment.sprite;
				const bool active = m_isAttack && m_canHit && !m_noHitForSprite && !m_noHitboxes && !m_never &&
					m_source.hasHitbox && m_source.hasHitbox(m_shown);
				if (active)
					AddHit();
				const int index = (int)m_card.segments.size();
				m_card.segments.push_back(m_segment);
				for (int i = 0; i < m_segment.length && phase.frames.size() <= kMaxFrames; ++i)
				{
					Frame frame;
					frame.segment = index;
					frame.counter = m_counter;
					const bool on = m_invincible || m_timer > 0;
					frame.invincible = on && !m_guardPoint ? m_to : 0;
					frame.guardPoint = on && m_guardPoint ? m_to : 0;
					if (m_timer > 0)
						--m_timer;
					// It starts after the frame that calls it.
					frame.flash = m_flashing > 0;
					if (m_flashing > 0)
						--m_flashing;
					if (m_flash)
						m_flashing = m_flash;
					m_flash = 0;
					phase.frames.push_back(frame);
				}
			}

			void AddHit()
			{
				std::vector<Hit>& hits = m_card.hits;
				const int phase = (int)m_card.phases.size() - 1;
				const bool first = hits.empty() || m_newHit;
				if (first || hits.back().phase != phase || !Same(hits.back().values, m_attack))
				{
					Hit hit;
					hit.values = m_attack;
					hit.phase = phase;
					hit.late = !first;
					hit.insertAt = hit.late ? 0 : hits.empty() ? m_kindAt : m_newHitAt;
					hits.push_back(hit);
				}
				m_newHit = false;
				std::vector<std::pair<int, int>>& windows = hits.back().windows;
				const int length = m_segment.holds && !m_event ? 0 : m_segment.length;
				if (!windows.empty() && windows.back().second && windows.back().first + windows.back().second == m_segment.start)
					windows.back().second = length ? windows.back().second + length : 0;
				else
					windows.push_back({ m_segment.start, length });
				m_segment.hit = (int)hits.size() - 1;
			}

			static bool Same(const std::map<uint32_t, Value>& a, const std::map<uint32_t, Value>& b)
			{
				return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
					[](const std::pair<const uint32_t, Value>& x, const std::pair<const uint32_t, Value>& y)
					{ return x.first == y.first && x.second.number == y.second.number; });
			}

			Value Written(const Code& code, size_t at) const
			{
				Value value;
				value.number = Arg(code, at, 0);
				value.origin = Origin_Written;
				value.common = code.common;
				value.offset = at + 4;
				if (code.block->subroutine)
					value.subroutine = code.block->name;
				return value;
			}

			// head, body, foot, projectile, throw
			int Bits(const Code& code, size_t at) const
			{
				int bits = 0;
				for (int n = 0; n < 5; ++n)
					if (Arg(code, at, n))
						bits |= 1 << n;
				return bits;
			}

			// ---- conditions ----
			struct Operand { bool known = false; int number = 0; int slot = -1; };

			// { 0, number } or { 2, variable }
			Operand Access(const Code& code, size_t at, int n) const
			{
				Operand operand;
				const int kind = Arg(code, at, n), number = Arg(code, at, n + 1);
				if (kind == 0)
				{
					operand.known = true;
					operand.number = number;
				}
				else if (kind == 2)
				{
					operand.slot = number;
					const auto it = m_slots.find(number);
					operand.known = it != m_slots.end();
					operand.number = operand.known ? it->second : 0;
				}
				return operand;
			}

			void Assign(int slot, const Operand& value)
			{
				if (value.known)
					m_slots[slot] = value.number;
				else
					m_slots.erase(slot);
			}

			static bool Compute(int how, int a, int b, int& out)
			{
				switch (how)
				{
				case 0: out = (int)((uint32_t)a + (uint32_t)b); return true;
				case 1: out = (int)((uint32_t)a - (uint32_t)b); return true;
				case 2: out = (int)((uint32_t)a * (uint32_t)b); return true;
				case 5: out = a && b; return true;
				case 6: out = a || b; return true;
				case 7: out = a & b; return true;
				case 8: out = a | b; return true;
				case 9: out = a == b; return true;
				case 10: out = a > b; return true;
				case 11: out = a < b; return true;
				case 12: out = a >= b; return true;
				case 13: out = a <= b; return true;
				case 15: out = a != b; return true;
				default: return false;
				}
			}

			static std::string Text(const Operand& operand)
			{
				return operand.slot >= 0 ? "var " + std::to_string(operand.slot) : std::to_string(operand.number);
			}

			Check Compare(const Code& code, size_t at) const
			{
				static const char* const kSigns[] = { "+", "-", "x", "/", "%", "and", "or", "&", "|", "=", ">", "<", ">=", "<=", "&~", "!=" };
				Check check;
				check.offset = at;
				const int how = Arg(code, at, 0);
				const Operand left = Access(code, at, 1);
				int result = 0;
				if (U32(code, at) == Op_Check1)
				{
					check.known = left.known && (how == 0 || how == 1);
					check.result = check.known && (left.number != 0) == (how == 0);
					check.text = Text(left) + (how == 0 ? " != 0" : how == 1 ? " = 0" : " ?");
				}
				else
				{
					const Operand right = Access(code, at, 3);
					check.known = left.known && right.known && Compute(how, left.number, right.number, result);
					check.result = result != 0;
					check.text = Text(left) + " " + (how >= 0 && how < 16 ? kSigns[how] : "?") + " " + Text(right);
					if (right.slot >= 0)
						check.slots.push_back(right.slot);
				}
				if (left.slot >= 0)
					check.slots.push_back(left.slot);
				return check;
			}

			// The condition of an if: a variable, or variable 0 for what the check before found.
			Check Test(const Code& code, size_t at, int n) const
			{
				const Operand operand = Access(code, at, n);
				if (operand.slot == 0)
					return m_check;
				Check check;
				check.offset = at;
				check.known = operand.known;
				check.result = operand.known && operand.number != 0;
				check.text = Text(operand);
				if (operand.slot >= 0)
					check.slots.push_back(operand.slot);
				return check;
			}

			void Note(const Check& check, bool timing)
			{
				if (check.slots.empty() && check.known && !m_assumptions.checks.count(check.offset))
					return;   // a number
				for (Condition& known : m_card.conditions)
					if (known.offset == check.offset)
					{
						known.timing = known.timing || (timing && !check.known);
						return;
					}
				Condition condition;
				condition.text = check.text;
				condition.slots = check.slots;
				condition.offset = check.offset;
				condition.known = check.known;
				condition.result = check.result;
				condition.timing = timing && !check.known;
				m_card.conditions.push_back(condition);
			}

			// Would the frames differ if this part ran?
			bool Timed(const Code& code, size_t at, size_t end) const
			{
				while (at < end)
				{
					switch (U32(code, at))
					{
					case Op_Upon:
						if (Arg(code, at, 0) == 0)
							break;
						// Only once its event happens.
						at = Skip(code, at, Op_Upon, Op_EndUpon);
						continue;
					case Op_Sprite: case Op_Label: case Op_Goto: case Op_GotoIf: case Op_GotoIfNot: case Op_SpriteTimeIf:
					case Op_JumpToState: case Op_ExitState: case Op_NewHit: case Op_NoHit: case Op_NoHitForSprite:
					case Op_NoHitForState: case Op_NoHitboxes:
						return true;
					default: break;
					}
					at += SizeAt(code, at);
				}
				return false;
			}

			static std::string EventText(int event)
			{
				switch (event)
				{
				case 2: return "on landing";
				case 10: case 11: return "once it touched";
				case 12: return "once it hit";
				default: return "on event " + std::to_string(event);
				}
			}

			// The values a part that does not run would have written.
			void CollectSkipped(const Code& code, size_t at, size_t end, const std::string& when)
			{
				for (; at < end; at += SizeAt(code, at))
				{
					bool reset;
					if (U32(code, at) == Op_CreateObject || U32(code, at) == Op_CreateShared)
						Create(code, at, 0, when);
					const uint32_t target = Target(U32(code, at), reset);
					if (!target || reset)
						continue;
					Alternative other;
					other.opcode = target;
					other.value = Written(code, at);
					other.when = when;
					if (std::none_of(m_card.alternatives.begin(), m_card.alternatives.end(), [&](const Alternative& a)
						{ return a.value.offset == other.value.offset && a.value.common == other.value.common; }))
						m_card.alternatives.push_back(other);
				}
			}

			const Source& m_source;
			const Assumptions& m_assumptions;
			Card& m_card;

			std::map<int, int> m_slots;
			Check m_check;
			std::vector<bool> m_ifs;
			bool m_lastIf = false;

			Stop m_stop = Stop_None;
			int m_label = 0, m_depth = 0;
			std::string m_jump;
			size_t m_commands = 0;
			std::map<int, int> m_targets;                // event -> label
			std::set<int> m_passed;                      // labels
			std::map<int, std::pair<std::map<int, int>, int>> m_seen;   // label -> the variables when it was reached, and the frame
			bool m_holding = false;

			Motion m_motion;
			Code m_root;                                 // the state itself: where labels are
			std::set<int> m_unsure;                      // events that lead somewhere only sometimes, or to another state
			bool m_landingMoves = false, m_lastKnown = true, m_repeat = false;
			int m_event = 0, m_rounds = 0;

			Segment m_segment;
			bool m_open = false;
			std::string m_shown;
			std::map<uint32_t, Value> m_attack;
			bool m_isAttack = false, m_canHit = true, m_newHit = false, m_never = false;
			bool m_noHitForSprite = false, m_noHitboxes = false;
			size_t m_kindAt = 0, m_newHitAt = 0;
			bool m_counter = true, m_invincible = false, m_guardPoint = false;
			int m_timer = 0, m_to = Hits_All;
			int m_flash = 0, m_flashing = 0;   // frames: asked for, left
		};

		Value Default(Origin origin, int number)
		{
			Value value;
			value.origin = origin;
			value.number = number;
			return value;
		}

		const Value* Find(const Hit& hit, uint32_t opcode)
		{
			const auto it = hit.values.find(opcode);
			return it != hit.values.end() ? &it->second : nullptr;
		}
	}

	bool Card::TimingUncertain() const
	{
		return incomplete || std::any_of(conditions.begin(), conditions.end(), [](const Condition& c) { return c.timing && !c.known; });
	}

	int Card::Startup() const
	{
		if (!hits.empty())
			return phases[hits[0].phase].at < 0 ? 0 : phases[hits[0].phase].at + hits[0].windows[0].first;
		int first = 0;
		for (const Projectile& projectile : projectiles)
		{
			const int frame = StartupOf(*this, projectile);
			if (!frame)
				return 0;   // it could be the first
			first = first ? (std::min)(first, frame) : frame;
		}
		return first;
	}

	std::string Card::StartupText() const
	{
		const int created = hits.empty() ? Startup() : 0;
		if (hits.empty() && !created)
			return std::string();
		std::string text;
		int run = 0;
		bool flash = false;
		const auto close = [&]()
		{
			if (run)
				text += (text.empty() ? "" : "+") + (flash ? "(" + std::to_string(run) + ")" : std::to_string(run));
			run = 0;
		};
		if (created)
		{
			// It may hit once the move is over.
			for (int i = 0; i < created; ++i, ++run)
				if (i < (int)phases[0].frames.size() && phases[0].frames[i].flash != flash)
				{
					close();
					flash = !flash;
				}
			close();
			return text;
		}
		for (int p = 0; p <= hits[0].phase; ++p)
		{
			const int count = p < hits[0].phase ? phases[p].Length() : hits[0].windows[0].first;
			for (int i = 0; i < count; ++i)
			{
				if (phases[p].frames[i].flash != flash)
				{
					close();
					flash = !flash;
				}
				++run;
			}
			if (p < hits[0].phase && phases[p + 1].at < 0)
			{
				close();
				text += "...";
			}
		}
		close();
		return text;
	}

	int Card::LongestSegment(int part) const
	{
		int best = -1;
		const int phase = hits.empty() ? 0 : hits[0].phase;
		// Only an object hits: what makes it later is what comes before it is created.
		int created = 0;
		const int startup = hits.empty() ? Startup() : 0;
		for (const Projectile& projectile : projectiles)
			if (startup && projectile.from.empty() && StartupOf(*this, projectile) == startup)
				created = projectile.frames[0];
		bool seen = false;
		int last = -1;
		for (int i = 0; i < (int)segments.size(); ++i)
			if (segments[i].hit >= 0)
				last = i;
		for (int i = 0; i < (int)segments.size(); ++i)
		{
			const Segment& segment = segments[i];
			seen = seen || segment.hit >= 0;
			const int now = segment.hit >= 0 ? 1 : !seen ? 0 : i > last ? 2 : -1;
			if (hits.empty() && segment.start >= created)
				continue;
			const bool landing = part == 2 && air == Air_Landed && End() >= 0;
			if (segment.phase != (landing ? (int)phases.size() - 1 : phase) || now != part || segment.common || segment.holds || segment.repeat)
				continue;
			if (best < 0 || segment.length > segments[best].length)
				best = i;
		}
		return best;
	}

	std::string Card::Active() const
	{
		std::string text;
		int end = 0, phase = -1;
		int length = 0;
		bool open = false;
		const auto close = [&]() { if (open) text += length ? std::to_string(length) : "..."; open = false; };
		for (const Hit& hit : hits)
			for (const auto& window : hit.windows)
			{
				if (open && hit.late && hit.phase == phase && window.first == end)
				{
					length = window.second ? length + window.second : 0;
					end = window.first + window.second;
					continue;
				}
				close();
				if (!text.empty())
					text += hit.phase != phase || window.first <= end ? ", " : "(" + std::to_string(window.first - end) + ")";
				phase = hit.phase;
				length = window.second;
				end = window.first + window.second;
				open = true;
			}
		close();
		return text;
	}

	int Card::Recovery() const
	{
		if (hits.empty())
			return 0;
		const int phase = hits.back().phase;
		const auto& window = hits.back().windows.back();
		if (End() >= 0 && phases[phase].at >= 0)
			return End() - (phases[phase].at + window.first + window.second - 1);
		if (phases[phase].holds)
			return -1;
		return phases[phase].Length() - (window.first + window.second - 1);
	}

	int Card::End() const
	{
		return phases.empty() || phases.back().holds || phases.back().at < 0 ? -1 : phases.back().at + phases.back().Length();
	}

	int Card::Landing() const
	{
		int frames = 0;
		for (size_t i = hits.empty() ? 1 : hits.back().phase + 1; i < phases.size(); ++i)
			if (phases[i].event == kLanding)
				frames = phases[i].Length();
		return frames;
	}

	int Card::Total() const
	{
		return End() >= 0 ? End() : phases.empty() || phases[0].holds ? -1 : phases[0].Length();
	}

	namespace
	{
		void ReadInto(Card& card, const Source& source, const std::string& state, const Assumptions& assumptions, std::vector<std::string> within)
		{
			Walker walker(source, assumptions, card);
			walker.Run(state);
			const Source* objects = source.isObjects ? &source : source.objects;
			if (!objects || !objects->data || !objects->script || within.size() > 3)
				return;
			// Its variables are its own, but for the version of the game; its checks are elsewhere.
			Assumptions inside;
			for (const int shared : { 10, 11 })
				if (assumptions.slots.count(shared))
					inside.slots[shared] = assumptions.slots.at(shared);
			within.push_back(state);
			for (const Created& created : card.objects)
			{
				if (!created.when.empty() || created.shared)
					continue;
				bool changed = walker.m_changed.count(created.name) != 0;
				const bool loops = walker.m_loops.count(created.name) != 0;
				// Made again: the same object, later.
				bool known = false;
				for (Projectile& projectile : card.projectiles)
					if (projectile.name == created.name && projectile.from.empty())
					{
						projectile.frames.push_back(created.frame);
						known = true;
					}
				if (known || !objects->script->Find(created.name, false) || std::find(within.begin(), within.end(), created.name) != within.end())
					continue;
				Card object;
				ReadInto(object, *objects, created.name, inside, within);
				changed = changed || object.elsewhere || std::any_of(object.signals.begin(), object.signals.end(),
					[&](int signal) { return walker.m_signals.count(signal) != 0; });
				if (!object.hits.empty())
				{
					Projectile projectile;
					projectile.name = created.name;
					projectile.frames.push_back(created.frame);
					projectile.loops = loops;
					projectile.uncertain = changed || object.TimingUncertain();
					projectile.manyHits = object.manyHits;
					projectile.hits = object.hits;
					projectile.active = object.Active();
					projectile.first = object.Startup();
					card.projectiles.push_back(projectile);
				}
				for (Projectile& projectile : object.projectiles)
				{
					for (int& frame : projectile.frames)
						frame = frame && created.frame ? created.frame + frame - 1 : 0;
					if (projectile.from.empty())
						projectile.from = created.name;
					projectile.loops = projectile.loops || loops;
					projectile.uncertain = projectile.uncertain || changed || object.TimingUncertain();
					card.projectiles.push_back(projectile);
				}
			}
		}
	}

	Card Read(const Source& source, const std::string& state, const Assumptions& assumptions)
	{
		Card card;
		if (source.data && source.script && source.sizes)
			ReadInto(card, source, state, assumptions, std::vector<std::string>());
		return card;
	}

	Value Get(const Hit& hit, uint32_t opcode, const Levels& levels)
	{
		if (const Value* value = Find(hit, opcode))
			return *value;
		const Value* written = Find(hit, 9002);
		const int level = written ? (std::max)(0, (std::min)(5, written->number)) : 0;
		const auto counter = [&](uint32_t normal, int percent, int plus)
		{
			return Default(Origin_Derived, Get(hit, normal, levels).number * percent / 100 + plus);
		};
		switch (opcode)
		{
		case 9002: return Default(Origin_Game, 0);
		case 9003: return Default(Origin_Level, levels.damage[level]);
		case 9154: return Default(Origin_Level, levels.hitstun[level]);
		case 9156: return counter(9154, 120, 2);
		case 9166: return Default(Origin_Level, levels.untech[level]);
		case 9168: return counter(9166, 160, 4);
		case 9274: return Default(Origin_Game, 100);
		case 9286: return Default(Origin_Level, levels.proration[level]);
		case 11000: return Default(Origin_Level, levels.hitstop[level]);
		case 11028: return Default(Origin_Level, levels.blockstun[level]);
		case 11029: return Default(Origin_Game, 2);
		case 11030: return Default(Origin_Level, levels.guardCrush[level]);
		default: return Value();
		}
	}

	Value CrouchHitstun(const Hit& hit, const Levels& levels)
	{
		return Default(Origin_Derived, Get(hit, 9154, levels).number + 2);
	}

	Value AirBlockstun(const Hit& hit, const Levels& levels)
	{
		return Default(Origin_Derived, Get(hit, 11028, levels).number + Get(hit, 11029, levels).number);
	}

	bool OnBlock(const Card& card, const Levels& levels, int& frames)
	{
		const Hit* last = nullptr;
		for (const Hit& hit : card.hits)
			if (!hit.late)
				last = &hit;
		if (!last || card.TimingUncertain() ||
			(card.air == Air_Start && last->values.count(Kind_Air)))
			return false;
		const Guard guard = GuardOf(*last);
		if (guard == Guard_Throw || guard == Guard_Unblockable || (card.air == Air_Landed && card.touchMoves))
			return false;
		// In the last part all is known from its first frame, whenever that comes.
		const Phase& phase = card.phases[last->phase];
		const bool whole = card.End() >= 0 && phase.at >= 0;
		if (!whole && (phase.holds || card.phases.size() > (size_t)last->phase + 1))
			return false;
		const int end = whole ? card.End() - phase.at : phase.Length();
		const Value* extra = Find(*last, Extra_GuardHitstop);
		frames = Get(*last, 11028, levels).number + (extra ? extra->number : 0) - (end - last->windows[0].first);
		return true;
	}

	int StartupOf(const Card& card, const Projectile& projectile)
	{
		if (projectile.uncertain || card.TimingUncertain() || !projectile.first || !projectile.frames[0])
			return 0;
		const int from = projectile.frames[0], hit = from + projectile.first - 1;
		// A super flash stops it too, unless it says otherwise.
		for (int i = from - 1; !card.phases.empty() && i < hit && i < (int)card.phases[0].frames.size(); ++i)
			if (card.phases[0].frames[i].flash)
				return 0;
		return hit;
	}

	bool OnBlockPointBlank(const Card& card, const Levels& levels, int& frames)
	{
		if (!card.hits.empty() || card.projectiles.size() != 1 || card.End() < 0 || card.air == Air_Start)
			return false;
		const Projectile& projectile = card.projectiles[0];
		const int startup = StartupOf(card, projectile);
		if (!startup || projectile.loops || projectile.manyHits || projectile.frames.size() != 1 || projectile.hits.size() != 1 || projectile.hits[0].windows.size() != 1)
			return false;
		const Hit& hit = projectile.hits[0];
		const Guard guard = GuardOf(hit);
		if (guard == Guard_Throw || guard == Guard_Unblockable)
			return false;
		// Only the opponent stops on a projectile: the hitstop counts for the attacker.
		const Value* extra = Find(hit, Extra_GuardHitstop);
		frames = Get(hit, 11000, levels).number + Get(hit, 11028, levels).number + (extra ? extra->number : 0) - (card.End() - startup);
		return true;
	}

	Guard GuardOf(const Hit& hit)
	{
		const auto number = [&](uint32_t opcode) { const Value* value = Find(hit, opcode); return value ? value->number : 0; };
		const int low = number(11035), high = number(11036), air = number(11037);
		if (number(kAttribute) & Hits_Throw)
			return Guard_Throw;
		if ((low >= 2 && high >= 2) || low >= 99 || high >= 99)
			return Guard_Unblockable;
		if (low == 2)
			return Guard_Low;
		if (high == 2)
			return Guard_High;
		if (low || high)
			return Guard_Other;
		return air == 3 ? Guard_Mid : air ? Guard_Other : Guard_All;
	}

	bool Launches(int hitAction)
	{
		return hitAction == 1 || (hitAction >= 8 && hitAction <= 13);
	}

	std::string AttributeText(int bits)
	{
		std::string text;
		for (int n = 0; n < 5; ++n)
			if (bits & 1 << n)
				text += "HBFPT"[n];
		return text;
	}

	std::string RangesText(const Phase& phase, bool guardPoint)
	{
		std::string text;
		int bits = 0, from = 0;
		for (int i = 0; i <= (int)phase.frames.size(); ++i)
		{
			const int now = i == (int)phase.frames.size() ? 0 : guardPoint ? phase.frames[i].guardPoint : phase.frames[i].invincible;
			if (now == bits)
				continue;
			if (bits)
				text += (text.empty() ? "" : ", ") + std::to_string(from) + "~" + std::to_string(i) + " " + (bits == Hits_All ? "All" : AttributeText(bits));
			bits = now;
			from = i + 1;
		}
		return text;
	}

	namespace
	{
		std::string Direction(int number) { return number == 5 ? std::string() : std::to_string(number); }

		// The command list's own number for a normal: the button in the high byte, the direction in the
		// low one (1 to 3 crouching, 4 to 6 standing, 9 to 14 in the air).
		std::string NormalInput(uint32_t type)
		{
			static const char* const kSystem[] = { "B+C", "j.B+C", "Taunt", "6A+B", "4B+C", "5A+B" };
			if (type >= 0x600 && type <= 0x605)
				return kSystem[type - 0x600];
			const int button = (int)(type >> 8), way = (int)(type & 0xFF);
			if (button < 1 || button > 4)
				return std::string();
			const std::string letter(1, (char)('A' + button - 1));
			if (way <= 5)
				return std::to_string(way + 1) + letter;
			if (way >= 9 && way <= 14)
				return "j." + Direction(way - 8) + letter;
			return std::string();
		}

		// One moveInput: false = not one with a plain name. Directions come before buttons.
		bool InputText(uint32_t input, std::string& direction, std::string& buttons)
		{
			static const std::map<uint32_t, const char*> kDirections = {
				{ 68, "2" }, { 69, "2" }, { 81, "3" }, { 94, "4" }, { 95, "4" }, { 107, "5" }, { 120, "6" }, { 121, "6" },
				{ 172, "236" }, { 173, "623" }, { 174, "214" }, { 175, "41236" }, { 176, "421" }, { 177, "63214" }, { 178, "236236" },
				{ 179, "214214" }, { 182, "632146" }, { 184, "214236" }, { 185, "236214" }, { 186, "22" }, { 217, "66" }, { 218, "44" },
				{ 222, "22" }, { 246, "1632143" }, { 249, "632146" }, { 255, "236236236" } };
			// "Not this way" only narrows what the others say.
			static const uint32_t kNots[] = { 5, 14, 23, 32, 63, 76, 77, 89, 102, 103, 115, 128, 141, 154, 167 };
			if (std::binary_search(std::begin(kNots), std::end(kNots), input))
				return true;
			const auto way = kDirections.find(input);
			if (way != kDirections.end())
			{
				direction += way->second;
				return true;
			}
			// Per button: held, only this one, released, pressed.
			if (input >= 1 && input < 37 && (input - 1) % 9 < 4)
			{
				const std::string letter(1, (char)('A' + (input - 1) / 9));
				const uint32_t how = (input - 1) % 9;
				buttons += (buttons.empty() ? "" : "+") + (how == 0 ? "[" + letter + "]" : how == 2 ? "]" + letter + "[" : letter);
				return true;
			}
			return false;
		}
	}

	std::vector<Move> ListMoves(const Source& source)
	{
		std::vector<Move> moves;
		std::set<std::string> listed;
		if (!source.data || !source.script || !source.sizes)
			return moves;
		const Bytes& data = *source.data;
		const auto word = [&](size_t at) { uint32_t value; memcpy(&value, &data[at], sizeof(value)); return value; };
		for (const Block& block : source.script->blocks)
		{
			if (!block.subroutine)
				continue;
			Move move;
			uint32_t type = 0;
			std::string direction, buttons;
			bool open = false, plain = true, air = false, seen = false;
			for (size_t at = block.offset; at < block.offset + block.size; at += source.sizes->SizeOf(word(at)))
			{
				const uint32_t op = word(at);
				if (op == 14001)
				{
					move = Move();
					const char* name = (const char*)&data[at + 4];
					move.state.assign(name, strnlen(name, ScriptFormat::kNameSize));
					type = word(at + 4 + 32);
					direction.clear();
					buttons.clear();
					open = plain = true;
					air = seen = false;
				}
				else if (open && op == 14012)
				{
					seen = true;
					plain = InputText(word(at + 4), direction, buttons) && plain;
				}
				else if (open && op == 14003 && word(at + 4) == 0x2001)
					air = true;
				else if (open && op == 14002)
				{
					open = false;
					if (!source.script->Find(move.state, false) || !listed.insert(move.state).second)
						continue;
					if (seen && plain)
						move.input = (air ? "j." : "") + direction + buttons;
					else if (!seen)
						move.input = NormalInput(type);
					moves.push_back(move);
				}
			}
		}
		for (const Block& block : source.script->blocks)
			if (!block.subroutine && listed.insert(block.name).second)
				moves.push_back({ block.name, std::string() });
		return moves;
	}
}
