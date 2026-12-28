// typingbubble.cpp
#include "typingbubble.h"
#include "bitmap.h"
#include "cache.h"
#include "color.h"
#include "drawable_mgr.h"
#include "font.h"
#include "game_screen.h"
#include "game_player.h"
#include "main_data.h"
#include "multiplayercharacter.h"
#include "nametags.h"
#include "multiplayerstate.h"
#include "scene.h"
#include "connection.h"
#include "settings.h"
#include "text.h"
#include "packets/typingpacket.h"
#include <algorithm>
#include <cmath>
#include <memory>

namespace {

constexpr int kCloserToHead = 2;       // without a nametag the dots sit this much lower than it would
constexpr int kRaise = 2;              // extra pixels up, with or without a nametag
constexpr int kTypingStepFrames = 28;  // time per number of dots while typing
constexpr int kFadeStepFrames = 48;    // time per dot while counting down after stopping
// A player reported typing counts as stopped when nothing was heard for this long
// (a lost "stopped" signal must not leave the bubble up forever)
constexpr int kStaleFrames = 180;
// Own player: no key for this long means "stopped typing"
constexpr int kOwnIdleFrames = 90;
// Own player: how often "still typing" is repeated. Below kStaleFrames so the
// other players' bubble never lapses while we keep typing.
constexpr int kOwnResendFrames = 60;

} // namespace

MapDrawableListScope::MapDrawableListScope() {
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		oldList = &DrawableMgr::GetLocalList();
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
		changed = true;
	}
}

MapDrawableListScope::~MapDrawableListScope() {
	if (changed) {
		DrawableMgr::SetLocalList(oldList);
	}
}

TypingBubble::TypingBubble(const Game_Character* character)
	: sprite(), character(character) {
	// Plain text, exactly like the chat bubbles: Tiny font, the player's own system graphic colour
	FontRef font = Font::Tiny();
	if (!font) {
		return;
	}
	BitmapRef system = nullptr;
	if (const auto* mpChar = dynamic_cast<const MultiplayerCharacter*>(character)) {
		if (mpChar->IsSystemGraphicReady() && !mpChar->GetSystem().empty()) {
			system = Cache::System(mpChar->GetSystem());
		}
	}
	if (!system) {
		system = Cache::SystemOrBlack();
	}

	// Sized like a nametag: the bitmap is exactly the text
	const Rect fullSize = Text::GetSize(*font, "...");
	const int fullWidth = fullSize.width;
	const int height = fullSize.height;
	if (fullWidth <= 0 || height <= 0) {
		return;
	}
	// All images are as wide as the full "..." and centred on the character
	for (int dots = 1; dots <= 3; dots++) {
		BitmapRef bmp = Bitmap::Create(fullWidth, height, Color(0, 0, 0, 0));
		if (!bmp) {
			return;
		}
		// Centred, so the dots grow outwards from the middle: "." then ".." then "..."
		const std::string text(dots, '.');
		const int x = (fullWidth - Text::GetSize(*font, text).width) / 2;
		Text::Draw(*bmp, x, 0, *font, *system, 0, text);
		dotImages[dots - 1] = bmp;
	}
	sprite.SetOx(fullWidth / 2);
	sprite.SetOy(height);
	sprite.SetZ(Priority_EventsAbove + 1000);
	ready = true;
	Place();
}

void TypingBubble::SetActive(bool newActive) {
	if (newActive && (!active || shown == 0)) {
		// Typing again after stopping: the dots start over from one
		if (shown == 0) {
			shown = 1;
		}
		stepFrames = 0;
	}
	active = newActive;
	if (newActive) {
		sinceRefresh = 0;
	}
}

void TypingBubble::Update() {
	sinceRefresh++;
	if (active && sinceRefresh > kStaleFrames) {
		active = false;
	}
	stepFrames++;
	if (active) {
		// 1 -> 2 -> 3 -> 1 -> 2 -> 3 -> ...
		if (stepFrames >= kTypingStepFrames) {
			stepFrames = 0;
			shown = (shown >= 3) ? 1 : shown + 1;
		}
	} else if (stepFrames >= kFadeStepFrames) {
		// Stopped without sending: count down to nothing
		stepFrames = 0;
		shown = std::max(0, shown - 1);
	}
	Place();
}

