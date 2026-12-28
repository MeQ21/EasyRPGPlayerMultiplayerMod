#include <iostream>
#include <cstring>
#include <vector>
#include <limits>
#include <utility>
#include "connection.h"
#include "output.h"
#include "packets/basepacket.h"
#include "packets/datapacket.h"
#include "multiplayercharacter.h"
#include "packets/connectpacket.h"
#include "packets/inmappacket.h"
#include "packets/disconnectpacket.h"
#include "datapacketshandler.h"
#include "init.h"
#include "multiplayerstate.h"
#include "multiplayerparty.h"
#include "credentials.h"
#include "chat_integrated.h"
#ifdef __EMSCRIPTEN__
#include <emscripten/websocket.h>
EMSCRIPTEN_WEBSOCKET_T emsocket;

EM_BOOL onEmOpen(int eventType, const EmscriptenWebSocketOpenEvent *websocketEvent, void *userData) {
	return EM_TRUE;
}

EM_BOOL onEmClose(int eventType, const EmscriptenWebSocketCloseEvent *websocketEvent, void *userData) {
	emscripten_websocket_deinitialize();
	return EM_TRUE;
}

EM_BOOL onEmMessage(int eventType, const EmscriptenWebSocketMessageEvent *websocketEvent, void *userData) {
	onMessage(websocketEvent->data, websocketEvent->numBytes);
	return EM_TRUE;
}

#else
#include <queue>
#include <mutex>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXUserAgent.h>

ix::WebSocket* webSocketPtr;
std::queue<std::pair<unsigned char*, unsigned int>> packetQ;
std::mutex packetQLock;
#endif

Credentials g_credentials;

namespace
{
	constexpr unsigned int batchingFrames = 6;
	constexpr size_t maxBatchBytes = 1024 * 1024;
	constexpr size_t maxBatchRecords = 0xffff;

	struct PendingDataPacket
	{
		unsigned char flags;
		unsigned short slot;
		std::vector<unsigned char> payload;
	};

	std::vector<PendingDataPacket> pendingDataPackets;
	unsigned int batchingFrameCounter = 0;

	unsigned short ReadUint16LE(const unsigned char* data)
	{
		return static_cast<unsigned short>(data[0] | (static_cast<unsigned short>(data[1]) << 8));
	}

	unsigned int ReadUint32LE(const unsigned char* data)
	{
		return static_cast<unsigned int>(data[0])
			| (static_cast<unsigned int>(data[1]) << 8)
			| (static_cast<unsigned int>(data[2]) << 16)
			| (static_cast<unsigned int>(data[3]) << 24);
	}

	uint64_t ReadUint64LE(const unsigned char* data)
	{
		uint64_t value = 0;
		for (unsigned int i = 0; i < 8; ++i) {
			value |= static_cast<uint64_t>(data[i]) << (i * 8);
		}
		return value;
	}

	void SendRawMessage(unsigned char* data, unsigned int byteLength)
	{
		#ifdef __EMSCRIPTEN__
		unsigned short readyState = 0;
		if (emsocket != 0 &&
			emscripten_websocket_get_ready_state(emsocket, &readyState) == EMSCRIPTEN_RESULT_SUCCESS &&
			readyState == 1) {
			emscripten_websocket_send_binary(emsocket, data, byteLength);
		}
		#else
		if (webSocketPtr) {
			webSocketPtr->sendBinary(ix::IXWebSocketSendData(
				reinterpret_cast<char*>(data), byteLength));
		} else {
			Output::Debug("[Multiplayer] Cannot send multiplayer packet before the WebSocket is initialized");
		}
		#endif
	}

	void ClearPendingDataPackets()
	{
		pendingDataPackets.clear();
		batchingFrameCounter = 0;
	}

