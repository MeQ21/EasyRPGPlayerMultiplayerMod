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

#include "multiplayer/teleport_finder.h"

#include "bitmap.h"
#include "cache.h"
#include "color.h"
#include "drawable_mgr.h"
#include "font.h"
#include "game_event.h"
#include "game_clock.h"
#include "game_map.h"
#include "game_message.h"
#include "game_player.h"
#include "game_screen.h"
#include "game_system.h"
#include "input.h"
#include "main_data.h"
#include "map_data.h"
#include "multiplayer/nametags.h"
#include "multiplayer/settings.h"
#include "multiplayer/typingbubble.h"
#include "player.h"
#include "rand.h"
#include "scene.h"
#include "scene_map.h"
#include "text.h"
#include "utils.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr size_t kPathBufferSize = 500 * 500;
constexpr int kPathBitmapMargin = 128;
constexpr uint32_t kUnreachablePathDistance = std::numeric_limits<uint32_t>::max();
constexpr uint32_t kQueuedTileFlag = 0x80000000u;
constexpr uint32_t kProcessedUnreachablePathDistance = kQueuedTileFlag;
constexpr uint32_t kQueueEnd = 0x3fffffffu;
constexpr uint32_t kQueueIndexMask = 0x3fffffffu;

struct PathBuffer {
	std::array<uint32_t, kPathBufferSize> values;

	PathBuffer() {
		values.fill(kUnreachablePathDistance);
	}
};

PathBuffer path_buffer;

struct PathDebugOverlay {
	int map_id = 0;
	int player_x = std::numeric_limits<int>::min();
	int player_y = std::numeric_limits<int>::min();
	int camera_tile_x = std::numeric_limits<int>::min();
	int camera_tile_y = std::numeric_limits<int>::min();
	int anchor_display_x = 0;
	int anchor_display_y = 0;
	BitmapRef bitmap;
	std::unique_ptr<Sprite> sprite;
};

template <typename Callback>
void ForEachNeighbor(int x, int y, Callback&& callback) {
	constexpr int offsets_x[] = { 0, 1, 0, -1 };
	constexpr int offsets_y[] = { -1, 0, 1, 0 };
	for (size_t direction = 0; direction < 4; ++direction) {
		int neighbor_x = Game_Map::RoundX(x + offsets_x[direction]);
		int neighbor_y = Game_Map::RoundY(y + offsets_y[direction]);
		if (!Game_Map::IsValid(neighbor_x, neighbor_y)) {
			continue;
		}
		callback(neighbor_x, neighbor_y);
	}
}

template <typename Callback>
void ForEachNeighborWithDirection(int x, int y, Callback&& callback) {
	constexpr int offsets_x[] = { 0, 1, 0, -1 };
	constexpr int offsets_y[] = { -1, 0, 1, 0 };
	for (size_t direction = 0; direction < 4; ++direction) {
		const int neighbor_x = Game_Map::RoundX(x + offsets_x[direction]);
		const int neighbor_y = Game_Map::RoundY(y + offsets_y[direction]);
		if (!Game_Map::IsValid(neighbor_x, neighbor_y)) {
			continue;
		}
		callback(neighbor_x, neighbor_y, offsets_x[direction], offsets_y[direction]);
	}
}

bool IsPathStepAllowed(
	Game_Player& player,
	int from_x,
	int from_y,
	int to_x,
	int to_y,
	int dx,
	int dy,
	bool entering_solid_target) {
	if (Game_Map::CheckWay(player, from_x, from_y, to_x, to_y, false, {})) {
		return true;
	}
	if (!entering_solid_target) {
		return false;
	}

	int direction_bit = 0;
	if (dx > 0) {
		direction_bit |= Passable::Right;
	} else if (dx < 0) {
		direction_bit |= Passable::Left;
	}
	if (dy > 0) {
		direction_bit |= Passable::Down;
	} else if (dy < 0) {
		direction_bit |= Passable::Up;
	}
	return direction_bit != 0
		&& Game_Map::IsPassableTile(&player, direction_bit, from_x, from_y);
}

int DirectionFromOffset(int dx, int dy) {
	return dx > 0 ? Game_Character::Right
		: dx < 0 ? Game_Character::Left
		: dy > 0 ? Game_Character::Down
		: Game_Character::Up;
}

// Whether stepping (or facing) along dx/dy satisfies a teleport facing mask.
bool IsFacingAllowed(int facing_mask, int dx, int dy) {
	return (facing_mask & (1 << DirectionFromOffset(dx, dy))) != 0;
}

struct TeleportDirectionLabel {
	std::unique_ptr<Nametags::NametagSprite> sprite;
	std::string text;
	int width = 0;
	int height = 0;
	int target_map_id = 0;
	int event_x = 0;
	int event_y = 0;
};

struct TeleportGroup {
	int label_id = 0;
	int target_map_id = 0;
	int event_x = 0;
	int event_y = 0;
	int facing_mask = Multiplayer::kAnyFacingMask;
	double screen_x = 0.0;
	double screen_y = 0.0;
	int top_screen_y = 0;
};

struct TeleportPathState {
	int event_id = 0;
	int map_id = 0;
	int event_x = 0;
	int event_y = 0;
	int facing_mask = Multiplayer::kAnyFacingMask;
	bool auto_walk = false;
	bool show_line = true;
	bool auto_walk_ignore_initial_input = false;
	int blocked_direction = -1;
	int blocked_origin_x = std::numeric_limits<int>::min();
	int blocked_origin_y = std::numeric_limits<int>::min();
	int blocked_frames = 0;
	int random_walk_frames = 0;
	int random_previous_x = std::numeric_limits<int>::min();
	int random_previous_y = std::numeric_limits<int>::min();
	int player_x = std::numeric_limits<int>::min();
	int player_y = std::numeric_limits<int>::min();
	int bitmap_display_x = std::numeric_limits<int>::min();
	int bitmap_display_y = std::numeric_limits<int>::min();
	BitmapRef bitmap;
	std::unique_ptr<Sprite> sprite;
};

struct TeleportAutoExploreState {
	bool enabled = false;
	int previous_map_id = 0;
};

std::map<int, TeleportDirectionLabel> teleport_labels;
std::map<int, std::string> map_location_names;
TeleportPathState teleport_path;
TeleportAutoExploreState teleport_auto_explore;
PathDebugOverlay path_debug_overlay;
int label_map_id = 0;
std::string label_system_name;

std::string GetTeleportDestinationName(int map_id) {
	const auto location = map_location_names.find(map_id);
	if (location != map_location_names.end() && !location->second.empty()) {
		return location->second;
	}

	const std::string_view map_name = Game_Map::GetMapName(map_id);
	if (!map_name.empty()) {
		return std::string(map_name);
	}
	return std::to_string(map_id);
}

void SetLabelBitmap(TeleportDirectionLabel& label, const std::string& text, const std::string& system_name) {
	FontRef font = Font::Tiny();
	if (!font) {
		label.sprite->SetBitmap(nullptr);
		label.width = 0;
		label.height = 0;
		return;
	}

	const Rect text_size = Text::GetSize(*font, text);
	if (text_size.width <= 0 || text_size.height <= 0) {
		label.sprite->SetBitmap(nullptr);
		label.width = 0;
		label.height = 0;
		return;
	}

	BitmapRef system = Cache::System(system_name);
	if (!system) {
		system = Cache::SystemOrBlack();
	}

	BitmapRef bitmap = Bitmap::Create(text_size.width, text_size.height, Color(0, 0, 0, 0));
	if (!bitmap) {
		label.sprite->SetBitmap(nullptr);
		label.width = 0;
		label.height = 0;
		return;
	}

	Text::Draw(*bitmap, 0, 0, *font, *system, 0, text);
	label.sprite->SetBitmap(bitmap);
	label.sprite->SetOx(text_size.width / 2);
	label.sprite->SetOy(text_size.height);
	label.width = text_size.width;
	label.height = text_size.height;
	label.text = text;
}

bool IsOffscreen(int x, int y) {
	return x + 12 <= 0 || x - 12 >= Player::screen_width
		|| y <= 0 || y - 32 >= Player::screen_height;
}

int GetClosestWrappedCoordinate(int coordinate, int origin, int map_size, bool loops) {
	if (!loops || map_size <= 0) {
		return coordinate;
	}

	const int delta = coordinate - origin;
	return origin + Utils::PositiveModulo(delta + map_size / 2, map_size) - map_size / 2;
}

int GetTileDistance(int first, int second, int map_size, bool loops) {
	int distance = std::abs(first - second);
	if (loops && map_size > 0) {
		distance %= map_size;
		distance = std::min(distance, map_size - distance);
	}
	return distance;
}

