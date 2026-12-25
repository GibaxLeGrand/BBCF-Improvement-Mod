#include "MoveViewerPanel.h"

#include "BoxEditorPanel.h"

#include "Core/interfaces.h"
#include "Core/Localization.h"
#include "Game/Scr/ScrStateNames.h"
#include "Game/Scripts/BoxEditor.h"
#include "Game/Scripts/MoveCard.h"
#include "Game/Scripts/ScriptHotSwap.h"
#include "Game/Scripts/ScriptLibrary.h"
#include "Game/Scripts/ScriptTuner.h"
#include "Game/Scripts/SystemRules.h"
#include "Overlay/Widget/LabUi.h"

#include "imgui.h"

#include <Windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace MainMenu
{
	namespace
	{
		using MoveCard::Card;
		using MoveCard::Hit;
		using MoveCard::Value;
		using ScriptTuner::g_session;
		typedef std::vector<BoxEditor::Box> Boxes;

		bool g_open = false;
		bool g_objects = false;
		char g_filter[32] = {};
		char g_saveName[48] = {};
		std::string g_message, g_saveMessage;
		std::string g_state;                  // the move shown
		MoveCard::Assumptions g_assumptions;

		std::string g_listKey;                // what g_moves was made from
		std::vector<MoveCard::Move> g_moves;

		ScriptHotSwap::Scripts g_common;
		ScriptFormat::Script g_commonScript, g_commonObjectsScript;

		std::string g_boxesKey;               // what g_files was copied from
		ScriptHotSwap::BoxFiles g_files;
		std::map<std::string, Boxes> g_boxes; // the ones read so far

		const ImU32 kStartup = IM_COL32(54, 179, 126, 255), kActive = IM_COL32(255, 93, 93, 255);
		const ImU32 kRecovery = IM_COL32(40, 120, 200, 255), kFlash = IM_COL32(120, 120, 120, 255);
		const ImU32 kInvincible = IM_COL32(255, 255, 255, 255), kGuardPoint = IM_COL32(190, 120, 255, 255);
		const ImU32 kCancel = IM_COL32(255, 200, 60, 255);

		// What one frame of the panel asks for; done once it is drawn.
		struct Change
		{
			bool set = false, insert = false;
			bool objects = false;   // in the script of the objects
			size_t offset = 0;
			uint32_t opcode = 0;
			int number = 0;
			void Write(bool inObjects, size_t at, int value) { set = true; insert = false; objects = inObjects; offset = at; number = value; }
			void Add(bool inObjects, size_t at, uint32_t op, int value) { set = insert = true; objects = inObjects; offset = at; opcode = op; number = value; }
			// Several at once: the numbers first, then whole commands, each at a place of the script as it is now.
			std::vector<std::pair<size_t, int>> writes;
			std::vector<std::pair<size_t, ScriptFormat::Bytes>> commands;
		};

		const CharData* DataOf(int owner)
		{
			return owner == ScriptHotSwap::kCommon ? nullptr : (owner == 1 ? g_interfaces.player2 : g_interfaces.player1).GetData();
		}

		std::string Text(const char* chars) { return std::string(chars, strnlen(chars, 32)); }

		// The boxes that run now, with what the box editor changed.
		const Boxes& BoxesOf(const std::string& sprite)
		{
			static Boxes edited;
			const BoxEditor::Session& editor = BoxEditor::g_session;
			const int owner = g_session.Owner();
			if (editor.Active() && editor.Owner() == owner && editor.SpriteEdited(sprite))
			{
				edited = editor.Boxes(sprite);
				return edited;
			}
			const ScriptHotSwap::Status status = ScriptHotSwap::GetStatus(owner);
			const std::string key = g_session.Tag() + "/" + std::to_string(owner) + "/" + std::to_string((int)status.state) + "/" +
				status.label + "/" + std::to_string(ScriptHotSwap::Generation()) + (editor.Active() ? "/editor" : "");
			if (key != g_boxesKey)
			{
				std::string error;
				g_boxesKey = key;
				g_boxes.clear();
				g_files.clear();
				if (!ScriptHotSwap::CopyBoxes(owner, g_files, error))
					g_message = error;
			}
			const auto known = g_boxes.find(sprite);
			if (known != g_boxes.end())
				return known->second;
			Boxes& boxes = g_boxes[sprite];
			const auto file = g_files.find(sprite + ".jonbin");
			std::string error;
			if (file != g_files.end() && !ScriptFormat::ReadBoxes(file->second, boxes, error))
				boxes.clear();
			return boxes;
		}

		bool HasHitbox(const std::string& sprite)
		{
			const Boxes& boxes = BoxesOf(sprite);
			return std::any_of(boxes.begin(), boxes.end(), [](const BoxEditor::Box& box) { return box.kind == BoxEditor::kHitbox; });
		}

		MoveCard::Source SourceNow()
		{
			static MoveCard::Source objects;
			const auto fill = [](MoveCard::Source& source, bool ofObjects)
			{
				const auto& common = ofObjects ? g_common.objects : g_common.main;
				const ScriptFormat::Script& script = ofObjects ? g_commonObjectsScript : g_commonScript;
				source = MoveCard::Source();
				source.data = &g_session.Data(ofObjects);
				source.script = &g_session.Parsed(ofObjects);
				source.isObjects = ofObjects;
				if (common && !script.blocks.empty())
				{
					source.commonData = common.get();
					source.commonScript = &script;
				}
				source.sizes = &ScriptLibrary::Sizes();
				source.hasHitbox = HasHitbox;
			};
			fill(objects, true);
			if (g_objects)
				return objects;
			MoveCard::Source source;
			fill(source, false);
			source.objects = &objects;
			return source;
		}

		// The defaults by level that run now.
		MoveCard::Levels LevelsNow()
		{
			MoveCard::Levels levels;
			const SystemRules::Values running = ScriptHotSwap::CurrentRules();
			const auto take = [&](const char* key, int (&to)[6])
			{
				const auto it = running.find(key);
				if (it != running.end() && it->second.size() == 6)
					std::copy(it->second.begin(), it->second.end(), to);
			};
			take("level_damage", levels.damage);
			take("level_hitstun", levels.hitstun);
			take("level_untech", levels.untech);
			take("level_blockstun", levels.blockstun);
			take("level_hitstop", levels.hitstop);
			take("level_proration", levels.proration);
			take("level_guard_crush", levels.guardCrush);
			return levels;
		}

		void Show(const std::string& state)
		{
			g_state = state;
			// They are places in the script, about the move before.
			g_assumptions.checks.clear();
			g_message.clear();
		}

		// ---- the list ----
		void DrawList()
		{
			const std::string key = g_session.Tag() + (g_objects ? "ea" : "");
			if (key != g_listKey)
			{
				g_listKey = key;
				g_moves = MoveCard::ListMoves(SourceNow());
			}
			std::vector<int> shown;
			for (int i = 0; i < (int)g_moves.size(); ++i)
				if (!g_filter[0] || StrStrIA(g_moves[i].input.c_str(), g_filter) || ScrStateNames::Matches(g_moves[i].state, g_filter))
					shown.push_back(i);
			ImGuiListClipper clipper;
			clipper.Begin((int)shown.size());
			while (clipper.Step())
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
				{
					const MoveCard::Move& move = g_moves[shown[row]];
					ImGui::PushID(shown[row]);
					if (ImGui::Selectable("##move", move.state == g_state))
						Show(move.state);
					ImGui::SameLine(0.0f, 0.0f);
					if (!move.input.empty())
					{
						ImGui::TextUnformatted(move.input.c_str());
						ImGui::SameLine((std::max)(LabUi::Em() * 48.0f, ImGui::GetItemRectSize().x + LabUi::Em() * 6.0f));
					}
					ImGui::PushStyleColor(ImGuiCol_Text, move.input.empty() ? LabUi::Text() : LabUi::Soft());
					ImGui::TextUnformatted(move.state.c_str());
					ImGui::PopStyleColor();
					ImGui::PopID();
				}
		}

		// ---- the top line ----
		// Startup, active and recovery are the lengths of sprites: - and + change the longest one.
		void PartButtons(const Card& card, int part, Change& change)
		{
			const int index = card.LongestSegment(part);
			ImGui::PushID(part);
			for (int step = -1; step <= 1; step += 2)
			{
				ImGui::SameLine(0.0f, LabUi::Em() * (step < 0 ? 5.0f : 1.0f));
				const bool off = index < 0 || (step < 0 && card.segments[index].length < 2);
				if (LabUi::Button(step < 0 ? "-" : "+", false, off))
					change.Write(g_objects, card.segments[index].offset, card.segments[index].length + step);
				if (index >= 0 && ImGui::IsItemHovered())
					ImGui::SetTooltip("%s: %d %+d", card.segments[index].sprite.c_str(), card.segments[index].length, step);
			}
			ImGui::PopID();
		}

		// `part`: the one its buttons change, -1 = no buttons.
		void Fact(const char* name, const std::string& value, const char* tip, const Card& card, int part, Change& change)
		{
			ImGui::BeginGroup();
			ImGui::PushStyleColor(ImGuiCol_Text, LabUi::Faint());
			ImGui::TextUnformatted(L(name).c_str());
			ImGui::PopStyleColor();
			bool hovered = ImGui::IsItemHovered();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(value.empty() ? "-" : value.c_str());
			hovered = hovered || ImGui::IsItemHovered();
			if (part >= 0)
				PartButtons(card, part, change);
			ImGui::EndGroup();
			if (tip && hovered)
				ImGui::SetTooltip("%s", L(tip).c_str());
		}

		// Why the landing has no frame.
		const char* AirText(MoveCard::Air air)
		{
			switch (air)
			{
			case MoveCard::Air_Start: return "The move does not start on the ground, or the script does not say so: the height is not known.";
			case MoveCard::Air_Motion: return "A command moves the character in a way the card does not follow: the landing is not known.";
			case MoveCard::Air_Event: return "Another event may send the move elsewhere before it lands.";
			default: return nullptr;
			}
		}

		void DrawFacts(const Card& card, const MoveCard::Levels& levels, Change& change)
		{
			const float gap = LabUi::Em() * 10.0f;
			ImGui::AlignTextToFramePadding();
			Fact("Startup", card.StartupText(), "In brackets: the super flash, the opponent is stopped. ... : until an event.", card, 0, change);
			ImGui::SameLine(0.0f, gap);
			Fact("Active", card.Active(), "In brackets: the frames between two hits.", card, 1, change);
			ImGui::SameLine(0.0f, gap);

			std::string recovery;
			const int landing = card.Landing() ? card.Landing() : card.landingRecovery;
			const bool landed = card.air == MoveCard::Air_Landed && card.End() >= 0;
			if (!card.hits.empty())
			{
				recovery = card.Recovery() < 0 ? landing ? L("until landing") : L("until an event") : std::to_string(card.Recovery());
				if (landing && !landed)
					recovery += " + " + std::to_string(landing);
				else if (landing)
					recovery += " (" + L("landing") + " " + std::to_string(landing) + ")";
			}
			Fact("Recovery", recovery, landed ? "The landing is worked out from the speeds and the gravity the move sets, on flat ground, touching nothing." :
				landing ? AirText(card.air) : nullptr, card, 2, change);
			ImGui::SameLine(0.0f, gap);
			Fact("Total", card.Total() < 0 ? std::string() : std::to_string(card.Total()), nullptr, card, -1, change);
			ImGui::SameLine(0.0f, gap);
			int advantage = 0;
			const bool known = MoveCard::OnBlock(card, levels, advantage);
			const bool blank = !known && MoveCard::OnBlockPointBlank(card, levels, advantage);
			Fact(blank ? "On block, point blank" : "On block", known || blank ? (advantage > 0 ? "+" : "") + std::to_string(advantage) : std::string(),
				blank ? "The projectile, blocked on its first active frame. From further away it is better for the attacker." :
				landed ? card.touchMoves ? "Not worked out: touching the opponent changes how this move goes on." :
				"Last hit, blocked on the ground on its first active frame. The jump goes on the same when it is blocked." :
				"Last hit, blocked on the ground on its first active frame. Not worked out for moves whose landing is not known.", card, -1, change);

			std::string invincible, guard;
			if (!card.phases.empty())
			{
				invincible = MoveCard::RangesText(card.phases[0], false);
				guard = MoveCard::RangesText(card.phases[0], true);
			}
			if (!invincible.empty())
			{
				ImGui::SameLine(0.0f, gap);
				Fact("Invincible", invincible, nullptr, card, -1, change);
			}
			if (!guard.empty())
			{
				ImGui::SameLine(0.0f, gap);
				Fact("Guard point", guard, nullptr, card, -1, change);
			}

			if (card.TimingUncertain())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, LabUi::Gold());
				ImGui::TextWrapped("%s", card.incomplete ? L("This move could not be followed to its end: its frames are not all here.").c_str() :
					L("These frames depend on conditions the script checks: see below.").c_str());
				ImGui::PopStyleColor();
			}
		}

		// ---- frames ----
		ImU32 ColourOf(const Card& card, int phase, int frame, bool& seen)
		{
			const MoveCard::Frame& now = card.phases[phase].frames[frame];
			if (now.flash)
				return kFlash;
			if (card.segments[now.segment].hit >= 0)
			{
				seen = true;
				return kActive;
			}
			return seen || card.hits.empty() ? kRecovery : kStartup;
		}

		void DrawFrameBar(const Card& card)
		{
			size_t count = 0;
			for (const MoveCard::Phase& phase : card.phases)
				count += phase.frames.size();
			if (!count)
				return;
			const float em = LabUi::Em();
			const float apart = em * 8.0f;
			const float room = ImGui::GetContentRegionAvail().x - apart * (card.phases.size() - 1);
			const float step = (std::max)(1.5f, (std::min)(em * 8.0f, room / count));
			const float height = em * 14.0f, line = em * 2.5f;
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("##frames", ImVec2((std::max)(em * 10.0f, ImGui::GetContentRegionAvail().x), height + 3 * line + em));
			const bool hovered = ImGui::IsItemHovered();
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			ImDrawList* draw = ImGui::GetWindowDrawList();
			float x = origin.x;
			bool seen = false;
			for (int p = 0; p < (int)card.phases.size(); ++p)
			{
				const MoveCard::Phase& phase = card.phases[p];
				for (int f = 0; f < (int)phase.frames.size(); ++f, x += step)
				{
					const MoveCard::Frame& frame = phase.frames[f];
					const float right = x + (step > 4.0f ? step - 1.0f : step);
					const bool free = phase.freeFrom && f + 1 >= phase.freeFrom;
					ImU32 colour = ColourOf(card, p, f, seen);
					if (free)
						colour = (colour & ~IM_COL32_A_MASK) | (80u << IM_COL32_A_SHIFT);
					draw->AddRectFilled(ImVec2(x, origin.y), ImVec2(right, origin.y + height), colour);
					if (frame.invincible || frame.guardPoint)
						draw->AddRectFilled(ImVec2(x, origin.y + height + 1), ImVec2(right, origin.y + height + line), frame.guardPoint ? kGuardPoint : kInvincible);
					// Allowed from the first frame = the chains on hit or block, listed below: no window to show.
					if (p == 0 && std::any_of(card.cancels.begin(), card.cancels.end(),
						[&](const MoveCard::Cancel& c) { return (c.from > 1 || c.until) && f + 1 >= c.from && (!c.until || f + 1 < c.until); }))
						draw->AddRectFilled(ImVec2(x, origin.y + height + line + 1), ImVec2(right, origin.y + height + 2 * line), kCancel);
					if (hovered && mouse.x >= x && mouse.x < x + step)
					{
						const MoveCard::Segment& segment = card.segments[frame.segment];
						std::string text = std::to_string(f + 1) + "  " + segment.sprite;
						if (segment.hit >= 0)
							text += "\n" + L("Active") + " " + std::to_string(segment.hit + 1);
						if (frame.invincible)
							text += "\n" + L("Invincible") + " " + MoveCard::AttributeText(frame.invincible);
						if (frame.guardPoint)
							text += "\n" + L("Guard point") + " " + MoveCard::AttributeText(frame.guardPoint);
						if (frame.flash)
							text += "\n" + L("Super flash");
						text += "\n" + (frame.counter ? L("A hit taken here is a counter hit") : L("A hit taken here is a normal hit"));
						if (free)
							text += "\n" + L("Free to act");
						ImGui::SetTooltip("%s", text.c_str());
					}
				}
				if (phase.holds)
					draw->AddText(ImVec2(x, origin.y), LabUi::Soft(), "...");
				x += apart;
			}
		}

		// ---- invincibility ----
		int g_invincibleFrom = 1, g_invincibleTo = 1, g_invincibleKind = 1;
		int g_invincibleBits = MoveCard::Hits_Head | MoveCard::Hits_Body | MoveCard::Hits_Foot | MoveCard::Hits_Projectile;
		std::string g_invincibleState;

		uint32_t U32At(const ScriptFormat::Bytes& data, size_t at)
		{
			uint32_t value = 0;
			if (at + sizeof(value) <= data.size())
				memcpy(&value, &data[at], sizeof(value));
			return value;
		}

		ScriptFormat::Bytes Command(uint32_t opcode, std::initializer_list<int32_t> numbers)
		{
			ScriptFormat::Bytes out(4 + 4 * numbers.size());
			memcpy(&out[0], &opcode, sizeof(opcode));
			size_t at = 4;
			for (const int32_t number : numbers)
			{
				memcpy(&out[at], &number, sizeof(number));
				at += 4;
			}
			return out;
		}

		// From there on: invincible (1), a guard point (2) or neither (0), as the game's own moves write it.
		std::vector<ScriptFormat::Bytes> InvincibleCommands(int kind, int bits)
		{
			if (!kind || !(bits & MoveCard::Hits_All))
				return { Command(22007, { 0 }) };   // enableInvuln
			return { Command(22007, { 1 }), Command(22020, { kind == 2 ? 1 : 0 }),   // invulnType: 1 = guard point
				Command(22019, { bits & MoveCard::Hits_Head ? 1 : 0, bits & MoveCard::Hits_Body ? 1 : 0, bits & MoveCard::Hits_Foot ? 1 : 0,
					bits & MoveCard::Hits_Projectile ? 1 : 0, bits & MoveCard::Hits_Throw ? 1 : 0 }) };   // SpecificInvincibility
		}

		// The commands after a sprite, up to the next one. `place`: after the last one there that sets invincibility,
		// so that what goes there wins; `next`: where the next sprite (or the end) starts. False when something in
		// between changes the order of reading (a label, a jump, a wait, a sprite time): the sprite cannot be cut.
		bool ReadSegment(const ScriptFormat::Bytes& data, size_t sprite, size_t end, size_t& place, size_t& next, bool& invincible)
		{
			const ScriptFormat::OpcodeSizes& sizes = ScriptLibrary::Sizes();
			size_t at = sprite + sizes.SizeOf(2);
			int depth = 0;
			bool clean = true;
			place = at;
			invincible = false;
			while (at < end)
			{
				const uint32_t opcode = U32At(data, at), size = sizes.SizeOf(opcode);
				if (!size || opcode == 0 || opcode == 1 || opcode == 2 || opcode == 8 || opcode == 9)
					break;
				if (opcode == 3 || opcode == 6 || opcode == 7 || opcode == 12 || opcode == 18 || opcode == 19 || opcode == 20)
					clean = false;
				if (opcode == 4 || opcode == 15 || opcode == 54 || opcode == 56)
					++depth;
				else if (opcode == 5 || opcode == 16 || opcode == 55 || opcode == 57)
					--depth;
				if (depth < 0)
				{
					clean = false;
					break;
				}
				at += size;
				if (depth == 0 && (opcode == 22007 || opcode == 22019 || opcode == 22020))
				{
					invincible = true;
					if (clean)
						place = at;
				}
			}
			next = at;
			return clean && depth == 0;
		}

		struct InvincibleEdit
		{
			const ScriptFormat::Bytes* data = nullptr;
			size_t end = 0;               // of the move's block
			std::vector<int> cut;         // segments cut in two: once each
			Change* change = nullptr;
			std::string why;
		};

		// `commands` run from `frame` of the first part on. A frame inside a sprite cuts it: the second piece is
		// a sprite of its own, put after the commands of the first so that they still run where they did.
		bool AddFrom(InvincibleEdit& edit, const Card& card, int frame, const std::vector<ScriptFormat::Bytes>& commands)
		{
			const int index = card.phases[0].frames[frame - 1].segment;
			const MoveCard::Segment& segment = card.segments[index];
			const size_t sprite = segment.offset - 4 - 32;
			const ScriptFormat::Bytes& data = *edit.data;
			if (segment.common || !segment.subroutine.empty() || segment.holds || segment.repeat || segment.phase != 0 ||
				segment.offset < 36 || sprite >= edit.end || U32At(data, sprite) != 2 || (int32_t)U32At(data, segment.offset) != segment.length)
			{
				edit.why = std::to_string(frame) + ": " + L("This frame is in a part the move shares with others, or that repeats: it cannot be changed here.");
				return false;
			}
			size_t place = 0, next = 0;
			bool invincible = false;
			const bool clean = ReadSegment(data, sprite, edit.end, place, next, invincible);
			if (segment.start == frame)
			{
				for (const ScriptFormat::Bytes& command : commands)
					edit.change->commands.push_back({ place, command });
				return true;
			}
			if (!clean || next >= edit.end || std::find(edit.cut.begin(), edit.cut.end(), index) != edit.cut.end())
			{
				edit.why = std::to_string(frame) + ": " + L("This sprite cannot be cut here: choose a frame where a sprite starts.");
				return false;
			}
			edit.cut.push_back(index);
			const int32_t first = frame - segment.start, rest = segment.length - first;
			edit.change->writes.push_back({ segment.offset, first });
			ScriptFormat::Bytes second(data.begin() + sprite, data.begin() + sprite + ScriptLibrary::Sizes().SizeOf(2));
			memcpy(&second[4 + 32], &rest, sizeof(rest));
			edit.change->commands.push_back({ next, second });
			for (const ScriptFormat::Bytes& command : commands)
				edit.change->commands.push_back({ next, command });
			return true;
		}

		// Frames `from` to `to` become `kind`; the frames after keep what they had.
		bool EditInvincible(const Card& card, int from, int to, int kind, int bits, Change& change, std::string& why)
		{
			const ScriptFormat::Block* block = g_session.Parsed(g_objects).Find(card.state, false);
			if (!block)
			{
				why = L("This move could not be found in the script.");
				return false;
			}
			InvincibleEdit edit;
			edit.data = &g_session.Data(g_objects);
			edit.end = block->offset + block->size;
			edit.change = &change;
			const std::vector<ScriptFormat::Bytes> wanted = InvincibleCommands(kind, bits);
			bool ok = AddFrom(edit, card, from, wanted);
			// What the move sets again inside the frames would undo it there.
			for (int i = 0; ok && i < (int)card.segments.size(); ++i)
			{
				const MoveCard::Segment& segment = card.segments[i];
				if (segment.phase != 0 || segment.start <= from || segment.start > to || segment.common || !segment.subroutine.empty() || segment.repeat)
					continue;
				size_t place = 0, next = 0;
				bool invincible = false;
				const size_t sprite = segment.offset - 4 - 32;
				if (segment.offset >= 36 && sprite < edit.end && U32At(*edit.data, sprite) == 2)
				{
					ReadSegment(*edit.data, sprite, edit.end, place, next, invincible);
					if (invincible)
						ok = AddFrom(edit, card, segment.start, wanted);
				}
			}
			if (ok && to < (int)card.phases[0].frames.size())
			{
				const MoveCard::Frame& after = card.phases[0].frames[to];
				ok = AddFrom(edit, card, to + 1, InvincibleCommands(after.guardPoint ? 2 : after.invincible ? 1 : 0,
					after.guardPoint ? after.guardPoint : after.invincible));
			}
			if (!ok)
			{
				why = edit.why;
				change.writes.clear();
				change.commands.clear();
				return false;
			}
			change.set = true;
			change.insert = false;
			change.objects = g_objects;
			return true;
		}

		void DrawInvincibility(const Card& card, Change& change)
		{
			if (card.phases.empty() || card.phases[0].frames.empty())
				return;
			const int last = (int)card.phases[0].frames.size();
			if (g_invincibleState != card.state)
			{
				// The first range the move has, to start from.
				g_invincibleState = card.state;
				g_invincibleFrom = g_invincibleTo = 1;
				g_invincibleKind = 1;
				g_invincibleBits = MoveCard::Hits_Head | MoveCard::Hits_Body | MoveCard::Hits_Foot | MoveCard::Hits_Projectile;
				const std::vector<MoveCard::Frame>& frames = card.phases[0].frames;
				for (int f = 0; f < last; ++f)
					if (frames[f].invincible || frames[f].guardPoint)
					{
						const MoveCard::Frame& first = frames[f];
						g_invincibleFrom = g_invincibleTo = f + 1;
						while (g_invincibleTo < last && frames[g_invincibleTo].invincible == first.invincible && frames[g_invincibleTo].guardPoint == first.guardPoint)
							++g_invincibleTo;
						g_invincibleKind = first.guardPoint ? 2 : 1;
						g_invincibleBits = first.guardPoint ? first.guardPoint : first.invincible;
						break;
					}
			}
			if (!ImGui::TreeNode(L("Edit invincibility").c_str()))
				return;
			const float em = LabUi::Em();
			ImGui::PushItemWidth(em * 30.0f);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(L("from frame").c_str());
			ImGui::SameLine();
			ImGui::InputInt("##from", &g_invincibleFrom, 0, 0);
			ImGui::SameLine();
			ImGui::TextUnformatted(L("to frame").c_str());
			ImGui::SameLine();
			ImGui::InputInt("##to", &g_invincibleTo, 0, 0);
			ImGui::PopItemWidth();
			g_invincibleFrom = (std::max)(1, (std::min)(last, g_invincibleFrom));
			g_invincibleTo = (std::max)(g_invincibleFrom, (std::min)(last, g_invincibleTo));
			ImGui::SameLine(0.0f, em * 6.0f);
			ImGui::RadioButton(L("None").c_str(), &g_invincibleKind, 0);
			ImGui::SameLine();
			ImGui::RadioButton(L("Invincible").c_str(), &g_invincibleKind, 1);
			ImGui::SameLine();
			ImGui::RadioButton(L("Guard point").c_str(), &g_invincibleKind, 2);
			ImGui::BeginDisabled(g_invincibleKind == 0);
			const std::pair<const char*, int> kAttributes[] = { { "Head", MoveCard::Hits_Head }, { "Body", MoveCard::Hits_Body },
				{ "Foot", MoveCard::Hits_Foot }, { "Projectile", MoveCard::Hits_Projectile }, { "Throw", MoveCard::Hits_Throw } };
			for (size_t i = 0; i < sizeof(kAttributes) / sizeof(kAttributes[0]); ++i)
			{
				if (i)
					ImGui::SameLine();
				ImGui::CheckboxFlags(L(kAttributes[i].first).c_str(), &g_invincibleBits, kAttributes[i].second);
			}
			ImGui::EndDisabled();
			ImGui::SameLine(0.0f, em * 6.0f);
			if (LabUi::Button(L("Apply").c_str(), true, g_invincibleKind != 0 && !(g_invincibleBits & MoveCard::Hits_All)))
			{
				std::string why;
				if (!EditInvincible(card, g_invincibleFrom, g_invincibleTo, g_invincibleKind, g_invincibleBits, change, why))
					g_message = why;
			}
			LabUi::Hint(L("Writes the invincibility as the game's own moves do (enableInvuln, invulnType, SpecificInvincibility). A frame in the middle of a sprite cuts it in two. The frames after keep what they had.").c_str());
			ImGui::TreePop();
		}

		// All of a Change with several parts, or none: each command is tried on a copy first.
		bool ApplyMany(const Change& change)
		{
			std::vector<size_t> order(change.commands.size());
			for (size_t i = 0; i < order.size(); ++i)
				order[i] = i;
			// From the last place to the first, so that each place is still where it was; those of one place
			// from the last, so that they end up in the order given.
			std::sort(order.begin(), order.end(), [&](size_t a, size_t b)
				{ return change.commands[a].first != change.commands[b].first ? change.commands[a].first > change.commands[b].first : a > b; });
			std::string error;
			ScriptFormat::Bytes data = g_session.Data(change.objects), out;
			ScriptFormat::Script script = g_session.Parsed(change.objects);
			for (const size_t i : order)
			{
				if (!ScriptFormat::InsertCommand(data, script, ScriptLibrary::Sizes(), change.commands[i].first, change.commands[i].second, out, error) ||
					!ScriptFormat::ParseScript(out.data(), out.size(), ScriptLibrary::Sizes(), script, error))
				{
					g_message = error;
					return false;
				}
				data.swap(out);
			}
			for (const std::pair<size_t, int>& write : change.writes)
				g_session.Write(change.objects, write.first, write.second);
			for (const size_t i : order)
			{
				if (!g_session.Insert(change.objects, change.commands[i].first, change.commands[i].second, error))
				{
					g_message = error;
					return true;
				}
				// They are places in the script shown.
				if (change.objects != g_objects)
					continue;
				std::set<size_t> moved;
				for (const size_t check : g_assumptions.checks)
					moved.insert(check >= change.commands[i].first ? check + change.commands[i].second.size() : check);
				g_assumptions.checks.swap(moved);
			}
			return true;
		}

		// Each sprite: its boxes, its name, its length.
		void DrawSprites(const Card& card, Change& change)
		{
			const float em = LabUi::Em();
			float left = -60, right = 60, top = -180, bottom = 20;
			std::vector<std::string> sprites;
			for (const MoveCard::Segment& segment : card.segments)
			{
				sprites.push_back(segment.sprite == "keep" && !sprites.empty() ? sprites.back() : segment.sprite);
				for (const BoxEditor::Box& box : BoxesOf(sprites.back()))
				{
					if (box.kind != BoxEditor::kHurtbox && box.kind != BoxEditor::kHitbox)
						continue;
					left = (std::min)(left, (std::min)(box.x, box.x + box.width));
					right = (std::max)(right, (std::max)(box.x, box.x + box.width));
					top = (std::min)(top, (std::min)(box.y, box.y + box.height));
					bottom = (std::max)(bottom, (std::max)(box.y, box.y + box.height));
				}
			}
			// As wide as the move's widest reach asks for.
			const float tall = em * 64.0f;
			const ImVec2 size((std::max)(em * 40.0f, (std::min)(em * 110.0f, (right - left) * (tall - 4) / (bottom - top) + 4)), tall);
			const float scale = (std::min)((size.x - 4) / (right - left), (size.y - 4) / (bottom - top));
			const CharData* data = DataOf(g_session.Owner());
			const std::string onScreen = data && Text(data->currentAction) == card.state ? Text(data->currentSprite) : std::string();

			ImGui::BeginChild("##sprites", ImVec2(0.0f, size.y + em * 42.0f), false, ImGuiWindowFlags_HorizontalScrollbar);
			ImDrawList* draw = ImGui::GetWindowDrawList();
			bool seen = false;
			for (int i = 0; i < (int)card.segments.size(); ++i)
			{
				const MoveCard::Segment& segment = card.segments[i];
				ImGui::PushID(i);
				if (i)
					ImGui::SameLine(0.0f, segment.phase != card.segments[i - 1].phase ? em * 10.0f : em * 2.0f);
				ImGui::BeginGroup();
				const ImVec2 origin = ImGui::GetCursorScreenPos();
				if (ImGui::InvisibleButton("##sprite", size))
				{
					const std::string error = OpenBoxEditor(g_session.Owner(), g_session.Tag(), sprites[i]);
					if (!error.empty())
						g_message = error;
				}
				const bool hovered = ImGui::IsItemHovered();
				const ImVec2 end(origin.x + size.x, origin.y + size.y);
				draw->PushClipRect(origin, end, true);
				draw->AddRectFilled(origin, end, IM_COL32(0, 0, 0, 90));
				const float middle = origin.x + size.x / 2 - (left + right) / 2 * scale, high = end.y - 2 - bottom * scale;
				for (const BoxEditor::Box& box : BoxesOf(sprites[i]))
				{
					if (box.kind != BoxEditor::kHurtbox && box.kind != BoxEditor::kHitbox)
						continue;
					const bool hit = box.kind == BoxEditor::kHitbox;
					// The game swaps the corners of a box of negative size; so must a filled rectangle.
					const float x0 = middle + box.x * scale, x1 = x0 + box.width * scale, y0 = high + box.y * scale, y1 = y0 + box.height * scale;
					const ImVec2 a((std::min)(x0, x1), (std::min)(y0, y1)), b((std::max)(x0, x1), (std::max)(y0, y1));
					draw->AddRectFilled(a, b, hit ? IM_COL32(255, 0, 0, 80) : IM_COL32(0, 90, 255, 60));
					draw->AddRect(a, b, hit ? IM_COL32(255, 60, 60, 255) : IM_COL32(70, 130, 255, 255));
				}
				draw->AddRectFilled(origin, ImVec2(end.x, origin.y + em * 3.0f), ColourOf(card, segment.phase, segment.start - 1, seen));
				if (hovered || sprites[i] == onScreen)
					draw->AddRect(origin, end, hovered ? LabUi::Accent() : kCancel);
				draw->PopClipRect();
				if (hovered)
					ImGui::SetTooltip("%s\n%s %d\n%s", segment.sprite.c_str(), L("from frame").c_str(), segment.start, L("Click: edit its boxes").c_str());

				ImGui::PushItemWidth(size.x);
				if (segment.common || segment.holds || segment.repeat)
					ImGui::TextUnformatted(segment.holds && segment.length == 1 ? "..." : std::to_string(segment.length).c_str());
				else
				{
					int length = segment.length;
					ImGui::InputInt("##length", &length, 0, 0);
					// Once, when the box is left: not at every digit typed.
					if (ImGui::IsItemDeactivatedAfterEdit())
						change.Write(g_objects, segment.offset, (std::max)(0, (std::min)(32766, length)));
					if (ImGui::IsItemHovered() && !segment.subroutine.empty())
						ImGui::SetTooltip("%s()\n%s", segment.subroutine.c_str(), L("In a subroutine: every move that calls it changes.").c_str());
				}
				ImGui::PopItemWidth();
				ImGui::EndGroup();
				ImGui::PopID();
			}
			ImGui::EndChild();
		}

		// ---- hits ----
		struct Row { const char* name; uint32_t opcode; bool always; };
		const Row kRows[] = {
			{ "Damage", 9003, true }, { "Damage multiplier %", 10000, false }, { "Attack level", 9002, true },
			{ "Proration P1", 9274, true }, { "Proration P2", 9286, true }, { "Starter rating", 12051, true },
			{ "Hitstun", 9154, true }, { "Hitstun, counter hit", 9156, true },
			{ "Untechable time", 9166, true }, { "Untechable time, counter hit", 9168, true },
			{ "Blockstun", 11028, true }, { "Hitstop", 11000, true },
			{ "Reaction, standing", 9322, false }, { "Reaction, standing, counter hit", 9324, false },
			{ "Reaction, in the air", 9334, false }, { "Reaction, in the air, counter hit", 9336, false },
			{ "Hard knockdown", 9310, false }, { "Hard knockdown, counter hit", 9312, false },
			{ "Sliding knockdown", 9202, false }, { "Sliding knockdown, counter hit", 9204, false },
			{ "Wall bounce", 9178, false }, { "Wall bounce, counter hit", 9180, false }, { "Untechable after a bounce", 9358, false },
			{ "Wall stick", 9362, false }, { "Wall stick time", 9364, false },
			{ "Ground bounce", 9190, false }, { "Ground bounce, counter hit", 9192, false },
			{ "Stagger before crumple", 9130, false }, { "Stagger before crumple, counter hit", 9132, false },
			{ "Stagger recovery", 9142, false }, { "Stagger recovery, counter hit", 9144, false },
			{ "Freeze time", 9262, false }, { "Guard crush", 11087, false }, { "Guard crush time", 11030, false },
			{ "Fatal counter", 11088, false }, { "Always a counter hit", 11042, false }, { "Chip damage %", 11031, false },
			{ "Minimum damage %", 11091, false }, { "Bonus proration %", 11090, false }, { "Life steal", 11097, false },
		};
		// What can be added to a move that has none, and the number to begin with.
		const std::pair<uint32_t, int> kAddable[] = { { 9310, 1 }, { 9202, 10 }, { 9178, 1 }, { 9190, 1 }, { 9130, 30 }, { 9142, 20 },
			{ 9322, 10 }, { 9334, 10 }, { 11088, 1 }, { 11042, 1 }, { 11031, 5 }, { 11091, 10 }, { 11090, 110 } };

		const char* NameOf(uint32_t opcode)
		{
			for (const Row& row : kRows)
				if (row.opcode == opcode)
					return row.name;
			const ScriptTuner::Command* command = ScriptTuner::FindCommand(opcode);
			return command ? command->name : "";
		}

		std::string Meaning(uint32_t opcode, int number)
		{
			static const char* const kStarters[] = { "Very short", "Short", "Normal", "Long" };
			if (opcode == 12051 && number >= 0 && number < 4)
				return L(kStarters[number]);
			if (opcode >= 9322 && opcode <= 9336 && MoveCard::Launches(number))
				return L("launches");
			return std::string();
		}

		const char* OriginText(const Value& value)
		{
			switch (value.origin)
			{
			case MoveCard::Origin_AttackKind: return "Set by its kind of attack.";
			case MoveCard::Origin_Level: return "The default for its attack level.";
			case MoveCard::Origin_Game: return "The game's default.";
			case MoveCard::Origin_Derived: return "Worked out from the normal hit.";
			default: return "The move does not set it, and the default is not known.";
			}
		}

		// One hit of the table: of the move, or of something it creates.
		struct Column
		{
			const Hit* hit;
			const MoveCard::Projectile* from;   // null = the move
			int number;                         // of the hit there
			bool Objects() const { return from || g_objects; }
		};

		void DrawCell(const std::vector<Column>& columns, int column, const Row& row, const MoveCard::Levels& levels, Change& change)
		{
			const Hit& hit = *columns[column].hit;
			const bool objects = columns[column].Objects();
			const Value value = MoveCard::Get(hit, row.opcode, levels);
			ImGui::PushID((int)row.opcode);
			ImGui::PushItemWidth(LabUi::Em() * 45.0f);
			if (value.Editable())
			{
				int number = value.number;
				ImGui::InputInt("##n", &number, 0, 0);
				if (ImGui::IsItemDeactivatedAfterEdit())
					change.Write(objects, value.offset, number);
				if (ImGui::IsItemHovered())
				{
					std::string tip = L("Loaded") + ": " + std::to_string(g_session.ReadLoaded(objects, value.offset));
					for (int i = 0; i < (int)columns.size(); ++i)
					{
						const auto other = columns[i].hit->values.find(row.opcode);
						if (i != column && columns[i].Objects() == objects && other != columns[i].hit->values.end() &&
							other->second.offset == value.offset && !other->second.common)
							tip += "\n" + L("Also hit") + " " + std::to_string(columns[i].number) + (columns[i].from ? " (" + columns[i].from->name + ")" : "");
					}
					if (columns[column].from)
						tip += "\n" + columns[column].from->name + "\n" + L("In the object's script: every move that creates it changes.");
					if (!value.subroutine.empty())
						tip += "\n" + value.subroutine + "()\n" + L("In a subroutine: every move that calls it changes.");
					ImGui::SetTooltip("%s", tip.c_str());
				}
			}
			else
			{
				ImGui::PushStyleColor(ImGuiCol_Text, LabUi::Soft());
				ImGui::TextUnformatted(value.Known() ? std::to_string(value.number).c_str() : "?");
				ImGui::PopStyleColor();
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip("%s", L(value.common ? "Written in the common script: edit it there." :
						value.combined ? "Several commands multiplied: change them with \"Edit numbers\"." : OriginText(value)).c_str());
				if (!value.common && !value.combined && ScriptLibrary::Sizes().SizeOf(row.opcode) == 8)
				{
					ImGui::SameLine();
					if (ImGui::SmallButton("+") && hit.insertAt)
						change.Add(objects, hit.insertAt, row.opcode, value.Known() || row.opcode != 12051 ? value.number : 3);   // starter: long, as on the known moves that leave it out
					if (ImGui::IsItemHovered())
						ImGui::SetTooltip("%s", L(hit.insertAt ? "Write it in the move, to edit it. The hits after this one take it too." :
							"Cannot be written for this hit: its attack is set in a subroutine, or it is a later part of the hit before.").c_str());
				}
			}
			ImGui::PopItemWidth();
			const std::string meaning = value.Known() ? Meaning(row.opcode, value.number) : std::string();
			if (!meaning.empty())
			{
				ImGui::SameLine();
				ImGui::TextUnformatted(meaning.c_str());
			}
			ImGui::PopID();
		}

		void DrawHits(const Card& card, const MoveCard::Levels& levels, Change& change)
		{
			static const char* const kGuards[] = { "All", "Mid", "Low", "High", "Throw", "Unblockable", "?" };
			std::vector<Column> columns;
			for (size_t i = 0; i < card.hits.size() && i < 12; ++i)
				columns.push_back({ &card.hits[i], nullptr, (int)i + 1 });
			for (const MoveCard::Projectile& projectile : card.projectiles)
				for (size_t i = 0; i < projectile.hits.size() && i < 6 && columns.size() < 18; ++i)
					columns.push_back({ &projectile.hits[i], &projectile, (int)i + 1 });
			const int count = (int)columns.size();
			if (!count)
			{
				LabUi::Hint(L("No hit of its own.").c_str());
				return;
			}
			// Many hits scroll sideways, on their own.
			ImGui::BeginChild("##hits", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_HorizontalScrollbar);
			if (ImGui::BeginTable("##table", count + 1, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX |
				ImGuiTableFlags_BordersInnerV))
			{
				const auto begin = [](const char* name)
				{
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(L(name).c_str());
				};
				if (!card.projectiles.empty())
				{
					begin("Hit of");
					for (const Column& column : columns)
					{
						ImGui::TableNextColumn();
						if (!column.from)
						{
							ImGui::TextUnformatted(L("the move").c_str());
							continue;
						}
						ImGui::PushStyleColor(ImGuiCol_Text, LabUi::Gold());
						ImGui::TextUnformatted(column.from->name.c_str());
						ImGui::PopStyleColor();
						if (ImGui::IsItemHovered())
							ImGui::SetTooltip("%s", (L("An object the move creates: these are its own values, in its own script.") +
								(column.from->from.empty() ? "" : "\n" + L("Created by") + " " + column.from->from)).c_str());
					}
					begin("Created on frame");
					for (const Column& column : columns)
					{
						ImGui::TableNextColumn();
						std::string text;
						for (size_t i = 0; column.from && i < column.from->frames.size() && i < 4; ++i)
							text += (i ? ", " : "") + (column.from->frames[i] ? std::to_string(column.from->frames[i]) : std::string("?"));
						if (column.from && (column.from->loops || column.from->frames.size() > 4))
							text += "...";
						ImGui::TextUnformatted(text.c_str());
					}
					begin("Startup");
					for (const Column& column : columns)
					{
						ImGui::TableNextColumn();
						const int startup = column.from ? MoveCard::StartupOf(card, *column.from) : 0;
						if (!column.from || column.number > 1)
							continue;
						ImGui::TextUnformatted(startup ? std::to_string(startup).c_str() : "?");
						if (ImGui::IsItemHovered())
							ImGui::SetTooltip("%s", L(startup ? "Of the move: the frame it is created on, and its own frames before it hits. Further away it takes longer." :
								"Depends on conditions, a signal, a super flash or an event: see its own card, under \"Projectiles and effects\".").c_str());
					}
					begin("Active");
					for (const Column& column : columns)
					{
						ImGui::TableNextColumn();
						if (column.number == 1)
							ImGui::TextUnformatted((column.from ? column.from->active : card.Active()).c_str());
					}
				}
				if (count > 1)
				{
					begin("Hit");
					for (int i = 0; i < count; ++i)
					{
						ImGui::TableNextColumn();
						ImGui::Text("%d%s", columns[i].number, columns[i].hit->late ? "*" : "");
						if (columns[i].hit->late && ImGui::IsItemHovered())
							ImGui::SetTooltip("%s", L("Not a new hit: the one before, with other values from here on.").c_str());
					}
				}
				begin("Guard");
				for (int i = 0; i < count; ++i)
				{
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(L(kGuards[MoveCard::GuardOf(*columns[i].hit)]).c_str());
				}
				begin("Attribute");
				for (int i = 0; i < count; ++i)
				{
					ImGui::TableNextColumn();
					const auto bits = columns[i].hit->values.find(MoveCard::kAttribute);
					ImGui::TextUnformatted(bits != columns[i].hit->values.end() ? MoveCard::AttributeText(bits->second.number).c_str() : "?");
				}
				for (const Row& row : kRows)
				{
					if (!row.always && std::none_of(columns.begin(), columns.end(),
						[&](const Column& column) { return column.hit->values.count(row.opcode) != 0; }))
						continue;
					begin(row.name);
					for (int i = 0; i < count; ++i)
					{
						ImGui::TableNextColumn();
						ImGui::PushID(i);
						DrawCell(columns, i, row, levels, change);
						ImGui::PopID();
					}
					// These two follow the row above; the script has no number of its own for them.
					if (row.opcode == 9154 || row.opcode == 11028)
					{
						begin(row.opcode == 9154 ? "Hitstun, crouching" : "Blockstun, in the air");
						for (int i = 0; i < count; ++i)
						{
							ImGui::TableNextColumn();
							const Value value = row.opcode == 9154 ? MoveCard::CrouchHitstun(*columns[i].hit, levels) : MoveCard::AirBlockstun(*columns[i].hit, levels);
							ImGui::Text("%d", value.number);
						}
					}
				}
				ImGui::EndTable();
			}
			ImGui::EndChild();
			ImGui::PushItemWidth(LabUi::Em() * 120.0f);
			const Hit& first = *columns[0].hit;
			if (first.insertAt && ImGui::BeginCombo("##add", L("Add an effect...").c_str()))
			{
				for (const auto& effect : kAddable)
					if (!first.values.count(effect.first) && ImGui::Selectable(L(NameOf(effect.first)).c_str()))
						change.Add(columns[0].Objects(), first.insertAt, effect.first, effect.second);
				ImGui::EndCombo();
			}
			ImGui::PopItemWidth();
		}

		// ---- the rest ----
		void DrawAlternatives(const Card& card, Change& change)
		{
			if (card.alternatives.empty() || !ImGui::TreeNode("##others", "%s (%d)", L("Other values in this move").c_str(), (int)card.alternatives.size()))
				return;
			for (const MoveCard::Alternative& other : card.alternatives)
			{
				ImGui::PushID((int)other.value.offset);
				ImGui::PushItemWidth(LabUi::Em() * 45.0f);
				if (other.value.Editable())
				{
					int number = other.value.number;
					ImGui::InputInt("##n", &number, 0, 0);
					if (ImGui::IsItemDeactivatedAfterEdit())
						change.Write(g_objects, other.value.offset, number);
				}
				else
					ImGui::Text("%d", other.value.number);
				ImGui::PopItemWidth();
				ImGui::SameLine();
				const char* name = NameOf(other.opcode);
				ImGui::Text("%s  (%s)", *name ? L(name).c_str() : std::to_string(other.opcode).c_str(), other.when.c_str());
				ImGui::PopID();
			}
			ImGui::TreePop();
		}

		void DrawConditions(const Card& card)
		{
			if (card.conditions.empty())
				return;
			const float em = LabUi::Em();
			ImGui::TextUnformatted(L("Conditions the script checks").c_str());
			LabUi::Hint(L("What is not known counts as false. Tick a variable to give it a value: the card shows the move in that case. It changes nothing in the game.").c_str());
			std::map<int, std::string> slots;   // variable -> the checks on it
			for (const MoveCard::Condition& condition : card.conditions)
				for (const int slot : condition.slots)
					slots[slot] += (slots[slot].empty() ? "" : "\n") + condition.text + (condition.timing ? " *" : "");
			for (const auto& slot : slots)
			{
				ImGui::PushID(slot.first);
				bool known = g_assumptions.slots.count(slot.first) != 0;
				if (ImGui::Checkbox("##known", &known))
				{
					if (known)
						g_assumptions.slots[slot.first] = 0;
					else
						g_assumptions.slots.erase(slot.first);
				}
				ImGui::SameLine();
				ImGui::Text("var %d", slot.first);
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip("%s", slot.second.c_str());
				if (known)
				{
					ImGui::SameLine();
					ImGui::PushItemWidth(em * 40.0f);
					ImGui::InputInt("##value", &g_assumptions.slots[slot.first], 0, 0);
					ImGui::PopItemWidth();
				}
				ImGui::SameLine();
				LabUi::TextEllipsis(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(),
					ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x,
					slot.second.substr(0, slot.second.find('\n')).c_str(), LabUi::Faint());
				ImGui::NewLine();
				ImGui::PopID();
			}
			for (const MoveCard::Condition& condition : card.conditions)
			{
				if (!condition.slots.empty())
					continue;
				ImGui::PushID((int)condition.offset);
				bool on = g_assumptions.checks.count(condition.offset) != 0;
				if (ImGui::Checkbox((condition.text + (condition.timing ? " *" : "")).c_str(), &on))
				{
					if (on)
						g_assumptions.checks.insert(condition.offset);
					else
						g_assumptions.checks.erase(condition.offset);
				}
				ImGui::PopID();
			}
		}

		void DrawDetails(const Card& card)
		{
			std::string text;
			const auto add = [&](const std::string& part) { text += (text.empty() ? "" : "   ") + part; };
			if (!card.phases.empty() && !card.hits.empty())
			{
				int counter = 0;
				const std::vector<MoveCard::Frame>& frames = card.phases[0].frames;
				while (counter < (int)frames.size() && frames[counter].counter)
					++counter;
				add(L("Counter hit state") + ": " + (counter == (int)frames.size() ? L("the whole move") : "1~" + std::to_string(counter)));
			}
			if (card.leavesGround)
				add(L("Leaves the ground on frame") + " " + std::to_string(card.leavesGround));
			std::map<std::string, std::string> cancels;   // frames -> the moves
			for (const MoveCard::Cancel& cancel : card.cancels)
			{
				std::string& moves = cancels[std::to_string(cancel.from) + "~" + (cancel.until ? std::to_string(cancel.until) : std::string())];
				moves += (moves.empty() ? "" : ", ") + cancel.state;
			}
			for (const auto& cancel : cancels)
				add(L("Cancels") + " " + cancel.first + ": " + cancel.second);
			if (!card.next.empty())
				add("-> " + card.next);
			if (!text.empty())
				ImGui::TextWrapped("%s", text.c_str());
			if (!card.objects.empty())
			{
				// "Shot (14, 20), Smoke (on landing)"
				std::vector<std::pair<std::string, std::string>> names;
				for (const MoveCard::Created& created : card.objects)
				{
					auto it = std::find_if(names.begin(), names.end(), [&](const std::pair<std::string, std::string>& name) { return name.first == created.name; });
					if (it == names.end())
						it = names.insert(it, { created.name, std::string() });
					it->second += (it->second.empty() ? "" : ", ") + (created.shared ? L("common script") + ", " : std::string()) + (!created.when.empty() ? created.when : created.frame ? std::to_string(created.frame) : "?");
				}
				std::string objects = L("Creates (on frame)") + ": ";
				for (size_t i = 0; i < names.size(); ++i)
					objects += (i ? ", " : "") + names[i].first + " (" + names[i].second + ")";
				ImGui::PushStyleColor(ImGuiCol_Text, LabUi::Soft());
				ImGui::TextWrapped("%s", objects.c_str());
				ImGui::PopStyleColor();
			}
		}

		bool DrawCard()
		{
			if (!g_session.Parsed(g_objects).Find(g_state, false))
			{
				LabUi::Hint(L("Pick a move.").c_str());
				return false;
			}
			const Card card = MoveCard::Read(SourceNow(), g_state, g_assumptions);
			const MoveCard::Levels levels = LevelsNow();
			Change change;
			std::string title = g_state;
			for (const MoveCard::Move& move : g_moves)
				if (move.state == g_state && !move.input.empty())
					title = move.input + "  " + title;
			if (card.state != g_state)
				title += " -> " + card.state;
			ImGui::TextUnformatted(title.c_str());
			DrawFacts(card, levels, change);
			DrawFrameBar(card);
			DrawInvincibility(card, change);
			DrawSprites(card, change);
			DrawDetails(card);
			DrawHits(card, levels, change);
			DrawAlternatives(card, change);
			DrawConditions(card);

			if (!change.set)
				return false;
			if (!change.writes.empty() || !change.commands.empty())
				return ApplyMany(change);
			if (!change.insert)
			{
				g_session.Write(change.objects, change.offset, change.number);
				return true;
			}
			std::string error;
			if (!g_session.Insert(change.objects, change.offset, change.opcode, change.number, error))
			{
				g_message = error;
				return false;
			}
			// They are places in the script shown.
			if (change.objects != g_objects)
				return true;
			std::set<size_t> moved;
			for (const size_t check : g_assumptions.checks)
				moved.insert(check >= change.offset ? check + 8 : check);
			g_assumptions.checks.swap(moved);
			return true;
		}
	}

	std::string BeginScriptEdit(int owner, const std::string& tag)
	{
		std::string error;
		g_saveMessage.clear();
		if (g_session.Active() && g_session.Owner() == owner && g_session.Tag() == tag && g_session.Edited())
			return error;
		if (!g_session.Begin(owner, tag, error))
			g_session.End();
		return error;
	}

	bool DrawScriptEditBar(bool run)
	{
		if (LabUi::Button(L("Undo all edits").c_str(), false, !g_session.Edited()))
		{
			g_session.Reset();
			g_assumptions.checks.clear();
			run = true;
		}
		if (run)
			g_session.Run();
		ImGui::SameLine();
		ImGui::PushItemWidth(LabUi::Em() * 120.0f);
		ImGui::InputText("##name", g_saveName, sizeof(g_saveName));
		ImGui::PopItemWidth();
		ImGui::SameLine();
		if (LabUi::Button(L("Save as a version").c_str(), true, !g_session.Edited() || !g_saveName[0]))
		{
			std::string error;
			g_saveMessage = g_session.SaveAs(g_saveName, error) ? L("Saved.") : L(error.c_str());
		}
		ImGui::SameLine();
		const bool closed = LabUi::Button(L("Close").c_str());
		if (!g_saveMessage.empty())
			ImGui::TextWrapped("%s", g_saveMessage.c_str());
		return closed;
	}

	std::string OpenMoveViewer(int owner, const std::string& tag)
	{
		const std::string error = BeginScriptEdit(owner, tag);
		if (!error.empty())
			return error;
		std::string ignored;
		g_common = ScriptHotSwap::Scripts();
		g_commonScript = g_commonObjectsScript = ScriptFormat::Script();
		// Without it, what the common script writes is missing: the card still works.
		if (owner != ScriptHotSwap::kCommon && ScriptHotSwap::CopyLoaded(ScriptHotSwap::kCommon, g_common, ignored))
		{
			if (g_common.main)
				ScriptFormat::ParseScript(g_common.main->data(), g_common.main->size(), ScriptLibrary::Sizes(), g_commonScript, ignored);
			if (g_common.objects)
				ScriptFormat::ParseScript(g_common.objects->data(), g_common.objects->size(), ScriptLibrary::Sizes(), g_commonObjectsScript, ignored);
		}
		g_open = true;
		g_objects = false;
		g_listKey.clear();
		g_boxesKey.clear();
		const CharData* data = DataOf(owner);
		Show(data ? Text(data->currentAction) : std::string());
		return error;
	}

	void DrawMoveViewer()
	{
		if (!g_session.Active())
			g_open = false;
		if (!g_open)
			return;
		const float em = LabUi::Em();
		ImGui::PushID("moves");
		ImGui::Separator();
		ImGui::Text("%s: %s", L("Moves").c_str(), g_session.Tag().c_str());
		LabUi::Hint(L("Read from the script the battle loaded, with your edits. Each change runs at once, from the move's next use. White boxes are written in the move; the other numbers are defaults.").c_str());
		if (const CharData* data = DataOf(g_session.Owner()))
		{
			const std::string state = Text(data->currentAction);
			if (LabUi::Button(L("Move on screen").c_str(), true, !g_session.Parsed(false).Find(state, false)))
			{
				g_objects = false;
				Show(state);
			}
			ImGui::SameLine();
		}
		if (ImGui::Checkbox(L("Projectiles and effects").c_str(), &g_objects))
			Show(std::string());
		ImGui::SameLine();
		ImGui::PushItemWidth(em * 100.0f);
		ImGui::InputText("##filter", g_filter, sizeof(g_filter));
		ImGui::PopItemWidth();
		ImGui::SameLine();
		ImGui::TextUnformatted(L("Search").c_str());

		ImGui::BeginChild("##list", ImVec2(em * 190.0f, em * 480.0f), true);
		DrawList();
		ImGui::EndChild();
		ImGui::SameLine();
		ImGui::BeginChild("##card", ImVec2(0.0f, em * 480.0f), true);
		const bool run = DrawCard();
		ImGui::EndChild();
		if (!g_message.empty())
			ImGui::TextWrapped("%s", L(g_message.c_str()).c_str());
		if (DrawScriptEditBar(run))
			g_open = false;
		ImGui::PopID();
	}
}