	void FlushPendingDataPackets()
	{
		if (pendingDataPackets.empty()) {
			return;
		}

		#ifdef __EMSCRIPTEN__
		unsigned short readyState = 0;
		if (emsocket == 0 ||
			emscripten_websocket_get_ready_state(emsocket, &readyState) != EMSCRIPTEN_RESULT_SUCCESS ||
			readyState != 1) {
			Output::Debug("[Multiplayer] Discarding queued multiplayer data because the WebSocket is not open");
			ClearPendingDataPackets();
			return;
		}
		#else
		if (!webSocketPtr) {
			Output::Debug("[Multiplayer] Cannot send multiplayer batch before the WebSocket is initialized");
			ClearPendingDataPackets();
			return;
		}
		#endif

		size_t packetIndex = 0;
		while (packetIndex < pendingDataPackets.size()) {
			std::vector<unsigned char> batch;
			batch.push_back(1);
			size_t batchRecordCount = 0;

			while (packetIndex < pendingDataPackets.size() && batchRecordCount < maxBatchRecords) {
				const PendingDataPacket& first = pendingDataPackets[packetIndex];
				const size_t availableBytes = maxBatchBytes - batch.size();
				if (availableBytes < 4) {
					break;
				}

				size_t groupEnd = packetIndex;
				size_t groupBytes = 4;
				while (
					groupEnd < pendingDataPackets.size() &&
					groupEnd - packetIndex < 255 &&
					batchRecordCount + groupEnd - packetIndex < maxBatchRecords) {
					const PendingDataPacket& packet = pendingDataPackets[groupEnd];
					if (packet.flags != first.flags || packet.slot != first.slot) {
						break;
					}
					const size_t recordBytes = sizeof(uint16_t) + packet.payload.size();
					if (groupBytes + recordBytes > availableBytes) {
						break;
					}
					groupBytes += recordBytes;
					++groupEnd;
				}

				if (groupEnd == packetIndex) {
					break;
				}

				const size_t groupCount = groupEnd - packetIndex;
				batch.push_back(first.flags);
				batch.push_back(static_cast<unsigned char>(first.slot & 0xff));
				batch.push_back(static_cast<unsigned char>((first.slot >> 8) & 0xff));
				batch.push_back(static_cast<unsigned char>(groupCount));
				for (size_t i = packetIndex; i < groupEnd; ++i) {
					const PendingDataPacket& packet = pendingDataPackets[i];
					const unsigned short payloadLength = static_cast<unsigned short>(packet.payload.size());
					batch.push_back(static_cast<unsigned char>(payloadLength & 0xff));
					batch.push_back(static_cast<unsigned char>((payloadLength >> 8) & 0xff));
					batch.insert(batch.end(), packet.payload.begin(), packet.payload.end());
				}
				packetIndex = groupEnd;
				batchRecordCount += groupCount;
			}

			if (batch.size() == 1) {
				Output::Debug("[Multiplayer] Unable to encode multiplayer data batch within the message size limit");
				break;
			}
			SendRawMessage(batch.data(), static_cast<unsigned int>(batch.size()));
		}

		pendingDataPackets.clear();
	}

	void UpdatePendingDataPackets()
	{
		if (++batchingFrameCounter >= batchingFrames) {
			batchingFrameCounter = 0;
			FlushPendingDataPackets();
		}
	}

	struct ServerDataRecord
	{
		unsigned short slot;
		unsigned short payloadLength;
		const unsigned char* payload;
	};

	void DispatchServerDataRecords(const IDataPacket& commonHeader, const std::vector<ServerDataRecord>& records)
	{
		for (const ServerDataRecord& record : records) {
			IDataPacket header = commonHeader;
			header.slot = record.slot;
			std::vector<unsigned char> packet(sizeof(IDataPacket) + record.payloadLength);
			std::memcpy(packet.data(), &header, sizeof(header));
			if (record.payloadLength > 0) {
				std::memcpy(packet.data() + sizeof(header), record.payload, record.payloadLength);
			}
			HandleDataPacket(packet.data(), static_cast<int>(packet.size()));
		}
	}

	void HandleServerDataBatch(const unsigned char* data, unsigned int byteLength)
	{
		constexpr size_t commonHeaderSize = sizeof(IDataPacket) - sizeof(unsigned short);
		constexpr size_t countOffset = commonHeaderSize;
		constexpr size_t recordsOffset = countOffset + sizeof(unsigned short);
		if (byteLength < recordsOffset || byteLength > maxBatchBytes) {
			Output::Debug("[Multiplayer] Rejected multiplayer data batch with invalid header");
			return;
		}

		const unsigned short count = ReadUint16LE(data + countOffset);
		if (count == 0) {
			Output::Debug("[Multiplayer] Rejected empty multiplayer data batch");
			return;
		}

		IDataPacket commonHeader{};
		commonHeader.type = data[0];
		commonHeader.scope = data[1];
		commonHeader.ownerId = ReadUint64LE(data + 2);
		commonHeader.mapId = ReadUint32LE(data + 10);

		std::vector<ServerDataRecord> records;
		records.reserve(count);
		size_t offset = recordsOffset;
		for (unsigned int i = 0; i < count; ++i) {
			if (byteLength - offset < 2 * sizeof(unsigned short)) {
				Output::Debug("[Multiplayer] Rejected truncated multiplayer data batch record");
				return;
			}
			ServerDataRecord record;
			record.slot = ReadUint16LE(data + offset);
			record.payloadLength = ReadUint16LE(data + offset + sizeof(unsigned short));
			offset += 2 * sizeof(unsigned short);
			if (record.payloadLength > byteLength - offset) {
				Output::Debug("[Multiplayer] Rejected multiplayer data batch record with invalid payload length");
				return;
			}
			record.payload = data + offset;
			offset += record.payloadLength;
			records.push_back(record);
		}
		if (offset != byteLength) {
			Output::Debug("[Multiplayer] Rejected multiplayer data batch with trailing bytes");
			return;
		}

		DispatchServerDataRecords(commonHeader, records);
	}

