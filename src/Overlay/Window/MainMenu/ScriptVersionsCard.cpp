#include "ScriptVersionsCard.h"

#include "BoxEditorPanel.h"
#include "MainMenuNav.h"

#include "Core/interfaces.h"
#include "Core/Localization.h"
#include "Game/characters.h"
#include "Game/Scripts/BoxEditor.h"
#include "Game/Scripts/ScriptHotSwap.h"
#include "Game/Scripts/ScriptLibrary.h"
#include "Game/Scripts/ScriptOnline.h"
#include "Game/Scripts/ScriptTuner.h"
#include "Game/Scripts/SystemRules.h"
#include "Overlay/Widget/LabUi.h"
#include "Overlay/imgui_utils.h"
#include "Palette/NativePalettes.h"

#include "imgui.h"

#include <Windows.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace MainMenu
{
	namespace
	{
		using ScriptLibrary::Version;

		ScriptTuner::Session g_editor;
		bool g_editObjects = false;
		int g_editBlock = -1;
		char g_editFilter[32] = {};
		char g_saveName[48] = {};
		std::string g_editMessage;
		bool g_editRules = false;
		char g_rulesName[48] = {};
		std::string g_rulesMessage;

		std::string CommonName() { return L("System (bursts, Barrier, rules)"); }

		// Whose script `owner` runs now: its tag, null when there is none.
		const char* TagOf(int owner)
		{
			if (owner == ScriptHotSwap::kCommon)
				return ScriptLibrary::kCommonTag;
			const CharData* data = (owner ? g_interfaces.player2 : g_interfaces.player1).GetData();
			return data ? NativePalettes::CharTag(data->charIndex) : nullptr;
		}

		std::string NameOf(int owner, bool shared)
		{
			if (owner == ScriptHotSwap::kCommon)
				return CommonName();
			const CharData* data = (owner ? g_interfaces.player2 : g_interfaces.player1).GetData();
			return std::string(shared ? "P1 + P2 " : owner ? "P2 " : "P1 ") + getCharacterNameByIndexA(data->charIndex);
		}

		bool Changes(const Version& version, const std::string& tag)
		{
			return std::find(version.tags.begin(), version.tags.end(), tag) != version.tags.end();
		}

		std::string NameOf(const std::vector<Version>& versions, const std::string& id)
		{
			for (const Version& version : versions)
				if (version.id == id)
					return version.name;
			return id;
		}

		// Picks one of the versions that change `tag` (null = any). `none` is the entry for "".
		bool VersionCombo(const char* id, const std::vector<Version>& versions, const char* tag,
			const std::string& current, const std::string& none, std::string& picked)
		{
			bool changed = false;
			const std::string preview = current.empty() ? none : NameOf(versions, current);
			if (!ImGui::BeginCombo(id, preview.c_str()))
				return false;
			ImGui::PushID("none");
			if (ImGui::Selectable(none.c_str(), current.empty()))
			{
				picked.clear();
				changed = true;
			}
			ImGui::PopID();
			for (const Version& version : versions)
			{
				if (tag && !Changes(version, tag))
					continue;
				ImGui::PushID(version.id.c_str());
				if (ImGui::Selectable(version.name.c_str(), version.id == current))
				{
					picked = version.id;
					changed = true;
				}
				if (ImGui::IsItemHovered() && !(version.author.empty() && version.notes.empty()))
					ImGui::SetTooltip("%s\n%s", version.author.c_str(), version.notes.c_str());
				ImGui::PopID();
			}
			ImGui::EndCombo();
			return changed;
		}

		void ShowErrors(const std::string& id)
		{
			const auto prepared = id.empty() ? nullptr : ScriptLibrary::Get(id);
			if (!prepared)
				return;
			for (const std::string& error : prepared->errors)
				ImGui::TextWrapped("%s", error.c_str());
		}

		void DrawLoading(const std::vector<Version>& versions)
		{
			ImGui::TextUnformatted(L("When a battle loads").c_str());
			LabUi::Hint(L("Training and local versus. Changes count from the next character select.").c_str());
			ScriptLibrary::Selection selection = ScriptLibrary::GetSelection();
			bool changed = false;

			ImGui::PushItemWidth(LabUi::Em() * 180.0f);
			std::string all;
			if (VersionCombo("##all", versions, nullptr, std::string(), L("Set every character..."), all) && !all.empty())
			{
				for (const Version& version : versions)
					if (version.id == all)
						for (const std::string& tag : version.tags)
							selection.byCharacter[tag] = all;
				changed = true;
			}
			ImGui::SameLine();
			if (LabUi::Button(L("Game's own for everyone").c_str(), false, selection.byCharacter.empty()))
			{
				selection.byCharacter.clear();
				changed = true;
			}
			for (int i = -1; i < getCharactersCount(); ++i)
			{
				const char* tag = i < 0 ? ScriptLibrary::kCommonTag : NativePalettes::CharTag(i);
				if (!tag || !std::any_of(versions.begin(), versions.end(), [&](const Version& v) { return Changes(v, tag); }))
					continue;
				ImGui::PushID(tag);
				const auto current = selection.byCharacter.find(tag);
				std::string picked;
				if (VersionCombo("##version", versions, tag,
					current != selection.byCharacter.end() ? current->second : std::string(), L("Game's own"), picked))
				{
					if (picked.empty())
						selection.byCharacter.erase(tag);
					else
						selection.byCharacter[tag] = picked;
					changed = true;
				}
				ImGui::SameLine();
				ImGui::TextUnformatted((i < 0 ? CommonName() : getCharacterNameByIndexA(i)).c_str());
				ImGui::PopID();
			}
			ImGui::PopItemWidth();
			if (changed)
				ScriptLibrary::SetSelection(selection);
		}

		void DrawLive(const std::vector<Version>& versions)
		{
			std::string why;
			const bool ready = ScriptHotSwap::Available(&why);
			ImGui::TextUnformatted(L("Swap now").c_str());
			if (!ready)
			{
				g_editor.End();
				g_editRules = false;
				LabUi::Hint(L(why.c_str()).c_str());
				return;
			}
			LabUi::Hint(L("Takes effect from each move's next use, boxes from the next sprite. Saving the version's files swaps it again. Health, speeds and the move list change at the next round.").c_str());
			const bool shared = ScriptHotSwap::SharesScript();
			for (int owner = 0; owner < ScriptHotSwap::kOwners; ++owner)
			{
				const char* tag = TagOf(owner);
				if (!tag || (owner == 1 && shared))
					continue;
				ImGui::PushID(owner);
				const ScriptHotSwap::Status status = ScriptHotSwap::GetStatus(owner);
				ImGui::PushItemWidth(LabUi::Em() * 180.0f);
				std::string picked;
				if (VersionCombo("##live", versions, tag, status.label, L("As loaded"), picked))
				{
					g_editor.End();
					BoxEditor::g_session.End();
					if (picked.empty())
						ScriptHotSwap::RequestLoaded(owner);
					else
						ScriptHotSwap::RequestVersion(owner, tag, picked);
				}
				ImGui::PopItemWidth();
				ImGui::SameLine();
				ImGui::TextUnformatted(NameOf(owner, shared).c_str());
				if (status.state == ScriptHotSwap::State_Working)
				{
					ImGui::SameLine();
					ImGui::TextUnformatted("...");
				}
				ImGui::SameLine();
				if (LabUi::Button(L("Edit numbers").c_str()))
				{
					g_editMessage.clear();
					g_editBlock = -1;
					if (!g_editor.Begin(owner, tag, g_editMessage))
						g_editor.End();
				}
				ImGui::SameLine();
				if (LabUi::Button(L("Edit boxes").c_str()))
					g_editMessage = OpenBoxEditor(owner, tag);
				if (owner == ScriptHotSwap::kCommon)
				{
					ImGui::SameLine();
					if (LabUi::Button(L("Edit rules").c_str(), g_editRules))
						g_editRules = !g_editRules;
				}
				if (status.state == ScriptHotSwap::State_Failed)
					ImGui::TextWrapped("%s", status.error.c_str());
				ImGui::PopID();
			}
			if (!g_editor.Active() && !g_editMessage.empty())
				ImGui::TextWrapped("%s", g_editMessage.c_str());
		}

		void DrawEditor()
		{
			if (!g_editor.Active())
				return;
			// The character this was opened on is gone.
			const char* tag = TagOf(g_editor.Owner());
			if (!tag || g_editor.Tag() != tag)
			{
				g_editor.End();
				return;
			}
			const float em = LabUi::Em();
			ImGui::Separator();
			ImGui::Text("%s: %s", L("Edit numbers").c_str(), NameOf(g_editor.Owner(), false).c_str());
			LabUi::Hint(L("Starts from the script the battle loaded. Each change runs at once.").c_str());
			if (ImGui::Checkbox(L("Projectiles and effects").c_str(), &g_editObjects))
				g_editBlock = -1;
			ImGui::SameLine();
			ImGui::PushItemWidth(em * 120.0f);
			ImGui::InputText("##filter", g_editFilter, sizeof(g_editFilter));
			ImGui::PopItemWidth();
			ImGui::SameLine();
			ImGui::TextUnformatted(L("Search").c_str());

			const std::vector<ScriptFormat::Block>& blocks = g_editor.Blocks(g_editObjects);
			ImGui::BeginChild("##blocks", ImVec2(em * 190.0f, em * 260.0f), true);
			for (int i = 0; i < (int)blocks.size(); ++i)
			{
				if (g_editFilter[0] && !StrStrIA(blocks[i].name.c_str(), g_editFilter))
					continue;
				ImGui::PushID(i);
				const std::string label = (g_editor.BlockEdited(g_editObjects, blocks[i]) ? "* " : "") + blocks[i].name;
				if (ImGui::Selectable(label.c_str(), i == g_editBlock))
					g_editBlock = i;
				ImGui::PopID();
			}
			ImGui::EndChild();
			ImGui::SameLine();
			ImGui::BeginChild("##values", ImVec2(0.0f, em * 260.0f), true);
			bool run = false;
			if (g_editBlock >= 0 && g_editBlock < (int)blocks.size())
			{
				for (const ScriptTuner::Value& value : g_editor.Values(g_editObjects, blocks[g_editBlock]))
				{
					ImGui::PushID((int)value.offset);
					ImGui::PushItemWidth(em * 80.0f);
					for (int n = 0; n < value.command->count; ++n)
					{
						const size_t offset = value.offset + 4 * n;
						int number = g_editor.Read(g_editObjects, offset);
						ImGui::PushID(n);
						if (n)
							ImGui::SameLine();
						ImGui::InputInt("##n", &number, 0, 0);
						// Once, when the box is left: not at every digit typed.
						if (ImGui::IsItemDeactivatedAfterEdit())
						{
							g_editor.Write(g_editObjects, offset, number);
							run = true;
						}
						if (ImGui::IsItemHovered())
							ImGui::SetTooltip("%d", g_editor.ReadLoaded(g_editObjects, offset));
						ImGui::PopID();
					}
					ImGui::PopItemWidth();
					ImGui::SameLine();
					ImGui::Text("f%d  %s", value.frame, value.command->name);
					ImGui::PopID();
				}
			}
			ImGui::EndChild();
			if (LabUi::Button(L("Undo all edits").c_str(), false, !g_editor.Edited()))
			{
				g_editor.Reset();
				run = true;
			}
			if (run)
				g_editor.Run();
			ImGui::SameLine();
			ImGui::PushItemWidth(em * 120.0f);
			ImGui::InputText("##name", g_saveName, sizeof(g_saveName));
			ImGui::PopItemWidth();
			ImGui::SameLine();
			if (LabUi::Button(L("Save as a version").c_str(), true, !g_editor.Edited() || !g_saveName[0]))
				g_editMessage = g_editor.SaveAs(g_saveName, g_editMessage) ? L("Saved.") : g_editMessage;
			ImGui::SameLine();
			if (LabUi::Button(L("Close").c_str()))
				g_editor.End();
			if (!g_editMessage.empty())
				ImGui::TextWrapped("%s", g_editMessage.c_str());
		}

		void DrawRules()
		{
			if (!g_editRules)
				return;
			const float em = LabUi::Em();
			ImGui::Separator();
			ImGui::TextUnformatted(L("Edit rules").c_str());
			LabUi::Hint(L("For both sides. Each change runs at once.").c_str());
			SystemRules::Values values = ScriptHotSwap::CurrentRules();
			bool run = false;
			for (const SystemRules::Rule& rule : SystemRules::Rules())
			{
				if (!rule.available)
					continue;
				const auto set = values.find(rule.key);
				std::vector<int> numbers = set != values.end() ? set->second : rule.original;
				ImGui::PushID(rule.key.c_str());
				ImGui::PushItemWidth(em * 40.0f);
				for (size_t n = 0; n < numbers.size(); ++n)
				{
					ImGui::PushID((int)n);
					if (n)
						ImGui::SameLine();
					ImGui::InputInt("##n", &numbers[n], 0, 0);
					if (ImGui::IsItemDeactivatedAfterEdit())
					{
						numbers[n] = (std::max)(rule.low, (std::min)(rule.high, numbers[n]));
						if (numbers == rule.original)
							values.erase(rule.key);
						else
							values[rule.key] = numbers;
						run = true;
					}
					if (ImGui::IsItemHovered())
						ImGui::SetTooltip("%d", rule.original[n]);
					ImGui::PopID();
				}
				ImGui::PopItemWidth();
				ImGui::SameLine();
				ImGui::TextUnformatted(rule.key.c_str());
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip("%s", L(rule.about.c_str()).c_str());
				ImGui::PopID();
			}
			if (LabUi::Button(L("Undo all edits").c_str(), false, values.empty()))
			{
				values.clear();
				run = true;
			}
			if (run)
				ScriptHotSwap::RequestRules(values, "live edit");
			ImGui::SameLine();
			ImGui::PushItemWidth(em * 120.0f);
			ImGui::InputText("##rulesname", g_rulesName, sizeof(g_rulesName));
			ImGui::PopItemWidth();
			ImGui::SameLine();
			if (LabUi::Button(L("Save as a version").c_str(), true, values.empty() || !g_rulesName[0]))
			{
				const std::string text = SystemRules::Print(values);
				const bool saved = ScriptLibrary::IsFolderName(g_rulesName) && ScriptLibrary::EnsureFolder() &&
					ScriptLibrary::WriteWholeFile(ScriptLibrary::Folder() + L"\\" + ScriptLibrary::ToWide(g_rulesName) + L"\\system.ini",
						ScriptFormat::Bytes(text.begin(), text.end()), false);
				g_rulesMessage = saved ? L("Saved.") : L("Could not save: this version may already have rules.");
			}
			if (!g_rulesMessage.empty())
				ImGui::TextWrapped("%s", g_rulesMessage.c_str());
		}

		std::string OnlineText(ScriptOnline::Status status)
		{
			switch (status)
			{
			case ScriptOnline::Status_NotReady: return L("This version is not ready, or part of it was refused.");
			case ScriptOnline::Status_NoOpponent: return L("Waiting for an opponent to sit down.");
			case ScriptOnline::Status_NotAllowed: return L("Only in player rooms and lobbies, never in ranked.");
			case ScriptOnline::Status_Spectators: return L("Someone is watching: this match uses the game's own scripts.");
			case ScriptOnline::Status_NoSupport: return L("Your opponent's mod does not have script versions.");
			case ScriptOnline::Status_Waiting: return L("Waiting for your opponent's answer.");
			case ScriptOnline::Status_Different: return L("Your opponent has another version: this match uses the game's own scripts.");
			case ScriptOnline::Status_Agreed: return L("Agreed: the next match uses this version.");
			default: return std::string();
			}
		}

		void DrawOnline(const std::vector<Version>& versions)
		{
			ScriptLibrary::Selection selection = ScriptLibrary::GetSelection();
			bool changed = LabUi::OptionSwitch("##online", &selection.onlineEnabled, L("Play it online").c_str(),
				L("When your opponent offers the same version.").c_str(),
				L("Only in player rooms and lobbies with nobody watching, and only when both of you have the exact same files. Otherwise the match uses the game's own scripts. Replays of these matches are not uploaded, and only play back correctly with the same version installed.").c_str());
			if (selection.onlineEnabled)
			{
				ImGui::PushItemWidth(LabUi::Em() * 180.0f);
				std::string picked;
				if (VersionCombo("##online_version", versions, nullptr, selection.online, L("None"), picked))
				{
					selection.online = picked;
					changed = true;
				}
				ImGui::PopItemWidth();
				if (!selection.online.empty())
					LabUi::Hint(OnlineText(ScriptOnline::GetStatus()).c_str());
				ShowErrors(selection.online);
			}
			if (changed)
				ScriptLibrary::SetSelection(selection);
		}
	}

	void DrawScriptVersionsCard()
	{
		Anchor(Game_Scripts);
		LabUi::BeginCard("##scripts");
		const bool supported = ScriptLibrary::Sizes().IsLoaded();
		LabUi::CardTitle(L("Character scripts").c_str(), supported ? nullptr : L("not available on this version of the game").c_str());
		LabUi::Hint(L("Rebalanced or edited characters. The game's own files are never changed.").c_str());
		if (supported)
		{
			if (LabUi::Button(L("Open the versions folder").c_str()) && ScriptLibrary::EnsureFolder())
				ShellExecuteW(nullptr, L"open", ScriptLibrary::Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			const std::vector<Version> versions = ScriptLibrary::Versions();
			if (versions.empty())
				LabUi::Hint(L("Put each version in a folder of its own, with its char_XX_scr.pac, scr_XX.bin, char_XX_col.pac or system.ini files.").c_str());
			else
			{
				DrawLoading(versions);
				std::vector<std::string> shown;
				for (const auto& item : ScriptLibrary::GetSelection().byCharacter)
					if (std::find(shown.begin(), shown.end(), item.second) == shown.end())
					{
						shown.push_back(item.second);
						ShowErrors(item.second);
					}
			}
			ImGui::Separator();
			DrawLive(versions);
			DrawEditor();
			DrawBoxEditor();
			DrawRules();
			if (!versions.empty())
			{
				ImGui::Separator();
				DrawOnline(versions);
			}
		}
		LabUi::EndCard();
	}
}
