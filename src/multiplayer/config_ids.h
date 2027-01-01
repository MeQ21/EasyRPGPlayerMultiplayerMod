#pragma once

#include <cstdint>
#include <limits>
#include <nlohmann/json.hpp>

namespace MultiplayerConfig {

inline bool ReadPositiveId(const nlohmann::json& value, int& id)
{
	if (!value.is_number_integer()) {
		return false;
	}
	if (value.is_number_unsigned()) {
		const uint64_t unsignedId = value.get<uint64_t>();
		if (unsignedId == 0 || unsignedId > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
			return false;
		}
		id = static_cast<int>(unsignedId);
		return true;
	}
	const int64_t signedId = value.get<int64_t>();
	if (signedId < 1 || signedId > std::numeric_limits<int>::max()) {
		return false;
	}
	id = static_cast<int>(signedId);
	return true;
}

}