bool TypingBubble::IsFinished() const {
	return !active && shown == 0;
}

void TypingBubble::Place() {
	if (!ready) {
		return;
	}
	if (shown <= 0) {
		sprite.SetVisible(false);
		return;
	}
	sprite.SetBitmap(dotImages[std::clamp(shown, 1, 3) - 1]);
	sprite.SetX(character->GetScreenX());
	// Just above the head, a little under where the nametag is drawn. When the
	// character has a nametag on screen, right above that instead.
	bool hasNametag;
	if (const auto* mpChar = dynamic_cast<const MultiplayerCharacter*>(character)) {
		hasNametag = mpChar->nametag_sprite && mpChar->nametag_sprite->IsVisible() && mpChar->nametag_sprite->GetBitmap();
	} else {
		hasNametag = isOwnNametagShown();
	}
	const int offset = (hasNametag ? Nametags::OFFSET_Y + Nametags::STACK_HEIGHT : Nametags::OFFSET_Y - kCloserToHead) + kRaise;
	sprite.SetY(character->GetScreenY() - offset);
	// Hidden and see-through characters get the same for their dots, like their nametag
	Nametags::ApplyFade(sprite, character->IsVisible() ? 255 : 0, character->GetOpacity());
	sprite.SetTone(Main_Data::game_screen->GetTone());
	sprite.SetFlashEffect(character->GetFlashColor());
}

// ---- the local player ----

namespace {

std::unique_ptr<TypingBubble> ownBubble;
bool ownSentTyping = false;   // the others were told we are typing
int ownSinceKey = 0;          // frames since the last key
int ownSinceSend = 0;         // frames since "typing" was last sent

void SendTyping(bool typing) {
	OTypingPacket packet(typing);
	sendMessage(reinterpret_cast<unsigned char*>(&packet), sizeof(packet));
}

void RemoveOwnBubble() {
	if (ownBubble) {
		MapDrawableListScope scope;
		ownBubble.reset();
	}
}

} // namespace

void NotifyOwnTyping() {
	if (!Settings::typingStatusAnimation || !Main_Data::game_player) {
		return;
	}
	if (!ownBubble) {
		MapDrawableListScope scope;
		ownBubble = std::make_unique<TypingBubble>(Main_Data::game_player.get());
	}
	ownBubble->SetActive(true);
	ownSinceKey = 0;
	// Repeating "typing" every second lets a missed packet or a late joiner catch up,
	// and costs one tiny packet per second while someone types.
	if (!ownSentTyping || ownSinceSend >= kOwnResendFrames) {
		SendTyping(true);
		ownSentTyping = true;
		ownSinceSend = 0;
	}
}

void StopOwnTyping() {
	if (!ownBubble) {
		return;
	}
	ownBubble->SetActive(false);
	if (ownSentTyping) {
		SendTyping(false);
		ownSentTyping = false;
	}
}

void CancelOwnTyping() {
	// The message that was sent makes the others' bubble go away by itself
	RemoveOwnBubble();
	ownSentTyping = false;
}

void UpdateOwnTyping() {
	if (!ownBubble) {
		return;
	}
	if (!Settings::typingStatusAnimation) {
		if (ownSentTyping) {
			SendTyping(false);
		}
		CancelOwnTyping();
		return;
	}
	ownSinceKey++;
	ownSinceSend++;
	if (ownSentTyping && ownSinceKey >= kOwnIdleFrames) {
		// No key for a while without sending: fade out, here and for the others
		StopOwnTyping();
	}
	MapDrawableListScope scope;
	ownBubble->Update();
	if (ownBubble->IsFinished()) {
		ownBubble.reset();
		ownSentTyping = false;
	}
}
