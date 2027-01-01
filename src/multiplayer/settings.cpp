#include "settings.h"
#include "audio.h"
#include "sync_rules.h"
#include <algorithm>
#include <cctype>
#include <unordered_map>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Settings
{
	bool sfxSync = true;
	bool playerCollision = false;
	int sfxVolume = 100;
	int masterVolume = 100;
	int bgmVolume = 100;
	int soundVolume = 100;
	int sfxDistance = 10;
	bool npcSync = true;
	bool npcPlayerDependentMovementSync = true;
	bool eventSync = false;
	bool npcSpriteSync = true;
	bool npcActivitySync = false;
	bool drawOwnNametag = false;
	bool drawOtherNametags = true;
	bool nametagSystemSync = true;
	bool chatBubbles = true;
	bool typingStatusAnimation = true;
	bool joinMessages = true;
	bool offscreenArrows = true;
	bool teleportDirections = false;
	bool mapTeleportLabels = true;
	bool pathDebugging = false;
	bool mapInfoDisplay = false;
	bool eventIds = false;
	bool clickToWalk = true;
	bool logVariableSwitchChanges = false;
	bool variableSwitchSyncEnabled = true;
	int chatBubbleFadeFrames = 60;
	int chatBubbleFramesBeforeFade = 60;
	int chatBubbleFloatSpeed = 4;
	int maxChatBubbleLength = 42;
	int maxChatBubbleWidthBeforeWrapping = 18;

	// Settings are stored in the browser's localStorage. Standalone builds have
	// no browser storage and keep the defaults for the session.

	// Reads a stored value as a number. Returns `fallback` when nothing usable
	// is stored (missing, not a number, storage unavailable).
	static int ReadStoredValue(const std::string& name, int fallback) {
#ifdef __EMSCRIPTEN__
		return EM_ASM_INT({
			try {
				const name = UTF8ToString($0);
				const gameId = window.parent && window.parent.gameId;
				const key = name === "Variable and switch synchronization" && gameId
					? name + ":" + gameId
					: name;
				const stored = window.localStorage.getItem("MultiplayerSettings[" + key + "]");
				if (stored === null) return $1;
				if (stored === "true") return 1;
				if (stored === "false") return 0;
				const value = parseInt(stored, 10);
				return Number.isFinite(value) ? value : $1;
			} catch (e) {
				return $1;
			}
		}, name.c_str(), fallback);
#else
		(void)name;
		return fallback;
#endif
	}

	// Each type has its own overload: writing an int through a bool pointer
	// overwrote the three bytes after every bool setting.
	void LoadSetting(const std::string& name, bool* ptr) {
		*ptr = ReadStoredValue(name, *ptr ? 1 : 0) != 0;
	}

	// The stored value is clamped to [min, max], so old or hand edited values
	// can't put the setting out of range (e.g. a bubble fade time of 0 or garbage).
	void LoadSetting(const std::string& name, int* ptr, int min, int max) {
		*ptr = std::clamp(ReadStoredValue(name, *ptr), min, max);
	}

	void SaveSetting(const std::string& name, int value) {
#ifdef __EMSCRIPTEN__
		EM_ASM({
			try {
				const name = UTF8ToString($0);
				const gameId = window.parent && window.parent.gameId;
				const key = name === "Variable and switch synchronization" && gameId
					? name + ":" + gameId
					: name;
				window.localStorage.setItem("MultiplayerSettings[" + key + "]", String($1));
			} catch (e) {}
		}, name.c_str(), value);
#else
		(void)name;
		(void)value;
#endif
	}

	namespace {
		const char* const masterVolumeKey = "Master volume";
		const char* const bgmVolumeKey = "BGM volume";
		const char* const soundVolumeKey = "Game SFX volume";

		bool volumesLoaded = false;
		int notifiedVolumes[3] = { -1, -1, -1 };

		void ApplyVolumes() {
			Audio().SetMasterVolume(masterVolume);
			Audio().BGM_SetGlobalVolume(bgmVolume);
			Audio().SE_SetGlobalVolume(soundVolume);
		}

		// Tells the website the current volume, only when it changed.
		void NotifyVolumes() {
			if (notifiedVolumes[0] == masterVolume && notifiedVolumes[1] == bgmVolume && notifiedVolumes[2] == soundVolume) {
				return;
			}
			notifiedVolumes[0] = masterVolume;
			notifiedVolumes[1] = bgmVolume;
			notifiedVolumes[2] = soundVolume;
#ifdef __EMSCRIPTEN__
			EM_ASM({
				try {
					const mp = window.parent && window.parent.EasyRPGMultiplayer;
					if (mp && typeof mp.onVolumeChange === "function") mp.onVolumeChange($0, $1, $2);
				} catch (e) {}
			}, masterVolume, bgmVolume, soundVolume);
#endif
		}

		void LoadVolumes() {
			volumesLoaded = true;
			// Nothing stored keeps the engine's own values (its ini file).
			bgmVolume = Audio().BGM_GetGlobalVolume();
			soundVolume = Audio().SE_GetGlobalVolume();
			LoadSetting(masterVolumeKey, &masterVolume, 0, 100);
			LoadSetting(bgmVolumeKey, &bgmVolume, 0, 100);
			LoadSetting(soundVolumeKey, &soundVolume, 0, 100);
			ApplyVolumes();
		}
	}

	void UpdateVolumes() {
		if (!volumesLoaded) {
			LoadVolumes();
		}
		// Changed in the engine's own settings menu
		if (Audio().BGM_GetGlobalVolume() != bgmVolume) {
			bgmVolume = Audio().BGM_GetGlobalVolume();
			SaveSetting(bgmVolumeKey, bgmVolume);
		}
		if (Audio().SE_GetGlobalVolume() != soundVolume) {
			soundVolume = Audio().SE_GetGlobalVolume();
			SaveSetting(soundVolumeKey, soundVolume);
		}
		NotifyVolumes();
	}

	void SetVolumes(int master, int bgm, int sound) {
		volumesLoaded = true;
		masterVolume = std::clamp(master, 0, 100);
		bgmVolume = std::clamp(bgm, 0, 100);
		soundVolume = std::clamp(sound, 0, 100);
		SaveSetting(masterVolumeKey, masterVolume);
		SaveSetting(bgmVolumeKey, bgmVolume);
		SaveSetting(soundVolumeKey, soundVolume);
		ApplyVolumes();
		// The website already shows these values
		notifiedVolumes[0] = masterVolume;
		notifiedVolumes[1] = bgmVolume;
		notifiedVolumes[2] = soundVolume;
	}

	void SetVariableSwitchSyncEnabled(bool enabled) {
		variableSwitchSyncEnabled = enabled;
		SaveSetting("Variable and switch synchronization", enabled ? 1 : 0);
		SyncVariableSwitches();
	}

	bool GetVariableSwitchSyncEnabled() {
		return variableSwitchSyncEnabled;
	}

	void LoadAll() {
		for (const SettingItem& item : GetItems()) {
			if (item.type == SettingType::Switch && item.boolTarget) {
				LoadSetting(item.name, item.boolTarget);
			} else if (item.type == SettingType::Range && item.intTarget) {
				LoadSetting(item.name, item.intTarget, item.min, item.max);
			}
		}
		ApplyVolumes();
		volumesLoaded = true;
	}

	const std::vector<SettingItem>& GetItems() {
		static const std::vector<SettingItem> items = {
			{ masterVolumeKey, "Volume of all game sound", SettingType::Range, nullptr, &masterVolume, 0, 100, 5 },
			{ bgmVolumeKey, "Volume of the background music", SettingType::Range, nullptr, &bgmVolume, 0, 100, 5 },
			{ soundVolumeKey, "Volume of the sound effects", SettingType::Range, nullptr, &soundVolume, 0, 100, 5 },
			{ "SFX sync", "Lets you hear sound effects that other players produce", SettingType::Switch, &sfxSync },
			{ "Player collision", "Prevents your player from moving through other players", SettingType::Switch, &playerCollision },
			{ "SFX distance", "Maximum distance at which you can hear players", SettingType::Range, nullptr, &sfxDistance, 4, 32, 1 },
			{ "SFX volume", "Volume of the sound effects that other players produce", SettingType::Range, nullptr, &sfxVolume, 0, 100, 2 },
			{ "Event movement synchronisation", "Lets you and other players see NPCs at same positions", SettingType::Switch, &npcSync },
			{ "Own nametag", "Lets you see your own nametag", SettingType::Switch, &drawOwnNametag },
			{ "Nametags", "Lets you see usernames of the players in game", SettingType::Switch, &drawOtherNametags },
			{ "Nametags system sync", "Render nametags with system colors that player is using", SettingType::Switch, &nametagSystemSync },
			//{ "Global chat", "Toggle global chat visibility", SettingType::Action, nullptr, nullptr, 0, 0, 1, &ToggleGlobalChatVisibility },
			{ "Reconnect", "Disconnect, clear players & connect again", SettingType::Action, nullptr, nullptr, 0, 0, 1, &Reconnect },
			{ "Chat bubbles", "Show sent messages above players who sent them", SettingType::Switch, &chatBubbles },
			{ "Typing status animation", "Show animated dots above players who are typing, and share yours", SettingType::Switch, &typingStatusAnimation },
			{ "Chat bubble show frames", "How long chat bubble should stay before fading away", SettingType::Range, nullptr, &chatBubbleFramesBeforeFade, 20, 240, 20 },
			{ "Chat bubble fade frames", "How long does it take chat bubble to fade", SettingType::Range, nullptr, &chatBubbleFadeFrames, 0, 240, 20 },
			{ "Chat bubble float speed", "How fast should chat bubble float up", SettingType::Range, nullptr, &chatBubbleFloatSpeed, 0, 16, 1 },
			{ "Chat bubble max length", "Max characters per chat bubble before truncating", SettingType::Range, nullptr, &maxChatBubbleLength, 16, 512, 8 },
			{ "Chat bubble max line length", "Max characters per chat bubble line before wrapping", SettingType::Range, nullptr, &maxChatBubbleWidthBeforeWrapping, 16, 256, 8 },
			{ "Join messages", "Show info messages about players connecting to the game", SettingType::Switch, &joinMessages},
			{ "Offscreen arrows", "Show arrows at screen edges pointing to offscreen players", SettingType::Switch, &offscreenArrows },
			{ "Teleport directions", "Show the destination of teleport events", SettingType::Switch, &teleportDirections },
			{ "Map teleport labels", "Show teleport destination names on the map", SettingType::Switch, &mapTeleportLabels },
			{ "Path debugging", "Show path distances on passable tiles and X on impassable tiles", SettingType::Switch, &pathDebugging },
			{ "Map and tile info", "Show the current map ID and your tile coordinates", SettingType::Switch, &mapInfoDisplay },
			{ "Event IDs", "Show each event's ID above the event", SettingType::Switch, &eventIds },
			{ "Click to walk", "Click or tap the map to walk there; double click to use what is there", SettingType::Switch, &clickToWalk },
			{ "Log variable and switch changes", "Log variable and switch changes to chat", SettingType::Switch, &logVariableSwitchChanges },
			{ "Variable and switch synchronization", "Synchronize whitelisted variables and switches with other players", SettingType::Switch, &variableSwitchSyncEnabled }
		};
		return items;
	}

	ActionResult HandleAction(const SettingItem& item, Input::InputButton action) {
		switch (item.type) {
		case SettingType::Switch:
			if (item.boolTarget) {
				*item.boolTarget = !*item.boolTarget;
				SaveSetting(item.name, (int)*item.boolTarget);
				if (item.boolTarget == &variableSwitchSyncEnabled) {
					SyncVariableSwitches();
				}
			}
			return ActionResult::Handled;
		case SettingType::Range: {
			if (!item.intTarget) {
				return ActionResult::Handled;
			}
			if (action == Input::InputButton::LEFT) {
				*item.intTarget -= item.step;
			} else if (action == Input::InputButton::RIGHT) {
				*item.intTarget += item.step;
			}

			ActionResult result = (*item.intTarget < item.min || *item.intTarget > item.max) ? ActionResult::Buzzer : ActionResult::Cursor;

			if (*item.intTarget > item.max) *item.intTarget = item.max;
			if (*item.intTarget < item.min) *item.intTarget = item.min;

			SaveSetting(item.name, *item.intTarget);
			if (item.intTarget == &masterVolume || item.intTarget == &bgmVolume || item.intTarget == &soundVolume) {
				ApplyVolumes();
				NotifyVolumes();
			}
			return result;
		}
		case SettingType::Action:
			return (item.action && item.action(action)) ? ActionResult::Handled : ActionResult::Buzzer;
		}
		return ActionResult::Handled;
	}

	namespace {
		struct SettingTranslation {
			const char* name;
			const char* help;
		};

		std::string currentLanguage = "en";

		std::string NormalizeLanguage(const std::string& lang) {
			std::string code;
			for (char c : lang) {
				if (c == '-' || c == '_') break;
				code.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
			}
			if (code == "es" || code == "ru") {
				return code;
			}
			return "en";
		}

		const std::unordered_map<std::string, std::unordered_map<std::string, SettingTranslation>>& GetTranslations() {
			static const std::unordered_map<std::string, std::unordered_map<std::string, SettingTranslation>> translations = {
				{ "en", {
					{ "Game SFX volume", { "SFX volume", "Volume of the sound effects" } },
					{ "SFX volume", { "Players SFX volume", "Volume of the sound effects that other players produce" } }
				} },
				{ "es", {
					{ "Master volume", { "Volumen general", "Volumen de todo el sonido del juego" } },
					{ "BGM volume", { "Volumen de música", "Volumen de la música de fondo" } },
					{ "Game SFX volume", { "Volumen de SFX", "Volumen de los efectos de sonido" } },
					{ "SFX sync", { "Sincronizar SFX", "Te permite oír los efectos de sonido de otros jugadores" } },
					{ "Player collision", { "Colisión de jugadores", "Impide que tu personaje atraviese a otros jugadores" } },
					{ "SFX distance", { "Distancia de SFX", "Distancia máxima a la que puedes oír a otros jugadores" } },
					{ "SFX volume", { "Volumen de SFX de jugadores", "Volumen de los efectos de sonido de otros jugadores" } },
					{ "Event movement synchronisation", { "Sincronizar movimiento NPC", "Permite que tú y otros jugadores vean los NPC en el mismo lugar" } },
					{ "Own nametag", { "Nombre propio", "Te permite ver tu propio nombre" } },
					{ "Nametags", { "Nombres de jugadores", "Te permite ver los nombres de los jugadores en el juego" } },
					{ "Nametags system sync", { "Color de sistema en nombres", "Muestra los nombres con los colores del sistema de cada jugador" } },
					{ "Reconnect", { "Reconectar", "Desconectarse, limpiar jugadores y conectar de nuevo" } },
					{ "Chat bubbles", { "Burbujas de chat", "Muestra los mensajes sobre los jugadores que los enviaron" } },
					{ "Typing status animation", { "Animación de escritura", "Muestra puntos animados al escribir y comparte tu estado" } },
					{ "Chat bubble show frames", { "Duración de burbuja (frames)", "Cuánto tiempo permanece la burbuja antes de desvanecerse" } },
					{ "Chat bubble fade frames", { "Desvanecido burbuja (frames)", "Cuánto tarda en desvanecerse la burbuja de chat" } },
					{ "Chat bubble float speed", { "Velocidad de burbuja", "Qué tan rápido sube la burbuja de chat" } },
					{ "Chat bubble max length", { "Longitud máx. de burbuja", "Máximo de caracteres por burbuja antes de recortar" } },
					{ "Chat bubble max line length", { "Ancho máx. línea burbuja", "Máximo de caracteres por línea antes del salto de línea" } },
					{ "Join messages", { "Mensajes de conexión", "Muestra avisos cuando otros jugadores se conectan al juego" } },
					{ "Offscreen arrows", { "Flechas fuera de pantalla", "Muestra flechas en los bordes hacia jugadores fuera de pantalla" } },
					{ "Teleport directions", { "Direcciones de teletransporte", "Muestra el destino de los eventos de teletransporte" } },
					{ "Map teleport labels", { "Nombres de teletransporte en mapa", "Muestra los nombres de destino de los teletransportes en el mapa" } },
					{ "Path debugging", { "Depuración de rutas", "Muestra distancias alcanzables y casillas no transitables" } },
					{ "Map and tile info", { "Información de mapa y casilla", "Muestra el ID del mapa actual y tus coordenadas de casilla" } },
					{ "Event IDs", { "IDs de eventos", "Muestra el ID de cada evento encima del evento" } },
					{ "Click to walk", { "Clic para caminar", "Haz clic o toca el mapa para caminar; doble clic para usar lo que hay" } },
					{ "Log variable and switch changes", { "Registrar cambios de variables e interruptores", "Registra en el chat los cambios de variables e interruptores" } },
					{ "Variable and switch synchronization", { "Sincronizar variables e interruptores", "Sincroniza las variables e interruptores permitidos con otros jugadores" } }
				} },
				{ "ru", {
					{ "Master volume", { "Общая громкость", "Громкость всего звука игры" } },
					{ "BGM volume", { "Громкость музыки", "Громкость фоновой музыки" } },
					{ "Game SFX volume", { "Громкость звуков", "Громкость звуковых эффектов" } },
					{ "SFX sync", { "Синхр. звуков (SFX)", "Позволяет слышать звуковые эффекты других игроков" } },
					{ "Player collision", { "Столкновение игроков", "Не даёт вашему персонажу проходить сквозь других игроков" } },
					{ "SFX distance", { "Дальность звуков", "Максимальная дистанция слышимости звуков игроков" } },
					{ "SFX volume", { "Громкость звуков игроков", "Громкость звуковых эффектов других игроков" } },
					{ "Event movement synchronisation", { "Синхр. движения NPC", "Вы и другие игроки видите NPC в одних и тех же местах" } },
					{ "Own nametag", { "Своё имя", "Позволяет видеть своё имя над персонажем" } },
					{ "Nametags", { "Имена игроков", "Позволяет видеть имена игроков в игре" } },
					{ "Nametags system sync", { "Цвета системы в именах", "Отображать имена с цветами системной темы каждого игрока" } },
					{ "Reconnect", { "Переподключиться", "Отключиться, очистить игроков и подключиться снова" } },
					{ "Chat bubbles", { "Облачка чата", "Показывать сообщения над отправившими их игроками" } },
					{ "Typing status animation", { "Анимация набора текста", "Показывать точки при наборе текста и делиться своим статусом" } },
					{ "Chat bubble show frames", { "Показ облачка (кадры)", "Как долго облачко чата остаётся видимым до исчезновения" } },
					{ "Chat bubble fade frames", { "Затухание облачка (кадры)", "Сколько кадров занимает затухание облачка чата" } },
					{ "Chat bubble float speed", { "Скорость всплытия облачка", "С какой скоростью облачко чата всплывает вверх" } },
					{ "Chat bubble max length", { "Макс. длина облачка", "Максимум символов в облачке чата до обрезки" } },
					{ "Chat bubble max line length", { "Макс. длина строки облачка", "Максимум символов в строке облачка до переноса" } },
					{ "Join messages", { "Сообщения о входе", "Показывать уведомления о подключении игроков к игре" } },
					{ "Offscreen arrows", { "Стрелки за экраном", "Показывать стрелки у краёв экрана к игрокам вне экрана" } },
					{ "Teleport directions", { "Направления телепортации", "Показывать место назначения событий телепортации" } },
					{ "Map teleport labels", { "Подписи телепортов на карте", "Показывать названия мест назначения телепортов на карте" } },
					{ "Path debugging", { "Отладка пути", "Показывать достижимые расстояния и непроходимые клетки" } },
					{ "Map and tile info", { "Информация о карте и клетке", "Показывать ID карты и координаты вашей клетки" } },
					{ "Event IDs", { "ID событий", "Показывать ID каждого события над ним" } },
					{ "Click to walk", { "Ходьба по клику", "Нажмите на карту, чтобы идти туда; двойной клик — использовать то, что там" } },
					{ "Log variable and switch changes", { "Журнал изменений переменных и переключателей", "Отображать изменения переменных и переключателей в чате" } },
					{ "Variable and switch synchronization", { "Синхронизация переменных и переключателей", "Синхронизировать разрешённые переменные и переключатели с другими игроками" } }
				} }
			};
			return translations;
		}

		const SettingTranslation* FindTranslation(const std::string& key) {
			const auto& all = GetTranslations();
			auto langIt = all.find(currentLanguage);
			if (langIt == all.end()) {
				return nullptr;
			}
			auto itemIt = langIt->second.find(key);
			if (itemIt == langIt->second.end()) {
				return nullptr;
			}
			return &itemIt->second;
		}
	}

	void SetLanguage(const std::string& lang) {
		currentLanguage = NormalizeLanguage(lang);
	}

	const std::string& GetLanguage() {
		return currentLanguage;
	}

	void SyncLanguage() {
#ifdef __EMSCRIPTEN__
		const char* lang = emscripten_run_script_string(
			"(function(){"
			"try{"
			"if(window.parent&&window.parent.EasyRPGMultiplayer&&typeof window.parent.EasyRPGMultiplayer.getLanguage==='function'){"
			"var l=window.parent.EasyRPGMultiplayer.getLanguage();if(l)return l;"
			"}"
			"}catch(e){}"
			"try{var s=window.localStorage.getItem('site-language');if(s)return s;}catch(e){}"
			"try{if(window.parent&&window.parent.document&&window.parent.document.documentElement&&window.parent.document.documentElement.lang)return window.parent.document.documentElement.lang;}catch(e){}"
			"return 'en';"
			"})()"
		);
		SetLanguage(lang ? lang : "en");
#endif
	}

	std::string GetItemName(const SettingItem& item) {
		if (const SettingTranslation* tr = FindTranslation(item.name)) {
			return tr->name;
		}
		return item.name;
	}

	std::string GetItemHelp(const SettingItem& item) {
		if (const SettingTranslation* tr = FindTranslation(item.name)) {
			return tr->help;
		}
		return item.help;
	}

	std::string GetSwitchText(bool value) {
		if (currentLanguage == "es") {
			return value ? "[SÍ]" : "[NO]";
		}
		if (currentLanguage == "ru") {
			return value ? "[ВКЛ]" : "[ВЫКЛ]";
		}
		return value ? "[ON]" : "[OFF]";
	}
}