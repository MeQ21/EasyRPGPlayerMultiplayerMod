#include <cstdint>
#include <string>

struct IDataPacket;

void HandleDataPacket(unsigned char* packet, int byteLength);
void ShowSystemMessage(const std::string& message);
void ShowConnectionInfo(uint64_t accountId, bool joined);