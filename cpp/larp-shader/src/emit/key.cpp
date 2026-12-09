// What the shader cache keys a translation on (see key.hpp).
#include "emit/key.hpp"

#include <format>

#include "blake3.h"
#include "emit/state.hpp"
#include "larp/core/rust.hpp"

namespace larp::shader::emit::key {

const std::string_view MANIFEST = R"MANIFEST(# The shader cache's translation manifest (larp-shader emit::key). Written by the check tool
# (cargo test -p larp-gpu --release --lib shader_manifest::translation_manifest -- --ignored --nocapture),
# never by hand: an edit makes the cache key on the sources again.
)MANIFEST";

namespace {

// Whether this host takes the path of the revision named `name`; one not
// known here is taken everywhere.
bool takes(std::string_view name) {
    if (name == "wave32") return host_uses_wave32();
    if (name == "wave64_retry") return host_runs_wave64() && !host_uses_wave32();
    if (name == "heap_first_lane") return heap_first_lane();
    if (name == "heap_nonuniform") return !heap_nonuniform_programs().empty();
    if (name == "bvh_fences") return bvh_fences_enabled();
    if (name == "mesh_counts_exact") return mesh_counts_exact();
    if (name == "mesh_edge_flags") return mesh_edge_flags();
    if (name == "amd_split_joins") return host_is_amd();
    return true;
}

// `str::split_whitespace`.
std::vector<std::string_view> words_of(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    while (pos < s.size()) {
        std::size_t start = pos;
        char32_t c = core::rust::next_char(s, pos);
        if (core::rust::is_whitespace(c)) continue;
        std::size_t end = pos;
        while (pos < s.size()) {
            std::size_t before = pos;
            char32_t d = core::rust::next_char(s, pos);
            if (core::rust::is_whitespace(d)) {
                pos = before;
                break;
            }
            end = pos;
        }
        out.push_back(s.substr(start, end - start));
    }
    return out;
}

}  // namespace

std::vector<Revision> active() {
    std::vector<Revision> out;
    for (const Revision& r : REVISIONS) {
        if (takes(r.name)) out.push_back(r);
    }
    return out;
}

std::string revisions_digest() { return digest_of(EPOCH, active()); }

std::string digest_of(std::uint32_t epoch, const std::vector<Revision>& act) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    static constexpr char tag[] = "larp-shader epoch and revisions";
    blake3_hasher_update(&h, tag, sizeof tag);  // with its NUL
    auto u32 = [&](std::uint32_t v) {
        std::uint8_t b[4] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
                             static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 24)};
        blake3_hasher_update(&h, b, 4);
    };
    u32(epoch);
    for (const Revision& r : act) {
        blake3_hasher_update(&h, r.name.data(), r.name.size());
        std::uint8_t zero = 0;
        blake3_hasher_update(&h, &zero, 1);
        u32(r.revision);
    }
    std::uint8_t out[32];
    blake3_hasher_finalize(&h, out, sizeof out);
    std::string hex;
    for (std::uint8_t b : out) hex += std::format("{:02x}", b);
    return hex;
}

Manifest Manifest::parse(std::string_view text) {
    Manifest m;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t nl = text.find('\n', pos);
        std::string_view line = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        if (line.ends_with('\r')) line.remove_suffix(1);
        line = core::rust::trim(line);
        if (!line.empty() && !line.starts_with('#')) {
            auto w = words_of(line);
            if (w.size() == 2 && w[0] == "sources") {
                m.sources = std::string(w[1]);
            } else if (w.size() == 2 && w[0] == "cache_source") {
                m.cache_source = std::string(w[1]);
            } else if (!w.empty() && w[0] == "corpus") {
                std::string joined;
                for (std::size_t k = 1; k < w.size(); ++k) {
                    if (k > 1) joined += ' ';
                    joined += w[k];
                }
                m.corpus = joined;
            } else if (w.size() == 8 && w[0] == "profile" && w[2] == "signature" && w[4] == "revisions" &&
                       w[6] == "outputs") {
                m.profiles.push_back(Profile{std::string(w[1]), std::string(w[3]), std::string(w[5]), std::string(w[7])});
            }
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return m;
}

std::string Manifest::render() const {
    std::string out =
        "# The shader cache's translation manifest (larp-shader emit::key). Written by the check tool\n"
        "# (cargo test -p larp-gpu --release --lib shader_manifest::translation_manifest -- --ignored --nocapture),\n"
        "# never by hand: an edit makes the cache key on the sources again.\n";
    out += std::format("sources {}\n", sources);
    out += std::format("cache_source {}\n", cache_source);
    out += std::format("corpus {}\n", corpus);
    for (const Profile& p : profiles) {
        out += std::format("profile {} signature {} revisions {} outputs {}\n", p.name, p.signature, p.revisions, p.outputs);
    }
    return out;
}

const Manifest& manifest() {
    static const Manifest read = Manifest::parse(MANIFEST);
    return read;
}

}  // namespace larp::shader::emit::key
