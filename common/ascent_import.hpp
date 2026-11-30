// Moves the calling mod's lines of every Save\world_<name>.ascent into that world's options.
// Called from the mod's start: before Server.exe loads its world. Include after windows.h.
//
// A world is left alone when it has no database (the record of a deleted world: its name may be used again) or when the mod
// already has an options file there (the world has its values; an old record must not replace them).
#pragma once
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "ascent_record.hpp"
#include "kyubu.hpp"

namespace ascent_record {

inline std::string utf8(const std::wstring& wide) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? static_cast<std::size_t>(n) : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

inline bool file_there(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// `convert` as in take_lines. `mod_id` is the calling mod's.
template <typename Convert>
void import_records(kyubu::Mod& mod, const char* mod_id, Convert convert) {
    const KyubuApi* api = mod.api();
    if (api->size < offsetof(KyubuApi, world_option_store) + sizeof(void*)) return;
    wchar_t exe[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    std::wstring save(exe, length);
    save.erase(save.find_last_of(L"\\/") + 1);
    save += L"Save\\";
    // the names first: the files are rewritten while they are gone through
    std::vector<std::wstring> records;
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((save + L"world_*.ascent").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return;
    do records.push_back(found.cFileName);
    while (FindNextFileW(search, &found));
    FindClose(search);

    constexpr std::size_t kPrefix = 6, kSuffix = 7;   // "world_", ".ascent"
    for (const std::wstring& file : records) {
        // the search also matches longer extensions ("*.ascent.tmp" by their short names)
        if (file.size() <= kPrefix + kSuffix || file.compare(file.size() - kSuffix, kSuffix, L".ascent") != 0) continue;
        const std::wstring base = save + file.substr(0, file.size() - kSuffix);
        const std::string world = utf8(file.substr(kPrefix, file.size() - kPrefix - kSuffix));
        if (!file_there(base + L".db")) continue;
        if (file_there(base + L".kyubu-options\\" + std::wstring(mod_id, mod_id + std::strlen(mod_id)) + L".toml")) continue;
        FILE* f = _wfopen((save + file).c_str(), L"rb");
        if (!f) continue;
        char text[4096];
        const std::size_t n = std::fread(text, 1, sizeof text, f);
        std::fclose(f);
        if (n == sizeof text) {
            mod.warn("%s: the record of world %s is too long to be one: left as it is", mod_id, world.c_str());
            continue;
        }
        const std::string record(text, n);
        std::string moved;
        const std::string rest = take_lines(record, convert, [&](const Option& o) {
            const KyubuResult r = api->world_option_store(mod.handle(), world.c_str(), mod_id, o.key.c_str(), o.value.c_str());
            if (r != KY_OK) {
                mod.warn("%s: could not move %s of world %s to its options (result %d): it stays in the record", mod_id, o.key.c_str(), world.c_str(),
                         static_cast<int>(r));
                return false;
            }
            moved += (moved.empty() ? "" : ", ") + o.key + " = " + o.value;
            return true;
        });
        if (moved.empty()) continue;
        bool written = false;
        if (rest.empty()) {
            written = DeleteFileW((save + file).c_str()) != 0;
        } else {
            // beside it first, then over it: a failure keeps the other mod's lines
            const std::wstring temp = save + file + L".tmp";
            if (FILE* out = _wfopen(temp.c_str(), L"wb")) {
                const bool whole = std::fwrite(rest.data(), 1, rest.size(), out) == rest.size();
                written = std::fclose(out) == 0 && whole && MoveFileExW(temp.c_str(), (save + file).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
            }
        }
        mod.info("%s: world %s: moved from its record to its options: %s%s", mod_id, world.c_str(), moved.c_str(),
                 written ? "" : " (the record could not be rewritten)");
    }
}

}  // namespace ascent_record
