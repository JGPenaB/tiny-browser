// Curve25519 for the Web Cryptography API's Ed25519 and X25519: the X25519 function (RFC 7748, 5) and Ed25519 keys,
// signatures and their verification (RFC 8032, 5.1), on 32-byte little-endian strings. SHA-512 is the caller's.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace tb::curve25519 {

using Sha512 = std::function<std::vector<uint8_t>(const std::vector<uint8_t>&)>;

// X25519(k, u): the scalar clamped, the u-coordinate's top bit ignored; the result can be all zeros (a small-order u)
void x25519(const uint8_t k[32], const uint8_t u[32], uint8_t out[32]);
void x25519Public(const uint8_t k[32], uint8_t out[32]);  // X25519(k, 9)

// An Ed25519 private key is its 32-byte seed
void ed25519Public(const uint8_t seed[32], uint8_t pub[32], const Sha512& sha);
void ed25519Sign(const uint8_t seed[32], const std::vector<uint8_t>& message, uint8_t sig[64], const Sha512& sha);
// As the Web Cryptography API has it: false for a public key or an R that is not a point's canonical encoding or is
// of small order, or an S of L or more; else the cofactorless equation [S]B = R + [k]A
bool ed25519Verify(const uint8_t pub[32], const std::vector<uint8_t>& message, const uint8_t sig[64], const Sha512& sha);

}  // namespace tb::curve25519
