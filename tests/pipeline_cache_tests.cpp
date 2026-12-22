// Pipeline cache invalidation after a shader or vertex input change: shaders and pipeline keys cached by earlier
// builds are read as stale and removed one by one, never the whole cache or other user data. No Vulkan device.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                       \
        }                                                                                          \
    } while (0)

// The last versions written before vertex inputs were described from the key.
constexpr u32 PreviousShaderBinaryVersion = 9;
constexpr u32 PreviousShaderMetaVersion = 9;
constexpr u32 PreviousPipelineKeyVersion = 7;

std::string ReadSource(const std::string& relative) {
    std::ifstream file{std::filesystem::path{CFB_SOURCE_DIR} / relative, std::ios::binary};
    std::stringstream text;
    text << file.rdbuf();
    std::string result = text.str();
    std::erase(result, '\r');
    return result;
}

std::string FunctionBody(const std::string& text, const std::string& signature) {
    const size_t start = text.find(signature);
    if (start == std::string::npos) {
        return {};
    }
    return text.substr(start, text.find("\n}\n", start) - start);
}

bool Has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

void EarlierBuildsAreStale() {
    CHECK(Serialization::ShaderBinaryVersion > PreviousShaderBinaryVersion);
    CHECK(Serialization::ShaderMetaVersion > PreviousShaderMetaVersion);
    CHECK(Serialization::PipelineKeyVersion > PreviousPipelineKeyVersion);
}

// A meta carries both versions and the loader rejects either mismatch; a pipeline key carries its own.
void LoadersCompareTheCurrentVersions() {
    const std::string source = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    const std::string writer = FunctionBody(source, "void RegisterShaderMeta(");
    CHECK(Has(writer, "meta.Write(Serialization::ShaderMetaVersion);"));
    CHECK(Has(writer, "meta.Write(Serialization::ShaderBinaryVersion);"));
    const std::string meta = FunctionBody(source, "static bool LoadShaderMeta(");
    CHECK(Has(meta, "if (meta_version != Serialization::ShaderMetaVersion) {\n        return false;"));
    CHECK(Has(meta, "if (binary_version != Serialization::ShaderBinaryVersion) {\n        return false;"));
    const std::string key = FunctionBody(source, "bool PipelineCache::ReadPipelineKey(");
    CHECK(Has(key, "if (version != Serialization::PipelineKeyVersion) {\n            return false;"));
    CHECK(Has(source, "pldata.Write(Serialization::PipelineKeyVersion);"));
}

// A stale entry costs only its own cache blob: the version paths never clear the cache or touch other files.
void StaleEntriesAreRemovedOneByOne() {
    const std::string source = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    const std::string remove = FunctionBody(source, "void RemoveStale(");
    CHECK(Has(remove, "Storage::DataBase::Instance().Remove(type, name);"));
    const std::string stage = FunctionBody(source, "static bool ReadCachedStage(");
    CHECK(Has(stage, "RemoveStale(Storage::BlobType::ShaderMeta, meta_name, \"damaged or of another build\");"));
    for (const char* signature : {"void RemoveStale(", "static bool LoadShaderMeta(", "static bool ReadCachedStage(",
                                  "bool PipelineCache::ReadPipelineKey(", "PipelineCache::CacheLoad PipelineCache::LoadPipelineStage("}) {
        const std::string body = FunctionBody(source, signature);
        CHECK(!body.empty());
        CHECK(!Has(body, "Clear()") && !Has(body, "remove_all(") && !Has(body, "std::filesystem::remove"));
    }
    // A whole-cache clear stays limited to the files of this game's cache folder.
    const std::string storage = FunctionBody(ReadSource("gpu/shadps4/video_core/cache_storage.cpp"), "void DataBase::Clear() {");
    CHECK(Has(storage, "ForEachEntry(cache_path,") && Has(storage, "entry.is_regular_file(ec)") &&
          !Has(storage, "remove_all("));
}

} // namespace

int main() {
    EarlierBuildsAreStale();
    LoadersCompareTheCurrentVersions();
    StaleEntriesAreRemovedOneByOne();
    std::printf("pipeline cache tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
