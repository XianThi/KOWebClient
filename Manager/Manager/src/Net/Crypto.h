#pragma once

#include <array>
#include <cstdint>
#include <string>

// WebSocket el sıkışması için gerekli minimal SHA1 ve Base64.
std::array<uint8_t, 20> Sha1(const void* data, size_t size);
std::string Base64Encode(const void* data, size_t size);
