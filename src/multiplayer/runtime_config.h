#pragma once

#include <string>
#include "credentials.h"

std::string getGameName();
std::string getServerURL();
Credentials getCredentials();
bool IsIntegratedChatEnabled();
