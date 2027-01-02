#include "doctest.h"
#include "async_handler.h"
#include "multiplayer/packets/spritepacket.h"
#include "multiplayer/packets/soundpacket.h"
#include "multiplayer/packets/systempacket.h"
#include "multiplayer/packets/customframespacket.h"
#include <cstring>
#include <vector>

TEST_SUITE_BEGIN("ResourcePackets");

TEST_CASE("DeterministicResourceIds") {
	std::unordered_map<std::string, std::string> mappingA = {
		{"charset/zebra", "CharSet/Zebra.xyz"},
		{"charset/alpha", "CharSet/alpha.xyz"},
		{"charset/mid", "CharSet/Mid.xyz"},
		{"sound/bell", "Sound/Bell.wav"},
		{"sound/alarm", "Sound/Alarm.wav"},
		{"system/original", "System/Original.xyz"},
		{"faceset/hero", "FaceSet/Hero.xyz"},
	};

	std::unordered_map<std::string, std::string> mappingB = {
		{"faceset/hero", "FaceSet/Hero.xyz"},
		{"system/original", "System/Original.xyz"},
		{"sound/alarm", "Sound/Alarm.wav"},
		{"charset/mid", "CharSet/Mid.xyz"},
		{"sound/bell", "Sound/Bell.wav"},
		{"charset/alpha", "CharSet/alpha.xyz"},
		{"charset/zebra", "CharSet/Zebra.xyz"},
	};

	AsyncHandler::BuildResourceIndex(mappingA);
	const uint16_t a_alpha = AsyncHandler::GetResourceId("charset", "Alpha");
	const uint16_t a_mid = AsyncHandler::GetResourceId("charset", "mid");
	const uint16_t a_zebra = AsyncHandler::GetResourceId("charset", "ZEBRA");
	const uint16_t a_alarm = AsyncHandler::GetResourceId("sound", "alarm");
	const uint16_t a_bell = AsyncHandler::GetResourceId("sound", "Bell");
	const uint16_t a_sys = AsyncHandler::GetResourceId("system", "Original");
	const uint16_t a_face = AsyncHandler::GetResourceId("faceset", "Hero");

	REQUIRE_EQ(a_alpha, 1);
	REQUIRE_EQ(a_mid, 2);
	REQUIRE_EQ(a_zebra, 3);
	REQUIRE_EQ(a_alarm, 1);
	REQUIRE_EQ(a_bell, 2);
	REQUIRE_EQ(a_sys, 1);
	REQUIRE_EQ(a_face, 1);
	REQUIRE_EQ(AsyncHandler::GetResourceId("charset", ""), 0);
	REQUIRE_EQ(AsyncHandler::GetResourceId("charset", "nonexistent"), 0);

	// Rebuilding from differently ordered map produces identical IDs
	AsyncHandler::BuildResourceIndex(mappingB);
	REQUIRE_EQ(AsyncHandler::GetResourceId("charset", "alpha"), a_alpha);
	REQUIRE_EQ(AsyncHandler::GetResourceId("charset", "mid"), a_mid);
	REQUIRE_EQ(AsyncHandler::GetResourceId("charset", "zebra"), a_zebra);
	REQUIRE_EQ(AsyncHandler::GetResourceId("sound", "alarm"), a_alarm);
	REQUIRE_EQ(AsyncHandler::GetResourceId("sound", "bell"), a_bell);
	REQUIRE_EQ(AsyncHandler::GetResourceId("system", "original"), a_sys);
	REQUIRE_EQ(AsyncHandler::GetResourceId("faceset", "hero"), a_face);

	REQUIRE_EQ(AsyncHandler::GetResourceName("charset", a_alpha), "alpha");
	REQUIRE_EQ(AsyncHandler::GetResourceName("charset", a_zebra), "zebra");
	REQUIRE_EQ(AsyncHandler::GetResourceName("charset", 0), "");
	REQUIRE_EQ(AsyncHandler::GetResourceName("charset", 999), "");
}

TEST_CASE("SpriteSoundSystemCustomFramesPackets") {
	std::unordered_map<std::string, std::string> mapping = {
		{"charset/hero", "CharSet/Hero.xyz"},
		{"charset/ib", "CharSet/ib.xyz"},
		{"sound/bell", "Sound/Bell.wav"},
		{"system/original", "System/Original.xyz"},
	};
	AsyncHandler::BuildResourceIndex(mapping);

	// SpritePacket: 3 LSB = index (0..7), upper 21 bits = charset resource ID (3 bytes total)
	REQUIRE_EQ(sizeof(ISpritePacket), sizeof(IDataPacket) + 3);
	for (unsigned int idx = 0; idx < 8; ++idx) {
		OSpritePacket out("Ib", idx);
		const uint32_t packed =
			static_cast<uint32_t>(out.packed[0]) |
			(static_cast<uint32_t>(out.packed[1]) << 8) |
			(static_cast<uint32_t>(out.packed[2]) << 16);
		REQUIRE_EQ(packed & 0x7, idx);
		REQUIRE_EQ(packed >> 3, 2); // "ib" is 2nd after "hero"
		REQUIRE_EQ(AsyncHandler::GetResourceName("charset", packed >> 3), "ib");
	}

	// SoundPacket
	REQUIRE_EQ(sizeof(ISoundPacket), sizeof(IDataPacket) + 3 + sizeof(uint16_t));
	lcf::rpg::Sound se;
	se.name = "Bell";
	se.volume = 80;
	se.tempo = 100;
	se.balance = 50;
	OSoundPacket outSound(se);
	REQUIRE_EQ(outSound.soundId, 1);
	REQUIRE_EQ(AsyncHandler::GetResourceName("sound", outSound.soundId), "bell");

	// SystemPacket
	REQUIRE_EQ(sizeof(ISystemPacket), sizeof(IDataPacket) + sizeof(uint16_t));
	OSystemPacket outSys("Original");
	REQUIRE_EQ(outSys.systemId, 1);
	REQUIRE_EQ(AsyncHandler::GetResourceName("system", outSys.systemId), "original");

	// CustomFramesPacket round-trip
	std::vector<CustomFrame> frames;
	for (int i = 0; i < CustomFrameSet::kDirectionalFrames; ++i) {
		frames.push_back(CustomFrame{i % CustomFrameSet::kColumns, i / CustomFrameSet::kColumns});
	}
	OCustomFramesPacket outFrames("Hero", frames, true);
	std::vector<unsigned char> wire(sizeof(IDataPacket) + (outFrames.ByteLength() - sizeof(ODataPacket)), 0);
	std::memcpy(wire.data() + sizeof(IDataPacket),
		reinterpret_cast<const unsigned char*>(&outFrames) + sizeof(ODataPacket),
		outFrames.ByteLength() - sizeof(ODataPacket));

	std::string parsedSheet;
	std::vector<CustomFrame> parsedFrames;
	bool parsedDirectional = false;
	REQUIRE(ParseCustomFramesPacket(wire.data(), static_cast<int>(wire.size()), parsedSheet, parsedFrames, parsedDirectional));
	REQUIRE_EQ(parsedSheet, "hero");
	REQUIRE(parsedDirectional);
	REQUIRE_EQ(parsedFrames.size(), frames.size());
}

TEST_SUITE_END();
