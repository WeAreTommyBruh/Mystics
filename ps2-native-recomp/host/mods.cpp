#include "mods.hpp"

#include "settings.hpp"
#include "undub.hpp"

#include "ps2/legaia.hpp"
#include "ps2/memory.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace mods {

namespace {

constexpr std::size_t kMostGameFiles = 4096;  // per mod: a mod is a folder of edits, not a second disc

fs::path g_root;
std::vector<Mod> g_mods;         // the page's list: this run's, or a Refresh's
std::set<std::string> g_active;  // the ids this run loaded
std::vector<GameFile> g_files;
std::vector<std::pair<std::string, std::string>> g_settings;  // highest priority first

std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}
std::string lower(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool good_id(const std::string &id) {
    return !id.empty() && id.size() <= 64 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}
// a game file's name part as tools/legaia2_files.py prints it: lower case letters, digits, _ and ~n for a repeated name
bool good_part(const std::string &s) {
    return !s.empty() && s.size() <= 12 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_~") == std::string::npos;
}
bool split_game_path(const std::string &p, std::string &folder, std::string &file) {
    const auto slash = p.find('/');
    if (slash == std::string::npos) return false;
    folder = lower(trim(p.substr(0, slash))), file = lower(trim(p.substr(slash + 1)));
    return good_part(folder) && good_part(file);
}
// "SLUS-20414", "SLUS_204.14", "slus20414": the same game
std::string serial_key(const std::string &s) {
    std::string k;
    for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c))) k += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return k;
}

bool load_patches(const fs::path &path, std::vector<ps2::Patch> &patches, std::string &problem) {
    std::ifstream in(path);
    if (!in) return problem = "patches.txt cannot be read", false;
    const auto number = [](std::string_view word, int base, std::uint64_t &value) {
        if (base == 16 && (word.starts_with("0x") || word.starts_with("0X"))) word.remove_prefix(2);
        const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value, base);
        return error == std::errc{} && end == word.data() + word.size();
    };
    unsigned line_number = 0;
    for (std::string line; std::getline(in, line);) {
        ++line_number;
        std::istringstream row(line.substr(0, line.find('#')));
        std::string timing, address, width, value, extra;
        if (!(row >> timing)) continue;
        std::uint64_t at = 0, bytes = 0, data = 0;
        if (!(row >> address >> width >> value) || row >> extra || (timing != "boot" && timing != "frame") || !number(address, 16, at) ||
            !number(width, 10, bytes) || (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8) || at > ps2::kRamSize - bytes || at % bytes != 0 ||
            !number(value, 16, data) || (bytes < 8 && data >= (std::uint64_t{1} << (8 * bytes))))
            return problem = "patches.txt line " + std::to_string(line_number) + " is not valid", false;
        patches.push_back({static_cast<std::uint8_t>(timing == "frame"), static_cast<std::uint8_t>(bytes), static_cast<std::uint32_t>(at), data});
    }
    return true;
}

// [settings]: the gameplay settings a mod may set, and whether a value is one of them
bool good_setting(const std::string &key, const std::string &value) {
    const std::string v = lower(value);
    const bool on_off = v == "on" || v == "off" || v == "true" || v == "false" || v == "1" || v == "0";
    if (key == "random_encounters" || key == "always_escape") return on_off;
    if (key == "party_size") return v == "1" || v == "2" || v == "3";
    if (key == "exp_multiplier") {
        char *end = nullptr;
        const double x = std::strtod(v.c_str(), &end);
        return end && *end == 0 && x >= 0 && x <= 10;
    }
    return false;
}

