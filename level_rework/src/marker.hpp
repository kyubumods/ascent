// The save marker of a character made with level_rework (design D6). No game access: this builds the bytes the mod
// hands to the game's per-world position map. The reader of the saved form is tests/tools/charflag_reader.py.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace level_rework {

constexpr uint32_t kMarkerSeed = 0x4B4C5631;   // b"1VLK" little-endian
constexpr char kMarkerName[] = "kyubu-levels";
constexpr std::size_t kMarkerNameLength = sizeof kMarkerName - 1;
constexpr uint32_t kMarkerFormat = 1;

// The map key of character_world_map_index (0x44B9F0): a u32 seed, then an MSVC std::string (buffer at +0, size at +0x10, capacity at
// +0x14 of the string). The name is shorter than 16 characters, so it sits in the string's own buffer and the game copies the key
// into the map node without help from the mod.
constexpr std::size_t kKeySize = 0x1C;
constexpr std::size_t kStringOffset = 4;
static_assert(kMarkerNameLength < 16, "the marker name must fit the string's inline buffer");

inline std::array<uint8_t, kKeySize> marker_key() {
    std::array<uint8_t, kKeySize> key{};
    std::memcpy(key.data(), &kMarkerSeed, 4);
    std::memcpy(key.data() + kStringOffset, kMarkerName, kMarkerNameLength);   // the buffer's NUL is the zero from `key{}`
    const uint32_t size = static_cast<uint32_t>(kMarkerNameLength), capacity = 15;
    std::memcpy(key.data() + kStringOffset + 0x10, &size, 4);
    std::memcpy(key.data() + kStringOffset + 0x14, &capacity, 4);
    return key;
}

// The 24 bytes of the map value: `KLV1`, the format, 16 zero bytes. (The last 16 hold no fingerprint: a level edited by hand is
// caught by the load check, not by the marker.)
constexpr std::size_t kValueSize = 24;
inline std::array<uint8_t, kValueSize> marker_value() {
    std::array<uint8_t, kValueSize> value{};
    std::memcpy(value.data(), "KLV1", 4);
    std::memcpy(value.data() + 4, &kMarkerFormat, 4);
    return value;
}

}  // namespace level_rework
