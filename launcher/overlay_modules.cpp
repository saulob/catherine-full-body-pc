#include "overlay_modules.h"

#include <algorithm>
#include <exception>
#include <new>

namespace cfb::prompts {
namespace {

// The archive's paths ignore case, as CpkArchive::Find does.
bool SamePath(std::string_view a, std::string_view b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return lower(x) == lower(y); });
}

std::optional<size_t> IndexOf(const EntryStage::Entries& entries, std::string_view path) {
    for (size_t i = 0; i < entries.size(); ++i)
        if (SamePath(entries[i].first, path)) return i;
    return std::nullopt;
}

} // namespace

const Bytes* EntryStage::Read(std::string_view path) {
    const std::optional<size_t> at = IndexOf(committed_, path);
    if (!at) return nullptr;
    read_.push_back(*at);
    return &committed_[*at].second;
}

bool Composition::Applied(std::string_view module) const {
    return std::find(applied.begin(), applied.end(), module) != applied.end();
}

struct ModuleComposer {
    static bool Commit(const CpkArchive& archive, EntryStage& stage, EntryStage::Entries& entries, std::string* error) {
        for (size_t i = 0; i < stage.staged_.size(); ++i) {
            const auto& [path, data] = stage.staged_[i];
            if (!archive.Find(path) || data.empty()) {
                *error = (data.empty() ? "no data for " : "no entry in the archive: ") + path;
                return false;
            }
            for (size_t j = 0; j < i; ++j) {
                if (SamePath(stage.staged_[j].first, path)) {
                    *error = "two replacements of " + path;
                    return false;
                }
            }
            const std::optional<size_t> owned = IndexOf(entries, path);
            if (owned && std::find(stage.read_.begin(), stage.read_.end(), *owned) == stage.read_.end()) {
                *error = "conflicts with an earlier replacement of " + path;
                return false;
            }
        }
        // Nothing below can fail once the room is there.
        entries.reserve(entries.size() + stage.staged_.size());
        for (auto& [path, data] : stage.staged_) {
            if (const std::optional<size_t> owned = IndexOf(entries, path)) {
                entries[*owned].second = std::move(data);
            } else {
                entries.emplace_back(std::move(path), std::move(data));
            }
        }
        return true;
    }
};

Composition ComposeModules(const CpkArchive& archive, std::span<const OverlayModule> modules) {
    Composition composition;
    composition.applied.reserve(modules.size());
    composition.failed.reserve(modules.size());
    for (const OverlayModule& module : modules) {
        std::string error;
        try {
            EntryStage stage(composition.entries);
            std::string name = module.name;
            if (module.build(stage, &error) && ModuleComposer::Commit(archive, stage, composition.entries, &error)) {
                composition.applied.push_back(std::move(name));
                continue;
            }
        } catch (const std::bad_alloc&) {
            error = "out of memory";
        } catch (const std::exception& thrown) {
            error = thrown.what();
        }
        composition.failed.push_back({module.name, error.empty() ? "failed" : error});
    }
    return composition;
}

std::optional<ArchiveOverlay> OverlayKeeping(const CpkArchive& archive, const Replacements& required,
                                             const Replacements& optional, std::string* dropped, std::string* error) {
    std::string why;
    if (!optional.empty()) {
        try {
            Replacements all = required;
            for (const auto& extra : optional) {
                const bool shared = std::any_of(all.begin(), all.end(),
                                                [&](const auto& kept) { return SamePath(kept.first, extra.first); });
                if (shared) why = "two replacements of " + extra.first;
                else if (!extra.second || extra.second->empty()) why = "no data for " + extra.first;
                if (!why.empty()) break;
                all.push_back(extra);
            }
            if (why.empty()) {
                if (std::optional<ArchiveOverlay> overlay = archive.Overlay(all, &why)) return overlay;
            }
        } catch (const std::bad_alloc&) {
            why = "out of memory";
        }
    }
    if (dropped) *dropped = why;
    if (required.empty()) {
        if (error) *error = why.empty() ? "nothing to install" : why;
        return std::nullopt;
    }
    return archive.Overlay(required, error);
}

std::optional<Built> FirstBuild(std::span<const BuildAttempt> attempts, std::vector<ModuleFailure>* failed) {
    if (failed) failed->reserve(failed->size() + attempts.size());
    for (size_t i = 0; i < attempts.size(); ++i) {
        std::string error;
        try {
            if (std::optional<Installation> built = attempts[i].build(&error)) return Built{i, std::move(*built)};
        } catch (const std::bad_alloc&) {
            error = "out of memory";
        } catch (const std::exception& thrown) {
            error = thrown.what();
        }
        if (failed) failed->push_back({attempts[i].name, error.empty() ? "failed" : error});
    }
    return std::nullopt;
}

} // namespace cfb::prompts
