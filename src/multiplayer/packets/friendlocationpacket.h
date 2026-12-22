#pragma once
#include "datapacket.h"
#pragma pack(push)
#pragma pack(1)
struct OFriendLocationPacket : ODataPacket
{
	unsigned short x;
	unsigned short y;

	OFriendLocationPacket(unsigned int x, unsigned int y)
		: x(static_cast<unsigned short>(x)), y(static_cast<unsigned short>(y))
	{
		flags = 0;
		slot = friendLocationSlot;
	}
};
#pragma pack(pop)
