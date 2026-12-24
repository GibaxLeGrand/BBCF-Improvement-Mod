#include "BoxEditorPanel.h"

#include "Core/interfaces.h"
#include "Core/Localization.h"
#include "Game/Scripts/BoxEditor.h"
#include "Overlay/Widget/LabUi.h"

#include "imgui.h"

#include <Windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace MainMenu
{
	namespace
	{
		using BoxEditor::Box;
		using BoxEditor::g_box;
		using BoxEditor::g_session;
		using BoxEditor::g_sprite;

		char g_filter[32] = {};
		char g_saveName[48] = {};
		std::string g_message;
		std::vector<Box> g_copied;

		// The part of the sprite the canvas shows: kept while a box is dragged, or it would run away
		// from the mouse.
		struct View { std::string sprite; float x = 0, y = 0, width = 1, height = 1; };
		View g_view;

		enum Drag { Drag_None, Drag_Move, Drag_Size };
		Drag g_drag = Drag_None;
		int g_corner = 0;       // bit 0: the right side (x + width), bit 1: the lower one
		Box g_dragStart;
		ImVec2 g_dragMouse;

		const CharData* DataOf(int owner)
		{
			return (owner == 1 ? g_interfaces.player2 : g_interfaces.player1).GetData();
		}

		void Select(const std::string& sprite)
		{
			g_sprite = sprite;
			g_box = -1;
			g_drag = Drag_None;
			g_view.sprite.clear();
		}

		void Fit(const std::vector<Box>& boxes)
		{
			float left = -100, right = 100, top = -200, bottom = 50;
			for (const Box& box : boxes)
			{
				left = (std::min)(left, (std::min)(box.x, box.x + box.width));
				right = (std::max)(right, (std::max)(box.x, box.x + box.width));
				top = (std::min)(top, (std::min)(box.y, box.y + box.height));
				bottom = (std::max)(bottom, (std::max)(box.y, box.y + box.height));
			}
			const float margin = (std::max)(right - left, bottom - top) * 0.15f;
			g_view.sprite = g_sprite;
			g_view.x = left - margin;
			g_view.y = top - margin;
			g_view.width = right - left + 2 * margin;
			g_view.height = bottom - top + 2 * margin;
		}

		// Returns true when a drag ended: the boxes are to be run.
		bool DrawCanvas(std::vector<Box>& boxes, bool mirror, bool& changed)
		{
			const float em = LabUi::Em();
			const ImVec2 size((std::max)(ImGui::GetContentRegionAvail().x, em * 60.0f), em * 200.0f);
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("##canvas", size);
			if (g_drag == Drag_None && g_view.sprite != g_sprite)
				Fit(boxes);
			const float scale = (std::min)(size.x / g_view.width, size.y / g_view.height);
			const ImVec2 middle(origin.x + size.x / 2, origin.y + size.y / 2);
			const float side = mirror ? -1.0f : 1.0f;
			const auto toScreen = [&](float x, float y)
			{
				return ImVec2(middle.x + side * (x - g_view.x - g_view.width / 2) * scale, middle.y + (y - g_view.y - g_view.height / 2) * scale);
			};
			const auto corner = [&](const Box& box, int which)
			{
				return toScreen(box.x + (which & 1 ? box.width : 0), box.y + (which & 2 ? box.height : 0));
			};
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			const float handle = em * 4.0f;

			if (ImGui::IsItemActivated())
			{
				g_drag = Drag_None;
				if (g_box >= 0 && g_box < (int)boxes.size())
					for (int which = 0; which < 4; ++which)
					{
						const ImVec2 at = corner(boxes[g_box], which);
						if (std::fabs(at.x - mouse.x) <= handle && std::fabs(at.y - mouse.y) <= handle)
						{
							g_drag = Drag_Size;
							g_corner = which;
						}
					}
				if (g_drag == Drag_None)
				{
					// The smallest under the mouse, so one inside another can be picked.
					g_box = -1;
					float smallest = 0;
					for (int i = 0; i < (int)boxes.size(); ++i)
					{
						const ImVec2 a = corner(boxes[i], 0), b = corner(boxes[i], 3);
						const float area = std::fabs((b.x - a.x) * (b.y - a.y));
						if (mouse.x < (std::min)(a.x, b.x) || mouse.x > (std::max)(a.x, b.x) || mouse.y < (std::min)(a.y, b.y) ||
							mouse.y > (std::max)(a.y, b.y) || (g_box >= 0 && area >= smallest))
							continue;
						g_box = i;
						smallest = area;
					}
					if (g_box >= 0)
						g_drag = Drag_Move;
				}
				if (g_drag != Drag_None)
				{
					g_dragStart = boxes[g_box];
					g_dragMouse = mouse;
				}
			}
			if (g_box >= (int)boxes.size())
			{
				g_box = -1;
				g_drag = Drag_None;
			}
			if (g_drag != Drag_None && ImGui::IsItemActive())
			{
				const float dx = std::round(side * (mouse.x - g_dragMouse.x) / scale), dy = std::round((mouse.y - g_dragMouse.y) / scale);
				Box box = g_dragStart;
				if (g_drag == Drag_Move)
				{
					box.x += dx;
					box.y += dy;
				}
				else
				{
					if (g_corner & 1)
						box.width += dx;
					else
					{
						box.x += dx;
						box.width -= dx;
					}
					if (g_corner & 2)
						box.height += dy;
					else
					{
						box.y += dy;
						box.height -= dy;
					}
				}
				if (memcmp(&box, &boxes[g_box], sizeof(box)) != 0)
				{
					boxes[g_box] = box;
					changed = true;
				}
			}
			bool ended = false;
			if (g_drag != Drag_None && !ImGui::IsItemActive())
			{
				g_drag = Drag_None;
				ended = memcmp(&boxes[g_box], &g_dragStart, sizeof(Box)) != 0;
			}

			ImDrawList* draw = ImGui::GetWindowDrawList();
			const ImVec2 end(origin.x + size.x, origin.y + size.y);
			draw->PushClipRect(origin, end, true);
			draw->AddRectFilled(origin, end, IM_COL32(0, 0, 0, 90));
			// The ground and the character's axis.
			const ImVec2 feet = toScreen(0, 0);
			draw->AddLine(ImVec2(origin.x, feet.y), ImVec2(end.x, feet.y), IM_COL32(255, 255, 255, 60));
			draw->AddLine(ImVec2(feet.x, origin.y), ImVec2(feet.x, end.y), IM_COL32(255, 255, 255, 60));
			for (int i = 0; i < (int)boxes.size(); ++i)
			{
				const ImVec2 a = corner(boxes[i], 0), b = corner(boxes[i], 3);
				const ImVec2 low((std::min)(a.x, b.x), (std::min)(a.y, b.y)), high((std::max)(a.x, b.x), (std::max)(a.y, b.y));
				const bool hit = boxes[i].kind == BoxEditor::kHitbox;
				draw->AddRectFilled(low, high, hit ? IM_COL32(255, 0, 0, 60) : IM_COL32(0, 90, 255, 60));
				draw->AddRect(low, high, i == g_box ? IM_COL32(255, 255, 0, 255) : hit ? IM_COL32(255, 60, 60, 255) : IM_COL32(70, 130, 255, 255));
				if (i == g_box)
					for (int which = 0; which < 4; ++which)
						draw->AddCircleFilled(corner(boxes[i], which), em * 2.0f, IM_COL32(255, 255, 0, 255));
			}
			draw->PopClipRect();
			return ended;
		}

		// One row per box. Returns true when something is to be run.
		bool DrawNumbers(std::vector<Box>& boxes, bool& changed)
		{
			bool run = false;
			int removed = -1;
			for (int i = 0; i < (int)boxes.size(); ++i)
			{
				ImGui::PushID(i);
				if (ImGui::RadioButton(boxes[i].kind == BoxEditor::kHitbox ? L("Hitbox").c_str() : L("Hurtbox").c_str(), i == g_box))
					g_box = i;
				float* const numbers[4] = { &boxes[i].x, &boxes[i].y, &boxes[i].width, &boxes[i].height };
				static const char* const kNames[4] = { "X", "Y", "W", "H" };
				ImGui::PushItemWidth(LabUi::Em() * 32.0f);
				for (int n = 0; n < 4; ++n)
				{
					int number = (int)*numbers[n];
					ImGui::PushID(n);
					ImGui::SameLine();
					ImGui::InputInt("##n", &number, 0, 0);
					// Once, when the box is left: not at every digit typed.
					if (ImGui::IsItemDeactivatedAfterEdit())
					{
						*numbers[n] = (float)(std::max)(-20000, (std::min)(20000, number));
						changed = run = true;
					}
					if (ImGui::IsItemHovered())
						ImGui::SetTooltip("%s", kNames[n]);
					ImGui::PopID();
				}
				ImGui::PopItemWidth();
				ImGui::SameLine();
				if (LabUi::Button(L("Remove").c_str()))
					removed = i;
				ImGui::PopID();
			}
			if (removed >= 0)
			{
				boxes.erase(boxes.begin() + removed);
				g_box = -1;
				changed = run = true;
			}
			return run;
		}

		void AddBox(std::vector<Box>& boxes, int kind)
		{
			Box box;
			box.x = -50;
			box.y = -250;
			box.width = box.height = 100;
			if (g_box >= 0 && g_box < (int)boxes.size())
				box = boxes[g_box];
			box.kind = kind;
			// Hurtboxes come first, as in the file.
			const auto at = kind == BoxEditor::kHitbox ? boxes.end() :
				std::find_if(boxes.begin(), boxes.end(), [](const Box& b) { return b.kind != BoxEditor::kHurtbox; });
			g_box = (int)(boxes.insert(at, box) - boxes.begin());
		}

		void DrawSprites()
		{
			std::vector<int> shown;
			const std::vector<std::string>& sprites = g_session.Sprites();
			for (int i = 0; i < (int)sprites.size(); ++i)
				if (!g_filter[0] || StrStrIA(sprites[i].c_str(), g_filter))
					shown.push_back(i);
			ImGuiListClipper clipper;
			clipper.Begin((int)shown.size());
			while (clipper.Step())
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
				{
					const std::string& sprite = sprites[shown[row]];
					ImGui::PushID(shown[row]);
					if (ImGui::Selectable(((g_session.SpriteEdited(sprite) ? "* " : "") + sprite).c_str(), sprite == g_sprite))
						Select(sprite);
					ImGui::PopID();
				}
		}
	}

	std::string OpenBoxEditor(int owner, const std::string& tag)
	{
		std::string error;
		g_message.clear();
		if (!g_session.Begin(owner, tag, error))
		{
			g_session.End();
			return error;
		}
		const CharData* data = DataOf(owner);
		const std::string sprite = data && owner != ScriptHotSwap::kCommon ? std::string(data->currentSprite, strnlen(data->currentSprite, 32)) : std::string();
		Select(g_session.Has(sprite) ? sprite : g_session.Sprites().empty() ? std::string() : g_session.Sprites()[0]);
		return std::string();
	}

	std::string OpenBoxEditor(int owner, const std::string& tag, const std::string& sprite)
	{
		if (!g_session.Active() || g_session.Owner() != owner || g_session.Tag() != tag)
		{
			const std::string error = OpenBoxEditor(owner, tag);
			if (!error.empty())
				return error;
		}
		if (g_session.Has(sprite))
			Select(sprite);
		return std::string();
	}

	void DrawBoxEditor()
	{
		if (!g_session.Active())
			return;
		const float em = LabUi::Em();
		const int owner = g_session.Owner();
		const CharData* data = owner != ScriptHotSwap::kCommon ? DataOf(owner) : nullptr;
		ImGui::PushID("boxes");
		ImGui::Separator();
		ImGui::Text("%s: %s", L("Edit boxes").c_str(), g_sprite.c_str());
		LabUi::Hint(L("Drag a box to move it, its corners to resize it. With the hitbox overlay on, edits show on the character at once; they count from the next time the sprite appears.").c_str());
		if (data)
		{
			const std::string sprite(data->currentSprite, strnlen(data->currentSprite, 32));
			if (LabUi::Button(L("Sprite on screen").c_str(), true, !g_session.Has(sprite)))
				Select(sprite);
			ImGui::SameLine();
		}
		ImGui::PushItemWidth(em * 100.0f);
		ImGui::InputText("##filter", g_filter, sizeof(g_filter));
		ImGui::PopItemWidth();
		ImGui::SameLine();
		ImGui::TextUnformatted(L("Search").c_str());

		ImGui::BeginChild("##sprites", ImVec2(em * 100.0f, em * 320.0f), true);
		DrawSprites();
		ImGui::EndChild();
		ImGui::SameLine();
		ImGui::BeginChild("##sprite", ImVec2(0.0f, em * 320.0f), true);
		bool run = false;
		if (g_session.Has(g_sprite))
		{
			std::vector<Box> boxes = g_session.Boxes(g_sprite);
			bool changed = false;
			// Seen from the side the character faces now.
			run = DrawCanvas(boxes, data && !data->facingLeft, changed);
			const bool full = boxes.size() >= BoxEditor::kMaxBoxes;
			if (LabUi::Button(L("Add a hurtbox").c_str(), false, full))
			{
				AddBox(boxes, BoxEditor::kHurtbox);
				changed = run = true;
			}
			ImGui::SameLine();
			if (LabUi::Button(L("Add a hitbox").c_str(), false, full))
			{
				AddBox(boxes, BoxEditor::kHitbox);
				changed = run = true;
			}
			ImGui::SameLine();
			if (LabUi::Button(L("Copy").c_str(), false, boxes.empty()))
				g_copied = boxes;
			ImGui::SameLine();
			if (LabUi::Button(L("Paste").c_str(), false, g_copied.empty()))
			{
				boxes = g_copied;
				g_box = -1;
				changed = run = true;
			}
			ImGui::SameLine();
			const bool undo = LabUi::Button(L("Undo this sprite").c_str(), false, !g_session.SpriteEdited(g_sprite));
			run = DrawNumbers(boxes, changed) || run;
			if (undo)
			{
				g_session.Reset(g_sprite);
				g_box = -1;
				run = true;
			}
			else if (changed)
				g_session.Set(g_sprite, boxes);
		}
		ImGui::EndChild();

		if (LabUi::Button(L("Undo all edits").c_str(), false, !g_session.Edited()))
		{
			g_session.Reset();
			g_box = -1;
			run = true;
		}
		if (run)
			g_session.Run();
		ImGui::SameLine();
		ImGui::PushItemWidth(em * 120.0f);
		ImGui::InputText("##name", g_saveName, sizeof(g_saveName));
		ImGui::PopItemWidth();
		ImGui::SameLine();
		if (LabUi::Button(L("Save as a version").c_str(), true, !g_session.Edited() || !g_saveName[0]))
		{
			std::string error;
			g_message = g_session.SaveAs(g_saveName, error) ? L("Saved.") : L(error.c_str());
		}
		ImGui::SameLine();
		if (LabUi::Button(L("Close").c_str()))
			g_session.End();
		if (!g_message.empty())
			ImGui::TextWrapped("%s", g_message.c_str());
		ImGui::PopID();
	}
}
