// The loader's boot image (boot.bin, content.bin and the image.json report) built from a prepared game tree: the
// eboot mapped, the game's bundled modules linked after it, every other import left by name for the host runtime.
// Same output as scripts/prepare_image.py.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cfb {

// Writes the three files into `out` (created when missing). Empty on success, else the reason.
std::string BuildBootImage(const std::filesystem::path& game, const std::filesystem::path& out);

struct ProgramSegmentInfo {
    uint32_t type = 0, flags = 0;
    uint64_t offset = 0, vaddr = 0, filesz = 0, memsz = 0, align = 0;
};

struct SelfSegmentInfo {
    uint64_t flags = 0, offset = 0, size = 0, memory = 0;
};

// A PS4 SELF and its ELF as the boot image builder reads them; as much as was read before an error.
struct ExecutableLayout {
    std::string error; // why the builder cannot use it; empty when it can
    uint64_t file_size = 0;
    bool self = false;
    uint8_t self_version = 0, self_mode = 0, self_endian = 0, self_attributes = 0;
    uint32_t key_type = 0;
    uint16_t header_size = 0, meta_size = 0, self_flags = 0, self_segment_count = 0;
    uint64_t self_file_size = 0;
    bool elf = false;
    uint64_t elf_offset = 0; // of the ELF header in the file
    uint8_t elf_class = 0, elf_data = 0;
    uint16_t elf_type = 0, machine = 0, phnum = 0;
    uint64_t entry = 0, phoff = 0;
    std::vector<ProgramSegmentInfo> segments;
    std::vector<SelfSegmentInfo> self_segments;
    std::vector<std::string> needed;
    size_t symbols = 0, relocations = 0;
    std::optional<uint64_t> sdk_version;
    std::string sha256;
    bool parsed() const { return error.empty(); }
};

// The SELF file offset of image address `vaddr` of a parsed executable, when file data backs it.
std::optional<uint64_t> FileOffsetOf(const ExecutableLayout& layout, uint64_t vaddr);

// A module linked after the eboot as the builder links it.
struct LinkedModuleInfo {
    std::string file;
    bool linked = false;
    uint64_t base = 0, size = 0, exports = 0, tls_relocations = 0;
    std::string error;
};

// The production scans and locators, run on the in-memory image; nothing is patched.
struct FsLoadScan {
    std::string module;
    bool evaluated = false;
    std::vector<uint64_t> sites; // image addresses of mov rax, fs:[0]
};

struct InitEnvLocation {
    bool evaluated = false, found = false, in_code = false, is_ret = false;
    uint64_t address = 0, size = 0; // in libc.prx
    size_t matches = 0;              // definitions with _init_env's NID
    std::string failure;
};

// One pattern a game patch feature (src/render_resolution.c, src/skip_intro.c, src/cutscene_borders.c), the verified
// original frame timing (src/frame_timing.c) or the engine probe (src/engine_probe.c) expects once in the executable.
struct PatchLocatorScan {
    std::string feature, name;
    uint32_t matches = 0; // counted up to 2
    uint64_t first = 0;   // image address of the first match
};

// One import of the linked image, as the loader resolves it.
struct ImportInfo {
    std::string name; // NID#library
    std::string nid, library, module;
    uint32_t library_version = 0, module_version = 0;
    bool data = false, bound = false; // bound: to a bundled module's export
};

// Everything the boot image builder would decide about a game, from its files' bytes, without writing anything.
struct BootImageInspection {
    ExecutableLayout eboot;
    std::vector<std::pair<std::string, ExecutableLayout>> modules; // kBundledModules order; absent ones say so
    bool eboot_mapped = false;
    std::string map_error;
    uint64_t eboot_image_size = 0, image_size = 0, image_limit = 0;
    std::vector<LinkedModuleInfo> linked;
    std::vector<std::array<uint64_t, 3>> segments; // address, size, flags
    size_t relocations = 0;
    bool imports_bound = false;
    size_t imports = 0, bindings = 0, unresolved = 0;
    std::vector<std::pair<std::string, uint64_t>> imports_by_library, unresolved_by_library;
    std::vector<ImportInfo> import_list;
    std::string layout_error; // the builder's and the loader's checks of the finished layout
    std::vector<FsLoadScan> fs_loads;
    bool tcb_evaluated = false;
    std::vector<uint64_t> tcb_loads; // gs:[0] loads already in the code
    InitEnvLocation init_env;
    std::vector<PatchLocatorScan> patch_locators; // empty when the executable did not map
};

// `modules` holds kBundledModules' bytes in that order; nothing for a module the source does not have. The mapped
// image is limited to `image_limit` bytes (the loader's limit when 0).
BootImageInspection InspectBootImage(const std::vector<uint8_t>& eboot,
                                     const std::vector<std::optional<std::vector<uint8_t>>>& modules,
                                     uint64_t image_limit = 0);

} // namespace cfb
