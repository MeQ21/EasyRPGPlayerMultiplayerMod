#include "event_id_display.h"
#include "settings.h"
#include "nametags.h"
#include "bitmap.h"
#include "drawable_mgr.h"
#include "font.h"
#include "game_event.h"
#include "game_map.h"
#include "scene.h"
#include "scene_map.h"
#include "text.h"
#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>

namespace {
	std::unordered_map<int, std::unique_ptr<Nametags::NametagSprite>> event_id_sprites;
	int event_ids_map_id = 0;

	BitmapRef CreateOutlinedTinyTextBitmap(const std::string& text) {
		FontRef font = Font::Tiny();
		if (!font) {
			return nullptr;
		}
		const Rect text_size = Text::GetSize(*font, text);
		if (text_size.width <= 0 || text_size.height <= 0) {
			return nullptr;
		}
		constexpr int outline = 1;
		BitmapRef bitmap = Bitmap::Create(
			text_size.width + outline * 2,
			text_size.height + outline * 2,
			Color(0, 0, 0, 0));
		if (!bitmap) {
			return nullptr;
		}
		for (int offset_y = -1; offset_y <= 1; ++offset_y) {
			for (int offset_x = -1; offset_x <= 1; ++offset_x) {
				if (offset_x != 0 || offset_y != 0) {
					Text::Draw(*bitmap, outline + offset_x, outline + offset_y,
						*font, Color(0, 0, 0, 255), text);
				}
			}
		}
		Text::Draw(*bitmap, outline, outline, *font, Color(255, 255, 255, 255), text);
		return bitmap;
	}
}

void clearEventIdsDisplay()
{
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		auto old_list = &DrawableMgr::GetLocalList();
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
		event_id_sprites.clear();
		DrawableMgr::SetLocalList(old_list);
	} else {
		event_id_sprites.clear();
	}
	event_ids_map_id = 0;
}

void updateEventIdsDisplay()
{
	if (!Settings::eventIds) {
		if (!event_id_sprites.empty()) {
			clearEventIdsDisplay();
		}
		return;
	}

	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (!scene_map) {
		return;
	}

	auto old_list = &DrawableMgr::GetLocalList();
	DrawableMgr::SetLocalList(&scene_map->GetDrawableList());

	const int map_id = Game_Map::GetMapId();
	const DrawableList& map_list = scene_map->GetDrawableList();
	if (event_ids_map_id != map_id ||
		(!event_id_sprites.empty() &&
			std::find(map_list.begin(), map_list.end(), event_id_sprites.begin()->second.get()) == map_list.end())) {
		event_id_sprites.clear();
		event_ids_map_id = map_id;
	}

	for (const Game_Event& ev : Game_Map::GetEvents()) {
		const int event_id = ev.GetId();
		auto it = event_id_sprites.find(event_id);
		if (it == event_id_sprites.end()) {
			BitmapRef bitmap = CreateOutlinedTinyTextBitmap(std::to_string(event_id));
			if (!bitmap) {
				continue;
			}
			auto sprite = std::make_unique<Nametags::NametagSprite>();
			sprite->SetBitmap(bitmap);
			sprite->SetOx(bitmap->GetWidth() / 2);
			sprite->SetOy(bitmap->GetHeight());
			sprite->SetZ(Priority_EventsFlying + 1000);
			it = event_id_sprites.emplace(event_id, std::move(sprite)).first;
		}

		Nametags::NametagSprite& sprite = *it->second;
		const bool visible = ev.IsVisible();
		sprite.SetVisible(visible);
		if (visible) {
			sprite.SetX(ev.GetScreenX());
			sprite.SetY(ev.GetScreenY() - Nametags::OFFSET_Y);
		}
	}

	DrawableMgr::SetLocalList(old_list);
}
