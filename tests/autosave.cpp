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

#include "doctest.h"
#include "autosave.h"
#include <array>
#include <chrono>
#include <string>

TEST_SUITE_BEGIN("Autosave");

namespace {
struct MockStorage {
	int serialize_calls = 0;
	int flush_calls = 0;
	int current_minute = 0;
	bool fail_serialize = false;
	int fail_write_slot = 0;

	std::array<AutosaveManager::SerializedSave, 5> permanent; // 1..4

	AutosaveManager MakeManager() {
		return AutosaveManager(
			[this](AutosaveManager::SerializedSave& out) {
				++serialize_calls;
				if (fail_serialize) {
					return false;
				}
				out.bytes = "SAVE_MIN_" + std::to_string(current_minute);
				out.timestamp = 46000.0 + static_cast<double>(current_minute);
				out.valid = true;
				return true;
			},
			[this](int slot, const AutosaveManager::SerializedSave& save) {
				if (slot < 1 || slot > 4 || fail_write_slot == slot) {
					return false;
				}
				permanent[slot] = save;
				return true;
			},
			[this]() {
				++flush_calls;
			}
		);
	}
};
} // namespace

TEST_CASE("SingleSerializationPerMinuteAndSlot1Overwrite") {
	MockStorage storage;
	auto mgr = storage.MakeManager();

	// Inactive gameplay does not advance timer or serialize
	mgr.Tick(std::chrono::seconds(120), false);
	CHECK_EQ(storage.serialize_calls, 0);
	CHECK_EQ(mgr.GetMinutesElapsed(), 0);

	// 59 seconds: not yet
	mgr.Tick(std::chrono::seconds(59), true);
	CHECK_EQ(storage.serialize_calls, 0);

	// +1 second -> 60s -> minute 1
	storage.current_minute = 1;
	mgr.Tick(std::chrono::seconds(1), true);
	CHECK_EQ(storage.serialize_calls, 1);
	CHECK_EQ(storage.flush_calls, 1);
	CHECK_EQ(mgr.GetMinutesElapsed(), 1);
	CHECK(storage.permanent[1].valid);
	CHECK_EQ(storage.permanent[1].bytes, "SAVE_MIN_1");
	CHECK_EQ(storage.permanent[1].timestamp, 46001.0);

	// Large hitch (e.g. 5 minutes in one tick) still serializes at most once
	storage.current_minute = 2;
	mgr.Tick(std::chrono::minutes(5), true);
	CHECK_EQ(storage.serialize_calls, 2);
	CHECK_EQ(storage.permanent[1].bytes, "SAVE_MIN_2");
}

TEST_CASE("TwoStageHistoricalSlotsAndAgeInvariant") {
	MockStorage storage;
	auto mgr = storage.MakeManager();

	// Simulate 45 minutes of uninterrupted gameplay, 1 minute per tick
	for (int m = 1; m <= 45; ++m) {
		storage.current_minute = m;
		mgr.Tick(std::chrono::seconds(60), true);

		// Exactly 1 serialization per minute
		CHECK_EQ(storage.serialize_calls, m);
		// Slot 1 always has latest
		CHECK_EQ(storage.permanent[1].bytes, "SAVE_MIN_" + std::to_string(m));
		CHECK_EQ(storage.permanent[1].timestamp, 46000.0 + m);

		// Check historical slots [N, 2N] age invariant once t >= 2N
		const std::array<int, 3> intervals = {3, 8, 15};
		for (size_t i = 0; i < intervals.size(); ++i) {
			const int slot = static_cast<int>(i) + 2;
			const int N = intervals[i];
			if (m < N) {
				CHECK_FALSE(mgr.GetStagedSave(slot).has_value());
				CHECK_FALSE(storage.permanent[slot].valid);
			} else if (m < 2 * N) {
				CHECK(mgr.GetStagedSave(slot).has_value());
				CHECK_FALSE(storage.permanent[slot].valid);
			} else {
				CHECK(storage.permanent[slot].valid);
				int created_minute = static_cast<int>(storage.permanent[slot].timestamp - 46000.0);
				int age = m - created_minute;
				CHECK_GE(age, N);
				CHECK_LT(age, 2 * N);
				// Verify bytes match original creation minute, not promotion minute
				CHECK_EQ(storage.permanent[slot].bytes, "SAVE_MIN_" + std::to_string(created_minute));
			}
		}
	}

	// Specifically check slot 2 (N=3) at minute 6 and 9
	// At minute 45, slot 2 was promoted at 45 with staged from 42
	CHECK_EQ(storage.permanent[2].bytes, "SAVE_MIN_42");
	// Slot 3 (N=8): promoted at 40 with staged from 32
	CHECK_EQ(storage.permanent[3].bytes, "SAVE_MIN_32");
	// Slot 4 (N=15): promoted at 45 with staged from 30
	CHECK_EQ(storage.permanent[4].bytes, "SAVE_MIN_30");
}

TEST_CASE("StagingDiscardedOnShutdownAndReset") {
	MockStorage storage;
	auto mgr = storage.MakeManager();

	for (int m = 1; m <= 8; ++m) {
		storage.current_minute = m;
		mgr.Tick(std::chrono::seconds(60), true);
	}

	// At minute 8: slot 2 staged=6, slot 3 staged=8, slot 2 permanent=3
	CHECK(mgr.GetStagedSave(2).has_value());
	CHECK(mgr.GetStagedSave(3).has_value());
	CHECK(storage.permanent[2].valid);

	mgr.Shutdown();
	CHECK_FALSE(mgr.GetStagedSave(2).has_value());
	CHECK_FALSE(mgr.GetStagedSave(3).has_value());
	CHECK_FALSE(mgr.GetStagedSave(4).has_value());
	CHECK_EQ(mgr.GetMinutesElapsed(), 0);
	// Permanent saves survive
	CHECK(storage.permanent[1].valid);
	CHECK(storage.permanent[2].valid);
}

TEST_CASE("ErrorHandlingOnFailedSerializeOrWrite") {
	MockStorage storage;
	auto mgr = storage.MakeManager();

	// Minute 1 succeeds
	storage.current_minute = 1;
	mgr.Tick(std::chrono::seconds(60), true);
	CHECK_EQ(storage.permanent[1].bytes, "SAVE_MIN_1");

	// Minute 2 fails serialization -> Slot 1 must retain Minute 1
	storage.current_minute = 2;
	storage.fail_serialize = true;
	mgr.Tick(std::chrono::seconds(60), true);
	CHECK_EQ(storage.permanent[1].bytes, "SAVE_MIN_1");

	// Minute 3 fails Slot 1 write -> must not capture into staging
	storage.fail_serialize = false;
	storage.fail_write_slot = 1;
	storage.current_minute = 3;
	mgr.Tick(std::chrono::seconds(60), true);
	CHECK_EQ(storage.permanent[1].bytes, "SAVE_MIN_1");
	CHECK_FALSE(mgr.GetStagedSave(2).has_value());
}

TEST_SUITE_END();
