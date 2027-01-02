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

// Headers
#include "game_player.h"
#include <limits>
#include "async_handler.h"
#include "game_actor.h"
#include "game_map.h"
#include "game_message.h"
#include "game_party.h"
#include "game_system.h"
#include "game_screen.h"
#include "game_pictures.h"
#include "input.h"
#include "main_data.h"
#include "options.h"
#include "player.h"
#include "util_macro.h"
#include "game_switches.h"
#include "output.h"
#include "rand.h"
#include "utils.h"
#include <lcf/reader_util.h>
#include <lcf/scope_guard.h>
#include "scene_battle.h"
#include "scene_menu.h"
#include <lcf/rpg/savetarget.h>
#include <algorithm>
#include <cmath>
#include "scene_gameover.h"
#include "baseui.h"
#include "multiplayer/settings.h"
#include "multiplayer/teleport_finder.h"

//Multiplayer mod:
#include "multiplayer/connection.h"
#include "multiplayer/multiplayerstate.h"
#include "multiplayer/multiplayercharacter.h"
#include "multiplayer/packets/positionpacket.h"
#include "multiplayer/packets/facingpacket.h"

Game_Player::Game_Player(): Game_PlayerBase(Player)
{
	SetDirection(lcf::rpg::EventPage::Direction_down);
	SetMoveSpeed(4);
	SetAnimationType(lcf::rpg::EventPage::AnimType_non_continuous);
}

void Game_Player::SetSaveData(lcf::rpg::SavePartyLocation save)
{
	*data() = std::move(save);

	SanitizeData("Party");

	// RPG_RT will always reset the hero graphic on loading a save, even if
	// a move route changed the graphic.
	ResetGraphic();
}

lcf::rpg::SavePartyLocation Game_Player::GetSaveData() const {
	return *data();
}

Drawable::Z_t Game_Player::GetScreenZ(int x_offset, int y_offset) const {
	// Player is always "same layer as hero".
	// When the Player is on the same Y-coordinate as an event the Player is always rendered first.
	// This is different to events where, when Y is the same, the highest X-coordinate is rendered first.
	// To ensure this, fake a very high X-coordinate of 65535 (all bits set)
	// See base function for full explanation of the bitmask
	return Game_Character::GetScreenZ(x_offset, y_offset) | (0xFFFFu << 16u);
}

void Game_Player::ReserveTeleport(int map_id, int x, int y, int direction, TeleportTarget::Type tt) {
	teleport_target = TeleportTarget(map_id, x, y, direction, tt);

	FileRequestAsync* request = Game_Map::RequestMap(map_id);
	request->Start();
}

void Game_Player::ReserveTeleport(const lcf::rpg::SaveTarget& target) {
	const auto* target_map_info = &Game_Map::GetMapInfo(target.map_id);

	if (target_map_info->type == lcf::rpg::TreeMap::MapType_area) {
		// Area: Obtain the map the area belongs to
		target_map_info = &Game_Map::GetParentMapInfo(*target_map_info);
	}

	ReserveTeleport(target_map_info->ID, target.map_x, target.map_y, Down, TeleportTarget::eSkillTeleport);

	if (target.switch_on) {
		Main_Data::game_switches->Set(target.switch_id, true);
		Game_Map::SetNeedRefresh(true);
	}
}

void Game_Player::PerformTeleport() {
	assert(IsPendingTeleport());
	if (!IsPendingTeleport()) {
		return;
	}

	if (teleport_target.GetMapId() <= 0) {
		Output::Error("Invalid Teleport map id! mapid={} x={} y={} d={}", teleport_target.GetMapId(),
				teleport_target.GetX(), teleport_target.GetY(), teleport_target.GetDirection());
	}

	const auto map_changed = (GetMapId() != teleport_target.GetMapId());
	MoveTo(teleport_target.GetMapId(), teleport_target.GetX(), teleport_target.GetY());


	if (teleport_target.GetDirection() >= 0) {
		SetDirection(teleport_target.GetDirection());
		UpdateFacing();
	}

	if (map_changed && teleport_target.GetType() != TeleportTarget::eAsyncQuickTeleport) {
		Main_Data::game_screen->OnMapChange();
		Main_Data::game_pictures->OnMapChange();
		Game_Map::GetInterpreter().OnMapChange();
	}

	ResetTeleportTarget();
}

void Game_Player::MoveTo(int map_id, int x, int y) {
	const auto map_changed = (GetMapId() != map_id);

	Game_Character::MoveTo(map_id, x, y);
	SetTotalEncounterRate(0);
	SetMenuCalling(false);

	auto* vehicle = GetVehicle();
	if (vehicle) {
		// RPG_RT doesn't check the aboard flag for this one
		vehicle->MoveTo(map_id, x, y);
	}

	if (map_changed) {
		// FIXME: Assert map pre-loaded in cache.

		// pan_state does not reset when you change maps.
		data()->pan_speed = lcf::rpg::SavePartyLocation::kPanSpeedDefault;
		data()->pan_finish_x = GetDefaultPanX();
		data()->pan_finish_y = GetDefaultPanY();
		data()->pan_current_x = GetDefaultPanX();
		data()->pan_current_y = GetDefaultPanY();
		maniac_pan_current_x = static_cast<double>(GetDefaultPanX());
		maniac_pan_current_y = static_cast<double>(GetDefaultPanY());

		ResetAnimation();

		auto map = Game_Map::LoadMapFile(GetMapId());

		Game_Map::Setup(std::move(map));
		Game_Map::PlayBgm();

		// This Fixes an RPG_RT bug where the jumping flag doesn't get reset
		// if you change maps during a jump
		SetJumping(false);
	} else {
		Game_Map::SetPositionX(GetSpriteX() - GetPanX());
		Game_Map::SetPositionY(GetSpriteY() - GetPanY());
	}

	ResetGraphic();
}

bool Game_Player::MakeWay(int from_x, int from_y, int to_x, int to_y) {
	if (IsAboard()) {
		return GetVehicle()->MakeWay(from_x, from_y, to_x, to_y);
	}

	return Game_Character::MakeWay(from_x, from_y, to_x, to_y);
}

void Game_Player::MoveRouteSetSpriteGraphic(std::string sprite_name, int index) {
	auto* vh = GetVehicle();
	if (vh) {
		vh->MoveRouteSetSpriteGraphic(std::move(sprite_name), index);
	} else {
		Game_Character::MoveRouteSetSpriteGraphic(std::move(sprite_name), index);
	}
}

