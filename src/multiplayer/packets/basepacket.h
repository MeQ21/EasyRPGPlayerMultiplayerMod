#pragma once

#pragma pack(push)
#pragma pack(1)
struct IPacketType
{
	enum Type
	{
		connect,
		inmap,
		disconnect,
		mdata,
		id,
		// Data packets with shorter labels (varints), sent to games that connect with ?proto=2
		mdataCompact
	};
};

struct OutgoingPacket
{
	unsigned char type;
};

struct IncomingPacket
{
	unsigned char type;
};
#pragma pack(pop)