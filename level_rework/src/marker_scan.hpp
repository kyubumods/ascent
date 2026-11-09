// Reads the save marker (marker.hpp) out of a character's per-world position map without loading the character (D6).
// No game access: the caller gives a function that reads game memory, so the test can run it on a map built in the test.
// The map is an MSVC std::map as the game's own lookup (0x44BE10) walks it: the map object holds the head node's address; the head's
// +4 is the root; a node has left at +0, right at +8, an "is nil" byte at +0xD, the key at +0x10 (a u32 seed, then a std::string at
// +0x14: buffer or pointer at +0, size at +0x10, capacity at +0x14 of the string) and the 24-byte value at +0x30.
#pragma once
#include <cstdint>
#include <cstring>

#include "marker.hpp"

namespace level_rework {

enum class MarkerState { none, ok, damaged };   // the same three words as tests/tools/charflag.py

constexpr uint32_t kNodeLeft = 0x00, kNodeRight = 0x08, kNodeIsNil = 0x0D, kNodeSeed = 0x10, kNodeString = 0x14, kNodeValue = 0x30;
constexpr uint32_t kScanMaxNodes = 4096;   // a map of a character holds a few worlds; a bound keeps a damaged tree from looping
constexpr uint32_t kScanMaxDepth = 64;

// `read(address, out, size)` returns true when the bytes were read. `map` is the address of the map object (the player style
// object + 0x1C). Returns `none` when the tree has no entry with the marker's key (or cannot be read), `ok` when the entry's
// value is the bytes of marker_value(), and `damaged` when the entry is there and its value is something else.
template <class Read>
MarkerState scan_marker(Read&& read, uint32_t map) {
    uint32_t head = 0, root = 0;
    if (!map || !read(map, &head, 4) || !head || !read(head + 4, &root, 4)) return MarkerState::none;
    uint32_t stack[kScanMaxDepth];
    uint32_t depth = 0, visited = 0;
    stack[depth++] = root;
    while (depth) {
        const uint32_t node = stack[--depth];
        uint8_t is_nil = 1;
        if (!node || !read(node + kNodeIsNil, &is_nil, 1) || is_nil) continue;
        if (++visited > kScanMaxNodes) return MarkerState::none;
        uint32_t seed = 0, size = 0, capacity = 0;
        if (read(node + kNodeSeed, &seed, 4) && seed == kMarkerSeed && read(node + kNodeString + 0x10, &size, 4) &&
            read(node + kNodeString + 0x14, &capacity, 4) && size == kMarkerNameLength) {
            char name[16] = {};
            uint32_t buffer = node + kNodeString;
            bool have_name = true;
            if (capacity >= 16) have_name = read(node + kNodeString, &buffer, 4);   // a long string keeps a pointer in its first word
            if (have_name && size < sizeof name && read(buffer, name, size) && std::memcmp(name, kMarkerName, size) == 0) {
                uint8_t value[kValueSize] = {};
                if (!read(node + kNodeValue, value, kValueSize)) return MarkerState::damaged;
                const auto want = marker_value();
                return std::memcmp(value, want.data(), kValueSize) == 0 ? MarkerState::ok : MarkerState::damaged;
            }
        }
        uint32_t left = 0, right = 0;
        const bool has_left = read(node + kNodeLeft, &left, 4), has_right = read(node + kNodeRight, &right, 4);
        if (depth + 2 > kScanMaxDepth) return MarkerState::none;
        if (has_right) stack[depth++] = right;
        if (has_left) stack[depth++] = left;
    }
    return MarkerState::none;
}

}  // namespace level_rework