bool AreAdjacent(const Multiplayer::ActiveTeleport& first, const Multiplayer::ActiveTeleport& second) {
	const int dx = GetTileDistance(first.event_x, second.event_x, Game_Map::GetTilesX(), Game_Map::LoopHorizontal());
	const int dy = GetTileDistance(first.event_y, second.event_y, Game_Map::GetTilesY(), Game_Map::LoopVertical());
	return dx <= 1 && dy <= 1;
}

std::vector<TeleportGroup> GroupAdjacentTeleports(
	const std::vector<Multiplayer::ActiveTeleport>& teleports,
	int player_x,
	int player_y) {
	std::vector<TeleportGroup> groups;
	std::vector<bool> visited(teleports.size(), false);
	const int map_width = Game_Map::GetTilesX() * TILE_SIZE;
	const int map_height = Game_Map::GetTilesY() * TILE_SIZE;

	for (size_t seed = 0; seed < teleports.size(); ++seed) {
		if (visited[seed]) {
			continue;
		}

		visited[seed] = true;
		std::vector<size_t> pending = { seed };
		TeleportGroup group;
		group.label_id = teleports[seed].event_id;
		group.target_map_id = teleports[seed].target_map_id;
		group.event_x = teleports[seed].event_x;
		group.event_y = teleports[seed].event_y;
		group.facing_mask = teleports[seed].facing_mask;
		int top_screen_y = std::numeric_limits<int>::max();
		double total_x = 0.0;
		double total_y = 0.0;

		for (size_t current = 0; current < pending.size(); ++current) {
			const Multiplayer::ActiveTeleport& teleport = teleports[pending[current]];
			if (teleport.event_id < group.label_id) {
				group.label_id = teleport.event_id;
				group.event_x = teleport.event_x;
				group.event_y = teleport.event_y;
				group.facing_mask = teleport.facing_mask;
			}

			const int screen_x = GetClosestWrappedCoordinate(
				teleport.event_screen_x, player_x, map_width, Game_Map::LoopHorizontal());
			const int screen_y = GetClosestWrappedCoordinate(
				teleport.event_screen_y, player_y, map_height, Game_Map::LoopVertical());
			total_x += screen_x;
			total_y += screen_y;
			top_screen_y = std::min(top_screen_y, screen_y);

			for (size_t candidate = 0; candidate < teleports.size(); ++candidate) {
				if (visited[candidate]
					|| teleports[candidate].target_map_id != group.target_map_id
					|| !AreAdjacent(teleport, teleports[candidate])) {
					continue;
				}
				visited[candidate] = true;
				pending.push_back(candidate);
			}
		}

		const double count = static_cast<double>(pending.size());
		group.screen_x = total_x / count;
		group.screen_y = total_y / count;
		group.top_screen_y = top_screen_y;
		groups.push_back(group);
	}

	return groups;
}

void PlaceLabel(TeleportDirectionLabel& label, const TeleportGroup& group) {
	const int screen_w = Player::screen_width;
	const int screen_h = Player::screen_height;
	const int event_x = static_cast<int>(std::lround(group.screen_x));
	const int event_y = static_cast<int>(std::lround(group.screen_y));

	if (!IsOffscreen(event_x, event_y)) {
		label.sprite->SetX(std::clamp(event_x, label.width / 2 + 1, std::max(label.width / 2 + 1, screen_w - label.width / 2 - 1)));
		label.sprite->SetY(std::clamp(group.top_screen_y - 32 - 2, label.height + 1, std::max(label.height + 1, screen_h - 1)));
		return;
	}

	const double center_x = screen_w * 0.5;
	const double center_y = screen_h * 0.5;
	const double dx = group.screen_x - center_x;
	const double dy = group.screen_y - 32 - center_y;
	if (dx == 0.0 && dy == 0.0) {
		return;
	}

	constexpr double margin = 6.0;
	const double half_w = std::max(1.0, center_x - margin);
	const double half_h = std::max(1.0, center_y - margin);
	const double tx = dx != 0.0 ? half_w / std::abs(dx) : std::numeric_limits<double>::infinity();
	const double ty = dy != 0.0 ? half_h / std::abs(dy) : std::numeric_limits<double>::infinity();
	const double t = std::min(tx, ty);
	const int edge_x = static_cast<int>(std::lround(center_x + dx * t));
	const int edge_y = static_cast<int>(std::lround(center_y + dy * t));
	label.sprite->SetX(std::clamp(edge_x, label.width / 2 + 1, std::max(label.width / 2 + 1, screen_w - label.width / 2 - 1)));
	label.sprite->SetY(std::clamp(edge_y, label.height + 1, std::max(label.height + 1, screen_h - 1)));
}

} // namespace

