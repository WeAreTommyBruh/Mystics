#pragma once

#include <string>

namespace updates {

struct Result {
    std::string status;
    bool available = false;
};

Result check(bool dev, const std::string &installed_tag, const std::string &installed_commit);
const char *source_page(bool dev);

}  // namespace updates
