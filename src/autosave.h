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

#ifndef EP_AUTOSAVE_H
#define EP_AUTOSAVE_H

#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <string>

/**
 * Manages periodic autosaving with a per-minute live slot (Slot 1) and
 * three two-stage historical slots (Slots 2-4) with intervals of 3, 8, and 15 minutes.
 */
class AutosaveManager {
public:
	static constexpr int kNumSlots = 4;
	static constexpr std::chrono::milliseconds kAutosaveInterval{60000};
	static constexpr std::array<int, 3> kHistoricalIntervals{3, 8, 15};

	struct SerializedSave {
		std::string bytes;
		double timestamp = 0.0;
		bool valid = false;
	};

	using SerializeFn = std::function<bool(SerializedSave& out)>;
	using WriteSlotFn = std::function<bool(int slot_number, const SerializedSave& save)>;
	using FlushFn = std::function<void()>;

	AutosaveManager();
	AutosaveManager(SerializeFn serialize_fn, WriteSlotFn write_fn, FlushFn flush_fn = {});

	/**
	 * Advance the autosave timer by `elapsed` milliseconds.
	 * Triggers at most one serialization per 60-second interval.
	 */
	void Tick(std::chrono::milliseconds elapsed, bool gameplay_active);

	/**
	 * Discard all temporary staging saves and reset session timers.
	 */
	void ResetSession();

	/**
	 * Shutdown and discard all temporary staging saves.
	 */
	void Shutdown();

	int GetMinutesElapsed() const { return minutes_elapsed; }
	std::chrono::milliseconds GetAccumulatedTime() const { return accumulated_ms; }

	const std::optional<SerializedSave>& GetStagedSave(int slot_number) const;

private:
	struct HistoricalSlot {
		int slot_number = 0;
		int interval_minutes = 0;
		std::optional<SerializedSave> staged;
	};

	bool PerformMinuteAutosave(int minute);

	SerializeFn serialize_fn;
	WriteSlotFn write_fn;
	FlushFn flush_fn;

	std::chrono::milliseconds accumulated_ms{0};
	int minutes_elapsed = 0;
	std::array<HistoricalSlot, 3> historical_slots;
};

namespace Autosave {
	/** Initialize the global autosave manager. */
	void Init();

	/** Update autosave timer from Game_Clock during gameplay. */
	void Update();

	/** Reset session state (called on New Game, Load Savegame, Return to Title). */
	void ResetSession();

	/** Shutdown autosave and discard temporary staging saves. */
	void Shutdown();

	/** Returns true if autosaving is currently safe/active in gameplay. */
	bool IsGameplayActive();

	/** Returns the filename for autosave slot 1..4 (e.g. "Autosave01.lsd"). */
	std::string GetSlotFilename(int slot_number);

	/** Returns true if at least one permanent autosave file exists. */
	bool HasAutosave();

	/** Formats an LCF Delphi TDateTime timestamp for UI display. */
	std::string FormatTimestamp(double lcf_timestamp, bool include_year = false);
}

#endif
