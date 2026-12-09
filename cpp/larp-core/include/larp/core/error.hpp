// An error with its causes, as anyhow keeps them: `{}` shows the outermost
// message, `{:#}` the whole chain joined by ": ".
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace larp::core {

struct Error {
    // Outermost first.
    std::vector<std::string> chain;

    Error() = default;
    explicit Error(std::string message) : chain{std::move(message)} {}

    // `{}`.
    const std::string& message() const { return chain.front(); }

    // `{:#}`.
    std::string full() const {
        std::string out;
        for (std::size_t i = 0; i < chain.size(); ++i) {
            if (i) {
                out += ": ";
            }
            out += chain[i];
        }
        return out;
    }

    // `.context(outer)`.
    Error context(std::string outer) && {
        chain.insert(chain.begin(), std::move(outer));
        return std::move(*this);
    }
};

} // namespace larp::core
