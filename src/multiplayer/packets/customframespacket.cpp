#include "customframespacket.h"
#include "../../async_handler.h"
#include <algorithm>
#include <cstring>

OCustomFramesPacket::OCustomFramesPacket(const std::string& sheet, const std::vector<CustomFrame>& frame_list, bool directional)
{
	this->flags = DataPacketFlag::broadcastForMap | DataPacketFlag::saveForPlayer;
	this->slot = DataPacketSlot::customframes;
	this->directional = 0;
	this->sheetId = 0;
	memset(this->frames, 0, sizeof(this->frames));

	const uint32_t rawId = sheet.empty() ? 0 : AsyncHandler::GetResourceId("charset", sheet);
	const uint16_t resolvedId = rawId > 0xFFFF ? 0 : static_cast<uint16_t>(rawId);
	const size_t count = (resolvedId == 0) ? 0 : std::min<size_t>(frame_list.size(), CustomFrameSet::kMaxFrames);
	this->count = static_cast<uint8_t>(count);
	if (count == 0)
	{
		return;
	}
	this->sheetId = resolvedId;
	this->directional = (directional && count == CustomFrameSet::kDirectionalFrames) ? 1 : 0;
	for (size_t i = 0; i < count; i++)
	{
		this->frames[i] = static_cast<unsigned char>(frame_list[i].row * CustomFrameSet::kColumns + frame_list[i].col);
	}
}

unsigned int OCustomFramesPacket::ByteLength() const
{
	const size_t headerLength = sizeof(OCustomFramesPacket) - sizeof(this->frames);
	return static_cast<unsigned int>(headerLength + this->count);
}

bool ParseCustomFramesPacket(const unsigned char* data, int byteLength, std::string& sheet, std::vector<CustomFrame>& frames, bool& directional)
{
	const int headerLength = static_cast<int>(sizeof(ICustomFramesPacket) - sizeof(unsigned char) * CustomFrameSet::kMaxFrames);
	if (!data || byteLength < headerLength)
	{
		return false;
	}
	ICustomFramesPacket packet;
	memset(&packet, 0, sizeof(packet));
	memcpy(&packet, data, std::min<size_t>(static_cast<size_t>(byteLength), sizeof(packet)));

	const int count = packet.count;
	if (count > CustomFrameSet::kMaxFrames)
	{
		return false;
	}
	if (byteLength != headerLength + count)
	{
		return false;
	}

	std::vector<CustomFrame> parsed;
	std::string parsedSheet;
	const bool parsedDirectional = count == CustomFrameSet::kDirectionalFrames && packet.directional != 0;
	if (count > 0)
	{
		parsedSheet = AsyncHandler::GetResourceName("charset", packet.sheetId);
		if (parsedSheet.empty())
		{
			return false;
		}
		for (int i = 0; i < count; i++)
		{
			CustomFrame frame;
			frame.col = packet.frames[i] % CustomFrameSet::kColumns;
			frame.row = packet.frames[i] / CustomFrameSet::kColumns;
			if (!CustomFrameSet::IsValid(frame))
			{
				return false;
			}
			parsed.push_back(frame);
		}
	}
	sheet = std::move(parsedSheet);
	frames = std::move(parsed);
	directional = parsedDirectional;
	return true;
}
