#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tb {

// The formats of WHATWG Compression: raw DEFLATE (RFC 1951), zlib (RFC 1950) and gzip (RFC 1952)
enum { kDeflateRaw = 0, kDeflate = 1, kGzip = 2 };
// The data a compressed stream holds; false when it is not a well-formed stream of that format, its checksum
// does not match or something follows it
bool inflate_data(const uint8_t* p, size_t n, int format, std::vector<uint8_t>& out);
std::vector<uint8_t> deflate_data(const uint8_t* p, size_t n, int format);

}  // namespace tb
