#include "updates.hpp"

#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <regex>
#include <string_view>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace updates {
namespace {

constexpr char kReleasePage[] = "https://github.com/WeAreTommyBruh/Mystics/releases";
constexpr char kDevPage[] = "https://github.com/WeAreTommyBruh/Mystics/tree/dev-build";

#ifdef _WIN32
#define MYSTICS_CURL "curl.exe"
#else
#define MYSTICS_CURL "curl"
#endif

// Constant commands only. curl bounds network time and response size.
constexpr char kStableCommand[] = MYSTICS_CURL " -q -fsS --max-time 8 --proto =https --max-filesize 262144"
    " \"https://api.github.com/repos/WeAreTommyBruh/Mystics/releases?per_page=1\"";
constexpr char kCommitCommand[] = MYSTICS_CURL " -q -fsS --max-time 8 --proto =https --max-filesize 4096"
    " -H \"Accept: application/vnd.github.sha\" https://api.github.com/repos/WeAreTommyBruh/Mystics/commits/";

std::string request(const char *command) {
    constexpr std::size_t limit = 262144;
    std::string output;
#ifdef _WIN32
    // Not _popen: it starts cmd.exe, and a window program (no console of its own) gets a console window for it, which showed
    // beside the game at every start. curl runs directly with no window, its output read from a pipe.
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE read_end = nullptr, write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) return {};
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_end;
    si.hStdError = nullptr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::string line = command;
    const BOOL started = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(write_end);
    if (!started) {
        CloseHandle(read_end);
        return {};
    }
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(read_end, buffer, sizeof buffer, &got, nullptr) && got > 0)
        if (output.size() <= limit) output.append(buffer, got);
    CloseHandle(read_end);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    const int status = static_cast<int>(code);
#else
    std::FILE *pipe = popen(command, "r");
    if (!pipe) return {};
    char buffer[4096];
    while (const auto size = std::fread(buffer, 1, sizeof buffer, pipe))
        if (output.size() <= limit) output.append(buffer, size);
    const int status = pclose(pipe);
#endif
    if (status != 0 || output.size() > limit) return {};
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r')) output.pop_back();
    return output;
}

std::optional<std::array<unsigned, 3>> version(std::string_view tag) {
    if (!tag.starts_with('v')) return std::nullopt;
    tag.remove_prefix(1);
    std::array<unsigned, 3> parts{};
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto [end, error] = std::from_chars(tag.data(), tag.data() + tag.size(), parts[i]);
        if (error != std::errc{}) return std::nullopt;
        if (end == tag.data() + tag.size())
            return i > 0 ? std::optional{parts} : std::nullopt;
        if (*end != '.') return std::nullopt;
        tag.remove_prefix(static_cast<std::size_t>(end - tag.data()) + 1);
    }
    return std::nullopt;
}

bool commit_id(std::string_view value) {
    return value.size() == 40 && value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

}  // namespace

const char *source_page(bool dev) { return dev ? kDevPage : kReleasePage; }

Result check(bool dev, const std::string &installed_tag, const std::string &installed_commit) {
    // RecompLauncher (recomplauncher.json) installs every release and builds it again: no check of our own while it starts the game
    if (const char *launcher = std::getenv("RECOMPLAUNCHER"); launcher && std::string_view(launcher) == "1")
        return {"Updated by RecompLauncher"};
    const std::string command = dev ? std::string(kCommitCommand) + "dev-build" : kStableCommand;
    const std::string response = request(command.c_str());
    if (dev) {
        if (!commit_id(response)) return {"Check failed"};
        if (response == installed_commit) return {"Up to date"};
        if (!commit_id(installed_commit)) return {"Main: " + response.substr(0, 7)};
        return {"Main differs: " + response.substr(0, 7), true};
    }
    const std::regex tag_field(R"json("tag_name"\s*:\s*"(v[0-9]+(?:\.[0-9]+){1,2})")json");
    std::smatch match;
    if (!std::regex_search(response, match, tag_field)) return {"Check failed"};
    const std::string tag = match[1].str();
    const auto latest = version(tag);
    if (!latest) return {"Check failed"};
    const auto installed = version(installed_tag);
    if (!installed) return {"Latest: " + tag};
    if (*latest <= *installed) {
        if (tag == installed_tag && commit_id(installed_commit)) {
            // The tag is numeric and came from the validated release field above.
            const std::string tag_command = std::string(kCommitCommand) + tag;
            const std::string release_commit = request(tag_command.c_str());
            if (!commit_id(release_commit)) return {"Check failed"};
            if (release_commit != installed_commit) return {tag + " refreshed", true};
        }
        return {"Up to date"};
    }
    return {tag + " available", true};
}

}  // namespace updates