// a mod's folder: its manifest, what it has, and whether it can load at all (the checks that need no other mod)
Mod read_mod(const fs::path &dir, const std::string &id) {
    Mod m;
    m.id = id;
    m.name = id;
    std::error_code ec;
    const fs::path manifest = dir / "mod.ini";
    std::string section;
    const auto fail = [&](Mod::State s, std::string why) {
        if (m.status == Mod::ok) m.status = s, m.problem = std::move(why);
    };
    if (fs::is_regular_file(manifest, ec)) {
        m.manifest = true;
        std::ifstream in(manifest);
        unsigned n = 0;
        for (std::string line; std::getline(in, line);) {
            ++n;
            line = trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            if (line.front() == '[' && line.back() == ']') {
                section = lower(trim(line.substr(1, line.size() - 2)));
                if (section != "mod" && section != "files" && section != "settings") fail(Mod::invalid, "mod.ini: unknown section [" + section + "]");
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos) {
                fail(Mod::invalid, "mod.ini line " + std::to_string(n) + " has no =");
                continue;
            }
            const std::string key = lower(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
            if (section.empty() || section == "mod") {
                if (key == "name") m.name = value;
                else if (key == "author") m.author = value;
                else if (key == "version") m.version = value;
                else if (key == "description") m.description = value;
                else if (key == "game") m.game = value;
                else if (key == "mystics_min") m.min_mystics = value;
                else if (key == "mystics_max") m.max_mystics = value;
                else if (key == "requires" || key == "conflicts") {
                    std::istringstream list(value);
                    for (std::string item; std::getline(list, item, ',');) {
                        item = trim(item);
                        if (item.empty()) continue;
                        if (key == "conflicts") {
                            m.conflicts.push_back(item);
                            continue;
                        }
                        Dependency d;  // "other-mod" or "other-mod >= 1.2"
                        const auto ge = item.find(">=");
                        d.id = trim(item.substr(0, ge));
                        if (ge != std::string::npos) d.min_version = trim(item.substr(ge + 2));
                        if (!good_id(d.id)) fail(Mod::invalid, "mod.ini: requires names no mod folder: " + d.id);
                        m.needs.push_back(d);
                    }
                } else
                    fail(Mod::invalid, "mod.ini: unknown key " + key);
            } else if (section == "settings") {
                if (!good_setting(key, value)) fail(Mod::invalid, "mod.ini [settings]: " + key + " = " + value + " is not a setting a mod can set");
                else m.settings.emplace_back(key, value);
            } else if (section == "files") {
                std::string folder, file;
                if (!split_game_path(key, folder, file)) {
                    fail(Mod::invalid, "mod.ini [files]: " + key + " is not a game file (folder/file)");
                    continue;
                }
                GameFile g{folder, file, {}, {}, {}, id};
                if (value.rfind("game:", 0) == 0) {
                    if (!split_game_path(value.substr(5), g.alias_folder, g.alias_file)) fail(Mod::invalid, "mod.ini [files]: " + value + " is not a game file");
                } else {
                    const fs::path p = dir / ps2::os::path(value);
                    if (!fs::is_regular_file(p, ec)) fail(Mod::invalid, "mod.ini [files]: " + value + " is missing");
                    g.path = ps2::os::utf8(p);
                }
                ++m.files;
            }
        }
    }
    if (m.name.empty()) m.name = id;
    m.has_patches = fs::is_regular_file(dir / "patches.txt", ec);
    m.has_textures = fs::is_regular_file(dir / "textures_index.tsv", ec);
    // files/<folder>/<file>
    const fs::path files = dir / "files";
    if (fs::is_directory(files, ec))
        for (const auto &folder : fs::directory_iterator(files, ec)) {
            if (!folder.is_directory(ec)) continue;
            for (const auto &file : fs::directory_iterator(folder.path(), ec)) {
                if (!file.is_regular_file(ec)) continue;
                const std::string f = ps2::os::utf8(folder.path().filename()), n = ps2::os::utf8(file.path().filename());
                if (!good_part(lower(f)) || !good_part(lower(n))) {
                    fail(Mod::invalid, "files/" + f + "/" + n + " is not a game file's name (see tools/legaia2_files.py)");
                    continue;
                }
                if (++m.files > kMostGameFiles) {
                    fail(Mod::invalid, "more than " + std::to_string(kMostGameFiles) + " game files");
                    break;
                }
            }
        }
    if (!m.has_patches && !m.has_textures && !m.files && m.settings.empty()) fail(Mod::invalid, "nothing in it: no textures, patches, files or settings");
    // A mod that names no game is for the USA version. Textures and settings fit both versions; addresses and game files only their own.
    const bool pal = ps2::legaia::is_pal(pcsettings::standalone().serial);
    const std::string usa = "SLUS-20414", eu = "SLES-50891", made_for = m.game.empty() ? usa : m.game, game = pal ? eu : usa;
    if (serial_key(made_for) != serial_key(game)) {
        if (serial_key(made_for) != serial_key(pal ? usa : eu)) fail(Mod::incompatible, "made for " + made_for + ", not " + game);
        else if (m.has_patches || m.files) fail(Mod::incompatible, std::string("its ") + (m.has_patches ? "patches" : "game files") + " are for " + made_for + ", not " + game);
    }
    const std::string me = mystics_version();
    if (!me.empty() && !m.min_mystics.empty() && compare_versions(me, m.min_mystics) < 0) fail(Mod::incompatible, "needs Mystics " + m.min_mystics + " or newer");
    if (!me.empty() && !m.max_mystics.empty() && compare_versions(me, m.max_mystics) > 0) fail(Mod::incompatible, "made for Mystics up to " + m.max_mystics);
    return m;
}

std::vector<std::string> read_enabled(const fs::path &root) {
    std::vector<std::string> ids;
    std::ifstream list(root / "enabled.txt");
    for (std::string line; std::getline(list, line);) {
        const std::string id = trim(line.substr(0, line.find('#')));
        if (id.empty()) continue;
        if (!good_id(id)) {
            std::fprintf(stderr, "[mods] enabled.txt: not a mod folder name: %s\n", id.c_str());
            continue;
        }
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    }
    return ids;
}

}  // namespace