	// Unsigned LEB128: 7 bits per byte, the high bit set on every byte but the last
	bool ReadVarint(const unsigned char* data, size_t byteLength, size_t& offset, uint32_t& value)
	{
		value = 0;
		for (unsigned int shift = 0; shift < 32; shift += 7) {
			if (offset >= byteLength) {
				return false;
			}
			const unsigned char byte = data[offset++];
			value |= static_cast<uint32_t>(byte & 0x7f) << shift;
			if ((byte & 0x80) == 0) {
				return true;
			}
		}
		return false;
	}

	// Same records as HandleServerDataBatch with shorter labels: type u8, scope u8, owner u64,
	// room varint, count varint, then per record slot varint, length varint, data
	void HandleServerCompactDataBatch(const unsigned char* data, unsigned int byteLength)
	{
		constexpr size_t ownerEnd = 2 + sizeof(uint64_t);
		if (byteLength < ownerEnd || byteLength > maxBatchBytes) {
			Output::Debug("[Multiplayer] Rejected compact multiplayer data batch with invalid header");
			return;
		}
		IDataPacket commonHeader{};
		commonHeader.type = IPacketType::mdata;
		commonHeader.scope = data[1];
		commonHeader.ownerId = ReadUint64LE(data + 2);
		size_t offset = ownerEnd;
		uint32_t mapId = 0;
		uint32_t count = 0;
		if (!ReadVarint(data, byteLength, offset, mapId) || !ReadVarint(data, byteLength, offset, count)
				|| count == 0 || count > maxBatchRecords) {
			Output::Debug("[Multiplayer] Rejected compact multiplayer data batch with invalid header");
			return;
		}
		commonHeader.mapId = mapId;

		std::vector<ServerDataRecord> records;
		records.reserve(count);
		for (uint32_t i = 0; i < count; ++i) {
			uint32_t slot = 0;
			uint32_t payloadLength = 0;
			if (!ReadVarint(data, byteLength, offset, slot) || !ReadVarint(data, byteLength, offset, payloadLength)
					|| slot > std::numeric_limits<unsigned short>::max()
					|| payloadLength > std::numeric_limits<unsigned short>::max()
					|| payloadLength > byteLength - offset) {
				Output::Debug("[Multiplayer] Rejected compact multiplayer data batch record");
				return;
			}
			ServerDataRecord record;
			record.slot = static_cast<unsigned short>(slot);
			record.payloadLength = static_cast<unsigned short>(payloadLength);
			record.payload = data + offset;
			offset += payloadLength;
			records.push_back(record);
		}
		if (offset != byteLength) {
			Output::Debug("[Multiplayer] Rejected compact multiplayer data batch with trailing bytes");
			return;
		}

		DispatchServerDataRecords(commonHeader, records);
	}
}

void onMessageAsync(unsigned char* data, unsigned int byteLength) 
{
	#ifndef __EMSCRIPTEN__
	packetQLock.lock();
	unsigned char* msgcopy = new unsigned char[byteLength];
	memcpy(msgcopy, data, byteLength);
	packetQ.push({msgcopy, byteLength});
	packetQLock.unlock();
	#endif
}