void Game_Player::UpdateScroll(int amount, bool was_jumping) {
	if (IsPanLocked()) {
		return;
	}

	const auto map_width = Game_Map::GetTilesX() * SCREEN_TILE_SIZE;
	const auto map_height = Game_Map::GetTilesY() * SCREEN_TILE_SIZE;

	// When using FakeResolution mode, if the map is too small to fit the screen
	// we need to calculate the black border offset, in case of a looping map for example
	int screen_offset_x = 0;
	if (Player::game_config.fake_resolution.Get()) {
		int map_width_in_pixels = Game_Map::GetTilesX() * TILE_SIZE;
		if (map_width_in_pixels < Player::screen_width) {
			screen_offset_x = ((Player::screen_width - map_width_in_pixels) / 2 / TILE_SIZE) * SCREEN_TILE_SIZE;
		}
	}
	int screen_offset_y = 0;
	if (Player::game_config.fake_resolution.Get()) {
		int map_height_in_pixels = Game_Map::GetTilesY() * TILE_SIZE;
		if (map_height_in_pixels < Player::screen_height) {
			screen_offset_y = ((Player::screen_height - map_height_in_pixels) / 2 / TILE_SIZE) * SCREEN_TILE_SIZE;
		}
	}

	auto dx = (GetX() * SCREEN_TILE_SIZE) - Game_Map::GetPositionX() - GetPanX() + screen_offset_x;
	auto dy = (GetY() * SCREEN_TILE_SIZE) - Game_Map::GetPositionY() - GetPanY() + screen_offset_y;

	dx = Utils::PositiveModulo(dx + map_width / 2, map_width) - map_width / 2;
	dy = Utils::PositiveModulo(dy + map_height / 2, map_height) - map_height / 2;

	// If sx or sy equals zero, no scrolling is needed in the corresponding direction
	const auto sx = Utils::Signum(dx);
	const auto sy = Utils::Signum(dy);

	if (was_jumping) {
		const auto jdx = sx * std::abs(GetX() - GetBeginJumpX());
		const auto jdy = sy * std::abs(GetY() - GetBeginJumpY());

		Game_Map::Scroll(amount * jdx, amount * jdy);

		if (!IsJumping()) {
			// RPG does this to fix rounding errors?
			const auto x = SCREEN_TILE_SIZE * Utils::RoundTo<int>(Game_Map::GetPositionX() / static_cast<double>(SCREEN_TILE_SIZE));
			const auto y = SCREEN_TILE_SIZE * Utils::RoundTo<int>(Game_Map::GetPositionY() / static_cast<double>(SCREEN_TILE_SIZE));

			// RPG_RT does adjust map position, but not panorama!
			Game_Map::SetPositionX(x, false);
			Game_Map::SetPositionY(y, false);
		}
		return;
	}

	int move_sx = 0;
	int move_sy = 0;
	const auto d = GetDirection();
	if (sy < 0 && (d == Up || d == UpRight || d == UpLeft)) {
		move_sy = sy;
	}
	if (sy > 0 && (d == Down || d == DownRight || d == DownLeft)) {
		move_sy = sy;
	}
	if (sx > 0 && (d == Right || d == UpRight || d == DownRight)) {
		move_sx = sx;
	}
	if (sx < 0 && (d == Left || d == UpLeft || d == DownLeft)) {
		move_sx = sx;
	}

	Game_Map::Scroll(move_sx * amount, move_sy * amount);
}

bool Game_Player::UpdateAirship() {
	auto* vehicle = GetVehicle();

	// RPG_RT doesn't check vehicle, but we have to as we don't have another way to fetch it.
	// Also in vanilla RPG_RT it's impossible for the hero to fly without the airship.
	if (vehicle && vehicle->IsFlying()) {
		if (vehicle->AnimateAscentDescent()) {
			if (!vehicle->IsFlying()) {
				// If we landed, them disembark
				Main_Data::game_player->SetFlying(vehicle->IsFlying());
				data()->aboard = false;
				SetFacing(Down);
				data()->vehicle = 0;
				SetMoveSpeed(data()->preboard_move_speed);

				Main_Data::game_system->BgmPlay(Main_Data::game_system->GetBeforeVehicleMusic());
			}

			return true;
		}
	}
	return false;
}

void Game_Player::UpdateNextMovementAction() {
	if (UpdateAirship()) {
		return;
	}

	UpdateMoveRoute(data()->move_route_index, data()->move_route, true);

	if (Game_Map::GetInterpreter().IsRunning()) {
		SetMenuCalling(false);
		return;
	}

	if(IsPaused() || IsMoveRouteOverwritten() || Game_Message::IsMessageActive()) {
		return;
	}

	if (IsEncounterCalling()) {
		SetMenuCalling(false);
		SetEncounterCalling(false);

		BattleArgs args;
		if (Game_Map::PrepareEncounter(args)) {
			Scene::instance->SetRequestedScene(Scene_Battle::Create(std::move(args)));
			return;
		}
	}

	if (IsMenuCalling()) {
		SetMenuCalling(false);

		ResetAnimation();
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Decision));
		Game_Map::GetInterpreter().RequestMainMenuScene();
		return;
	}

	CheckEventTriggerHere({ lcf::rpg::EventPage::Trigger_collision }, false);

	if (Game_Map::IsAnyEventStarting()) {
		return;
	}

	int move_dir = -1;
	switch (Input::dir4) {
		case 2:
			move_dir = Down;
			break;
		case 4:
			move_dir = Left;
			break;
		case 6:
			move_dir = Right;
			break;
		case 8:
			move_dir = Up;
			break;
	}
	// Click to walk: arrow keys always win, otherwise take the next planned step
	bool click_step = false;
	if (move_dir >= 0) {
		if (click_active) {
			ClearClickWalk();
		}
	} else if (click_active && !click_path.empty()) {
		move_dir = click_path.front();
		click_step = true;
	}

	if (move_dir >= 0) {
		const int old_x = GetX();
		const int old_y = GetY();
		SetThrough((Player::debug_flag && Input::IsPressed(Input::DEBUG_THROUGH)) || data()->move_route_through);
		Move(move_dir);
		ResetThrough();
		if (IsStopping()) {
			int front_x = Game_Map::XwithDirection(GetX(), GetDirection());
			int front_y = Game_Map::YwithDirection(GetY(), GetDirection());
			CheckEventTriggerThere({lcf::rpg::EventPage::Trigger_touched, lcf::rpg::EventPage::Trigger_collision}, front_x, front_y, false);
		}
		if (click_step) {
			OnClickStep(GetX() != old_x || GetY() != old_y);
		}
	} else if (click_active && IsStopping() && !Game_Map::IsAnyEventStarting()) {
		// Arrived (the route is used up)
		FinishClickWalk();
	}

	if (IsStopping()) {
		if (Input::IsTriggered(Input::DECISION)) {
			if (!GetOnOffVehicle()) {
				MultiplayerCharacter::RequestPushInFront(*this);
				CheckActionEvent();
			}
		}
		return;
	}

	Main_Data::game_party->IncSteps();
	if (Main_Data::game_party->ApplyStateDamage()) {
		Main_Data::game_screen->FlashMapStepDamage();
	}
	UpdateEncounterSteps();
}

void Game_Player::UpdateMovement(int amount) {
	const bool was_jumping = IsJumping();

	Game_Character::UpdateMovement(amount);

	UpdateScroll(amount, was_jumping);

	if (!IsMoveRouteOverwritten() && IsStopping()) {
		TriggerSet triggers = { lcf::rpg::EventPage::Trigger_touched, lcf::rpg::EventPage::Trigger_collision };
		CheckEventTriggerHere(triggers, false);
	}
}

