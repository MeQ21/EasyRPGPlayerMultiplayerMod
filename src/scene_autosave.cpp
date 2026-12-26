/*
 * This file is part of EasyRPG Player.
 *
 * EasyRPG Player is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * EasyRPG Player is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with EasyRPG Player. If not, see <http://www.gnu.org/licenses/>.
 */

#include <algorithm>
#include <lcf/lsd/reader.h>
#include "autosave.h"
#include "filefinder.h"
#include "output.h"
#include "player.h"
#include "scene_autosave.h"

Scene_Autosave::Scene_Autosave() :
	Scene_File("Autosaves") {
	Scene::type = Scene::Load;
}

void Scene_Autosave::Start() {
	CreateHelpWindow();
	border_top = Scene_File::MakeBorderSprite(32);

	fs = FileFinder::Save();

	file_windows.clear();
	for (int i = 0; i < AutosaveManager::kNumSlots; ++i) {
		auto w = std::make_shared<Window_SaveFile>(Player::menu_offset_x, 40 + i * 64, MENU_WIDTH, 64);
		w->SetIndex(i);
		w->SetDisplayOverride("Autosave", 0);
		w->SetZ(Priority_Window);
		PopulateSaveWindow(*w, i);
		w->Refresh();
		file_windows.push_back(std::move(w));
	}

	border_bottom = Scene_File::MakeBorderSprite(Player::screen_height - 8);
	up_arrow = Scene_File::MakeArrowSprite(false);
	down_arrow = Scene_File::MakeArrowSprite(true);

	index = latest_slot;
	top_index = std::max(0, index - 2);

	RefreshWindows();
	for (auto& fw : file_windows) {
		fw->Update();
	}

	extra_commands_window = std::make_unique<Window_Command>(std::vector<std::string>{});
	extra_commands_window->SetZ(Priority_Window + 100);
	extra_commands_window->SetVisible(false);

	UpdateHelpText();
}

void Scene_Autosave::Refresh() {
	fs = FileFinder::Save();
	for (int i = 0; i < AutosaveManager::kNumSlots; ++i) {
		if (i < static_cast<int>(file_windows.size())) {
			Window_SaveFile* w = file_windows[i].get();
			PopulateSaveWindow(*w, i);
			w->Refresh();
		}
	}
	UpdateHelpText();
}

void Scene_Autosave::vUpdate() {
	Scene_File::vUpdate();
	UpdateHelpText();
}

void Scene_Autosave::PopulateSaveWindow(Window_SaveFile& win, int id) {
	if (id >= 0 && id < static_cast<int>(full_timestamps.size())) {
		full_timestamps[id].clear();
	}
	win.SetTimestampText({});

	if (!fs) {
		return;
	}

	const std::string file = fs.FindFile(Autosave::GetSlotFilename(id + 1));
	if (file.empty()) {
		return;
	}

	auto save_stream = fs.OpenInputStream(file);
	if (!save_stream) {
		Output::Debug("Autosave {} read error", file);
		win.SetCorrupted(true);
		return;
	}

	std::unique_ptr<lcf::rpg::Save> savegame = lcf::LSD_Reader::Load(save_stream, Player::encoding);
	if (!savegame) {
		Output::Debug("Autosave {} corrupted", file);
		win.SetCorrupted(true);
		return;
	}

	PopulatePartyFaces(win, id, *savegame);
	UpdateLatestTimestamp(id, *savegame);

	const std::string short_ts = Autosave::FormatTimestamp(savegame->title.timestamp, false);
	if (!short_ts.empty()) {
		win.SetTimestampText(short_ts);
	}
	if (id >= 0 && id < static_cast<int>(full_timestamps.size())) {
		full_timestamps[id] = Autosave::FormatTimestamp(savegame->title.timestamp, true);
	}
}

void Scene_Autosave::Action(int index) {
	if (!fs) {
		return;
	}

	const std::string save_name = fs.FindFile(Autosave::GetSlotFilename(index + 1));
	if (save_name.empty()) {
		return;
	}

	Player::LoadSavegame(save_name, 0);
}

bool Scene_Autosave::IsSlotValid(int index) {
	return index >= 0 && index < static_cast<int>(file_windows.size()) && file_windows[index]->IsValid();
}

void Scene_Autosave::UpdateHelpText() {
	if (!help_window || index == last_help_index) {
		return;
	}
	last_help_index = index;

	if (index >= 0 && index < static_cast<int>(full_timestamps.size()) && !full_timestamps[index].empty()) {
		help_window->SetText("Autosaves (" + full_timestamps[index] + ")");
	} else {
		help_window->SetText("Autosaves");
	}
}