void Connect(std::string url, std::string game, Credentials credentials) 
{
	ClearPendingDataPackets();
	g_credentials = credentials;
	// proto=2: this game reads the compact data packets and chat messages of any length
	std::string connectionURL = url + "?game=" + game + "&proto=2";
	#ifdef __EMSCRIPTEN__
	if (emsocket != 0) {
		emscripten_websocket_deinitialize();
		emsocket = 0;
	}
	//create emscripten WS//
	EmscriptenWebSocketCreateAttributes ws_attrs = {
		connectionURL.c_str(),
		"binary",
		EM_TRUE
	};

	emsocket = emscripten_websocket_new(&ws_attrs);
	emscripten_websocket_set_onopen_callback(emsocket, NULL, onEmOpen);

	emscripten_websocket_set_onclose_callback(emsocket, NULL, onEmClose);
	emscripten_websocket_set_onmessage_callback(emsocket, NULL, onEmMessage);
	#else
	ix::initNetSystem();
	webSocketPtr = new ix::WebSocket();
	ix::WebSocket& webSocket = *webSocketPtr;
	webSocket.setUrl(connectionURL.c_str());
	webSocket.setHandshakeTimeout(5);
	webSocket.disablePerMessageDeflate();
	
	if (!g_credentials.authToken.empty()) {
		webSocket.setExtraHeaders({{"Cookie", "auth_token=" + g_credentials.authToken}});
	}
	
	Output::Debug("[Multiplayer] Multiplayer Setting WebSocket callbacks.");
	webSocket.setOnMessageCallback([](const ix::WebSocketMessagePtr& msg)
		{
			if (msg->type == ix::WebSocketMessageType::Message)
			{
				onMessageAsync((unsigned char*)(msg->str.c_str()), msg->str.length());
			}
			else if (msg->type == ix::WebSocketMessageType::Open)
			{
				Output::Debug("[Multiplayer] Multiplayer WebSocket open.");
			}
			else if (msg->type == ix::WebSocketMessageType::Error)
			{
				if(msg->errorInfo.http_status)
					Output::Debug("[Multiplayer] IXWebSocket error: {}", msg->errorInfo.reason);
				else
					Output::Debug("[Multiplayer] {}", "Unknow IXWebSocket error");
			} 
			else if(msg->type == ix::WebSocketMessageType::Close) 
			{
				Output::Debug("[Multiplayer] Multiplayer WebSocket connection closed: {}.", msg->closeInfo.reason);
			}
		}
	);

	Output::Debug("[Multiplayer] Multiplayer Starting WebSocket.");
	webSocket.start();
	#endif
}

int reconnectTimeout = 200;
const int sendStateTimeout = 60;
int sendStateTimeoutCounter = sendStateTimeout;
#ifdef __EMSCRIPTEN__
bool wasConnected = false;
bool sentInitialState = false;
#endif

void ConnectionUpdate() 
{
	if (!IsMultiplayerStarted()) {
		return;
	}
	#ifndef __EMSCRIPTEN__
	while (true) 
	{
		std::pair<unsigned char*, unsigned int> packetPair = {0,0};
		packetQLock.lock();
		if(packetQ.size() == 0) 
		{
			packetQLock.unlock();
			break;
		}
		packetPair = packetQ.front();
		packetQ.pop();
		packetQLock.unlock();

		onMessage(packetPair.first, packetPair.second);
		delete[] packetPair.first;
	}
	#else
	unsigned short readyState = 0;

	if (emsocket != 0 &&
		emscripten_websocket_get_ready_state(emsocket, &readyState)
			== EMSCRIPTEN_RESULT_SUCCESS &&
		readyState == 1) 
	{
		if (!wasConnected) {
			Chat_Integrated::setStatusConnection(true);
			EM_ASM({
				window.parent.EasyRPGMultiplayer.setConnection(true);
			});
			wasConnected = true;
			sendStateTimeoutCounter = sendStateTimeout;
			sentInitialState = false;
		}
		if (!sentInitialState) {
			if (sendStateTimeoutCounter > 0) {
				sendStateTimeoutCounter--;
			}
			if (sendStateTimeoutCounter <= 0) {
				if (getCurrentMapId() >= 0) {
					ChangeMap(getCurrentMapId());
				}
				sendAllSettings();
				sendConnectionNotification();
				sentInitialState = true;
			}
		}
	}
	else 
	{
		if (wasConnected) {
			Chat_Integrated::setStatusConnection(false);
			wasConnected = false;
		}
		reconnectTimeout--;
		if(reconnectTimeout <= 0) 
		{
			if (emsocket != 0) {
				emscripten_websocket_deinitialize();
				emsocket = 0;
			}
			Connect(getServerURL(), getGameName(), g_credentials);
			reconnectTimeout = 300;
			EM_ASM({
				window.parent.EasyRPGMultiplayer.setConnection(false);
			});
		}
	}
	#endif
	UpdatePendingDataPackets();
	MultiplayerParty::Update();
}

