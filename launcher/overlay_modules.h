// The entries of one CPK overlay, built by modules that succeed or fail on their own.
#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller_prompts.h"
#include "prompt_archive.h"

namespace cfb::prompts {

// One module's changes, discarded unless the module succeeds.
class EntryStage {
public:
    using Entries = std::vector<std::pair<std::string, Bytes>>;

    explicit EntryStage(const Entries& committed) : committed_(committed) {}

    // What an earlier module left for `path`, or null. Reading it lets this module replace it.
    const Bytes* Read(std::string_view path);
    void Put(std::string path, Bytes data) { staged_.emplace_back(std::move(path), std::move(data)); }

private:
    friend struct ModuleComposer;
    const Entries& committed_;
    Entries staged_;
    std::vector<size_t> read_;
};

struct OverlayModule {
    std::string name;
    std::function<bool(EntryStage&, std::string* error)> build;
};

struct ModuleFailure {
    std::string module, error;
};

struct Composition {
    EntryStage::Entries entries;
    std::vector<std::string> applied;
    std::vector<ModuleFailure> failed;

    bool Applied(std::string_view module) const;
};

// Runs the modules in order. A module's changes are kept whole or not at all: it fails when it says so, runs out of
// memory, names an entry the archive lacks, or replaces an earlier module's entry without having read it.
Composition ComposeModules(const CpkArchive& archive, std::span<const OverlayModule> modules);

using Replacements = std::vector<std::pair<std::string, const Bytes*>>;

// The overlay of `required` and `optional`. When the two cannot be built together, `optional` is left out and `dropped`
// says why.
std::optional<ArchiveOverlay> OverlayKeeping(const CpkArchive& archive, const Replacements& required,
                                             const Replacements& optional, std::string* dropped, std::string* error);

struct BuildAttempt {
    std::string name;
    std::function<std::optional<Installation>(std::string* error)> build;
};

struct Built {
    size_t attempt = 0;
    Installation installation;
};

// The first attempt that succeeds, in order of preference. Those that failed before it are listed in `failed`.
std::optional<Built> FirstBuild(std::span<const BuildAttempt> attempts, std::vector<ModuleFailure>* failed);

} // namespace cfb::prompts