void Game_Player::Update() {
	UpdateClickWalk();
	Game_Character::Update();

	if (IsStopping()) {
		if (data()->boarding) {
			// Boarding completed
			data()->aboard = true;
			data()->boarding = false;
			// Note: RPG_RT ignores the lock_facing flag here!
			SetFacing(Left);

			auto* vehicle = GetVehicle();
			SetMoveSpeed(vehicle->GetMoveSpeed());
		}
		if (data()->unboarding) {
			// Unboarding completed
			data()->unboarding = false;
		}
	}

	auto* vehicle = GetVehicle();

	if (IsAboard() && vehicle) {
		vehicle->SyncWithRider(this);
	}

	UpdatePan();

	// ESC-Menu calling
	if (Main_Data::game_system->GetAllowMenu()
			&& !Game_Message::IsMessageActive()
			&& !Game_Map::GetInterpreter().IsRunning())
	{
		if (Input::IsTriggered(Input::CANCEL)) {
			SetMenuCalling(true);
		}
	}
}

bool Game_Player::CheckActionEvent() {
	if (IsFlying()) {
		return false;
	}

	bool result = false;
	int front_x = Game_Map::XwithDirection(GetX(), GetDirection());
	int front_y = Game_Map::YwithDirection(GetY(), GetDirection());

	result |= CheckEventTriggerThere({lcf::rpg::EventPage::Trigger_touched, lcf::rpg::EventPage::Trigger_collision}, front_x, front_y, true);
	result |= CheckEventTriggerHere({lcf::rpg::EventPage::Trigger_action}, true);

	// Counter tile loop stops only if you talk to an action event.
	bool got_action = CheckEventTriggerThere({lcf::rpg::EventPage::Trigger_action}, front_x, front_y, true);
	// RPG_RT allows maximum of 3 counter tiles
	for (int i = 0; !got_action && i < 3; ++i) {
		if (!Game_Map::IsCounter(front_x, front_y)) {
			break;
		}

		front_x = Game_Map::XwithDirection(front_x, GetDirection());
		front_y = Game_Map::YwithDirection(front_y, GetDirection());

		got_action |= CheckEventTriggerThere({lcf::rpg::EventPage::Trigger_action}, front_x, front_y, true);
	}
	return result || got_action;
}

bool Game_Player::CanBeMultiplayerPushed() const {
	return Scene::instance && Scene::instance->type == Scene::Map
		&& IsStopping() && !IsPaused() && !IsMoveRouteOverwritten()
		&& !Game_Message::IsMessageActive()
		&& !Game_Map::GetInterpreter().IsRunning() && !Game_Map::IsAnyEventStarting()
		&& !IsPendingTeleport() && !IsMenuCalling() && !IsEncounterCalling()
		&& !InVehicle() && !IsBoardingOrUnboarding() && !IsFlying();
}

bool Game_Player::TriggerActionEvent() {
	return CheckActionEvent();
}

namespace {
	constexpr int kClickDoubleFrames = 24;
	constexpr int kClickHoldFrames = 12;
	// Most tiles one tap may search (about one screen)
	constexpr size_t kClickSearchLimit = 300;
	// A route may be this many steps longer than the straight distance (or half of it, if more)
	constexpr int kClickDetourMin = 4;
	constexpr int kClickStraightSteps = 200;

	struct ClickFacingSearch {
		int x;
		int y;
		int mask = Multiplayer::kAnyFacingMask;
	};

	void MatchClickFacing(const Multiplayer::ActiveTeleport& teleport, void* context) {
		auto& search = *static_cast<ClickFacingSearch*>(context);
		if (Game_Map::RoundX(teleport.event_x) == search.x && Game_Map::RoundY(teleport.event_y) == search.y) {
			search.mask &= teleport.facing_mask;
		}
	}

	// Doors that only work while the hero faces a certain way: which sides the
	// target tile may be entered (or faced) from.
	int GetClickTargetFacingMask(int x, int y) {
		ClickFacingSearch search{ x, y };
		Multiplayer::GetActiveTeleports(&MatchClickFacing, &search);
		Multiplayer::GetActiveSameMapTeleports(&MatchClickFacing, &search);
		return search.mask != 0 ? search.mask : Multiplayer::kAnyFacingMask;
	}

	int WrappedDelta(int from, int to, int size, bool loops) {
		int delta = to - from;
		if (loops && size > 0) {
			delta = Utils::PositiveModulo(delta + size / 2, size) - size / 2;
		}
		return delta;
	}
}

void Game_Player::ClearClickWalk() {
	click_path.clear();
	click_active = false;
	click_interact = false;
	click_following = false;
	click_replanned = false;
	click_straight = false;
	click_face_dir = -1;
}

