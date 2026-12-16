#include "achievements.hpp"

#include "ps2/system.hpp"

#include <rc_client.h>
#include <rc_consoles.h>
#include <rc_hash.h>
#include <rc_api_runtime.h>
#include <rc_runtime.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace achievements {
namespace fs = std::filesystem;
namespace {

#ifdef _WIN32
#define MYSTICS_CURL "curl.exe"
#else
#define MYSTICS_CURL "curl"
#endif

// Everything here lives until the program ends (never freed): a request still running on its own thread at exit finds it whole.
struct State {
    rc_client_t *client = nullptr;
    fs::path ini;
    std::string disc;
    std::string username;
    std::mutex lock;  // the fields below
    std::deque<std::string> notes;
    std::string status = "RetroAchievements: off";
    std::atomic<bool> stopping{false};
    std::atomic<unsigned> request_number{0};
};
State *g = nullptr;

void note(const std::string &text) {
    std::fprintf(stderr, "[ra] %s\n", text.c_str());
    std::lock_guard hold(g->lock);
    g->notes.push_back(text);
}
void set_status(const std::string &text) {
    std::lock_guard hold(g->lock);
    g->status = text;
}

std::string trim(const std::string &s) {
    const auto a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::map<std::string, std::string> read_ini(const fs::path &path) {
    std::map<std::string, std::string> values;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const auto eq = line.find('=');
        if (eq != std::string::npos) values[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return values;
}

// Owner-only file: it holds the token (and, until the first sign-in, the password the player wrote there).
bool write_private(const fs::path &path, const std::string &text) {
    const fs::path temp = path.string() + ".new";
#ifdef _WIN32
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << text;
    out.close();
    if (!out) return false;
#else
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    if (!ok) return false;
#endif
    std::error_code error;
    fs::rename(temp, path, error);
    return !error;
}

// After a sign-in: the name and the token stay, the password goes.
void save_token(const std::string &username, const std::string &token) {
    std::ostringstream out;
    out << "# RetroAchievements account (README: Achievements). The password you wrote here was replaced by a sign-in token.\n"
        << "# To sign in as someone else, write username and password again and remove the token line.\n"
        << "username = " << username << "\ntoken = " << token << "\nenabled = on\n";
    if (!write_private(g->ini, out.str())) note("RetroAchievements: could not save the sign-in token in " + g->ini.string());
}

// --- the server: curl, with everything about the request (address, form data, which may hold the password) in a config file of its
// own rather than on the command line, where other programs could read it
std::string config_quote(const std::string &value) {
    std::string out = "\"";
    for (const char ch : value) {
        if (ch == '"' || ch == '\\') out += '\\';
        if (ch == '\n' || ch == '\r') continue;
        out += ch;
    }
    return out + "\"";
}

void http(std::string url, std::string post, std::string content_type, rc_client_server_callback_t callback, void *data) {
    std::string user_agent = "Mystics/1.0 ";
    char clause[128] = {};
    if (g->client) rc_client_get_user_agent_clause(g->client, clause, sizeof clause);
    user_agent += clause;
    std::error_code error;
    fs::path dir = fs::temp_directory_path(error);
    if (error) dir = g->ini.parent_path();
    const fs::path config = dir / ("mystics-ra-" + std::to_string(::time(nullptr)) + "-" + std::to_string(g->request_number.fetch_add(1)) + ".cfg");
    std::string text = "silent\nshow-error\nmax-time = 30\nproto = \"=https\"\nmax-filesize = 16777216\n";
    text += "url = " + config_quote(url) + "\nuser-agent = " + config_quote(user_agent) + "\n";
    if (!post.empty()) {
        text += "data-binary = " + config_quote(post) + "\n";
        text += "header = " + config_quote("Content-Type: " + (content_type.empty() ? std::string("application/x-www-form-urlencoded") : content_type)) + "\n";
    }
    text += "write-out = \"\\n%{http_code}\"\n";
    rc_api_server_response_t response{};
    std::string output;
    if (config.string().find('"') == std::string::npos && write_private(config, text)) {
        const std::string command = MYSTICS_CURL " -q --config \"" + config.string() + "\"";
#ifdef _WIN32
        std::FILE *pipe = _popen(command.c_str(), "rb");
#else
        std::FILE *pipe = popen(command.c_str(), "r");
#endif
        if (pipe) {
            char buffer[8192];
            while (const auto size = std::fread(buffer, 1, sizeof buffer, pipe)) output.append(buffer, size);
#ifdef _WIN32
            _pclose(pipe);
#else
            pclose(pipe);
#endif
        }
        fs::remove(config, error);
    }
    const auto last = output.rfind('\n');
    int status = 0;
    if (last != std::string::npos) {
        status = std::atoi(output.c_str() + last + 1);
        output.resize(last);
    }
    // no answer: rc_client's "no connection" status, so it retries later instead of giving up
    response.http_status_code = status > 0 ? status : RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
    response.body = output.c_str();
    response.body_length = output.size();
    if (!g->stopping.load()) callback(&response, data);
}

void RC_CCONV server_call(const rc_api_request_t *request, rc_client_server_callback_t callback, void *data, rc_client_t *) {
    std::thread(http, std::string(request->url), request->post_data ? std::string(request->post_data) : std::string(),
                request->content_type ? std::string(request->content_type) : std::string(), callback, data)
        .detach();
}

// The game's memory as RetroAchievements numbers it for the PS2: main RAM from 0 (32 MB); the scratchpad above it is not read.
uint32_t RC_CCONV read_memory(uint32_t address, uint8_t *buffer, uint32_t bytes, rc_client_t *) {
    if (address >= 0x02000000u) return 0;
    const uint32_t n = std::min<uint32_t>(bytes, 0x02000000u - address);
    return ps2::read_ee(address, buffer, n) ? n : 0;
}

void RC_CCONV log_message(const char *message, const rc_client_t *) { std::fprintf(stderr, "[ra] %s\n", message); }

void update_status() {
    const rc_client_user_t *user = rc_client_get_user_info(g->client);
    const rc_client_game_t *game = rc_client_get_game_info(g->client);
    if (!user) return set_status("RetroAchievements: not signed in");
    std::string text = "RetroAchievements: " + std::string(user->display_name) + " (softcore)";
    if (game && game->id) {
        rc_client_user_game_summary_t summary{};
        rc_client_get_user_game_summary(g->client, &summary);
        text += ", " + std::to_string(summary.num_unlocked_achievements) + " of " + std::to_string(summary.num_core_achievements) + " unlocked";
    }
    set_status(text);
}

// The log: how the set stands (unlocked, waiting, active with progress), to tell "nothing happened yet" from "memory read wrong"
void log_progress() {
    rc_client_achievement_list_t *list = rc_client_create_achievement_list(g->client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
    if (!list) return;
    for (uint32_t b = 0; b < list->num_buckets; ++b) {
        const rc_client_achievement_bucket_t &bucket = list->buckets[b];
        std::fprintf(stderr, "[ra] %s: %u\n", bucket.label ? bucket.label : "?", bucket.num_achievements);
        for (uint32_t i = 0; i < bucket.num_achievements; ++i) {
            const rc_client_achievement_t *a = bucket.achievements[i];
            if (a->measured_progress[0]) std::fprintf(stderr, "[ra]   %s: %s\n", a->title, a->measured_progress);
        }
    }
    rc_client_destroy_achievement_list(list);
}

void RC_CCONV on_event(const rc_client_event_t *event, rc_client_t *) {
    switch (event->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
        note("Achievement unlocked: " + std::string(event->achievement->title) + " (" + std::to_string(event->achievement->points) + " points)");
        update_status();
        break;
    case RC_CLIENT_EVENT_GAME_COMPLETED: note("Every achievement of this game is unlocked"); break;
    case RC_CLIENT_EVENT_SERVER_ERROR:
        if (event->server_error) note("RetroAchievements server: " + std::string(event->server_error->error_message ? event->server_error->error_message : "error"));
        break;
    case RC_CLIENT_EVENT_DISCONNECTED: note("RetroAchievements: offline, unlocks are kept and sent later"); break;
    case RC_CLIENT_EVENT_RECONNECTED: note("RetroAchievements: back online"); break;
    default: break;
    }
}

void RC_CCONV game_loaded(int result, const char *error, rc_client_t *client, void *) {
    if (result != RC_OK) {
        note(result == RC_NO_GAME_LOADED ? "RetroAchievements does not know this disc image (its hash has no achievement set)"
                                         : "RetroAchievements: the game could not be loaded: " + std::string(error ? error : "error"));
        update_status();
        return;
    }
    const rc_client_game_t *game = rc_client_get_game_info(client);
    rc_client_user_game_summary_t summary{};
    rc_client_get_user_game_summary(client, &summary);
    note(std::string(game->title) + ": " + std::to_string(summary.num_unlocked_achievements) + " of " +
         std::to_string(summary.num_core_achievements) + " achievements unlocked (softcore)");
    update_status();
    log_progress();
}

void RC_CCONV logged_in(int result, const char *error, rc_client_t *client, void *) {
    if (result != RC_OK) {
        note("RetroAchievements sign-in failed: " + std::string(error ? error : "error") + " (" + g->ini.string() + ")");
        set_status("RetroAchievements: sign-in failed");
        return;
    }
    const rc_client_user_t *user = rc_client_get_user_info(client);
    save_token(user->username, user->token);
    note("RetroAchievements: signed in as " + std::string(user->display_name));
    update_status();
    std::error_code ec;
    if (g->disc.empty() || !fs::is_regular_file(g->disc, ec)) {
        note("RetroAchievements needs the game started from an ISO file to identify it");
        return;
    }
    rc_client_begin_identify_and_load_game(client, RC_CONSOLE_PLAYSTATION_2, g->disc.c_str(), nullptr, 0, game_loaded, nullptr);
}

// --- PS2_RA_SET=<file>: tests, any run (headless too): the set's achievements from a saved server answer (the "patch" JSON), checked
// here with rcheevos' own runtime every frame, nothing sent. Each event is logged with its frame: primed, triggered, reset.
// PS2_RA_ONLY=<id> keeps one achievement.
struct Offline {
    rc_runtime_t runtime;
    std::map<uint32_t, std::string> titles;
};
Offline *g_offline = nullptr;

uint32_t RC_CCONV offline_peek(uint32_t address, uint32_t bytes, void *) {
    uint8_t b[4] = {};
    if (address >= 0x02000000u || !ps2::read_ee(address, b, bytes)) return 0;
    return bytes == 1 ? b[0] : bytes == 2 ? (b[0] | b[1] << 8) : (b[0] | b[1] << 8 | b[2] << 16 | static_cast<uint32_t>(b[3]) << 24);
}

void RC_CCONV offline_event(const rc_runtime_event_t *e) {
    static const char *const kNames[] = {"triggered", "lb started", "lb canceled", "lb updated", "lb triggered", "disabled", "lb disabled",
                                         "unprimed", "progress"};
    const char *name = e->type == RC_RUNTIME_EVENT_ACHIEVEMENT_ACTIVATED ? "activated"
                     : e->type == RC_RUNTIME_EVENT_ACHIEVEMENT_PAUSED  ? "paused"
                     : e->type == RC_RUNTIME_EVENT_ACHIEVEMENT_RESET   ? "reset"
                     : e->type == RC_RUNTIME_EVENT_ACHIEVEMENT_PRIMED  ? "primed"
                     : e->type >= RC_RUNTIME_EVENT_ACHIEVEMENT_TRIGGERED && e->type <= RC_RUNTIME_EVENT_ACHIEVEMENT_PROGRESS_UPDATED
                         ? kNames[e->type - RC_RUNTIME_EVENT_ACHIEVEMENT_TRIGGERED] : "?";
    std::fprintf(stderr, "[ra offline] frame %llu: %u %s: %s\n", static_cast<unsigned long long>(ps2::frames_run()), e->id, name,
                 g_offline->titles[e->id].c_str());
}

}  // namespace

bool start_offline() {
    const char *path = std::getenv("PS2_RA_SET");
    if (!path || !*path || g_offline) return g_offline != nullptr;
    std::ifstream in(path, std::ios::binary);
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    rc_api_fetch_game_data_response_t set{};
    rc_api_server_response_t answer{json.c_str(), json.size(), 200};
    if (rc_api_process_fetch_game_data_server_response(&set, &answer) != RC_OK) {
        std::fprintf(stderr, "[ra offline] %s is not a set the server sent\n", path);
        return false;
    }
    g_offline = new Offline;
    rc_runtime_init(&g_offline->runtime);
    const char *only = std::getenv("PS2_RA_ONLY");
    unsigned active = 0;
    for (uint32_t i = 0; i < set.num_achievements; ++i) {
        const rc_api_achievement_definition_t &a = set.achievements[i];
        if (only && std::strtoul(only, nullptr, 10) != a.id) continue;
        g_offline->titles[a.id] = a.title;
        if (rc_runtime_activate_achievement(&g_offline->runtime, a.id, a.definition, nullptr, 0) == RC_OK) ++active;
    }
    std::fprintf(stderr, "[ra offline] %s: %u achievements checked every frame\n", set.title, active);
    rc_api_destroy_fetch_game_data_response(&set);
    return true;
}

void watch_frame();

void offline_frame() {
    if (!g_offline) return;
    rc_runtime_do_frame(&g_offline->runtime, offline_event, offline_peek, nullptr, nullptr);
    watch_frame();
}

void watch_frame() {
    // PS2_RA_WATCH=addr:bytes,...: tests: each value logged when it changes
    static std::vector<std::pair<uint32_t, uint32_t>> watch = [] {
        std::vector<std::pair<uint32_t, uint32_t>> list;
        std::stringstream in(std::getenv("PS2_RA_WATCH") ? std::getenv("PS2_RA_WATCH") : "");
        for (std::string item; std::getline(in, item, ',');)
            list.emplace_back(std::strtoul(item.c_str(), nullptr, 16), item.find(':') == std::string::npos ? 1 : std::strtoul(item.c_str() + item.find(':') + 1, nullptr, 10));
        return list;
    }();
    static std::vector<uint32_t> last(watch.size(), 0xFFFFFFFFu);
    for (std::size_t i = 0; i < watch.size(); ++i) {
        const uint32_t v = offline_peek(watch[i].first, watch[i].second, nullptr);
        if (v != last[i]) std::fprintf(stderr, "[ra watch] frame %llu: %06X = %X\n", static_cast<unsigned long long>(ps2::frames_run()), watch[i].first, v);
        last[i] = v;
    }
}

void start(const std::string &user_dir, const std::string &disc_path) {
    if (g || user_dir.empty()) return;
    const fs::path ini = fs::path(user_dir) / "retroachievements.ini";
    std::error_code error;
    if (!fs::exists(ini, error)) return;  // not set up: nothing is sent
    auto values = read_ini(ini);
    if (values["enabled"] == "off" || values["username"].empty() || (values["token"].empty() && values["password"].empty())) return;
    g = new State;
    g->ini = ini;
    g->disc = disc_path;
    g->username = values["username"];
    rc_hash_init_default_cdreader();
    g->client = rc_client_create(read_memory, server_call);
    rc_client_enable_logging(g->client, RC_CLIENT_LOG_LEVEL_WARN, log_message);
    rc_client_set_event_handler(g->client, on_event);
    rc_client_set_hardcore_enabled(g->client, 0);  // softcore: save states, cheats and the speed-up stay usable
    set_status("RetroAchievements: signing in");
    if (!values["token"].empty())
        rc_client_begin_login_with_token(g->client, g->username.c_str(), values["token"].c_str(), logged_in, nullptr);
    else
        rc_client_begin_login_with_password(g->client, g->username.c_str(), values["password"].c_str(), logged_in, nullptr);
}

void frame() {
    if (!g || !g->client) return;
    rc_client_do_frame(g->client);
    watch_frame();
}

void idle() {
    if (!g || !g->client) return;
    static std::uint32_t last = 0;
    const std::uint32_t now = static_cast<std::uint32_t>(::time(nullptr));
    if (now == last) return;  // once a second is plenty: it only retries and pings
    last = now;
    rc_client_idle(g->client);
    // the rich presence (built from the game's memory: where the party is, its level) when it changes, checked every 10 s
    static std::string presence;
    if (now % 10 == 0 && rc_client_get_game_info(g->client)) {
        char text[256] = {};
        rc_client_get_rich_presence_message(g->client, text, sizeof text);
        if (presence != text) {
            presence = text;
            std::fprintf(stderr, "[ra] rich presence: %s\n", text);
        }
        static std::uint32_t progress_at = now;
        if (now - progress_at >= 120) {
            progress_at = now;
            log_progress();
        }
    }
}

bool next_note(std::string &text) {
    if (!g) return false;
    std::lock_guard hold(g->lock);
    if (g->notes.empty()) return false;
    text = std::move(g->notes.front());
    g->notes.pop_front();
    return true;
}

std::string status() {
    if (!g) return "RetroAchievements: off (README: Achievements)";
    std::lock_guard hold(g->lock);
    return g->status;
}

void stop() {
    if (g) g->stopping.store(true);
}

}  // namespace achievements
