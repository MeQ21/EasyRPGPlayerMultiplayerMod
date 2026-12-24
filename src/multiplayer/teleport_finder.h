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

#ifndef EP_MULTIPLAYER_TELEPORT_FINDER_H
#define EP_MULTIPLAYER_TELEPORT_FINDER_H

#include <cstdint>
#include <string>
#include <vector>
#include <lcf/rpg/eventcommand.h>

namespace Multiplayer {

/**
 * A currently active map teleport found on the current map.
 *
 * Represents an event whose active page contains a map transfer
 * (Teleport) command, meaning the player can be teleported to a
 * different map by interacting with (or triggering) this event.
 */
struct ActiveTeleport {
	/** Event ID on the current map. */
	int event_id = 0;
	/** Event X position in tiles. */
	int event_x = 0;
	/** Event Y position in tiles. */
	int event_y = 0;
	/** Event X screen position in pixels. */
	int event_screen_x = 0;
	/** Event Y screen position in pixels. */
	int event_screen_y = 0;
	/** Map ID the player is teleported to. */
	int target_map_id = 0;
	/** Destination X position in tiles. */
	int target_x = 0;
	/** Destination Y position in tiles. */
	int target_y = 0;
	/**
	 * Bit mask of hero facing directions (1 << Game_Character::Up, ...) that
	 * reach the Teleport command. Doors often wrap the teleport in a
	 * "hero is facing up" conditional branch. 0xF means any direction.
	 */
	int facing_mask = 0xF;
};

/** Facing mask that allows every direction. */
constexpr int kAnyFacingMask = 0xF;

using ActiveTeleportCallback = void (*)(const ActiveTeleport&, void*);

/**
 * Gets a list of currently active teleports to a different map.
 *
 * Scans all events on the current map and returns those whose active
 * page contains a map transfer (Teleport) command.
 *
 * @return vector of ActiveTeleport items.
 */
std::vector<ActiveTeleport> GetActiveTeleports();

/**
 * Builds shortest distances from every reachable tile to the supplied target
 * tile, including same-map teleport shortcuts, using the fixed path buffer.
 * target_facing_mask restricts which directions the target tile may be
 * entered (or faced) from, so the hero arrives facing the way the event needs.
 */
void BuildPaths(int x, int y, int target_facing_mask = kAnyFacingMask);

/**
 * Returns the stored path distance for a tile, wrapping coordinates by map size.
 * Unreachable tiles return the maximum uint32_t value.
 */
uint32_t GetPathDistance(int tileX, int tileY);

/** Returns whether the player can enter a tile from at least one direction. */
bool IsPassableByPlayer(int x, int y);

/**
 * Gets active teleports whose destination is on the current map.
 *
 * @return vector of ActiveTeleport items.
 */
std::vector<ActiveTeleport> GetActiveSameMapTeleports();

/** Visits same-map teleports without allocating a result vector. */
void GetActiveSameMapTeleports(ActiveTeleportCallback callback, void* context);

/** Visits active teleports without allocating a result vector. */
void GetActiveTeleports(ActiveTeleportCallback callback, void* context);

/** Updates a location name received from the frontend's maps.json index. */
void SetMapLocationName(int map_id, const std::string& location_name);

/** Display name of a map: the frontend's location name, else the map tree name, else the id. */
std::string GetMapLocationName(int map_id);

/** Updates the visible location labels for this frame. */
void UpdateTeleportDirections();

/** Returns the active teleport path targets on the current map as JSON. */
std::string GetTeleportPathTargets();

/** Selects an active teleport event as the path target and optionally enables auto-walking. */
std::string SetTeleportPathTarget(int event_id, bool auto_walk);

/** Like SetTeleportPathTarget, to any tile of the current map (a teleport on it is entered properly). */
std::string SetTeleportPathTile(int x, int y, bool auto_walk);

/** Tile the current path leads to; false when there is no path on this map. */
bool GetTeleportPathTile(int& x, int& y);

using TeleportPathSegmentCallback = void (*)(int from_x, int from_y, int to_x, int to_y, void* context);

/** Calls back every walked step of the current path from the hero, in tiles; false if there is none. */
bool VisitTeleportPath(TeleportPathSegmentCallback callback, void* context);

/** Starts automatically walking to random reachable teleport destinations across maps. */
std::string StartTeleportAutoExplore();

/** Hides and clears the current teleport path. */
void ClearTeleportPath();

/** Refreshes the selected path when its map, target, or player position changes. */
void UpdateTeleportPath();

/** Updates the optional on-screen path distance and passability overlay. */
void UpdatePathDebugOverlay();

/** Removes labels owned by the current map scene. */
void ClearTeleportDirections();

} // namespace Multiplayer

#endif