bool Game_Player::PlanClickPath(int target_x, int target_y) {
	click_path.clear();
	click_face_dir = -1;
	click_straight = false;

	const int w = Game_Map::GetTilesX();
	const int h = Game_Map::GetTilesY();
	if (w <= 0 || h <= 0 || !Game_Map::IsValid(target_x, target_y)) {
		return false;
	}
	const int start = GetY() * w + GetX();

	// Map-sized work arrays, kept between clicks: only the tiles a search touched are
	// reset afterwards, so a click costs what it searched, not the size of the map.
	// came: -1 = not reached (else the step into the tile), dist: -1 = unknown.
	static std::vector<int8_t> came;
	static std::vector<int> dist;
	static std::vector<uint8_t> avoid;
	static std::vector<int> queue;
	static std::vector<int> back_queue;
	static std::vector<int> avoided;
	const size_t tiles = static_cast<size_t>(w) * h;
	if (came.size() != tiles) {
		came.assign(tiles, static_cast<int8_t>(-1));
		dist.assign(tiles, -1);
		avoid.assign(tiles, 0);
	}
	queue.clear();
	back_queue.clear();
	avoided.clear();
	// Leaves the arrays clean however the search ends
	struct Reset {
		~Reset() {
			for (int i : queue) { came[i] = -1; dist[i] = -1; }
			for (int i : back_queue) { dist[i] = -1; }
			for (int i : avoided) { avoid[i] = 0; }
		}
	} reset;

	// Tiles with a touch or collision event (doors, teleports) are avoided unless
	// they are the clicked tile, so a route never walks through a door by accident.
	for (const Game_Event& ev : Game_Map::GetEvents()) {
		const auto trigger = ev.GetTrigger();
		if (!ev.IsActive() || !trigger.has_value()
				|| (*trigger != lcf::rpg::EventPage::Trigger_touched && *trigger != lcf::rpg::EventPage::Trigger_collision)) {
			continue;
		}
		const int ex = ev.GetX();
		const int ey = ev.GetY();
		if (Game_Map::IsValid(ex, ey) && !(ex == target_x && ey == target_y) && !avoid[ey * w + ex]) {
			avoid[ey * w + ex] = 1;
			avoided.push_back(ey * w + ex);
		}
	}

	// Tapping helps you walk to what you see; it doesn't find long ways around for you.
	// A route stays on the screen and is at most a bit longer than the straight distance
	// (except in mazes, see maze_search). When that isn't enough, the hero walks up to
	// the obstacle instead (closest tile).
	const bool loop_x = Game_Map::LoopHorizontal();
	const bool loop_y = Game_Map::LoopVertical();
	const int screen_cols = Player::screen_width / TILE_SIZE + 1;
	const int screen_rows = Player::screen_height / TILE_SIZE + 1;
	const int view_x = Game_Map::GetDisplayX() / (TILE_SIZE * TILE_SIZE);
	const int view_y = Game_Map::GetDisplayY() / (TILE_SIZE * TILE_SIZE);
	const auto on_screen = [&](int x, int y) {
		if (screen_cols < w) {
			const int ox = loop_x ? Utils::PositiveModulo(x - view_x, w) : x - view_x;
			if (ox < 0 || ox >= screen_cols) {
				return false;
			}
		}
		if (screen_rows < h) {
			const int oy = loop_y ? Utils::PositiveModulo(y - view_y, h) : y - view_y;
			if (oy < 0 || oy >= screen_rows) {
				return false;
			}
		}
		return true;
	};
	const auto straight_distance = [&](int x, int y) {
		return std::abs(WrappedDelta(x, target_x, w, loop_x)) + std::abs(WrappedDelta(y, target_y, h, loop_y));
	};
	const int straight = straight_distance(GetX(), GetY());
	int max_steps = straight + std::max(kClickDetourMin, straight / 2);
	// Mazes: when the short search fails only because the way is longer than that,
	// search once more without the length limit (still on screen and within
	// kClickSearchLimit tiles). Open ground and walls never need the second search.
	bool maze_search = false;

	const int facing_mask = GetClickTargetFacingMask(target_x, target_y);
	// First try to reach the target from the side its door needs, then from anywhere
	for (int pass = 0; pass < 2; ++pass) {
		const int mask = pass == 0 ? facing_mask : Multiplayer::kAnyFacingMask;
		if (pass == 1 && facing_mask == Multiplayer::kAnyFacingMask) {
			break;
		}
		for (int i : queue) { came[i] = -1; dist[i] = -1; }
		for (int i : back_queue) { dist[i] = -1; }
		queue.clear();
		back_queue.clear();

		// Can the target be stepped onto at all (from an allowed side)? Walls, furniture
		// and the like can't: then the closest tile next to it is the answer, and the
		// search stops there instead of searching the whole map for a way in.
		bool enterable = false;
		for (int d : { Up, Right, Down, Left }) {
			const int back = (d + 2) % 4;
			const int px = Game_Map::XwithDirection(target_x, back);
			const int py = Game_Map::YwithDirection(target_y, back);
			if ((mask & (1 << d)) != 0 && Game_Map::IsValid(px, py)
					&& Game_Map::CheckWay(*this, px, py, target_x, target_y)) {
				enterable = true;
				break;
			}
		}

		came[start] = 4;
		dist[start] = 0;
		queue.push_back(start);
		int found = -1;
		int best_adjacent = -1;
		int adjacent_dir = -1;
		// Reached tile closest to the target (the first one found is also the nearest to walk)
		int closest = start;
		int closest_distance = straight;
		bool cut_by_length = false;
		for (size_t qi = 0; qi < queue.size() && qi < kClickSearchLimit; ++qi) {
			const int x = queue[qi] % w;
			const int y = queue[qi] / w;
			if (x == target_x && y == target_y) {
				found = queue[qi];
				break;
			}
			if (best_adjacent >= 0 && !enterable) {
				break;
			}
			for (int d : { Up, Right, Down, Left }) {
				const int nx = Game_Map::XwithDirection(x, d);
				const int ny = Game_Map::YwithDirection(y, d);
				const bool into_target = nx == target_x && ny == target_y;
				if (into_target && (mask & (1 << d)) == 0) {
					continue;
				}
				if (into_target && best_adjacent < 0) {
					// Closest tile next to the target, for targets you can't stand on
					best_adjacent = queue[qi];
					adjacent_dir = d;
				}
				if (!Game_Map::IsValid(nx, ny) || !on_screen(nx, ny)) {
					continue;
				}
				if (dist[queue[qi]] + 1 > max_steps) {
					cut_by_length = true;
					continue;
				}
				const int ni = ny * w + nx;
				if (came[ni] != -1 || avoid[ni]) {
					continue;
				}
				if (!Game_Map::CheckWay(*this, x, y, nx, ny)) {
					continue;
				}
				came[ni] = static_cast<int8_t>(d);
				dist[ni] = dist[queue[qi]] + 1;
				queue.push_back(ni);
				const int distance = straight_distance(nx, ny);
				if (distance < closest_distance) {
					closest_distance = distance;
					closest = ni;
				}
			}
		}

		int goal = found >= 0 ? found : best_adjacent;
		bool walk_up_to = false;
		if (goal < 0 && cut_by_length && !maze_search) {
			// The way exists but winds around (a maze): search this pass again, unlimited length
			maze_search = true;
			max_steps = std::numeric_limits<int>::max();
			--pass;
			continue;
		}
		if (goal < 0) {
			const bool last_pass = pass == 1 || facing_mask == Multiplayer::kAnyFacingMask;
			if (!last_pass || closest == start) {
				continue;
			}
			// Can't get there without a long way around: walk up to it as far as it goes
			goal = closest;
			walk_up_to = true;
		}
		// Distance of every searched tile to the goal (a second search, backwards from the goal),
		// so the route can be built forwards choosing freely among the equally short ways.
		for (int i : queue) { dist[i] = -1; }
		dist[goal] = 0;
		back_queue.push_back(goal);
		for (size_t qi = 0; qi < back_queue.size(); ++qi) {
			const int c = back_queue[qi];
			if (c == start) {
				break;
			}
			const int x = c % w;
			const int y = c / w;
			for (int d : { Up, Right, Down, Left }) {
				// p is the tile a step in direction d into c starts from
				const int back = (d + 2) % 4;
				const int px = Game_Map::XwithDirection(x, back);
				const int py = Game_Map::YwithDirection(y, back);
				if (!Game_Map::IsValid(px, py)) {
					continue;
				}
				const int pi = py * w + px;
				if (came[pi] == -1 || dist[pi] != -1) {
					continue;
				}
				if (c == found && (mask & (1 << d)) == 0) {
					continue;
				}
				if (!Game_Map::CheckWay(*this, px, py, x, y)) {
					continue;
				}
				dist[pi] = dist[c] + 1;
				back_queue.push_back(pi);
			}
		}

		// Walk forwards. At every tile take the step along the axis where the goal is farther
		// away (more X left: move on X, more Y left: move on Y, equal: switch axis so it
		// zigzags), as long as that step is still on a shortest route.
		const int goal_x = goal % w;
		const int goal_y = goal / w;
		int prev_dir = -1;
		for (int i = start; i != goal && dist[i] > 0;) {
			const int x = i % w;
			const int y = i / w;
			const int left_x = std::abs(WrappedDelta(x, goal_x, w, loop_x));
			const int left_y = std::abs(WrappedDelta(y, goal_y, h, loop_y));
			int best_dir = -1;
			int best_next = -1;
			int best_score = -1;
			for (int d : { Up, Right, Down, Left }) {
				const int nx = Game_Map::XwithDirection(x, d);
				const int ny = Game_Map::YwithDirection(y, d);
				if (!Game_Map::IsValid(nx, ny)) {
					continue;
				}
				const int ni = ny * w + nx;
				if (dist[ni] != dist[i] - 1) {
					continue;
				}
				if (ni == found && (mask & (1 << d)) == 0) {
					continue;
				}
				if (!Game_Map::CheckWay(*this, x, y, nx, ny)) {
					continue;
				}
				const bool horizontal = d == Left || d == Right;
				int score;
				if (left_x != left_y) {
					score = (horizontal == (left_x > left_y)) ? 2 : 0;
				} else {
					const bool prev_horizontal = prev_dir == Left || prev_dir == Right;
					score = (prev_dir < 0 || horizontal != prev_horizontal) ? 1 : 0;
				}
				if (score > best_score) {
					best_score = score;
					best_dir = d;
					best_next = ni;
				}
			}
			if (best_dir < 0) {
				break;
			}
			click_path.push_back(best_dir);
			prev_dir = best_dir;
			i = best_next;
		}
		if (found < 0 && !walk_up_to) {
			// Walk next to it and bump into it, like walking into it with the arrows
			click_face_dir = adjacent_dir;
			click_path.push_back(adjacent_dir);
		}
		return true;
	}
	return false;
}

