#include "updates.hpp"

#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <regex>
#include <string_view>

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
#ifdef _WIN32
    std::FILE *pipe = _popen(command, "r");
#else
    std::FILE *pipe = popen(command, "r");
#endif
    if (!pipe) return {};
    std::string output;
    constexpr std::size_t limit = 262144;
    char buffer[4096];
    while (const auto size = std::fread(buffer, 1, sizeof buffer, pipe))
        if (output.size() <= limit) output.append(buffer, size);
#ifdef _WIN32
    const int status = _pclose(pipe);
#else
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
