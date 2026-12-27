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

#include "autosave.h"
#include "async_handler.h"
#include "filefinder.h"
#include "game_clock.h"
#include "game_map.h"
#include "main_data.h"
#include "output.h"
#include "player.h"
#include "scene.h"
#include "scene_save.h"
#include <lcf/lsd/reader.h>
#include <fmt/format.h>
#include <ctime>
#include <sstream>

namespace {
	std::optional<AutosaveManager> g_manager;
	Game_Clock::time_point g_last_tick_time;
	bool g_has_last_tick = false;
	bool g_initialized = false;

	bool DefaultSerialize(AutosaveManager::SerializedSave& out) {
		if (!Main_Data::game_system || !Main_Data::game_player || !Main_Data::game_party) {
			return false;
		}

		std::ostringstream oss(std::ios::binary);
		double timestamp = 0.0;
		if (!Scene_Save::Serialize(oss, 0, true, false, &timestamp) || !oss.good()) {
			Output::Warning("Autosave: failed to serialize game state");
			return false;
		}

		out.bytes = oss.str();
		if (out.bytes.empty()) {
			Output::Warning("Autosave: serialized save buffer is empty");
			return false;
		}
		out.timestamp = timestamp;
		out.valid = true;
		return true;
	}

	bool DefaultWriteSlot(int slot_number, const AutosaveManager::SerializedSave& save) {
		if (!save.valid || save.bytes.empty()) {
			return false;
		}

		auto save_fs = FileFinder::Save();
		if (!save_fs) {
			Output::Warning("Autosave: save filesystem unavailable");
			return false;
		}

		const std::string filename = Autosave::GetSlotFilename(slot_number);
		auto stream = save_fs.OpenOutputStream(filename);
		if (!stream) {
			Output::Warning("Autosave: failed to open {} for writing", filename);
			return false;
		}

		stream.write(save.bytes.data(), static_cast<std::streamsize>(save.bytes.size()));
		stream.flush();
		if (!stream.good()) {
			Output::Warning("Autosave: failed writing to {}", filename);
			return false;
		}

		return true;
	}

	void DefaultFlush() {
		AsyncHandler::SaveFilesystem();
	}
}

AutosaveManager::AutosaveManager()
	: AutosaveManager(DefaultSerialize, DefaultWriteSlot, DefaultFlush) {
}

AutosaveManager::AutosaveManager(SerializeFn serialize_fn, WriteSlotFn write_fn, FlushFn flush_fn)
	: serialize_fn(std::move(serialize_fn))
	, write_fn(std::move(write_fn))
	, flush_fn(std::move(flush_fn)) {
	for (size_t i = 0; i < historical_slots.size(); ++i) {
		historical_slots[i].slot_number = static_cast<int>(i) + 2;
		historical_slots[i].interval_minutes = kHistoricalIntervals[i];
	}
}

void AutosaveManager::Tick(std::chrono::milliseconds elapsed, bool gameplay_active) {
	if (!gameplay_active || elapsed.count() <= 0) {
		return;
	}

	accumulated_ms += elapsed;
	if (accumulated_ms < kAutosaveInterval) {
		return;
	}

	// Never serialize more than once per minute even after a large frame hitch.
	accumulated_ms -= kAutosaveInterval;
	if (accumulated_ms >= kAutosaveInterval) {
		accumulated_ms = std::chrono::milliseconds{0};
	}

	++minutes_elapsed;
	PerformMinuteAutosave(minutes_elapsed);
}

bool AutosaveManager::PerformMinuteAutosave(int minute) {
	if (!serialize_fn || !write_fn) {
		return false;
	}

	SerializedSave latest;
	if (!serialize_fn(latest) || !latest.valid || latest.bytes.empty()) {
		return false;
	}

	if (!write_fn(1, latest)) {
		return false;
	}

	for (auto& slot : historical_slots) {
		if (minute > 0 && (minute % slot.interval_minutes) == 0) {
			if (slot.staged.has_value() && slot.staged->valid) {
				if (!write_fn(slot.slot_number, *slot.staged)) {
					Output::Warning("Autosave: failed to promote staged save to slot {}", slot.slot_number);
				}
			}
			slot.staged = latest;
		}
	}

	if (flush_fn) {
		flush_fn();
	}

	return true;
}