std::string Mod::what() const {
    std::vector<std::string> parts;
    if (has_textures) parts.push_back("textures");
    if (files) parts.push_back(std::to_string(files) + (files == 1 ? " game file" : " game files"));
    if (has_patches) parts.push_back("patches");
    if (!settings.empty()) parts.push_back("settings");
    std::string s;
    for (const auto &p : parts) s += (s.empty() ? "" : ", ") + p;
    return s;
}

std::string mystics_version() { return pcsettings::standalone().source_tag; }

int compare_versions(const std::string &a, const std::string &b) {
    const auto parts = [](std::string s) {
        if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(0, 1);
        std::vector<long> p;
        std::istringstream in(s);
        for (std::string x; std::getline(in, x, '.');) p.push_back(std::strtol(x.c_str(), nullptr, 10));
        return p;
    };
    auto pa = parts(a), pb = parts(b);
    const std::size_t n = std::max(pa.size(), pb.size());
    pa.resize(n), pb.resize(n);
    for (std::size_t i = 0; i < n; ++i)
        if (pa[i] != pb[i]) return pa[i] < pb[i] ? -1 : 1;
    return 0;
}

std::vector<Mod> scan(const fs::path &root) {
    std::vector<Mod> all;
    std::error_code ec;
    const std::vector<std::string> order = read_enabled(root);
    if (fs::is_directory(root, ec))
        for (const auto &entry : fs::directory_iterator(root, ec)) {
            if (!entry.is_directory(ec)) continue;
            const std::string id = ps2::os::utf8(entry.path().filename());
            if (!good_id(id)) {
                std::fprintf(stderr, "[mods] %s: not a mod folder name (letters, digits, _ and - only)\n", id.c_str());
                continue;
            }
            all.push_back(read_mod(entry.path(), id));
        }
    for (const std::string &id : order)
        if (std::none_of(all.begin(), all.end(), [&](const Mod &m) { return m.id == id; })) {
            Mod m;  // listed but not there: shown so it can be turned off
            m.id = m.name = id;
            m.status = Mod::invalid;
            m.problem = "the folder is missing";
            all.push_back(m);
        }
    for (Mod &m : all) m.enabled = std::find(order.begin(), order.end(), m.id) != order.end();
    // enabled first, in priority order, then the rest by name
    const auto rank = [&](const Mod &m) {
        const auto at = std::find(order.begin(), order.end(), m.id);
        return at == order.end() ? order.size() : static_cast<std::size_t>(at - order.begin());
    };
    std::sort(all.begin(), all.end(), [&](const Mod &a, const Mod &b) {
        const std::size_t ra = rank(a), rb = rank(b);
        if (ra != rb) return ra < rb;
        return lower(a.name) < lower(b.name);
    });
    // conflicts: a lower-priority mod that conflicts with one already accepted (either side may say so) is left out
    std::vector<const Mod *> accepted;
    for (Mod &m : all) {
        if (!m.enabled || m.status != Mod::ok) continue;
        for (const Mod *a : accepted) {
            const bool says = std::find(m.conflicts.begin(), m.conflicts.end(), a->id) != m.conflicts.end() ||
                              std::find(a->conflicts.begin(), a->conflicts.end(), m.id) != a->conflicts.end();
            if (says) {
                m.status = Mod::conflict;
                m.problem = "conflicts with " + a->name + ", which comes first";
                break;
            }
        }
        if (m.status == Mod::ok) accepted.push_back(&m);
    }
    // dependencies, until nothing changes: a mod whose requirement is not loading cannot load either
    for (bool changed = true; changed;) {
        changed = false;
        for (Mod &m : all) {
            if (m.status != Mod::ok) continue;
            for (const Dependency &d : m.needs) {
                const auto dep = std::find_if(all.begin(), all.end(), [&](const Mod &x) { return x.id == d.id; });
                std::string why;
                if (dep == all.end()) why = "needs the mod " + d.id + ", which is not installed";
                else if (!d.min_version.empty() && compare_versions(dep->version, d.min_version) < 0)
                    why = "needs " + dep->name + " " + d.min_version + " or newer (" + (dep->version.empty() ? "no version" : dep->version) + " installed)";
                else if (m.enabled && !dep->enabled) why = "needs " + dep->name + " enabled";
                else if (m.enabled && dep->status != Mod::ok) why = "needs " + dep->name + ", which cannot load";
                if (!why.empty()) {
                    m.status = Mod::missing_dependency;
                    m.problem = why;
                    changed = true;
                    break;
                }
            }
        }
    }
    return all;
}