void Game_Player::BuildStraightPath(int target_x, int target_y) {
	click_path.clear();
	click_face_dir = -1;
	click_straight = true;
	int dx = WrappedDelta(GetX(), target_x, Game_Map::GetTilesX(), Game_Map::LoopHorizontal());
	int dy = WrappedDelta(GetY(), target_y, Game_Map::GetTilesY(), Game_Map::LoopVertical());
	while ((dx != 0 || dy != 0) && static_cast<int>(click_path.size()) < kClickStraightSteps) {
		if (std::abs(dx) >= std::abs(dy)) {
			click_path.push_back(dx > 0 ? Right : Left);
			dx += dx > 0 ? -1 : 1;
		} else {
			click_path.push_back(dy > 0 ? Down : Up);
			dy += dy > 0 ? -1 : 1;
		}
	}
}

void Game_Player::StartClickWalk(int target_x, int target_y, bool interact) {
	click_target_x = target_x;
	click_target_y = target_y;
	click_interact = interact;
	click_replanned = false;
	click_map_id = Game_Map::GetMapId();
	if (!PlanClickPath(target_x, target_y)) {
		BuildStraightPath(target_x, target_y);
	}
	click_active = true;
}

void Game_Player::OnClickStep(bool moved) {
	if (click_path.empty()) {
		return;
	}
	if (moved) {
		click_path.erase(click_path.begin());
		return;
	}
	if (click_path.size() == 1 && click_face_dir >= 0) {
		// The final bump into the clicked thing: touch events already ran
		click_path.clear();
		FinishClickWalk();
		return;
	}
	if (!click_straight && !click_replanned) {
		// Someone walked into the way: plan again, once
		click_replanned = true;
		const bool interact = click_interact;
		if (PlanClickPath(click_target_x, click_target_y)) {
			click_interact = interact;
			return;
		}
	}
	// Blocked for good: stay facing the way, after a double click use what blocked us
	if (click_interact) {
		ClickInteract();
	}
	ClearClickWalk();
}

void Game_Player::FinishClickWalk() {
	if (click_face_dir >= 0 && GetDirection() != click_face_dir) {
		SetDirection(click_face_dir);
		UpdateFacing();
	}
	const bool interact = click_interact;
	ClearClickWalk();
	if (interact) {
		ClickInteract();
	}
}

void Game_Player::ClickInteract() {
	// Doors first (touch events in front), then what the confirm key does
	if (TriggerTouchEventInFront()) {
		return;
	}
	if (!GetOnOffVehicle()) {
		CheckActionEvent();
	}
}

void Game_Player::UpdateClickWalk() {
	++click_frame;
	if (!Settings::clickToWalk) {
		if (click_active) {
			ClearClickWalk();
		}
		click_count = 0;
		return;
	}

	const bool event_busy = Game_Map::GetInterpreter().IsRunning() || Game_Map::IsAnyEventStarting();
	if (click_active && (Game_Map::GetMapId() != click_map_id || IsMoveRouteOverwritten() || event_busy
			|| Input::dir4 != 0 || Input::IsTriggered(Input::CANCEL)
			|| (Input::IsTriggered(Input::DECISION) && !Input::IsRawKeyTriggered(Input::Keys::MOUSE_LEFT)))) {
		ClearClickWalk();
	}

	const bool pressed = Input::IsRawKeyPressed(Input::Keys::MOUSE_LEFT);
	const bool triggered = Input::IsRawKeyTriggered(Input::Keys::MOUSE_LEFT);
	if (!pressed) {
		click_hold_frames = 0;
		if (click_following) {
			// Letting go stops after the current step
			ClearClickWalk();
		}
	}

	const Point mouse = Input::GetMousePosition();
	const bool can_walk = !Game_Message::IsMessageActive() && !event_busy && !IsPaused()
		&& !IsMoveRouteOverwritten() && !InVehicle() && !IsBoardingOrUnboarding() && !IsFlying()
		&& !IsMenuCalling() && !BaseUi::IsOutsideGameArea(mouse);
	if (!can_walk || !pressed) {
		// Otherwise the click stays a normal confirm (advances messages)
		return;
	}

	// Tile under the pointer. The display position is in 1/16 pixels.
	int render_ox = 0;
	int render_oy = 0;
	if (Player::game_config.fake_resolution.Get()) {
		render_ox = std::max(0, (Player::screen_width - std::max(Game_Map::GetTilesX(), 20) * TILE_SIZE) / 2);
		render_oy = std::max(0, (Player::screen_height - std::max(Game_Map::GetTilesY(), 15) * TILE_SIZE) / 2);
	}
	const int px = Game_Map::GetDisplayX() / TILE_SIZE + mouse.x - render_ox;
	const int py = Game_Map::GetDisplayY() / TILE_SIZE + mouse.y - render_oy;
	if (px < 0 && !Game_Map::LoopHorizontal()) return;
	if (py < 0 && !Game_Map::LoopVertical()) return;
	const int tx = Game_Map::RoundX(Utils::PositiveModulo(px, Game_Map::GetTilesX() * TILE_SIZE) / TILE_SIZE);
	const int ty = Game_Map::RoundY(Utils::PositiveModulo(py, Game_Map::GetTilesY() * TILE_SIZE) / TILE_SIZE);
	if (!Game_Map::IsValid(tx, ty) || (!Game_Map::LoopHorizontal() && px >= Game_Map::GetTilesX() * TILE_SIZE)
			|| (!Game_Map::LoopVertical() && py >= Game_Map::GetTilesY() * TILE_SIZE)) {
		return;
	}

	if (triggered) {
		// A walking click must not also talk to whatever we're facing
		Input::triggered.reset(Input::DECISION);

		const bool second = click_count == 1 && click_frame - click_last_frame <= kClickDoubleFrames;
		click_count = second ? 2 : 1;
		click_last_frame = click_frame;
		click_hold_frames = 0;
		click_following = false;

		const bool was_on_self = click_on_self;
		click_on_self = false;
		const int back = (GetDirection() + 2) % 4;
		const bool near_self = (tx == GetX() && ty == GetY())
			|| (tx == Game_Map::XwithDirection(click_target_x, back) && ty == Game_Map::YwithDirection(click_target_y, back));
		if (second && was_on_self && near_self) {
			// Double tap on yourself: the step forward from the first tap, then use what is in front
			if (click_active) {
				click_interact = true;
			} else {
				ClickInteract();
			}
			return;
		}
		if (tx == GetX() && ty == GetY()) {
			if (click_active || !IsStopping() || !BaseUi::IsPointerTouch()) {
				// Tapping yourself while walking stops you. With a mouse (PC) a click on
				// yourself only stops, and a double click uses what is here.
				ClearClickWalk();
				if (second && !BaseUi::IsPointerTouch()) {
					ClickInteract();
				}
				return;
			}
			// Tapping yourself while standing takes one step forward, like one press of the
			// arrow key you are facing: walks onto (or bumps into) the tile in front, so
			// teleports you have to step into, or walk off the map edge into, work by touch.
			click_on_self = true;
			const int dir = GetDirection();
			click_target_x = Game_Map::XwithDirection(GetX(), dir);
			click_target_y = Game_Map::YwithDirection(GetY(), dir);
			click_path.assign(1, dir);
			click_face_dir = dir;
			click_straight = true;
			click_interact = false;
			click_replanned = false;
			click_map_id = Game_Map::GetMapId();
			click_active = true;
			return;
		}
		StartClickWalk(tx, ty, second);
		return;
	}

	// Holding: follow the pointer, planning again whenever its tile changes
	if (++click_hold_frames > kClickHoldFrames) {
		if (!click_following) {
			click_following = true;
			click_interact = false;
			click_count = 0;
		}
		if (!click_active || tx != click_target_x || ty != click_target_y) {
			if (tx == GetX() && ty == GetY()) {
				click_path.clear();
				click_target_x = tx;
				click_target_y = ty;
				click_active = true;
				click_map_id = Game_Map::GetMapId();
			} else {
				StartClickWalk(tx, ty, false);
			}
			click_following = true;
		}
	}
}

