#include "level_pack.hpp"

#include <climits>
#include <zlib.h>

namespace gdc {
namespace {

constexpr size_t kMaxUnpackedBytes = 32u * 1024u * 1024u;
constexpr size_t kMaxPackedBytes = 16u * 1024u * 1024u;

int b64Value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

}  // namespace

bool looksLikeLevelString(std::string const& value) {
    if (value.empty()) return false;
    return value.find(';') != std::string::npos || value.rfind("kS", 0) == 0 || value.rfind("kA", 0) == 0;
}

std::string gzipCompress(std::string const& raw) {
    if (raw.size() > kMaxUnpackedBytes) return {};
    // zlib avail_in is uInt. On Android32 that is 32-bit, so reject sizes that
    // would truncate instead of compressing a silently shortened buffer.
    if (raw.size() > static_cast<size_t>(UINT_MAX)) return {};
    z_stream strm{};
    if (deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return {};
    }
    strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(raw.data()));
    strm.avail_in = static_cast<uInt>(raw.size());
    std::string out;
    out.reserve(raw.size() / 2 + 64);
    char buf[4096];
    int ret = Z_OK;
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buf);
        strm.avail_out = sizeof(buf);
        ret = deflate(&strm, Z_FINISH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            deflateEnd(&strm);
            return {};
        }
        size_t produced = sizeof(buf) - strm.avail_out;
        if (out.size() + produced > kMaxPackedBytes) {
            deflateEnd(&strm);
            return {};
        }
        out.append(buf, produced);
    } while (ret != Z_STREAM_END);
    deflateEnd(&strm);
    return out;
}

std::string gzipDecompress(std::string const& gz) {
    if (gz.empty() || gz.size() > kMaxPackedBytes) return {};
    if (gz.size() > static_cast<size_t>(UINT_MAX)) return {};
    z_stream strm{};
    if (inflateInit2(&strm, 15 + 32) != Z_OK) return {};
    strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(gz.data()));
    strm.avail_in = static_cast<uInt>(gz.size());
    std::string out;
    char buf[4096];
    int ret = Z_OK;
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buf);
        strm.avail_out = sizeof(buf);
        uInt availInBefore = strm.avail_in;
        uInt availOutBefore = strm.avail_out;
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&strm);
            return {};
        }
        size_t produced = sizeof(buf) - strm.avail_out;
        if (out.size() + produced > kMaxUnpackedBytes) {
            inflateEnd(&strm);
            return {};
        }
        out.append(buf, produced);
        if (ret != Z_STREAM_END && strm.avail_in == availInBefore && strm.avail_out == availOutBefore) {
            inflateEnd(&strm);
            return {};
        }
        if (ret != Z_STREAM_END && strm.avail_in == 0 && produced == 0) {
            inflateEnd(&strm);
            return {};
        }
    } while (ret != Z_STREAM_END);
    inflateEnd(&strm);
    return out;
}

std::string base64UrlEncode(std::string const& raw) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((raw.size() + 2) / 3) * 4);
    int val = 0, valb = -6;
    for (unsigned char c : raw) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kTable[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(kTable[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

std::string base64UrlDecode(std::string const& input) {
    std::string in = input;
    if (in.size() > kMaxPackedBytes) return {};
    std::string cleaned;
    cleaned.reserve(in.size());
    for (unsigned char c : in) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        cleaned.push_back(static_cast<char>(c));
    }
    while (!cleaned.empty() && cleaned.back() == '=') cleaned.pop_back();
    std::string out;
    out.reserve((cleaned.size() * 3) / 4 + 4);
    int val = 0, valb = -8;
    for (unsigned char c : cleaned) {
        int d = b64Value(c);
        if (d < 0) return {};
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

std::string packLevelString(std::string const& raw) {
    try {
        if (raw.empty() || !looksLikeLevelString(raw)) return {};
        auto gz = gzipCompress(raw);
        if (gz.empty()) return {};
        auto packed = base64UrlEncode(gz);
        if (packed.empty() || packed.rfind("H4sI", 0) != 0) return {};
        if (unpackPackedLevelString(packed) != raw) return {};
        return packed;
    } catch (...) {
        return {};
    }
}

std::string unpackPackedLevelString(std::string const& stored) {
    try {
        if (stored.empty()) return {};
        if (looksLikeLevelString(stored) && stored.find("H4sI") != 0) return stored;
        auto inflated = gzipDecompress(base64UrlDecode(stored));
        if (looksLikeLevelString(inflated)) return inflated;
        return {};
    } catch (...) {
        return {};
    }
}

}  // namespace gdc