void load(const fs::path &root) {
    g_root = root;
    g_mods = scan(root);
    g_active.clear(), g_files.clear(), g_settings.clear();
    std::vector<std::vector<ps2::Patch>> patch_sets;
    std::size_t loaded = 0;
    for (Mod &m : g_mods) {
        if (!m.enabled) continue;
        if (m.status != Mod::ok) {
            std::fprintf(stderr, "[mods] skipped %s: %s\n", m.id.c_str(), m.problem.c_str());
            continue;
        }
        const fs::path dir = root / m.id;
        std::vector<ps2::Patch> patches;
        if (m.has_patches) {
            std::string problem;
            if (!load_patches(dir / "patches.txt", patches, problem)) {
                m.status = Mod::failed, m.problem = problem;
                std::fprintf(stderr, "[mods] skipped %s: %s\n", m.id.c_str(), problem.c_str());
                continue;
            }
        }
        if (m.has_textures) ps2::g_options.mod_texture_indexes.push_back(ps2::os::utf8(dir / "textures_index.tsv"));
        // its game files: those of mod.ini [files] (read again: the scan keeps counts only), then files/<folder>/<file>
        std::error_code ec;
        std::ifstream in(dir / "mod.ini");
        std::string section;
        for (std::string line; std::getline(in, line);) {
            line = trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            if (line.front() == '[') {
                section = lower(trim(line.substr(1, line.size() - 2)));
                continue;
            }
            const auto eq = line.find('=');
            if (section != "files" || eq == std::string::npos) continue;
            const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
            GameFile g{{}, {}, {}, {}, {}, m.id};
            split_game_path(key, g.folder, g.file);
            if (value.rfind("game:", 0) == 0) split_game_path(value.substr(5), g.alias_folder, g.alias_file);
            else g.path = ps2::os::utf8(dir / ps2::os::path(value));
            g_files.push_back(g);
        }
        if (fs::is_directory(dir / "files", ec))
            for (const auto &folder : fs::directory_iterator(dir / "files", ec)) {
                if (!folder.is_directory(ec)) continue;
                for (const auto &file : fs::directory_iterator(folder.path(), ec))
                    if (file.is_regular_file(ec))
                        g_files.push_back({lower(ps2::os::utf8(folder.path().filename())), lower(ps2::os::utf8(file.path().filename())), ps2::os::utf8(file.path()), {}, {}, m.id});
            }
        for (const auto &s : m.settings) g_settings.push_back(s);
        patch_sets.push_back(std::move(patches));
        m.active = true;
        g_active.insert(m.id);
        ++loaded;
        std::fprintf(stderr, "[mods] enabled %s%s%s (%s)\n", m.name.c_str(), m.version.empty() ? "" : " ", m.version.c_str(), m.what().c_str());
    }
    // The highest-priority mod is first in the list, so its writes go last
    for (auto it = patch_sets.rbegin(); it != patch_sets.rend(); ++it) ps2::g_options.patches.insert(ps2::g_options.patches.end(), it->begin(), it->end());
    // two mods with the same game file: the first (higher priority) one serves it
    std::set<std::string> seen;
    std::vector<GameFile> kept;
    for (const GameFile &g : g_files) {
        if (seen.insert(g.folder + "/" + g.file).second) kept.push_back(g);
        else std::fprintf(stderr, "[mods] %s/%s of %s is left out: a mod before it in enabled.txt replaces it too\n", g.folder.c_str(), g.file.c_str(), g.mod.c_str());
    }
    g_files = std::move(kept);
    std::vector<undub::FileOverride> files;
    for (const GameFile &g : g_files)
        files.push_back({g.folder, g.file, g.path, g.alias_folder.empty() ? std::string() : g.alias_folder + "/" + g.alias_file, g.mod});
    undub::set_files(std::move(files), [](const std::string &mod, const std::string &why) { report(mod, why); });
    if (loaded || !g_mods.empty()) std::fprintf(stderr, "[mods] %zu of %zu mods loaded from %s\n", loaded, g_mods.size(), ps2::os::utf8(root).c_str());
}