bool Game_Player::TriggerTouchEventInFront() {
	const int front_x = Game_Map::XwithDirection(GetX(), GetDirection());
	const int front_y = Game_Map::YwithDirection(GetY(), GetDirection());
	return CheckEventTriggerThere({lcf::rpg::EventPage::Trigger_touched, lcf::rpg::EventPage::Trigger_collision}, front_x, front_y, false);
}

bool Game_Player::CheckEventTriggerHere(TriggerSet triggers, bool triggered_by_decision_key, bool face_player) {
	if (InAirship()) {
		return false;
	}

	bool result = false;

	for (auto& ev: Game_Map::GetEvents()) {
		const auto trigger = ev.GetTrigger();
		if (ev.IsActive()
				&& ev.GetX() == GetX()
				&& ev.GetY() == GetY()
				&& ev.GetLayer() != lcf::rpg::EventPage::Layers_same
				&& trigger.has_value()
				&& triggers[*trigger]) {
			SetEncounterCalling(false);
			result |= ev.ScheduleForegroundExecution(triggered_by_decision_key, face_player);
		}
	}
	return result;
}

bool Game_Player::CheckEventTriggerThere(TriggerSet triggers, int x, int y, bool triggered_by_decision_key, bool face_player) {
	if (InAirship()) {
		return false;
	}
	bool result = false;

	for (auto& ev : Game_Map::GetEvents()) {
		const auto trigger = ev.GetTrigger();
		if (ev.IsActive()
				&& ev.GetX() == x
				&& ev.GetY() == y
				&& ev.GetLayer() == lcf::rpg::EventPage::Layers_same
				&& trigger.has_value()
				&& triggers[*trigger]) {
			SetEncounterCalling(false);
			result |= ev.ScheduleForegroundExecution(triggered_by_decision_key, face_player);
		}
	}
	return result;
}

void Game_Player::ResetGraphic() {

	auto* actor = Main_Data::game_party->GetActor(0);
	if (actor == nullptr) {
		SetSpriteGraphic("", 0);
		SetTransparency(0);
		return;
	}

	SetSpriteGraphic(ToString(actor->GetSpriteName()), actor->GetSpriteIndex());
	SetTransparency(actor->GetSpriteTransparency());
}

bool Game_Player::GetOnOffVehicle() {
	if (IsDirectionDiagonal(GetDirection())) {
		SetDirection(GetFacing());
	}

	return IsAboard()
		? GetOffVehicle()
		: GetOnVehicle();
}

bool Game_Player::GetOnVehicle() {
	assert(!IsDirectionDiagonal(GetDirection()));
	assert(!IsAboard());

	auto* vehicle = Game_Map::GetVehicle(Game_Vehicle::Airship);

	if (vehicle->IsInPosition(GetX(), GetY()) && IsStopping() && vehicle->IsStopping()) {
		data()->vehicle = Game_Vehicle::Airship;
		data()->aboard = true;

		// Note: RPG_RT ignores the lock_facing flag here!
		SetFacing(Left);

		data()->preboard_move_speed = GetMoveSpeed();
		SetMoveSpeed(vehicle->GetMoveSpeed());
		vehicle->StartAscent();
		Main_Data::game_player->SetFlying(vehicle->IsFlying());
	} else {
		const auto front_x = Game_Map::XwithDirection(GetX(), GetDirection());
		const auto front_y = Game_Map::YwithDirection(GetY(), GetDirection());

		vehicle = Game_Map::GetVehicle(Game_Vehicle::Ship);
		if (!vehicle->IsInPosition(front_x, front_y)) {
			vehicle = Game_Map::GetVehicle(Game_Vehicle::Boat);
			if (!vehicle->IsInPosition(front_x, front_y)) {
				return false;
			}
		}

		if (!Game_Map::CanEmbarkShip(*this, front_x, front_y)) {
			return false;
		}

		SetThrough(true);
		Move(GetDirection());
		// FIXME: RPG_RT resets through to move_route_through || not visible?
		ResetThrough();

		data()->vehicle = vehicle->GetVehicleType();
		data()->preboard_move_speed = GetMoveSpeed();
		data()->boarding = true;
	}

	Main_Data::game_system->SetBeforeVehicleMusic(Main_Data::game_system->GetCurrentBGM());
	Main_Data::game_system->BgmPlay(vehicle->GetBGM());
	return true;
}