namespace Multiplayer {

namespace {

struct TeleportSourceSearch {
	int x;
	int y;
	bool found = false;
};

void MatchTeleportSource(const ActiveTeleport& teleport, void* context) {
	auto& search = *static_cast<TeleportSourceSearch*>(context);
	if (Game_Map::RoundX(teleport.event_x) == search.x
		&& Game_Map::RoundY(teleport.event_y) == search.y) {
		search.found = true;
	}
}

bool IsSameMapTeleportSourceAt(int x, int y) {
	TeleportSourceSearch search{ x, y };
	GetActiveSameMapTeleports(&MatchTeleportSource, &search);
	return search.found;
}

bool IsCrossMapTeleportSourceAt(int x, int y) {
	TeleportSourceSearch search{ x, y };
	GetActiveTeleports(&MatchTeleportSource, &search);
	return search.found;
}

bool IsAnyTeleportSourceAt(int x, int y) {
	return IsSameMapTeleportSourceAt(x, y) || IsCrossMapTeleportSourceAt(x, y);
}

bool IsSpecialPathTile(int x, int y, int target_x, int target_y) {
	return (x == target_x && y == target_y) || IsSameMapTeleportSourceAt(x, y);
}

bool IsPathTilePassable(int x, int y, int target_x, int target_y) {
	if (IsSpecialPathTile(x, y, target_x, target_y)) {
		return true;
	}
	return !IsCrossMapTeleportSourceAt(x, y) && IsPassableByPlayer(x, y);
}

void EnqueuePathIndex(size_t index, size_t& queue_head, size_t& queue_tail) {
	path_buffer.values[index] = kQueuedTileFlag | kQueueEnd;
	if (queue_tail == kPathBufferSize) {
		queue_head = index;
	} else {
		path_buffer.values[queue_tail] = kQueuedTileFlag | static_cast<uint32_t>(index);
	}
	queue_tail = index;
}

struct TeleportPathContext {
	int x;
	int y;
	int map_width;
	size_t* queue_head = nullptr;
	size_t* queue_tail = nullptr;
	uint32_t* distance = nullptr;
};

void AddTeleportDistance(const ActiveTeleport& teleport, void* context) {
	auto& path = *static_cast<TeleportPathContext*>(context);
	const int source_x = Game_Map::RoundX(teleport.event_x);
	const int source_y = Game_Map::RoundY(teleport.event_y);
	if (path.x != source_x || path.y != source_y) {
		return;
	}

	const int target_x = Game_Map::RoundX(teleport.target_x);
	const int target_y = Game_Map::RoundY(teleport.target_y);
	if (!Game_Map::IsValid(target_x, target_y)) {
		return;
	}
	const size_t target_index = static_cast<size_t>(target_x + target_y * path.map_width);
	const uint32_t target_distance = path_buffer.values[target_index];
	if (target_distance < kQueuedTileFlag) {
		*path.distance = std::min(*path.distance, target_distance + 1);
	}
}

void AddTeleportSource(const ActiveTeleport& teleport, void* context) {
	auto& path = *static_cast<TeleportPathContext*>(context);
	if (Game_Map::RoundX(teleport.target_x) != path.x
		|| Game_Map::RoundY(teleport.target_y) != path.y) {
		return;
	}

	const int source_x = Game_Map::RoundX(teleport.event_x);
	const int source_y = Game_Map::RoundY(teleport.event_y);
	if (!Game_Map::IsValid(source_x, source_y)) {
		return;
	}

	const size_t source_index = static_cast<size_t>(source_x + source_y * path.map_width);
	if (path_buffer.values[source_index] == kUnreachablePathDistance) {
		EnqueuePathIndex(source_index, *path.queue_head, *path.queue_tail);
	}
}

} // namespace

bool IsPassableByPlayer(int x, int y) {
	if (!Main_Data::game_player) {
		return false;
	}

	x = Game_Map::RoundX(x);
	y = Game_Map::RoundY(y);
	if (!Game_Map::IsValid(x, y)) {
		return false;
	}

	for (const Game_Event& event : Game_Map::GetEvents()) {
		const lcf::rpg::EventPage* page = event.GetActivePage();
		if (!page || !event.IsActive() || event.GetThrough() || event.IsFlying()
			|| !event.IsInPosition(x, y)) {
			continue;
		}

		const auto move_type = page->move_type;
		if (move_type == lcf::rpg::EventPage::MoveType_random
			|| move_type == lcf::rpg::EventPage::MoveType_toward
			|| move_type == lcf::rpg::EventPage::MoveType_away) {
			continue;
		}

		if (event.GetLayer() == Main_Data::game_player->GetLayer()) {
			return false;
		}
	}

	bool passable = false;
	ForEachNeighbor(x, y, [&](int from_x, int from_y) {
		if (!passable && Game_Map::CheckWay(
			*Main_Data::game_player, from_x, from_y, x, y, false, {})) {
			passable = true;
		}
	});
	return passable;
}

void BuildPaths(int x, int y, int target_facing_mask) {
	path_buffer.values.fill(kUnreachablePathDistance);

	const int map_width = Game_Map::GetTilesX();
	const int map_height = Game_Map::GetTilesY();
	if (map_width <= 0 || map_height <= 0
		|| static_cast<size_t>(map_width) * static_cast<size_t>(map_height) > kPathBufferSize
		|| !Main_Data::game_player) {
		return;
	}

	x = Game_Map::RoundX(x);
	y = Game_Map::RoundY(y);
	if (!Game_Map::IsValid(x, y)) {
		return;
	}

	const auto get_index = [map_width](int tile_x, int tile_y) {
		return static_cast<size_t>(tile_x + tile_y * map_width);
	};
	const size_t start_index = get_index(x, y);
	size_t queue_head = start_index;
	size_t queue_tail = start_index;
	path_buffer.values[start_index] = kQueuedTileFlag | kQueueEnd;

	while (queue_head != kPathBufferSize) {
		const size_t current_index = queue_head;
		const uint32_t queue_link = path_buffer.values[current_index] & kQueueIndexMask;
		queue_head = queue_link == kQueueEnd ? kPathBufferSize : queue_link;
		if (queue_head == kPathBufferSize) {
			queue_tail = kPathBufferSize;
		}

		const int current_x = static_cast<int>(current_index % map_width);
		const int current_y = static_cast<int>(current_index / map_width);
		uint32_t distance = 0;
		if (current_index != start_index) {
			distance = kUnreachablePathDistance;
			ForEachNeighborWithDirection(current_x, current_y,
				[&](int neighbor_x, int neighbor_y, int offset_x, int offset_y) {
				const uint32_t neighbor_distance = path_buffer.values[get_index(neighbor_x, neighbor_y)];
				const bool entering_target = neighbor_x == x && neighbor_y == y;
				if (neighbor_distance < kQueuedTileFlag
					&& (!entering_target || IsFacingAllowed(target_facing_mask, offset_x, offset_y))
					&& IsPathStepAllowed(
						*Main_Data::game_player,
						current_x, current_y, neighbor_x, neighbor_y,
						offset_x, offset_y,
						(neighbor_x == x && neighbor_y == y)
							|| IsSpecialPathTile(neighbor_x, neighbor_y, x, y))) {
					distance = std::min(distance, neighbor_distance + 1);
				}
			});
			TeleportPathContext outgoing_teleport{ current_x, current_y, map_width, nullptr, nullptr, &distance };
			GetActiveSameMapTeleports(&AddTeleportDistance, &outgoing_teleport);
		}
		path_buffer.values[current_index] = distance == kUnreachablePathDistance
			? kProcessedUnreachablePathDistance
			: distance;

		ForEachNeighborWithDirection(current_x, current_y,
			[&](int neighbor_x, int neighbor_y, int offset_x, int offset_y) {
			const size_t neighbor_index = get_index(neighbor_x, neighbor_y);
			if (path_buffer.values[neighbor_index] != kUnreachablePathDistance
				|| (current_index == start_index
					&& !IsFacingAllowed(target_facing_mask, -offset_x, -offset_y))
				|| !IsPathTilePassable(neighbor_x, neighbor_y, x, y)
				|| !IsPathStepAllowed(
					*Main_Data::game_player,
					neighbor_x, neighbor_y, current_x, current_y,
					-offset_x, -offset_y,
					current_index == start_index
						|| IsSpecialPathTile(current_x, current_y, x, y))) {
				return;
			}

			EnqueuePathIndex(neighbor_index, queue_head, queue_tail);
		});

		TeleportPathContext incoming_teleport{ current_x, current_y, map_width, &queue_head, &queue_tail, nullptr };
		GetActiveSameMapTeleports(&AddTeleportSource, &incoming_teleport);
	}
}

uint32_t GetPathDistance(int tileX, int tileY) {
	const int map_width = Game_Map::GetTilesX();
	const int map_height = Game_Map::GetTilesY();
	if (map_width <= 0 || map_height <= 0
		|| static_cast<size_t>(map_width) * static_cast<size_t>(map_height) > kPathBufferSize) {
		return kUnreachablePathDistance;
	}

	tileX = Utils::PositiveModulo(tileX, map_width);
	tileY = Utils::PositiveModulo(tileY, map_height);
	const uint32_t distance = path_buffer.values[static_cast<size_t>(tileX + tileY * map_width)];
	return distance >= kQueuedTileFlag ? kUnreachablePathDistance : distance;
}

namespace {

void VisitActiveTeleports(bool same_map_only, ActiveTeleportCallback callback, void* context) {
	if (!callback) {
		return;
	}
	const int current_map_id = Game_Map::GetMapId();

	const auto& events = Game_Map::GetEvents();
	for (const Game_Event& event : events) {
		const lcf::rpg::EventPage* page = event.GetActivePage();
		if (!page) {
			continue;
		}

		// Open conditional branches as (indent, facing mask). Branches that
		// don't test the hero's facing allow every direction.
		std::vector<std::pair<int, int>> branches;
		for (const lcf::rpg::EventCommand& com : page->event_commands) {
			using Code = lcf::rpg::EventCommand::Code;
			const bool else_branch = com.code == static_cast<int32_t>(Code::ElseBranch);
			while (!branches.empty() && branches.back().first >= com.indent) {
				if (else_branch && branches.back().first == com.indent) {
					if (branches.back().second != kAnyFacingMask) {
						branches.back().second = kAnyFacingMask & ~branches.back().second;
					}
					break;
				}
				branches.pop_back();
			}
			if (com.code == static_cast<int32_t>(Code::ConditionalBranch)) {
				int mask = kAnyFacingMask;
				const auto& p = com.parameters;
				if (p.size() >= 3 && p[0] == 6 && p[1] == Game_Character::CharPlayer
					&& !(Player::IsPatchManiac() && p.size() >= 5 && (p[3] != 0 || p[4] == 1))
					&& p[2] >= Game_Character::Up && p[2] <= Game_Character::Left) {
					mask = 1 << p[2];
				}
				branches.emplace_back(com.indent, mask);
				continue;
			}
			if (com.code != static_cast<int32_t>(Code::Teleport)
				|| com.parameters.size() < 3) {
				continue;
			}

			ActiveTeleport teleport;
			teleport.event_id = event.GetId();
			teleport.event_x = event.GetX();
			teleport.event_y = event.GetY();
			teleport.event_screen_x = event.GetScreenX();
			teleport.event_screen_y = event.GetScreenY();
			teleport.target_map_id = com.parameters[0];
			teleport.target_x = com.parameters[1];
			teleport.target_y = com.parameters[2];
			for (const auto& branch : branches) {
				teleport.facing_mask &= branch.second;
			}
			if (teleport.facing_mask == 0) {
				teleport.facing_mask = kAnyFacingMask;
			}
			if ((teleport.target_map_id == current_map_id) == same_map_only) {
				callback(teleport, context);
			}
			break;
		}
	}
}

void AppendActiveTeleport(const ActiveTeleport& teleport, void* context) {
	static_cast<std::vector<ActiveTeleport>*>(context)->push_back(teleport);
}

} // namespace

std::vector<ActiveTeleport> GetActiveTeleports() {
	std::vector<ActiveTeleport> teleports;
	VisitActiveTeleports(false, &AppendActiveTeleport, &teleports);
	return teleports;
}

std::vector<ActiveTeleport> GetActiveSameMapTeleports() {
	std::vector<ActiveTeleport> teleports;
	VisitActiveTeleports(true, &AppendActiveTeleport, &teleports);
	return teleports;
}

void GetActiveSameMapTeleports(ActiveTeleportCallback callback, void* context) {
	VisitActiveTeleports(true, callback, context);
}

void GetActiveTeleports(ActiveTeleportCallback callback, void* context) {
	VisitActiveTeleports(false, callback, context);
}

namespace {

struct TeleportPathSuccessor {
	int x = 0;
	int y = 0;
	int map_width = 0;
	uint32_t distance = 0;
	bool found = false;
	int successor_x = 0;
	int successor_y = 0;
};

void FindTeleportPathSuccessor(const ActiveTeleport& teleport, void* context) {
	auto& search = *static_cast<TeleportPathSuccessor*>(context);
	if (search.found
		|| search.x != Game_Map::RoundX(teleport.event_x)
		|| search.y != Game_Map::RoundY(teleport.event_y)) {
		return;
	}

	const int target_x = Game_Map::RoundX(teleport.target_x);
	const int target_y = Game_Map::RoundY(teleport.target_y);
	if (!Game_Map::IsValid(target_x, target_y)) {
		return;
	}
	const uint32_t target_distance = path_buffer.values[
		static_cast<size_t>(target_x + target_y * search.map_width)];
	if (target_distance < kQueuedTileFlag && target_distance + 1 == search.distance) {
		search.found = true;
		search.successor_x = target_x;
		search.successor_y = target_y;
	}
}

bool FindWalkingPathSuccessor(
	Game_Player& player,
	int x,
	int y,
	uint32_t distance,
	int& successor_x,
	int& successor_y,
	int* successor_direction = nullptr) {
	bool found = false;
	const int target_x = Game_Map::RoundX(teleport_path.event_x);
	const int target_y = Game_Map::RoundY(teleport_path.event_y);
	ForEachNeighborWithDirection(x, y,
		[&](int neighbor_x, int neighbor_y, int offset_x, int offset_y) {
		const uint32_t neighbor_distance = GetPathDistance(neighbor_x, neighbor_y);
		if (found || neighbor_distance >= kQueuedTileFlag
			|| neighbor_distance + 1 != distance
			|| (neighbor_x == target_x && neighbor_y == target_y
				&& !IsFacingAllowed(teleport_path.facing_mask, offset_x, offset_y))
			|| !IsPathStepAllowed(player, x, y, neighbor_x, neighbor_y,
				offset_x, offset_y,
				IsSpecialPathTile(neighbor_x, neighbor_y, target_x, target_y))) {
			return;
		}
		successor_x = neighbor_x;
		successor_y = neighbor_y;
		if (successor_direction) {
			*successor_direction = DirectionFromOffset(offset_x, offset_y);
		}
		found = true;
	});
	return found;
}

void ResetAutoWalkRecovery() {
	teleport_path.blocked_direction = -1;
	teleport_path.blocked_origin_x = std::numeric_limits<int>::min();
	teleport_path.blocked_origin_y = std::numeric_limits<int>::min();
	teleport_path.blocked_frames = 0;
	teleport_path.random_walk_frames = 0;
	teleport_path.random_previous_x = std::numeric_limits<int>::min();
	teleport_path.random_previous_y = std::numeric_limits<int>::min();
}

int GetAutoWalkDurationFrames(int seconds) {
	return std::max(1, Game_Clock::GetTargetGameFps()) * seconds;
}

bool TryAutoWalkDirection(
	Game_Player& player,
	int x,
	int y,
	int direction,
	int next_x,
	int next_y) {
	if (player.Move(direction)) {
		ResetAutoWalkRecovery();
		return true;
	}

	const int target_x = Game_Map::RoundX(teleport_path.event_x);
	const int target_y = Game_Map::RoundY(teleport_path.event_y);
	// Bump first like real input: many doors are touch events that ignore
	// the decision key ("started by decision key" branch does nothing).
	if (IsSpecialPathTile(next_x, next_y, target_x, target_y)
		&& (player.TriggerTouchEventInFront() || player.TriggerActionEvent())) {
		ResetAutoWalkRecovery();
		if (next_x == target_x && next_y == target_y) {
			teleport_path.auto_walk = false;
		}
		return true;
	}

	if (teleport_path.blocked_direction != direction
		|| teleport_path.blocked_origin_x != x
		|| teleport_path.blocked_origin_y != y) {
		teleport_path.blocked_direction = direction;
		teleport_path.blocked_origin_x = x;
		teleport_path.blocked_origin_y = y;
		teleport_path.blocked_frames = 0;
	}
	++teleport_path.blocked_frames;
	if (teleport_path.blocked_frames >= GetAutoWalkDurationFrames(4)) {
		teleport_path.blocked_direction = -1;
		teleport_path.blocked_frames = 0;
		teleport_path.random_walk_frames = GetAutoWalkDurationFrames(3);
		teleport_path.random_previous_x = std::numeric_limits<int>::min();
		teleport_path.random_previous_y = std::numeric_limits<int>::min();
	}
	return false;
}

void TryRandomAutoWalkStep(Game_Player& player, int x, int y) {
	std::array<int, 4> directions = {
		Game_Character::Up, Game_Character::Right,
		Game_Character::Down, Game_Character::Left
	};
	std::shuffle(directions.begin(), directions.end(), Rand::GetRNG());
	for (const int direction : directions) {
		const int next_x = Game_Map::RoundX(x + Game_Character::GetDxFromDirection(direction));
		const int next_y = Game_Map::RoundY(y + Game_Character::GetDyFromDirection(direction));
		if (!Game_Map::IsValid(next_x, next_y)
			|| (next_x == x && next_y == y)
			|| (next_x == teleport_path.random_previous_x
				&& next_y == teleport_path.random_previous_y)
			|| IsAnyTeleportSourceAt(next_x, next_y)) {
			continue;
		}
		if (player.Move(direction)) {
			teleport_path.random_previous_x = x;
			teleport_path.random_previous_y = y;
			return;
		}
	}
}

void UpdateTeleportAutoWalk(Game_Player& player) {
	if (!teleport_path.auto_walk) {
		return;
	}
	const bool input_pressed = Input::IsAnyPressed();
	if (teleport_path.auto_walk_ignore_initial_input) {
		if (input_pressed) {
			return;
		}
		teleport_path.auto_walk_ignore_initial_input = false;
	} else if (input_pressed) {
		teleport_path.auto_walk = false;
		teleport_auto_explore.enabled = false;
		return;
	}
	if (player.IsPaused() || player.IsMoveRouteOverwritten()
		|| player.IsMenuCalling() || player.IsEncounterCalling()
		|| Game_Message::IsMessageActive() || Game_Map::GetInterpreter().IsRunning()
		|| Game_Map::IsAnyEventStarting()) {
		return;
	}

	const int x = Game_Map::RoundX(player.GetX());
	const int y = Game_Map::RoundY(player.GetY());
	if (teleport_path.random_walk_frames > 0) {
		if (player.IsStopping()) {
			TryRandomAutoWalkStep(player, x, y);
		}
		--teleport_path.random_walk_frames;
		if (teleport_path.random_walk_frames == 0) {
			teleport_path.random_previous_x = std::numeric_limits<int>::min();
			teleport_path.random_previous_y = std::numeric_limits<int>::min();
		}
		return;
	}
	if (!player.IsStopping()) {
		return;
	}

	if (teleport_path.blocked_direction >= 0) {
		if (teleport_path.blocked_origin_x == x && teleport_path.blocked_origin_y == y) {
			const int next_x = Game_Map::RoundX(x + Game_Character::GetDxFromDirection(
				teleport_path.blocked_direction));
			const int next_y = Game_Map::RoundY(y + Game_Character::GetDyFromDirection(
				teleport_path.blocked_direction));
			TryAutoWalkDirection(
				player, x, y, teleport_path.blocked_direction, next_x, next_y);
			return;
		}
		ResetAutoWalkRecovery();
	}

	const uint32_t distance = GetPathDistance(x, y);
	if (distance == kUnreachablePathDistance) {
		return;
	}
	if (distance == 0) {
		if (teleport_path.facing_mask & (1 << player.GetFacing())) {
			player.TriggerActionEvent();
			teleport_path.auto_walk = false;
			return;
		}
		// Standing on the target but facing the wrong way (e.g. a door that
		// only opens while facing up): turn and press, or step off so the
		// path can walk back in from the needed side.
		for (int direction = Game_Character::Up; direction <= Game_Character::Left; ++direction) {
			if ((teleport_path.facing_mask & (1 << direction)) == 0) {
				continue;
			}
			player.SetDirection(direction);
			player.UpdateFacing();
			if (player.TriggerActionEvent()) {
				teleport_path.auto_walk = false;
				return;
			}
		}
		for (int direction = Game_Character::Up; direction <= Game_Character::Left; ++direction) {
			if ((teleport_path.facing_mask & (1 << direction)) != 0
				&& player.Move(Game_Character::ReverseDir(direction))) {
				return;
			}
		}
		teleport_path.auto_walk = false;
		return;
	}

	int successor_x = 0;
	int successor_y = 0;
	int successor_direction = Game_Character::Up;
	if (FindWalkingPathSuccessor(
		player, x, y, distance, successor_x, successor_y, &successor_direction)) {
		TryAutoWalkDirection(
			player, x, y, successor_direction, successor_x, successor_y);
		return;
	}

	TeleportPathSuccessor teleport_successor{ x, y, Game_Map::GetTilesX(), distance };
	GetActiveSameMapTeleports(&FindTeleportPathSuccessor, &teleport_successor);
	if (teleport_successor.found && player.TriggerActionEvent()) {
		return;
	}
	teleport_path.auto_walk = false;
}

template <typename Callback>
bool VisitTeleportPathSegments(Game_Player& player, Callback&& callback) {
	const int map_width = Game_Map::GetTilesX();
	const int map_height = Game_Map::GetTilesY();
	if (map_width <= 0 || map_height <= 0) {
		return false;
	}

	int current_x = Game_Map::RoundX(player.GetX());
	int current_y = Game_Map::RoundY(player.GetY());
	bool connected_from_previous = false;
	for (size_t step = 0; step <= static_cast<size_t>(map_width) * map_height; ++step) {
		const uint32_t distance = GetPathDistance(current_x, current_y);
		if (distance == kUnreachablePathDistance || distance >= kQueuedTileFlag) {
			return false;
		}
		if (distance == 0) {
			return true;
		}

		int successor_x = 0;
		int successor_y = 0;
		const bool walking_successor = FindWalkingPathSuccessor(
			player, current_x, current_y, distance, successor_x, successor_y);
		if (!walking_successor) {
			TeleportPathSuccessor search{ current_x, current_y, map_width, distance };
			GetActiveSameMapTeleports(&FindTeleportPathSuccessor, &search);
			if (!search.found) {
				return false;
			}
			current_x = search.successor_x;
			current_y = search.successor_y;
			connected_from_previous = false;
			continue;
		}

		bool connected_to_successor = false;
		if (distance > 1) {
			int ignored_x = 0;
			int ignored_y = 0;
			connected_to_successor = FindWalkingPathSuccessor(
				player, successor_x, successor_y, distance - 1, ignored_x, ignored_y);
		}
		if (walking_successor) {
			callback(current_x, current_y, successor_x, successor_y,
				connected_from_previous, connected_to_successor);
		}

		current_x = successor_x;
		current_y = successor_y;
		connected_from_previous = true;
	}
	return false;
}

bool BuildTeleportPathDistances() {
	Game_Player* player = Main_Data::game_player.get();
	if (!player || Game_Map::GetMapId() != teleport_path.map_id) {
		return false;
	}

	const int map_width = Game_Map::GetTilesX();
	const int map_height = Game_Map::GetTilesY();
	if (map_width <= 0 || map_height <= 0
		|| static_cast<size_t>(map_width) * static_cast<size_t>(map_height) > kPathBufferSize) {
		return false;
	}

	const int target_x = Game_Map::RoundX(teleport_path.event_x);
	const int target_y = Game_Map::RoundY(teleport_path.event_y);
	const int player_x = Game_Map::RoundX(player->GetX());
	const int player_y = Game_Map::RoundY(player->GetY());
	BuildPaths(target_x, target_y, teleport_path.facing_mask);
	if (teleport_path.facing_mask != kAnyFacingMask
		&& GetPathDistance(player_x, player_y) == kUnreachablePathDistance) {
		// The required side is unreachable; walk there anyway.
		teleport_path.facing_mask = kAnyFacingMask;
		BuildPaths(target_x, target_y);
	}
	teleport_path.player_x = player_x;
	teleport_path.player_y = player_y;
	teleport_path.event_x = target_x;
	teleport_path.event_y = target_y;
	return true;
}

void PlotPathPixel(Bitmap& bitmap, int x, int y, const Color& color) {
	if (x >= 0 && x < bitmap.GetWidth() && y >= 0 && y < bitmap.GetHeight()) {
		bitmap.FillRect(Rect(x, y, 1, 1), color);
	}
}

void DrawPathOutlineSegment(
	Bitmap& bitmap,
	int x0,
	int y0,
	int x1,
	int y1,
	bool start_continues,
	bool end_continues) {
	const auto for_each_line_pixel = [&](auto&& callback) {
		int x = x0;
		int y = y0;
		const int dx = std::abs(x1 - x0);
		const int sx = x < x1 ? 1 : -1;
		const int dy = -std::abs(y1 - y0);
		const int sy = y < y1 ? 1 : -1;
		int error = dx + dy;
		while (true) {
			callback(x, y);
			if (x == x1 && y == y1) {
				break;
			}
			const int doubled_error = 2 * error;
			if (doubled_error >= dy) {
				error += dy;
				x += sx;
			}
			if (doubled_error <= dx) {
				error += dx;
				y += sy;
			}
		}
	};

	const int sx = x0 < x1 ? 1 : -1;
	const int sy = y0 < y1 ? 1 : -1;
	const bool horizontal = x0 != x1;
	for_each_line_pixel([&](int x, int y) {
		if (x < -2 || x >= bitmap.GetWidth() + 2
			|| y < -2 || y >= bitmap.GetHeight() + 2) {
			return;
		}
		for (int offset_y = -1; offset_y <= 1; ++offset_y) {
			for (int offset_x = -1; offset_x <= 1; ++offset_x) {
				if (horizontal) {
					if ((x == x0 && start_continues && offset_x == -sx)
						|| (x == x1 && end_continues && offset_x == sx)) {
						continue;
					}
				} else if ((y == y0 && start_continues && offset_y == -sy)
					|| (y == y1 && end_continues && offset_y == sy)) {
					continue;
				}
				PlotPathPixel(bitmap, x + offset_x, y + offset_y, Color(0, 0, 0, 255));
			}
		}
	});
}

void DrawPathCenterline(Bitmap& bitmap, int x0, int y0, int x1, int y1) {
	int x = x0;
	int y = y0;
	const int dx = std::abs(x1 - x0);
	const int sx = x < x1 ? 1 : -1;
	const int dy = -std::abs(y1 - y0);
	const int sy = y < y1 ? 1 : -1;
	int error = dx + dy;

	while (true) {
		PlotPathPixel(bitmap, x, y, Color(255, 255, 255, 255));
		if (x == x1 && y == y1) {
			break;
		}
		const int doubled_error = 2 * error;
		if (doubled_error >= dy) {
			error += dy;
			x += sx;
		}
		if (doubled_error <= dx) {
			error += dx;
			y += sy;
		}
	}
}

int GetPathScreenX(int tile_x, int player_screen_x) {
	const int map_width = Game_Map::GetTilesX() * TILE_SIZE;
	const int screen_x = tile_x * TILE_SIZE - Game_Map::GetDisplayX() / TILE_SIZE + TILE_SIZE / 2;
	return GetClosestWrappedCoordinate(screen_x, player_screen_x, map_width, Game_Map::LoopHorizontal());
}

int GetPathScreenY(int tile_y, int player_screen_y) {
	const int map_height = Game_Map::GetTilesY() * TILE_SIZE;
	const int screen_y = tile_y * TILE_SIZE - Game_Map::GetDisplayY() / TILE_SIZE + TILE_SIZE / 2;
	return GetClosestWrappedCoordinate(screen_y, player_screen_y, map_height, Game_Map::LoopVertical());
}

bool EnsureTeleportPathDrawable() {
	if (Player::screen_width <= 0 || Player::screen_height <= 0) {
		return false;
	}
	if (!teleport_path.bitmap
		|| teleport_path.bitmap->GetWidth() != Player::screen_width + 2 * kPathBitmapMargin
		|| teleport_path.bitmap->GetHeight() != Player::screen_height + 2 * kPathBitmapMargin) {
		teleport_path.bitmap = Bitmap::Create(
			Player::screen_width + 2 * kPathBitmapMargin,
			Player::screen_height + 2 * kPathBitmapMargin,
			Color(0, 0, 0, 0));
		if (!teleport_path.bitmap) {
			return false;
		}
	}
	if (!teleport_path.sprite) {
		teleport_path.sprite = std::make_unique<Sprite>();
		teleport_path.sprite->SetZ(Priority_Player - 1);
		teleport_path.sprite->SetBitmap(teleport_path.bitmap);
	}
	teleport_path.sprite->SetVisible(true);
	return true;
}

bool RenderTeleportPath() {
	if (!EnsureTeleportPathDrawable()) {
		return false;
	}
	teleport_path.bitmap->Clear();

	Game_Player* player = Main_Data::game_player.get();
	const int player_screen_x = player->GetScreenX();
	const int player_screen_y = player->GetScreenY(false);
	const auto for_each_segment = [&](auto&& draw_segment) {
		// On looping maps every tile exists on several copies of the map. The path
		// is drawn as one connected line: each step starts where the previous one
		// ended and goes to the copy of the next tile next to it. Placing both ends
		// of a step separately near the player put them on different copies once
		// the path was more than half a map away, drawing lines across the screen.
		bool have_previous = false;
		int previous_tile_x = 0;
		int previous_tile_y = 0;
		int previous_x = 0;
		int previous_y = 0;
		return VisitTeleportPathSegments(*player,
			[&](int from_x, int from_y, int to_x, int to_y,
				bool start_continues, bool end_continues) {
				int x0;
				int y0;
				if (have_previous && from_x == previous_tile_x && from_y == previous_tile_y) {
					x0 = previous_x;
					y0 = previous_y;
				} else {
					// Start of the path, or after a teleport within the map
					x0 = GetPathScreenX(from_x, player_screen_x);
					y0 = GetPathScreenY(from_y, player_screen_y);
				}
				const int x1 = GetPathScreenX(to_x, x0);
				const int y1 = GetPathScreenY(to_y, y0);
				have_previous = true;
				previous_tile_x = to_x;
				previous_tile_y = to_y;
				previous_x = x1;
				previous_y = y1;
				draw_segment(x0 + kPathBitmapMargin, y0 + kPathBitmapMargin,
					x1 + kPathBitmapMargin, y1 + kPathBitmapMargin, start_continues, end_continues);
			});
	};
	if (!for_each_segment([&](int x0, int y0, int x1, int y1, bool start_continues, bool end_continues) {
		DrawPathOutlineSegment(
			*teleport_path.bitmap, x0, y0, x1, y1, start_continues, end_continues);
	}) || !for_each_segment([&](int x0, int y0, int x1, int y1, bool, bool) {
		DrawPathCenterline(*teleport_path.bitmap, x0, y0, x1, y1);
	})) {
		return false;
	}

	teleport_path.sprite->SetBitmap(teleport_path.bitmap);
	teleport_path.bitmap_display_x = Game_Map::GetDisplayX();
	teleport_path.bitmap_display_y = Game_Map::GetDisplayY();
	teleport_path.sprite->SetX(-kPathBitmapMargin);
	teleport_path.sprite->SetY(-kPathBitmapMargin);
	teleport_path.player_x = Game_Map::RoundX(player->GetX());
	teleport_path.player_y = Game_Map::RoundY(player->GetY());
	return true;
}

void ResetTeleportPath();

std::string SetTeleportPathTargetInternal(const TeleportGroup& target, bool auto_walk) {
	MapDrawableListScope scope;
	ResetTeleportPath();
	teleport_path.event_id = target.label_id;
	teleport_path.map_id = Game_Map::GetMapId();
	teleport_path.event_x = target.event_x;
	teleport_path.event_y = target.event_y;
	teleport_path.facing_mask = target.facing_mask;
	teleport_path.auto_walk = auto_walk;
	teleport_path.show_line = !auto_walk;
	teleport_path.auto_walk_ignore_initial_input = auto_walk && Input::IsAnyPressed();
	if (!BuildTeleportPathDistances()) {
		ResetTeleportPath();
		return "unavailable";
	}
	if (GetPathDistance(teleport_path.player_x, teleport_path.player_y) == kUnreachablePathDistance) {
		return "waiting";
	}
	if (!teleport_path.show_line) {
		return "ok";
	}
	if (!RenderTeleportPath()) {
		if (teleport_path.sprite) {
			teleport_path.sprite->SetVisible(false);
		}
		return "unavailable";
	}
	return "ok";
}

std::string SelectAutoExploreTarget(int previous_map_id) {
	if (!Scene::Find(Scene::SceneType::Map) || !Main_Data::game_player) {
		return "unavailable";
	}

	std::vector<ActiveTeleport> teleports = GetActiveTeleports();
	std::vector<TeleportGroup> groups = GroupAdjacentTeleports(
		teleports, Main_Data::game_player->GetScreenX(), Main_Data::game_player->GetScreenY());
	if (groups.empty()) {
		return "no_targets";
	}

	std::shuffle(groups.begin(), groups.end(), Rand::GetRNG());
	const int player_x = Game_Map::RoundX(Main_Data::game_player->GetX());
	const int player_y = Game_Map::RoundY(Main_Data::game_player->GetY());
	const TeleportGroup* previous_location = nullptr;
	const TeleportGroup* next_location = nullptr;
	for (const TeleportGroup& group : groups) {
		BuildPaths(group.event_x, group.event_y, group.facing_mask);
		if (GetPathDistance(player_x, player_y) == kUnreachablePathDistance) {
			BuildPaths(group.event_x, group.event_y);
			if (GetPathDistance(player_x, player_y) == kUnreachablePathDistance) {
				continue;
			}
		}
		if (group.target_map_id != previous_map_id) {
			next_location = &group;
			break;
		}
		if (!previous_location) {
			previous_location = &group;
		}
	}
	if (!next_location) {
		next_location = previous_location;
	}
	if (!next_location) {
		return "unreachable";
	}

	return SetTeleportPathTargetInternal(*next_location, true);
}

int GetPathCameraDelta(int current, int anchor, int map_size, bool loops) {
	int delta = current / TILE_SIZE - anchor / TILE_SIZE;
	if (loops && map_size > 0) {
		const int map_pixels = map_size * TILE_SIZE;
		delta = GetClosestWrappedCoordinate(delta, 0, map_pixels, true);
	}
	return delta;
}

void ResetTeleportPath() {
	teleport_path = TeleportPathState{};
}

void AppendJsonString(std::string& json, std::string_view value) {
	static constexpr char hex[] = "0123456789abcdef";
	json.push_back('"');
	for (const unsigned char character : value) {
		switch (character) {
		case '"': json += "\\\""; break;
		case '\\': json += "\\\\"; break;
		case '\b': json += "\\b"; break;
		case '\f': json += "\\f"; break;
		case '\n': json += "\\n"; break;
		case '\r': json += "\\r"; break;
		case '\t': json += "\\t"; break;
		default:
			if (character < 0x20) {
				json += "\\u00";
				json.push_back(hex[character >> 4]);
				json.push_back(hex[character & 0x0f]);
			} else {
				json.push_back(static_cast<char>(character));
			}
		}
	}
	json.push_back('"');
}

} // namespace

std::string GetTeleportPathTargets() {
	if (!Scene::Find(Scene::SceneType::Map) || !Main_Data::game_player) {
		return "[]";
	}

	const std::vector<ActiveTeleport> teleports = GetActiveTeleports();
	const std::vector<TeleportGroup> groups = GroupAdjacentTeleports(
		teleports, Main_Data::game_player->GetScreenX(), Main_Data::game_player->GetScreenY());
	std::string result = "[";
	bool first = true;
	for (const TeleportGroup& group : groups) {
		if (!first) {
			result += ",";
		}
		first = false;
		result += "{\"id\":";
		result += std::to_string(group.label_id);
		result += ",\"mapId\":";
		result += std::to_string(group.target_map_id);
		result += ",\"mapName\":";
		AppendJsonString(result, GetTeleportDestinationName(group.target_map_id));
		result += ",\"x\":";
		result += std::to_string(group.event_x);
		result += ",\"y\":";
		result += std::to_string(group.event_y);
		result += "}";
	}
	result += "]";
	return result;
}

std::string SetTeleportPathTarget(int event_id, bool auto_walk) {
	if (event_id <= 0) {
		return "not_found";
	}
	if (!Scene::Find(Scene::SceneType::Map) || !Main_Data::game_player) {
		return "unavailable";
	}

	const std::vector<ActiveTeleport> teleports = GetActiveTeleports();
	const std::vector<TeleportGroup> groups = GroupAdjacentTeleports(
		teleports, Main_Data::game_player->GetScreenX(), Main_Data::game_player->GetScreenY());
	const auto target = std::find_if(groups.begin(), groups.end(), [event_id](const TeleportGroup& group) {
		return group.label_id == event_id;
	});
	if (target == groups.end()) {
		return "not_found";
	}

	teleport_auto_explore.enabled = false;
	return SetTeleportPathTargetInternal(*target, auto_walk);
}

namespace {
struct TileTeleportSearch {
	int x;
	int y;
	const ActiveTeleport* found = nullptr;
	ActiveTeleport teleport;
};

void MatchTileTeleport(const ActiveTeleport& teleport, void* context) {
	auto& search = *static_cast<TileTeleportSearch*>(context);
	if (!search.found && Game_Map::RoundX(teleport.event_x) == search.x && Game_Map::RoundY(teleport.event_y) == search.y) {
		search.teleport = teleport;
		search.found = &search.teleport;
	}
}

struct PathSegmentVisit {
	TeleportPathSegmentCallback callback;
	void* context;
};
} // namespace

std::string SetTeleportPathTile(int x, int y, bool auto_walk) {
	if (!Scene::Find(Scene::SceneType::Map) || !Main_Data::game_player) {
		return "unavailable";
	}
	if (!Game_Map::IsValid(x, y)) {
		return "not_found";
	}
	// A tile has no event id (-1). A teleport standing on it is walked to like /path <id>,
	// so doors that need a facing are still entered from the right side.
	TeleportGroup target;
	target.label_id = -1;
	target.event_x = x;
	target.event_y = y;
	TileTeleportSearch search{ x, y };
	GetActiveTeleports(&MatchTileTeleport, &search);
	if (search.found) {
		target.target_map_id = search.found->target_map_id;
		target.facing_mask = search.found->facing_mask;
	} else if (!IsPassableByPlayer(x, y)) {
		// A plain tile must be one you can stand on. Things you walk up to (doors, people,
		// furniture with an event) are fine; a wall or the void around a room is not.
		bool has_event = false;
		for (const Game_Event& event : Game_Map::GetEvents()) {
			if (event.IsActive() && event.GetActivePage() && !event.GetThrough() && event.IsInPosition(x, y)) {
				has_event = true;
				break;
			}
		}
		if (!has_event) {
			return "blocked";
		}
	}
	teleport_auto_explore.enabled = false;
	return SetTeleportPathTargetInternal(target, auto_walk);
}

bool GetTeleportPathTile(int& x, int& y) {
	if (teleport_path.event_id == 0 || Game_Map::GetMapId() != teleport_path.map_id) {
		return false;
	}
	x = Game_Map::RoundX(teleport_path.event_x);
	y = Game_Map::RoundY(teleport_path.event_y);
	return true;
}

bool VisitTeleportPath(TeleportPathSegmentCallback callback, void* context) {
	Game_Player* player = Main_Data::game_player.get();
	if (!player || teleport_path.event_id == 0 || Game_Map::GetMapId() != teleport_path.map_id
			|| GetPathDistance(Game_Map::RoundX(player->GetX()), Game_Map::RoundY(player->GetY())) == kUnreachablePathDistance) {
		return false;
	}
	PathSegmentVisit visit{ callback, context };
	return VisitTeleportPathSegments(*player, [&visit](int from_x, int from_y, int to_x, int to_y, bool, bool) {
		visit.callback(from_x, from_y, to_x, to_y, visit.context);
	});
}

std::string StartTeleportAutoExplore() {
	ClearTeleportPath();
	teleport_auto_explore.enabled = true;
	const std::string result = SelectAutoExploreTarget(teleport_auto_explore.previous_map_id);
	if (result != "ok") {
		teleport_auto_explore.enabled = false;
	}
	return result;
}

void ClearTeleportPath() {
	teleport_auto_explore.enabled = false;
	if (Scene::Find(Scene::SceneType::Map)) {
		MapDrawableListScope scope;
		ResetTeleportPath();
	} else {
		ResetTeleportPath();
	}
}

void UpdateTeleportPath() {
	if (teleport_path.event_id == 0) {
		if (!teleport_auto_explore.enabled || !Scene::Find(Scene::SceneType::Map)
			|| !Main_Data::game_player) {
			return;
		}

		MapDrawableListScope scope;
		const std::string result = SelectAutoExploreTarget(teleport_auto_explore.previous_map_id);
		if (result != "ok") {
			teleport_auto_explore.enabled = false;
			ResetTeleportPath();
		}
		return;
	}
	if (teleport_auto_explore.enabled && !teleport_path.auto_walk
		&& Input::IsAnyPressed()) {
		teleport_auto_explore.enabled = false;
	}
	if (!Scene::Find(Scene::SceneType::Map) || !Main_Data::game_player) {
		if (teleport_auto_explore.enabled) {
			return;
		}
		ClearTeleportPath();
		return;
	}
	if (Game_Map::GetMapId() != teleport_path.map_id) {
		if (!teleport_auto_explore.enabled) {
			ClearTeleportPath();
			return;
		}

		MapDrawableListScope scope;
		teleport_auto_explore.previous_map_id = teleport_path.map_id;
		ResetTeleportPath();
		const std::string result = SelectAutoExploreTarget(teleport_auto_explore.previous_map_id);
		if (result != "ok") {
			teleport_auto_explore.enabled = false;
			ResetTeleportPath();
		}
		return;
	}

	if (!teleport_auto_explore.enabled && Settings::teleportDirections && teleport_path.event_id > 0) {
		const auto label = teleport_labels.find(teleport_path.event_id);
		if (label == teleport_labels.end() || !label->second.sprite
			|| !label->second.sprite->IsVisible() || label->second.width <= 0) {
			ClearTeleportPath();
			return;
		}
	}

	// A path to a tile (/path <x> <y>, or the map view) is done once you are there: standing on
	// it, or for something you walk up to (a person, furniture), right next to it facing it.
	if (teleport_path.event_id < 0 && !Main_Data::game_player->IsMoving()) {
		Game_Player& hero = *Main_Data::game_player;
		const int hero_x = Game_Map::RoundX(hero.GetX());
		const int hero_y = Game_Map::RoundY(hero.GetY());
		const int target_x = Game_Map::RoundX(teleport_path.event_x);
		const int target_y = Game_Map::RoundY(teleport_path.event_y);
		const bool on_target = hero_x == target_x && hero_y == target_y;
		const bool facing_target = Game_Map::RoundX(Game_Map::XwithDirection(hero_x, hero.GetDirection())) == target_x
			&& Game_Map::RoundY(Game_Map::YwithDirection(hero_y, hero.GetDirection())) == target_y
			&& !IsPassableByPlayer(target_x, target_y);
		if (on_target || facing_target) {
			ClearTeleportPath();
			return;
		}
	}

	MapDrawableListScope scope;
	Game_Player* player = Main_Data::game_player.get();
	UpdateTeleportAutoWalk(*player);
	const int player_x = Game_Map::RoundX(player->GetX());
	const int player_y = Game_Map::RoundY(player->GetY());
	const bool player_tile_changed = player_x != teleport_path.player_x
		|| player_y != teleport_path.player_y;
	if (GetPathDistance(player_x, player_y) == kUnreachablePathDistance) {
		if (teleport_path.sprite) {
			teleport_path.sprite->SetVisible(false);
		}
		teleport_path.player_x = player_x;
		teleport_path.player_y = player_y;
		return;
	}
	if (!teleport_path.show_line) {
		if (teleport_path.sprite) {
			teleport_path.sprite->SetVisible(false);
		}
		teleport_path.player_x = player_x;
		teleport_path.player_y = player_y;
		return;
	}

	const int display_x = Game_Map::GetDisplayX();
	const int display_y = Game_Map::GetDisplayY();
	const bool bitmap_size_changed = !teleport_path.bitmap
		|| teleport_path.bitmap->GetWidth() != Player::screen_width + 2 * kPathBitmapMargin
		|| teleport_path.bitmap->GetHeight() != Player::screen_height + 2 * kPathBitmapMargin;
	if (player_tile_changed || bitmap_size_changed) {
		if (!RenderTeleportPath()) {
			if (teleport_path.sprite) {
				teleport_path.sprite->SetVisible(false);
			}
			teleport_path.player_x = player_x;
			teleport_path.player_y = player_y;
		}
		return;
	}

	const int camera_dx = GetPathCameraDelta(
		display_x, teleport_path.bitmap_display_x,
		Game_Map::GetTilesX(), Game_Map::LoopHorizontal());
	const int camera_dy = GetPathCameraDelta(
		display_y, teleport_path.bitmap_display_y,
		Game_Map::GetTilesY(), Game_Map::LoopVertical());
	if (std::abs(camera_dx) >= kPathBitmapMargin
		|| std::abs(camera_dy) >= kPathBitmapMargin) {
		if (!RenderTeleportPath()) {
			if (teleport_path.sprite) {
				teleport_path.sprite->SetVisible(false);
			}
		}
		return;
	}

	const int sprite_x = -kPathBitmapMargin - camera_dx;
	const int sprite_y = -kPathBitmapMargin - camera_dy;
	if (teleport_path.sprite->GetX() != sprite_x) {
		teleport_path.sprite->SetX(sprite_x);
	}
	if (teleport_path.sprite->GetY() != sprite_y) {
		teleport_path.sprite->SetY(sprite_y);
	}
}

void UpdatePathDebugOverlay() {
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (!scene_map || !Main_Data::game_player || !Settings::pathDebugging) {
		if (path_debug_overlay.sprite || path_debug_overlay.bitmap) {
			if (scene_map) {
				MapDrawableListScope scope;
				path_debug_overlay = PathDebugOverlay{};
			} else {
				path_debug_overlay = PathDebugOverlay{};
			}
		}
		return;
	}

	MapDrawableListScope scope;
	Game_Player* player = Main_Data::game_player.get();
	const int player_x = Game_Map::RoundX(player->GetX());
	const int player_y = Game_Map::RoundY(player->GetY());

	if (Player::screen_width <= 0 || Player::screen_height <= 0) {
		return;
	}

	const int display_x = Game_Map::GetDisplayX();
	const int display_y = Game_Map::GetDisplayY();
	const int camera_tile_x = display_x / SCREEN_TILE_SIZE;
	const int camera_tile_y = display_y / SCREEN_TILE_SIZE;
	const bool bitmap_size_changed = !path_debug_overlay.bitmap
		|| path_debug_overlay.bitmap->GetWidth() != Player::screen_width + 32
		|| path_debug_overlay.bitmap->GetHeight() != Player::screen_height + 32;
	const bool needs_redraw = bitmap_size_changed
		|| !path_debug_overlay.sprite
		|| path_debug_overlay.map_id != Game_Map::GetMapId()
		|| path_debug_overlay.player_x != player_x
		|| path_debug_overlay.player_y != player_y
		|| path_debug_overlay.camera_tile_x != camera_tile_x
		|| path_debug_overlay.camera_tile_y != camera_tile_y;

	if (bitmap_size_changed) {
		path_debug_overlay.bitmap = Bitmap::Create(
			Player::screen_width + 32, Player::screen_height + 32, Color(0, 0, 0, 0));
		if (!path_debug_overlay.bitmap) {
			path_debug_overlay = PathDebugOverlay{};
			return;
		}
	}

	if (needs_redraw) {
		if (!path_debug_overlay.bitmap) {
			return;
		}
		path_debug_overlay.bitmap->Clear();
		FontRef font = Font::Tiny();
		if (!font) {
			path_debug_overlay = PathDebugOverlay{};
			return;
		}

		const int columns = Player::screen_width / TILE_SIZE + 2;
		const int rows = Player::screen_height / TILE_SIZE + 2;
		const int target_x = teleport_path.event_id != 0
			? Game_Map::RoundX(teleport_path.event_x)
			: -1;
		const int target_y = teleport_path.event_id != 0
			? Game_Map::RoundY(teleport_path.event_y)
			: -1;
		for (int row = -1; row < rows; ++row) {
			const int world_y = camera_tile_y + row;
			const int tile_y = Game_Map::RoundY(world_y);
			for (int column = -1; column < columns; ++column) {
				const int world_x = camera_tile_x + column;
				const int tile_x = Game_Map::RoundX(world_x);
				if (!Game_Map::IsValid(tile_x, tile_y)) {
					continue;
				}

				std::string text;
				if (!IsPathTilePassable(tile_x, tile_y, target_x, target_y)) {
					text = "X";
				} else {
					const uint32_t distance = GetPathDistance(tile_x, tile_y);
					if (distance == kUnreachablePathDistance || distance >= kQueuedTileFlag) {
						continue;
					}
					text = std::to_string(distance);
				}

				const Rect text_size = Text::GetSize(*font, text);
				if (text_size.width <= 0 || text_size.height <= 0) {
					continue;
				}
				const int screen_x = world_x * TILE_SIZE - display_x / TILE_SIZE + TILE_SIZE / 2;
				const int screen_y = world_y * TILE_SIZE - display_y / TILE_SIZE + TILE_SIZE / 2;
				const int text_x = screen_x + 16 - text_size.width / 2;
				const int text_y = screen_y + 16 - text_size.height / 2;
				for (int offset_y = -1; offset_y <= 1; ++offset_y) {
					for (int offset_x = -1; offset_x <= 1; ++offset_x) {
						if (offset_x != 0 || offset_y != 0) {
							Text::Draw(*path_debug_overlay.bitmap,
								text_x + offset_x, text_y + offset_y,
								*font, Color(0, 0, 0, 255), text);
						}
					}
				}
				Text::Draw(*path_debug_overlay.bitmap, text_x, text_y,
					*font, Color(255, 255, 255, 255), text);
			}
		}

		if (!path_debug_overlay.sprite) {
			path_debug_overlay.sprite = std::make_unique<Sprite>();
			path_debug_overlay.sprite->SetZ(Priority_Maximum - 1);
		}
		path_debug_overlay.sprite->SetBitmap(path_debug_overlay.bitmap);
		path_debug_overlay.sprite->SetVisible(true);
		path_debug_overlay.map_id = Game_Map::GetMapId();
		path_debug_overlay.player_x = player_x;
		path_debug_overlay.player_y = player_y;
		path_debug_overlay.camera_tile_x = camera_tile_x;
		path_debug_overlay.camera_tile_y = camera_tile_y;
		path_debug_overlay.anchor_display_x = display_x;
		path_debug_overlay.anchor_display_y = display_y;
	}

	const int camera_dx = GetPathCameraDelta(
		display_x, path_debug_overlay.anchor_display_x,
		Game_Map::GetTilesX(), Game_Map::LoopHorizontal());
	const int camera_dy = GetPathCameraDelta(
		display_y, path_debug_overlay.anchor_display_y,
		Game_Map::GetTilesY(), Game_Map::LoopVertical());
	const int sprite_x = -16 - camera_dx;
	const int sprite_y = -16 - camera_dy;
	if (path_debug_overlay.sprite->GetX() != sprite_x) {
		path_debug_overlay.sprite->SetX(sprite_x);
	}
	if (path_debug_overlay.sprite->GetY() != sprite_y) {
		path_debug_overlay.sprite->SetY(sprite_y);
	}
}

std::string GetMapLocationName(int map_id) {
	return GetTeleportDestinationName(map_id);
}

void SetMapLocationName(int map_id, const std::string& location_name) {
	if (map_id > 0 && !location_name.empty()) {
		map_location_names[map_id] = location_name;
	}
}

void UpdateTeleportDirections() {
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (!scene_map || !Main_Data::game_player) {
		return;
	}

	MapDrawableListScope scope;
	if (!Settings::teleportDirections) {
		teleport_labels.clear();
		label_map_id = Game_Map::GetMapId();
		return;
	}

	const int map_id = Game_Map::GetMapId();
	if (label_map_id != map_id) {
		teleport_labels.clear();
		label_map_id = map_id;
	}

	const std::string system_name(Main_Data::game_system->GetSystemName());
	const bool system_changed = system_name != label_system_name;
	label_system_name = system_name;

	const std::vector<ActiveTeleport> teleports = GetActiveTeleports();
	const std::vector<TeleportGroup> groups = GroupAdjacentTeleports(
		teleports, Main_Data::game_player->GetScreenX(), Main_Data::game_player->GetScreenY());
	std::set<int> active_label_ids;
	for (const TeleportGroup& group : groups) {
		const std::string text = GetTeleportDestinationName(group.target_map_id);
		auto [it, inserted] = teleport_labels.try_emplace(group.label_id);
		TeleportDirectionLabel& label = it->second;
		if (inserted) {
			label.sprite = std::make_unique<Nametags::NametagSprite>();
		}
		if (inserted || label.text != text || system_changed) {
			SetLabelBitmap(label, text, system_name);
		}
		active_label_ids.insert(group.label_id);
		label.sprite->SetVisible(true);
		label.sprite->SetZ(Priority_Maximum - 1);
		label.sprite->SetTone(Main_Data::game_screen->GetTone());
		label.target_map_id = group.target_map_id;
		label.event_x = group.event_x;
		label.event_y = group.event_y;
		PlaceLabel(label, group);
	}

	for (auto it = teleport_labels.begin(); it != teleport_labels.end();) {
		if (active_label_ids.find(it->first) == active_label_ids.end()) {
			it = teleport_labels.erase(it);
		} else {
			++it;
		}
	}
}

void ClearTeleportDirections() {
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	const int exited_map_id = teleport_path.map_id > 0
		? teleport_path.map_id
		: Game_Map::GetMapId();
	if (exited_map_id > 0) {
		teleport_auto_explore.previous_map_id = exited_map_id;
	}
	if (scene_map) {
		MapDrawableListScope scope;
		teleport_labels.clear();
		ResetTeleportPath();
		path_debug_overlay = PathDebugOverlay{};
	} else {
		teleport_labels.clear();
		ResetTeleportPath();
		path_debug_overlay = PathDebugOverlay{};
	}
	label_map_id = 0;
}

} // namespace Multiplayer
