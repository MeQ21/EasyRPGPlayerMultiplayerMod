#include "datapacket.h"
#pragma pack(push)
#pragma pack(1)
struct IJumpPacket : IDataPacket 
{
	unsigned short part0;
	unsigned char part1;
};

struct OJumpPacket : ODataPacket
{
	unsigned short part0;
	unsigned char part1;

	OJumpPacket(unsigned int x, unsigned int y, unsigned int covered)
	{
		part0 = 0;
		part1 = 0;
		this->slot = DataPacketSlot::jump;
		this->flags = DataPacketFlag::broadcastForMap;
		x &= 0b111111111u;
		y &= 0b111111111u;
		covered &= 1u;
		part0 |= x;
		part0 |= (y & 0b001111111u) << 9u;
		part1 |= y >> 7u;
		part1 |= covered << 2u;
	}
};

#pragma pack(pop)

inline void unpackIJumpPacket(
	unsigned int& x,
	unsigned int& y,
	unsigned int& covered,
	const IJumpPacket& packet
)
{
	x = packet.part0 & 0b111111111u;
	y = ((packet.part0 >> 9u) & 0b001111111u)
		| ((packet.part1 & 0b00000011u) << 7u);
	covered = (packet.part1 >> 2u) & 1u;
}