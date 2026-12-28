// Gzip + URL-safe Base64 packing for Geometry Dash 2.2091 local level strings.
// Standalone C++ with zlib only (no Geode), so unit tests can round-trip levels.
#pragma once

#include <string>

namespace gdc {

// True when `value` already looks like an unpacked GD level string.
bool looksLikeLevelString(std::string const& value);

std::string gzipCompress(std::string const& raw);
std::string gzipDecompress(std::string const& gz);
std::string base64UrlEncode(std::string const& raw);
std::string base64UrlDecode(std::string const& in);

// Pack an unpacked level string as gzip + URL-safe Base64 (starts with "H4sI").
// Returns empty on failure. Never throws.
std::string packLevelString(std::string const& raw);

// Unpack a stored m_levelString. Accepts already-unpacked strings, gzip+Base64,
// and standard Base64. Returns empty on failure. Never throws.
std::string unpackPackedLevelString(std::string const& stored);

}  // namespace gdc