bool Game_Player::GetOffVehicle() {
	assert(!IsDirectionDiagonal(GetDirection()));
	assert(IsAboard());

	auto* vehicle = GetVehicle();
	if (!vehicle) {
		return false;
	}

	if (InAirship()) {
		if (vehicle->IsAscendingOrDescending()) {
			return false;
		}

		// Note: RPG_RT ignores the lock_facing flag here!
		SetFacing(Left);
		vehicle->StartDescent();
		return true;
	}

	const auto front_x = Game_Map::XwithDirection(GetX(), GetDirection());
	const auto front_y = Game_Map::YwithDirection(GetY(), GetDirection());

	if (!Game_Map::CanDisembarkShip(*this, front_x, front_y)) {
		return false;
	}

	vehicle->SetDefaultDirection();
	data()->aboard = false;
	SetMoveSpeed(data()->preboard_move_speed);
	data()->unboarding = true;

	SetThrough(true);
	Move(GetDirection());
	ResetThrough();

	data()->vehicle = 0;
	Main_Data::game_system->BgmPlay(Main_Data::game_system->GetBeforeVehicleMusic());

	return true;
}

void Game_Player::ForceGetOffVehicle() {
	if (!IsAboard()) {
		return;
	}

	auto* vehicle = GetVehicle();
	vehicle->ForceLand();
	vehicle->SetDefaultDirection();

	data()->flying = false;
	data()->aboard = false;
	SetMoveSpeed(data()->preboard_move_speed);
	data()->unboarding = true;
	data()->vehicle = 0;
	Main_Data::game_system->BgmPlay(Main_Data::game_system->GetBeforeVehicleMusic());
}

bool Game_Player::InVehicle() const {
	return data()->vehicle > 0;
}

bool Game_Player::InAirship() const {
	return data()->vehicle == Game_Vehicle::Airship;
}

Game_Vehicle* Game_Player::GetVehicle() const {
	return Game_Map::GetVehicle((Game_Vehicle::Type) data()->vehicle);
}

bool Game_Player::Move(int dir) {

	//Multiplayer mod:
	int oldX = GetX();
	int oldY = GetY();
	//

	if (!IsStopping()) {
		return true;
	}

	Game_Character::Move(dir);
	if (IsStopping()) {
		return false;
	}

	if (InAirship()) {
		return true;
	}

	int terrain_id = Game_Map::GetTerrainTag(GetX(), GetY());
	const auto* terrain = lcf::ReaderUtil::GetElement(lcf::Data::terrains, terrain_id);
	bool red_flash = false;

	if (terrain) {
		if (terrain->damage != 0) {
			for (auto hero : Main_Data::game_party->GetActors()) {
				if (terrain->damage < 0 || !hero->PreventsTerrainDamage()) {
					if (terrain->damage > 0) {
						red_flash = true;
					}
					if (terrain->easyrpg_damage_in_percent) {
						int value = std::max<int>(1, std::abs(hero->GetMaxHp() * terrain->damage / 100));
						hero->ChangeHp((terrain->damage > 0 ? -value : value), terrain->easyrpg_damage_can_kill);
					} else {
						hero->ChangeHp(-terrain->damage, terrain->easyrpg_damage_can_kill);
					}
				}
			}
			if (terrain->damage > 0 && terrain->easyrpg_damage_can_kill) {
				if (!Main_Data::game_party->IsAnyActive() && Main_Data::game_party->GetBattlerCount() > 0) {
					Scene::instance->SetRequestedScene(std::make_shared<Scene_Gameover>());
					return true;
				}
			}
		}
		if ((!terrain->on_damage_se || red_flash) && Player::IsRPG2k3()) {
			Main_Data::game_system->SePlay(terrain->footstep);
		}
	} else {
		Output::Warning("Player BeginMove: Invalid terrain ID {} at ({}, {})", terrain_id, GetX(), GetY());
	}

	if (red_flash) {
		Main_Data::game_screen->FlashMapStepDamage();
	}

	//Multiplayer mod:
	if(oldX != GetX() || oldY != GetY()) 
	{
		const int covered = NpcSync::isCoveredAt(Main_Data::game_player->GetX(), Main_Data::game_player->GetY()) ? 1 : 0;
		sendPacket(OPositionPacket(GetX(), GetY(), covered, GetFacing(), GetTransparency()));
	}
	//
	return true;
}

bool Game_Player::IsAboard() const {
	return data()->aboard;
}

bool Game_Player::IsBoardingOrUnboarding() const {
	return data()->boarding || data()->unboarding;
}

void Game_Player::UpdateEncounterSteps() {
	if (Player::debug_flag && Input::IsPressed(Input::DEBUG_THROUGH)) {
		return;
	}

	if(IsFlying()) {
		return;
	}

	const auto encounter_steps = Game_Map::GetEncounterSteps();

	if (encounter_steps <= 0) {
		SetTotalEncounterRate(0);
		return;
	}

	int x = GetX();
	int y = GetY();

	const auto* terrain = lcf::ReaderUtil::GetElement(lcf::Data::terrains, Game_Map::GetTerrainTag(x,y));
	if (!terrain) {
		Output::Warning("UpdateEncounterSteps: Invalid terrain at ({}, {})", x, y);
		return;
	}

	data()->total_encounter_rate += terrain->encounter_rate;

	struct Row {
		int ratio;
		float pmod;
	};

#if 1
	static constexpr Row enc_table[] = {
		{ 0, 0.0625},
		{ 20, 0.125 },
		{ 40, 0.25 },
		{ 60, 0.5 },
		{ 100, 2.0 },
		{ 140, 4.0 },
		{ 160, 8.0 },
		{ 180, 16.0 },
		{ INT_MAX, 16.0 }
	};
#else
	//Old versions of RM2k used this table.
	//Left here for posterity.
	static constexpr Row enc_table[] = {
		{ 0, 0.5 },
		{ 20, 2.0 / 3.0 },
		{ 50, 5.0 / 6.0 },
		{ 100, 6.0 / 5.0 },
		{ 200, 3.0 / 2.0 },
		{ INT_MAX, 3.0 / 2.0 }
	};
#endif
	const auto ratio = GetTotalEncounterRate() / encounter_steps;

	auto& idx = last_encounter_idx;
	while (ratio >= enc_table[idx+1].ratio) {
		++idx;
	}
	const auto& row = enc_table[idx];

	const auto pmod = row.pmod;
	const auto p = (1.0f / float(encounter_steps)) * pmod * (float(terrain->encounter_rate) / 100.0f);

	if (!Rand::PercentChance(p)) {
		return;
	}

	SetTotalEncounterRate(0);
	SetEncounterCalling(true);
}

void Game_Player::SetTotalEncounterRate(int rate) {
	last_encounter_idx = 0;
	data()->total_encounter_rate = rate;
}

int Game_Player::GetDefaultPanX() {
	return static_cast<int>(std::ceil(static_cast<float>(Player::screen_width) / TILE_SIZE / 2) - 1) * SCREEN_TILE_SIZE;
}

int Game_Player::GetDefaultPanY() {
	return static_cast<int>(std::ceil(static_cast<float>(Player::screen_height) / TILE_SIZE / 2) - 1) * SCREEN_TILE_SIZE;
}

void Game_Player::LockPan() {
	data()->pan_state = lcf::rpg::SavePartyLocation::PanState_fixed;
}

void Game_Player::UnlockPan() {
	data()->pan_state = lcf::rpg::SavePartyLocation::PanState_follow;
}

