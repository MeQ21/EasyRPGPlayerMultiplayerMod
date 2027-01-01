#pragma once
#include <string>
#include <vector>
#include "input.h"

// User configurable multiplayer settings plus their persistence and the data
// oriented description of the settings shown in the multiplayer settings menu.
// Runtime state and logic live in multiplayerstate.h.

namespace Settings
{
	extern bool sfxSync;
	extern bool playerCollision;
	extern int sfxVolume;
	// Game volume, 0 - 100: the same values as the engine's own settings
	// (BGM / SFX) and the website's volume sliders.
	extern int masterVolume;
	extern int bgmVolume;
	extern int soundVolume;
	extern int sfxDistance;
	extern bool npcSync;
	extern bool npcStationaryVerticalMovementSync;
	extern bool npcPlayerDependentMovementSync;
	extern bool eventSync;
	extern bool npcSpriteSync;
	extern bool npcActivitySync;
	extern bool drawOwnNametag;
	extern bool drawOtherNametags;
	extern bool nametagSystemSync;
	extern bool chatBubbles;
	extern bool typingStatusAnimation;
	extern int chatBubbleFadeFrames;
	extern int chatBubbleFramesBeforeFade;
	extern int chatBubbleFloatSpeed;
	extern int maxChatBubbleLength;
	extern int maxChatBubbleWidthBeforeWrapping;
	extern bool joinMessages;
	extern bool offscreenArrows;
	extern bool teleportDirections;
	extern bool mapTeleportLabels;
	extern bool pathDebugging;
	extern bool mapInfoDisplay;
	extern bool eventIds;
	extern bool clickToWalk;
	extern bool logVariableSwitchChanges;
	extern bool variableSwitchSyncEnabled;

	enum class SettingType { Switch, Range, Action };

	enum class ActionResult { Handled, Buzzer, Cursor };

	// Data oriented description of a single settings entry. A Switch targets a
	// bool, a Range targets an int within [min, max] and an Action invokes a
	// callback.
	struct SettingItem {
		std::string name;
		std::string help;
		SettingType type = SettingType::Switch;

		bool* boolTarget = nullptr;
		int* intTarget = nullptr;
		int min = 0;
		int max = 0;
		int step = 1;

		bool (*action)(Input::InputButton) = nullptr;
	};

	// Action callbacks referenced by the item list (implemented in the logic
	// layer, see multiplayerstate.cpp).
	bool Reconnect(Input::InputButton action);
	bool ToggleGlobalChatVisibility(Input::InputButton action);

	// One overload per type (never write an int through a bool pointer). Missing
	// or unusable stored values keep the current value; ints are kept in [min, max].
	void LoadSetting(const std::string& name, bool* ptr);
	void LoadSetting(const std::string& name, int* ptr, int min, int max);
	void SaveSetting(const std::string& name, int value);

	// Loads every setting from persistent storage. Must be called once at
	// startup so settings are available before the settings menu is opened.
	void LoadAll();

	// Game volume. UpdateVolumes runs every frame: it loads the stored volume
	// once, takes changes made in the engine's own settings menu and tells the
	// website when the volume changed. SetVolumes is called by the website.
	void UpdateVolumes();
	void SetVolumes(int master, int bgm, int sound);
	void SetVariableSwitchSyncEnabled(bool enabled);
	bool GetVariableSwitchSyncEnabled();

	// The settings entries shown in the multiplayer settings menu.
	const std::vector<SettingItem>& GetItems();

	// Applies an action to an item, mutating and persisting its value.
	ActionResult HandleAction(const SettingItem& item, Input::InputButton action);

	// Language synchronization with the hosting website (en, es, ru).
	void SetLanguage(const std::string& lang);
	const std::string& GetLanguage();
	void SyncLanguage();

	// Localized display strings for a setting item (falling back to English).
	std::string GetItemName(const SettingItem& item);
	std::string GetItemHelp(const SettingItem& item);
	std::string GetSwitchText(bool value);
}