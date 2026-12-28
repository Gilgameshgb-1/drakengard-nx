/*
 * Drakengard 3 Switch VFS title hook (src/game/mods.cpp).
 *
 * Adapted from dod3-recomp/src/kernel/mods.cpp (desktop launcher/translation UI stripped):
 *   - serve_install(): intercepts /dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3/
 *     SQEX03GAME/{COOKEDSOUND,COOKEDPS3} and serves them directly from the Switch SD disc
 *     tree (game/PS3_GAME/USRDIR/SQEX03GAME/...), eliminating the 5 GiB first-boot install
 *     copy and FAT32 symlink incompatibility.
 *   - Writable small files under BLES00000DATA go to the Switch data folder (gamedata/).
 *   - Optional game/mods/ overlay files are indexed at startup if present.
 */

#include "mods.h"
#include "util.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

extern "C" void (*ps3_vfs_title_hook)(char* path, size_t cap);
extern "C" void cellGame_set_host_path_hook(void (*hook)(char* path, size_t cap));

namespace fs = std::filesystem;

namespace {

std::string s_root;   /* upper-case PS3_VFS_ROOT with '/' */
std::string s_data;   /* writable console data root (sdmc:/switch/drakengard-nx/gamedata) */
std::string s_mods;   /* optional mods folder (sdmc:/switch/drakengard-nx/game/mods) */
std::unordered_map<std::string, std::string> s_mod_tree;
std::atomic<int> s_logged{ 0 };

std::string upper_slash(const std::string& s)
{
    std::string u = s;
    for (char& c : u)
        c = (c == '\\') ? '/' : static_cast<char>(toupper(static_cast<unsigned char>(c)));
    while (u.size() > 1 && u.back() == '/') u.pop_back();
    return u;
}

void log_redirect(std::string_view asked, const std::string& to)
{
    static const bool all = (getenv("DOD3_MODS_LOG") != nullptr);
    if (all || s_logged.fetch_add(1, std::memory_order_relaxed) < 32) {
        fprintf(stderr, "[mods] %.*s -> %s\n",
                static_cast<int>(asked.size()), asked.data(), to.c_str());
    }
}

/* Serve /dev_hdd0/game/BLES00000DATA/... directly from disc tree for COOKEDSOUND/COOKEDPS3,
 * and from s_data for small writable install metadata. */
bool serve_install(char* path, size_t cap, std::string_view rel, size_t root_len)
{
    static constexpr std::string_view kInstall = "/GAME/BLES00000DATA";
    if (!rel.starts_with(kInstall) || (rel.size() > kInstall.size() && rel[kInstall.size()] != '/'))
        return false;

    const std::string asked(path + root_len);
    static constexpr std::string_view kCooked = "/GAME/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3/SQEX03GAME/";
    if (rel.starts_with(kCooked)) {
        const std::string_view sub = rel.substr(kCooked.size());
        for (const std::string_view folder : { std::string_view("COOKEDSOUND"), std::string_view("COOKEDPS3") }) {
            if (sub.starts_with(folder) && (sub.size() == folder.size() || sub[folder.size()] == '/')) {
                const std::string to =
                    std::string(path, root_len) + "/PS3_GAME/USRDIR/SQEX03GAME/" + asked.substr(kCooked.size());
                log_redirect(rel, to);
                snprintf(path, cap, "%s", to.c_str());
                return true;
            }
        }
    }
    if (!s_data.empty()) {
        const std::string to = s_data + asked;
        log_redirect(rel, to);
        snprintf(path, cap, "%s", to.c_str());
        return true;
    }
    return false;
}

void vfs_title_hook(char* path, size_t cap)
{
    if (!path || !cap || s_root.empty()) return;
    char up[1024];
    const size_t n = strlen(path);
    const size_t rn = s_root.size();
    if (n <= rn || n >= sizeof(up)) return;

    for (size_t i = 0; i < n; i++) {
        const char c = path[i];
        up[i] = (c == '\\') ? '/' : static_cast<char>(toupper(static_cast<unsigned char>(c)));
    }
    if (memcmp(up, s_root.data(), rn) != 0 || up[rn] != '/') return;

    const std::string_view rel(up + rn, n - rn);
    if (!s_mod_tree.empty()) {
        if (const auto it = s_mod_tree.find(std::string(rel)); it != s_mod_tree.end()) {
            const std::string to = s_mods + it->second;
            log_redirect(rel, to);
            snprintf(path, cap, "%s", to.c_str());
            return;
        }
    }
    serve_install(path, cap, rel, rn);
}

}  // namespace

void dod3_vfs_data_root(const char* dir)
{
    s_data = dir ? dir : "";
    while (s_data.size() > 1 && (s_data.back() == '/' || s_data.back() == '\\'))
        s_data.pop_back();
}

void dod3_mods_prepare(void)
{
    const char* vfs = getenv("PS3_VFS_ROOT");
    if (!vfs || !*vfs) return;

    s_root = upper_slash(vfs);
    s_mod_tree.clear();

    const fs::path mods_dir = fs::path(vfs) / "mods";
    std::error_code ec;
    if (fs::is_directory(mods_dir, ec)) {
        s_mods = dod3::utf8(mods_dir);
        for (const auto& entry : fs::recursive_directory_iterator(mods_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const fs::path rel = fs::relative(entry.path(), mods_dir, ec);
            if (ec) continue;
            const std::string rel_str = "/" + dod3::utf8(rel);
            s_mod_tree[upper_slash(rel_str)] = rel_str;
        }
    }

    ps3_vfs_title_hook = vfs_title_hook;
    cellGame_set_host_path_hook(vfs_title_hook);
    fprintf(stderr, "[mods] Switch VFS hook active (root=%s, data=%s, mod_files=%zu)\n",
            s_root.c_str(), s_data.empty() ? "(none)" : s_data.c_str(), s_mod_tree.size());
}

bool dod3_dlc_jpvoice(void) { return false; }