void AutosaveManager::ResetSession() {
	accumulated_ms = std::chrono::milliseconds{0};
	minutes_elapsed = 0;
	for (auto& slot : historical_slots) {
		slot.staged.reset();
	}
}

void AutosaveManager::Shutdown() {
	ResetSession();
}

const std::optional<AutosaveManager::SerializedSave>& AutosaveManager::GetStagedSave(int slot_number) const {
	static const std::optional<SerializedSave> empty;
	for (const auto& slot : historical_slots) {
		if (slot.slot_number == slot_number) {
			return slot.staged;
		}
	}
	return empty;
}

namespace Autosave {

void Init() {
	if (!g_manager.has_value()) {
		g_manager.emplace();
	} else {
		g_manager->ResetSession();
	}
	g_has_last_tick = false;
	g_initialized = true;
}

bool IsGameplayActive() {
	if (!g_initialized || Player::exit_flag || Player::reset_flag) {
		return false;
	}
	if (!Scene::instance || Scene::IsAsyncPending()) {
		return false;
	}
	if (Scene::instance->type == Scene::Null ||
		Scene::instance->type == Scene::Title ||
		Scene::instance->type == Scene::Logo ||
		Scene::instance->type == Scene::GameBrowser ||
		Scene::instance->type == Scene::Gameover ||
		Scene::instance->type == Scene::Load ||
		Scene::instance->type == Scene::Save) {
		return false;
	}
	if (!Scene::Find(Scene::Map) || Game_Map::GetMapId() <= 0) {
		return false;
	}
	return true;
}

void Update() {
	if (!g_initialized || !g_manager.has_value()) {
		return;
	}

	if (!IsGameplayActive()) {
		g_has_last_tick = false;
		return;
	}

	const auto now = Game_Clock::now();
	if (!g_has_last_tick) {
		g_last_tick_time = now;
		g_has_last_tick = true;
		return;
	}

	const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_last_tick_time);
	g_last_tick_time = now;
	g_manager->Tick(dt, true);
}

void ResetSession() {
	if (g_manager.has_value()) {
		g_manager->ResetSession();
	}
	g_has_last_tick = false;
}

void Shutdown() {
	if (g_manager.has_value()) {
		g_manager->Shutdown();
		g_manager.reset();
	}
	g_has_last_tick = false;
	g_initialized = false;
}

std::string GetSlotFilename(int slot_number) {
	return fmt::format("Autosave{:02d}.lsd", slot_number);
}

bool HasAutosave() {
	auto save_fs = FileFinder::Save();
	if (!save_fs) {
		return false;
	}
	for (int slot = 1; slot <= AutosaveManager::kNumSlots; ++slot) {
		if (!save_fs.FindFile(GetSlotFilename(slot)).empty()) {
			return true;
		}
	}
	return false;
}

std::string FormatTimestamp(double lcf_timestamp, bool include_year) {
	if (lcf_timestamp <= 0.0) {
		return {};
	}

	std::time_t t = lcf::LSD_Reader::ToUnixTimestamp(lcf_timestamp);
	std::tm tm_buf{};
#ifdef _WIN32
	if (localtime_s(&tm_buf, &t) != 0) {
		return {};
	}
#else
	if (!localtime_r(&t, &tm_buf)) {
		return {};
	}
#endif

	char buf[32];
	const char* fmt_str = include_year ? "%Y-%m-%d %H:%M:%S" : "%m-%d %H:%M:%S";
	if (std::strftime(buf, sizeof(buf), fmt_str, &tm_buf) == 0) {
		return {};
	}
	return std::string(buf);
}

} // namespace Autosave
