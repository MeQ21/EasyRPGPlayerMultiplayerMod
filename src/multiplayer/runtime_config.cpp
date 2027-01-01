#include "runtime_config.h"

#include <cstdlib>
#include <cstring>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#ifdef __EMSCRIPTEN__
std::string getGameName()
{
	const char* result = emscripten_run_script_string(
		"new URLSearchParams(window.location.search).get('game') || ''"
	);
	return result ? result : "";
}

bool IsIntegratedChatEnabled()
{
	const char* result = emscripten_run_script_string(
		"new URLSearchParams(window.location.search).has('integrated-chat') ? '1' : '0'"
	);
	return result && std::strcmp(result, "1") == 0;
}

std::string getServerURL()
{
	const char* result = emscripten_run_script_string("window.parent.getServerURL()");
	return result ? result : "";
}

Credentials getCredentials()
{
	Credentials creds;
	const char* authToken = emscripten_run_script_string(
		"window.parent.EasyRPGMultiplayer.getAuthToken ? window.parent.EasyRPGMultiplayer.getAuthToken() : ''"
	);
	if (authToken && std::strlen(authToken) > 0) {
		creds.authToken = authToken;
	}

	const char* accountIdStr = emscripten_run_script_string(
		"window.parent.EasyRPGMultiplayer.getAccountId ? window.parent.EasyRPGMultiplayer.getAccountId() : ''"
	);
	if (accountIdStr && std::strlen(accountIdStr) > 0) {
		creds.accountId = std::strtoull(accountIdStr, nullptr, 10);
	}

	const char* accountType = emscripten_run_script_string(
		"window.parent.EasyRPGMultiplayer.getAccountType ? window.parent.EasyRPGMultiplayer.getAccountType() : ''"
	);
	if (accountType && std::strlen(accountType) > 0) {
		creds.accountType = accountType;
	}

	const char* username = emscripten_run_script_string(
		"window.parent.EasyRPGMultiplayer.getUsername ? window.parent.EasyRPGMultiplayer.getUsername() : ''"
	);
	if (username && std::strlen(username) > 0) {
		creds.username = username;
	}

	const char* guestUuid = emscripten_run_script_string(
		"window.parent.EasyRPGMultiplayer.getGuestUuid ? window.parent.EasyRPGMultiplayer.getGuestUuid() : ''"
	);
	if (guestUuid && std::strlen(guestUuid) > 0) {
		creds.guestUuid = guestUuid;
	}

	return creds;
}
#else
std::string getGameName()
{
	/*TO-DO: implement*/
	return "yumenikki";
}

std::string getServerURL()
{
	return "ws://localhost:4040";
}

Credentials getCredentials()
{
	return Credentials();
}

bool IsIntegratedChatEnabled()
{
	return false;
}
#endif