void FlushMessages()
{
	batchingFrameCounter = 0;
	FlushPendingDataPackets();
}

void sendMessage(unsigned char* data, unsigned int byteLength) 
{
	if (!IsMultiplayerStarted()) {
		return;
	}
	if (!data || byteLength == 0) {
		Output::Debug("[Multiplayer] Rejected empty multiplayer outgoing packet");
		return;
	}

	if (data[0] == 1) {
		if (byteLength < 4) {
			Output::Debug("[Multiplayer] Rejected multiplayer data packet with invalid header");
			return;
		}
		const unsigned int payloadLength = byteLength - 4;
		if (payloadLength > std::numeric_limits<unsigned short>::max()) {
			Output::Debug("[Multiplayer] Rejected multiplayer data packet with payload exceeding the 16-bit wire limit");
			return;
		}
		PendingDataPacket packet;
		packet.flags = data[1];
		packet.slot = ReadUint16LE(data + 2);
		packet.payload.assign(data + 4, data + byteLength);
		pendingDataPackets.push_back(std::move(packet));
		return;
	}

	FlushPendingDataPackets();
	SendRawMessage(data, byteLength);
}

namespace
{
	// Connect, in-map, and disconnect packets include the recipient room.
	struct RoomPacketInfo
	{
		uint64_t accountId = 0;
		unsigned int mapId = 0;
	};

	bool ReadRoomPacket(const unsigned char* data, unsigned int byteLength, RoomPacketInfo& info)
	{
		static_assert(sizeof(ConnectPacket) == sizeof(InMapPacket) && sizeof(InMapPacket) == sizeof(DisconnectPacket),
			"connect, inmap and disconnect packets share one layout");
		if(byteLength != sizeof(InMapPacket))
		{
			return false;
		}
		InMapPacket packet;
		memcpy(&packet, data, byteLength);
		info.accountId = packet.accountId;
		info.mapId = packet.mapId;
		return true;
	}

	// Packets can arrive after we moved to another room (they were sent while we
	// were still in the old one). The room they carry tells those apart.
	bool IsForOtherRoom(const RoomPacketInfo& info)
	{
		return info.mapId != getCurrentMapId();
	}
}

void onMessage(unsigned char* data, unsigned int byteLength)
{
	if(byteLength < sizeof(IncomingPacket))
	{
		Output::Debug("[Multiplayer] Rejected multiplayer packet with invalid header");
		return;
	}
	IncomingPacket packet;
	memcpy(&packet, data, sizeof(packet));
	switch (packet.type)
	{
	case IPacketType::connect:
	case IPacketType::inmap:
	{
		RoomPacketInfo info;
		if(!ReadRoomPacket(data, byteLength, info)) return;
		if(IsForOtherRoom(info)) return;
		MultiplayerCharacter::MakeCharacter(info.accountId);
	}
	break;

	case IPacketType::disconnect:
	{
		RoomPacketInfo info;
		if(!ReadRoomPacket(data, byteLength, info)) return;
		// Someone leaving the room we already left: nobody to remove here
		if(IsForOtherRoom(info)) return;
		MultiplayerCharacter::RemovePlayer(info.accountId);
	}
	break;

	case IPacketType::mdata:
	{
		HandleServerDataBatch(data, byteLength);
	}
	break;

	case IPacketType::mdataCompact:
	{
		HandleServerCompactDataBatch(data, byteLength);
	}
	break;
	
	case IPacketType::id: 
	{
		if (byteLength >= 9) {
			MultiplayerParty::SetOwnPlayerId(ReadUint64LE(data + 1));
		}
	}
	break;

	}
}

void ConnectionClose()
{
	ClearPendingDataPackets();
	#ifdef __EMSCRIPTEN__
	if (emsocket != 0) {
		emscripten_websocket_deinitialize();
		emsocket = 0;
	}
	wasConnected = false;
	sentInitialState = false;
	reconnectTimeout = 200;
	#else
	if (webSocketPtr) {
		webSocketPtr->stop();
	}
	#endif
}

void ConnectionReconnect()
{
	ClearPendingDataPackets();
	#ifdef __EMSCRIPTEN__
	// Closes the sockets, ConnectionUpdate opens a new connection
	emscripten_websocket_deinitialize();
	#else
	if (webSocketPtr) {
		webSocketPtr->stop();
		webSocketPtr->start();
	}
	#endif
}