const fs::path &root() { return g_root; }
const std::vector<GameFile> &game_files() { return g_files; }

void report(const std::string &mod, const std::string &problem) {
    std::fprintf(stderr, "[mods] %s: %s\n", mod.c_str(), problem.c_str());
    for (Mod &m : g_mods)
        if (m.id == mod && m.status == Mod::ok) m.status = Mod::failed, m.problem = problem;
}

bool setting(const std::string &key, std::string &value) {
    for (const auto &[k, v] : g_settings)
        if (k == key) return value = v, true;
    return false;
}

const std::vector<Mod> &loaded() { return g_mods; }

const std::vector<Mod> &refresh() {
    std::vector<Mod> now = scan(g_root);
    for (Mod &m : now) {
        m.active = g_active.count(m.id) != 0;
        const auto before = std::find_if(g_mods.begin(), g_mods.end(), [&](const Mod &x) { return x.id == m.id; });
        if (m.active && before != g_mods.end() && before->status == Mod::failed) m.status = before->status, m.problem = before->problem;
    }
    // the page's rows stay where they were (a mod turned on or off keeps its place under the cursor); new folders go after them
    std::stable_sort(now.begin(), now.end(), [&](const Mod &a, const Mod &b) {
        const auto place = [&](const Mod &m) {
            const auto at = std::find_if(g_mods.begin(), g_mods.end(), [&](const Mod &x) { return x.id == m.id; });
            return static_cast<std::size_t>(at - g_mods.begin());
        };
        return place(a) < place(b);
    });
    g_mods = std::move(now);
    std::fprintf(stderr, "[mods] refreshed: %zu mods in %s\n", g_mods.size(), ps2::os::utf8(g_root).c_str());
    return g_mods;
}

bool set_enabled(const std::string &id, bool on, std::string &error) {
    if (!good_id(id)) return error = "not a mod folder name", false;
    std::error_code ec;
    fs::create_directories(g_root, ec);
    const fs::path path = g_root / "enabled.txt";
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    bool listed = false;
    std::vector<std::string> out;
    for (const std::string &line : lines) {
        const std::string named = trim(line.substr(0, line.find('#')));
        if (named == id) {
            if (on && !listed) out.push_back(line);
            listed = true;
            continue;
        }
        out.push_back(line);
    }
    if (on && !listed) {
        if (lines.empty()) out.push_back("# Enabled mods, highest priority first (docs/MODDING.md). The Mods page writes this file too.");
        out.push_back(id);
    }
    const fs::path temp = g_root / "enabled.txt.new";
    {
        std::ofstream o(temp, std::ios::trunc);
        for (const std::string &line : out) o << line << "\n";
        if (!o) return error = "cannot write " + ps2::os::utf8(path), false;
    }
    fs::rename(temp, path, ec);
    if (ec) return error = "cannot write " + ps2::os::utf8(path), false;
    for (Mod &m : g_mods)
        if (m.id == id) m.enabled = on;
    std::fprintf(stderr, "[mods] %s %s for the next start\n", id.c_str(), on ? "enabled" : "disabled");
    return true;
}

}  // namespace mods