void Game_Player::StartPan(int direction, int distance, int speed) {
	distance *= SCREEN_TILE_SIZE;

	if (direction == PanUp) {
		int new_pan = data()->pan_finish_y + distance;
		data()->pan_finish_y = new_pan;
	} else if (direction == PanRight) {
		int new_pan = data()->pan_finish_x - distance;
		data()->pan_finish_x = new_pan;
	} else if (direction == PanDown) {
		int new_pan = data()->pan_finish_y - distance;
		data()->pan_finish_y = new_pan;
	} else if (direction == PanLeft) {
		int new_pan = data()->pan_finish_x + distance;
		data()->pan_finish_x = new_pan;
	}

	data()->pan_speed = 2 << speed;

	if (Player::IsPatchManiac()) {
		// Maniac uses separate horizontal/vertical pan for everything
		data()->maniac_horizontal_pan_speed = data()->pan_speed;
		data()->maniac_vertical_pan_speed = data()->pan_speed;
	}
}

void Game_Player::StartPixelPan(int h, int v, int speed, bool interpolated, bool centered, bool relative) {
	if (!Player::IsPatchManiac()) {
		return;
	}

	h *= TILE_SIZE;
	v *= TILE_SIZE;

	maniac_pan_current_x = static_cast<double>(data()->pan_current_x);
	maniac_pan_current_y = static_cast<double>(data()->pan_current_y);

	int new_pan_x;
	int new_pan_y;

	if (relative && centered) {
		int screen_width = static_cast<int>(std::ceil(static_cast<float>(Player::screen_width) / 2)) * TILE_SIZE;
		int screen_height = static_cast<int>(std::ceil(static_cast<float>(Player::screen_height) / 2)) * TILE_SIZE;
		new_pan_x = data()->pan_finish_x - (h - screen_width) * 0.5;
		new_pan_y = data()->pan_finish_y - (v - screen_height) * 0.5;
	} else if (relative) {
		new_pan_x = data()->pan_finish_x - h;
		new_pan_y = data()->pan_finish_y - v;
	} else if (centered) {
		new_pan_x = GetSpriteX() + GetDefaultPanX() - h;
		new_pan_y = GetSpriteY() + GetDefaultPanY() - v;
	} else {
		new_pan_x = GetSpriteX() - h;
		new_pan_y = GetSpriteY() - v;
	}

	double h_speed;
	double v_speed;

	if (speed == 0) {
		// Instant pan if speed is zero
		h_speed = std::abs((static_cast<double>(new_pan_x) - maniac_pan_current_x));
		v_speed = std::abs((static_cast<double>(new_pan_y) - maniac_pan_current_y));
	} else if (interpolated) {
		// Interpolate distance by number of frames
		h_speed = std::abs((static_cast<double>(new_pan_x) - maniac_pan_current_x)) / (speed + 1);
		v_speed = std::abs((static_cast<double>(new_pan_y) - maniac_pan_current_y)) / (speed + 1);
	} else {
		// Multiply speed by 0.001
		h_speed = std::max(static_cast<double>(speed * TILE_SIZE * 0.001), 1.0);
		v_speed = std::max(static_cast<double>(speed * TILE_SIZE * 0.001), 1.0);
	}

	data()->pan_finish_x = new_pan_x;
	data()->pan_finish_y = new_pan_y;
	data()->maniac_horizontal_pan_speed = h_speed;
	data()->maniac_vertical_pan_speed = v_speed;
}

void Game_Player::ResetPan(int speed) {
	data()->pan_finish_x = GetDefaultPanX();
	data()->pan_finish_y = GetDefaultPanY();
	data()->pan_speed = 2 << speed;

	if (Player::IsPatchManiac()) {
		// Maniac uses separate horizontal/vertical pan for everything
		data()->maniac_horizontal_pan_speed = data()->pan_speed;
		data()->maniac_vertical_pan_speed = data()->pan_speed;
	}
}

int Game_Player::GetPanWait() {
	bool is_maniac = Player::IsPatchManiac();
	const auto distance = std::max(
			std::abs(data()->pan_current_x - data()->pan_finish_x),
			std::abs(data()->pan_current_y - data()->pan_finish_y));
	const auto speed = !is_maniac ? data()->pan_speed : static_cast<int>(std::max(
			std::abs(data()->maniac_horizontal_pan_speed),
			std::abs(data()->maniac_vertical_pan_speed)));
	assert(speed > 0);
	return distance / speed + (distance % speed != 0);
}

// Fixes compilation error with OpenOrbis toolchain where std::abs fails to cast to double on values where it should
#if __PS4__
#	define PS4_WORKAROUND (double)
#else
#	define PS4_WORKAROUND
#endif
void Game_Player::UpdatePan() {
	if (!IsPanActive())
		return;

	const int step = data()->pan_speed;
	const int pan_remain_x = data()->pan_current_x - data()->pan_finish_x;
	const int pan_remain_y = data()->pan_current_y - data()->pan_finish_y;

	int dx;
	int dy;

	if (Player::IsPatchManiac()) {
		const double step_x = data()->maniac_horizontal_pan_speed;
		const double step_y = data()->maniac_vertical_pan_speed;

		// Maniac uses doubles for smoother screen scrolling
		double dx2 = std::min(step_x, PS4_WORKAROUND std::abs(static_cast<double>(pan_remain_x)));
		double dy2 = std::min(step_y, PS4_WORKAROUND std::abs(static_cast<double>(pan_remain_y)));

		dx2 = pan_remain_x >= 0 ? dx2 : -dx2;
		dy2 = pan_remain_y >= 0 ? dy2 : -dy2;

		maniac_pan_current_x -= dx2;
		maniac_pan_current_y -= dy2;

		// Depending on the position, floor or ceil the value
		dx = Utils::RoundTo<double>(std::abs(maniac_pan_current_x)) == std::ceil(std::abs(maniac_pan_current_x)) ? static_cast<int>(std::floor(dx2)) : static_cast<int>(std::ceil(dx2));
		dy = Utils::RoundTo<double>(std::abs(maniac_pan_current_y)) == std::ceil(std::abs(maniac_pan_current_y)) ? static_cast<int>(std::floor(dy2)) : static_cast<int>(std::ceil(dy2));
	} else {
		dx = std::min(step, std::abs(pan_remain_x));
		dy = std::min(step, std::abs(pan_remain_y));

		dx = pan_remain_x >= 0 ? dx : -dx;
		dy = pan_remain_y >= 0 ? dy : -dy;
	}

	int screen_x = Game_Map::GetPositionX();
	int screen_y = Game_Map::GetPositionY();

	Game_Map::AddScreenX(screen_x, dx);
	Game_Map::AddScreenY(screen_y, dy);

	// If we hit the edge of the map before pan finishes.
	if (dx == 0 && dy == 0) {
		return;
	}

	Game_Map::Scroll(dx, dy);

	data()->pan_current_x -= dx;
	data()->pan_current_y -= dy;
}

bool Game_Player::TriggerEventAt(int x, int y, bool triggered_by_decision_key, bool face_player) {
	return CheckEventTriggerThere({ lcf::rpg::EventPage::Trigger_action }, x, y, triggered_by_decision_key, face_player);
}
