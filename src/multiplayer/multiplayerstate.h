#pragma once
#include <cstdint>
#include <string>
#include "customframes.h"
#include "spriteoverrides.h"

class Sprite;

// Runtime multiplayer state and logic for the local player (username, current
// map, custom sprite, own nametag, outgoing packets). This is kept separate
// from the user configurable settings declared in settings.h.

const std::string& getClientUsername();
void setClientUsername(const std::string& name);

void setCurrentMapId(int map);
int getCurrentMapId();

bool getShouldDisplayOwnNametag();
// Own nametag is on screen right now (shown and has a name)
bool isOwnNametagShown();
const Sprite* getOwnNametagSprite();
void setShouldDisplayOwnNametag(bool value);
bool getShouldDisplayNametags();
void setShouldDisplayNametags(bool value);
void updateOwnNametag();
void updateOwnNametagBitmap();
void resetOwnNametag();
void updateMapInfoDisplay();

bool hasCustomSprite();
void setCustomSprite(const std::string& sheet, int index);
void restoreRealSprite();
void storeRealSprite(const std::string& sheet, int index);
void getCustomSprite(std::string& sheet, int& index);

// Custom frames of the local player (see customframes.h). One global, like the
// custom sprite above, so they stay when a game is loaded. Not saved anywhere.
CustomFrameSet& getOwnCustomFrames();
// spec is "col,row;col,row;..." (frame column 0-11 and row 0-7 of the sheet). False if it is not usable.
bool setOwnCustomFrames(const std::string& sheet, const std::string& spec);
void clearOwnCustomFrames();

// Sprite overrides of the local player (see spriteoverrides.h). One global, so they
// stay when a game is loaded. Text is one rule per line: from_sheet TAB from_index TAB to_sheet TAB to_index.
// Returns how many rules were kept and re-applies them to the current sprite.
size_t setOwnSpriteOverrides(const std::string& spec);
// The game says what the player's sprite is; this keeps it, before any override
void rememberGameSprite(const std::string& sheet, int index);
// Swaps sheet/index for the replacement when a rule applies
bool applySpriteOverride(std::string& sheet, int& index);
// "sheet<TAB>index" of the sprite the game gave the player (before overrides), or "" if unknown
std::string getOwnGameSprite();
// Every sprite the game has given the player this session, one "sheet<TAB>index" per line, first seen first
std::string getOwnGameSprites();
void clearOwnGameSprites();

void sendAllSettings();
void sendConnectionNotification();
void sendFriendLocation();

void mutePlayer(uint64_t userId);
void unmutePlayer(uint64_t userId);
void clearMutedPlayers();
bool isPlayerMuted(uint64_t userId);