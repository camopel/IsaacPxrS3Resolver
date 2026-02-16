// Copyright 2025 camopel
// SPDX-License-Identifier: MIT
//
// s3Resolver.cpp — AR 2.0 URI resolver implementation for s3:// URIs (v3.0)
//
// v3.0 — DFS dependency crawl approach:
//   - Downloads USD file to local cache (mirroring S3 structure)
//   - Parses composition arcs AND asset-path attributes (MDL, textures, etc.)
//   - Recursively downloads all dependencies
//   - Returns local cache path (not s3:// URI)
//   - All relative references resolve naturally via filesystem

#include "s3Resolver.h"
#include "s3Cache.h"
#include "s3Client.h"

#include "pxr/usd/ar/assetInfo.h"
#include "pxr/usd/ar/defaultResolver.h"
#include "pxr/usd/ar/defineResolver.h"
#include "pxr/usd/ar/filesystemAsset.h"
#include "pxr/usd/ar/filesystemWritableAsset.h"
#include "pxr/usd/ar/resolverContext.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/usd/sdf/attributeSpec.h"
#include "pxr/usd/sdf/layer.h"
#include "pxr/usd/sdf/primSpec.h"
#include "pxr/usd/sdf/propertySpec.h"
#include "pxr/usd/sdf/reference.h"
#include "pxr/usd/sdf/payload.h"
#include "pxr/usd/sdf/types.h"
#include "pxr/base/vt/value.h"
#include "pxr/base/tf/diagnostic.h"
#include "pxr/base/tf/envSetting.h"
#include "pxr/base/tf/pathUtils.h"
#include "pxr/base/tf/registryManager.h"
#include "pxr/base/tf/staticTokens.h"
#include "pxr/base/tf/type.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <regex>
#include <sstream>
#include <string>

PXR_NAMESPACE_OPEN_SCOPE

// ---------------------------------------------------------------------------
// Register this resolver as a URI scheme resolver for "s3".
//
// NVIDIA's Isaac Sim USD build does not export TfType::_DefineImpl(), which
// is called by TfType::Define<>() and therefore by AR_DEFINE_RESOLVER.
// We provide a shim: an assembly-level alias that makes _DefineImpl available
// by implementing it as a free function that delegates to exported NVIDIA APIs
// via dlsym.
// ---------------------------------------------------------------------------
#include <dlfcn.h>
#include <cstring>

namespace {

// Types matching TfType private API
using CastFn = void*(*)(void*, bool);
using DefineCppTypeFn = void(*)(const void*, const std::type_info&, size_t, bool, bool);
using AddCppCastFn = void(*)(const void*, const std::type_info&, CastFn);

// Cached dlsym lookups
static DefineCppTypeFn g_defineCppType = nullptr;
static AddCppCastFn g_addCppCast = nullptr;

void _InitSyms() {
    if (g_defineCppType) return;
    void* h = RTLD_DEFAULT;
    g_defineCppType = (DefineCppTypeFn)dlsym(h,
        "_ZNK32pxrInternal_v0_24__pxrReserved__6TfType14_DefineCppTypeERKSt9type_infombb");
    g_addCppCast = (AddCppCastFn)dlsym(h,
        "_ZNK32pxrInternal_v0_24__pxrReserved__6TfType15_AddCppCastFuncERKSt9type_infoPFPvS4_bE");
}

}  // anonymous namespace

// Provide the missing symbol as an exported C++ function with the exact
// mangled name that TfType::Define<> expects to link against.
extern "C" {
const void*
_ZN32pxrInternal_v0_24__pxrReserved__6TfType11_DefineImplERKSt9type_infoPPS2_PPFPvS6_bEmmbb(
    const std::type_info& thisType,
    const std::type_info** baseTypes,
    CastFn* castFns,
    size_t numBases,
    size_t sizeofType,
    bool isPod,
    bool isEnum)
{
    _InitSyms();

    // 1. Build base TfType vector
    std::vector<TfType> bases;
    bases.reserve(numBases);
    for (size_t i = 0; i < numBases; ++i) {
        bases.push_back(TfType::FindByTypeid(*baseTypes[i]));
    }

    // 2. Declare type
    std::string name = TfType::GetCanonicalTypeName(thisType);
    TfType t = TfType::Declare(name, bases, nullptr);

    // 3. _DefineCppType (private but exported)
    if (g_defineCppType) {
        g_defineCppType(&t, thisType, sizeofType, isPod, isEnum);
    }

    // 4. _AddCppCastFunc for each base
    if (g_addCppCast) {
        for (size_t i = 0; i < numBases; ++i) {
            g_addCppCast(&t, *baseTypes[i], castFns[i]);
        }
    }

    // 5. Return reference to the defined type (as pointer, reinterpreted)
    static TfType result;
    result = TfType::FindByTypeid(thisType);
    return &result;
}
}  // extern "C"

// Now the standard macro will work
AR_DEFINE_RESOLVER(S3Resolver, ArResolver);

// ---------------------------------------------------------------------------
// Environment variable overrides (highest priority — override config.yaml)
// ---------------------------------------------------------------------------
TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_CACHE_DIR, "",
    "Local cache directory. Default: ~/.cache/s3resolver");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_REGION, "",
    "AWS region (e.g. us-west-2). Default: SDK default.");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_ENDPOINT_URL, "",
    "Custom S3 endpoint URL (MinIO, LocalStack).");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_PROFILE, "",
    "AWS credential profile name.");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_MAX_CACHE_MB, 0,
    "Max cache size in MB (0 = unlimited).");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_VALIDATION, "",
    "Cache validation: etag (default), last-modified, none.");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_MAX_CONNECTIONS, 0,
    "Max concurrent S3 connections (0 = use config/default).");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_CONNECT_TIMEOUT_MS, 0,
    "S3 connection timeout in ms (0 = use config/default).");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_REQUEST_TIMEOUT_MS, 0,
    "S3 request timeout in ms (0 = use config/default).");

TF_DEFINE_ENV_SETTING(
    S3_RESOLVER_MDL_SYSTEM_PATH, "",
    "System MDL search path (Isaac Sim's kit/mdl/core/).");

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
namespace {

bool _IsS3Uri(const std::string& path) {
    return path.size() > 5 &&
           path[0] == 's' && path[1] == '3' &&
           path[2] == ':' && path[3] == '/' && path[4] == '/';
}

bool _ParseS3Uri(const std::string& uri,
                 std::string& outBucket,
                 std::string& outKey) {
    if (!_IsS3Uri(uri)) return false;

    auto rest = uri.substr(5);
    auto slashPos = rest.find('/');
    if (slashPos == std::string::npos || slashPos == 0) return false;

    outBucket = rest.substr(0, slashPos);
    outKey = rest.substr(slashPos + 1);

    while (!outKey.empty() && outKey.back() == '/') {
        outKey.pop_back();
    }
    return !outKey.empty();
}

std::string _NormaliseS3Uri(const std::string& uri) {
    if (!_IsS3Uri(uri)) return uri;

    std::string bucket, key;
    if (!_ParseS3Uri(uri, bucket, key)) return uri;

    std::filesystem::path keyPath(key);
    auto normalised = keyPath.lexically_normal().string();

    return "s3://" + bucket + "/" + normalised;
}

std::string _AnchorS3Path(const std::string& anchor, const std::string& path) {
    if (_IsS3Uri(path)) {
        return _NormaliseS3Uri(path);
    }

    if (!_IsS3Uri(anchor)) {
        return path;
    }

    std::string bucket, anchorKey;
    if (!_ParseS3Uri(anchor, bucket, anchorKey)) {
        return path;
    }

    std::filesystem::path anchorDir = std::filesystem::path(anchorKey).parent_path();
    std::filesystem::path resolved = anchorDir / path;
    auto normalised = resolved.lexically_normal().string();

    return "s3://" + bucket + "/" + normalised;
}

std::string _GetFileExtension(const std::string& path) {
    auto dotPos = path.rfind('.');
    if (dotPos == std::string::npos || dotPos + 1 >= path.size()) {
        return {};
    }
    auto slashPos = path.rfind('/');
    if (slashPos != std::string::npos && slashPos > dotPos) {
        return {};
    }
    return path.substr(dotPos + 1);
}

/// Check if a path is a real asset reference we should follow.
/// Filters out:
///   - Empty paths
///   - Absolute local paths (/foo/bar)
///   - HTTP(S) URLs (https://...)
///   - file: URIs (file:/C:/... from Windows exports)
///   - Pseudo-references from metricsAssembler (metrics:...)
///   - Fragment-only references (#foo)
///   - Windows absolute paths (C:\... or D:/...)
bool _IsFollowableRef(const std::string& path) {
    if (path.empty()) return false;
    if (path[0] == '/') return false;
    if (path[0] == '#') return false;
    if (path.rfind("http://", 0) == 0) return false;
    if (path.rfind("https://", 0) == 0) return false;
    if (path.rfind("file:", 0) == 0) return false;
    if (path.rfind("metrics:", 0) == 0) return false;
    // Windows absolute path: C:/ or C:\ etc.
    if (path.size() >= 3 && std::isalpha(path[0]) && path[1] == ':' &&
        (path[2] == '/' || path[2] == '\\')) return false;
    return true;
}

/// Check if a file extension indicates a USD layer (parseable for deps).
bool _IsUsdExtension(const std::string& path) {
    auto ext = _GetFileExtension(path);
    if (ext.empty()) return false;
    std::string lower;
    lower.reserve(ext.size());
    for (char c : ext) lower.push_back(static_cast<char>(std::tolower(c)));
    return (lower == "usd" || lower == "usda" || lower == "usdc" || lower == "usdz");
}

CacheValidation _ParseValidation(const std::string& s) {
    if (s == "last-modified" || s == "lastmodified" || s == "Last-Modified") {
        return CacheValidation::LastModified;
    }
    if (s == "none" || s == "off" || s == "skip") {
        return CacheValidation::None;
    }
    return CacheValidation::ETag;
}

/// Read a simple YAML config file (flat key: value pairs only).
/// Lines starting with # are comments. Empty lines are skipped.
/// No nesting, no arrays — just "key: value".
std::unordered_map<std::string, std::string> _ReadConfigYaml(
    const std::string& path)
{
    std::unordered_map<std::string, std::string> config;
    std::ifstream file(path);
    if (!file.is_open()) return config;

    std::string line;
    while (std::getline(file, line)) {
        // Skip empty lines and comments
        size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) continue;
        if (line[start] == '#') continue;

        auto colonPos = line.find(':');
        if (colonPos == std::string::npos) continue;

        // Extract key (trim whitespace)
        std::string key = line.substr(start, colonPos - start);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.pop_back();

        // Extract value (trim whitespace + optional quotes)
        std::string value = line.substr(colonPos + 1);
        size_t vstart = value.find_first_not_of(" \t");
        if (vstart == std::string::npos) { value.clear(); }
        else {
            value = value.substr(vstart);
            while (!value.empty() &&
                   (value.back() == ' ' || value.back() == '\t' ||
                    value.back() == '\n' || value.back() == '\r'))
                value.pop_back();
        }
        // Strip surrounding quotes
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);

        if (!key.empty())
            config[key] = value;
    }
    return config;
}

/// Expand ~ at the beginning of a path to $HOME.
std::string _ExpandHome(const std::string& path) {
    if (!path.empty() && path[0] == '~') {
        const char* home = std::getenv("HOME");
        return std::string(home ? home : "/tmp") + path.substr(1);
    }
    return path;
}

/// Helper: get a config value with priority: env var > yaml > default.
/// For env vars registered with TF_DEFINE_ENV_SETTING, we read them via
/// TfGetEnvSetting which checks the actual environment.
std::string _GetConfigStr(
    const std::string& envVal,
    const std::unordered_map<std::string, std::string>& yaml,
    const std::string& yamlKey,
    const std::string& defaultVal)
{
    if (!envVal.empty()) return envVal;
    auto it = yaml.find(yamlKey);
    if (it != yaml.end() && !it->second.empty()) return it->second;
    return defaultVal;
}

int _GetConfigInt(
    int envVal,
    const std::unordered_map<std::string, std::string>& yaml,
    const std::string& yamlKey,
    int defaultVal)
{
    if (envVal != 0) return envVal;
    auto it = yaml.find(yamlKey);
    if (it != yaml.end() && !it->second.empty()) {
        try { return std::stoi(it->second); } catch (...) {}
    }
    return defaultVal;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

S3Resolver::S3Resolver() {
    TF_STATUS("S3Resolver v3.0: constructor");
}

S3Resolver::~S3Resolver() = default;

// ---------------------------------------------------------------------------
// Lazy initialization — called once on first resolve.
//
// Configuration priority (highest to lowest):
//   1. Environment variables (S3_RESOLVER_CACHE_DIR, etc.)
//   2. Config file: ~/.config/s3resolver/config.yaml
//   3. Hardcoded defaults
//
// This allows the resolver to work both inside Kit (where the Python
// extension can set env vars) AND standalone (usdview, custom C++ apps)
// where only the config file is available.
// ---------------------------------------------------------------------------

void S3Resolver::_EnsureInitialized() const {
    if (_s3Client) return;

    auto* self = const_cast<S3Resolver*>(this);

    // Load config file from well-known path
    std::string configPath = _ExpandHome("~/.config/s3resolver/config.yaml");
    auto yaml = _ReadConfigYaml(configPath);

    // --- Resolve each setting: env var > yaml > default ---

    std::string cacheDir = _GetConfigStr(
        TfGetEnvSetting(S3_RESOLVER_CACHE_DIR), yaml,
        "cache_dir", "~/.cache/s3resolver");
    cacheDir = _ExpandHome(cacheDir);

    int maxCacheMB = _GetConfigInt(
        TfGetEnvSetting(S3_RESOLVER_MAX_CACHE_MB), yaml,
        "max_cache_mb", 0);

    std::string validationStr = _GetConfigStr(
        TfGetEnvSetting(S3_RESOLVER_VALIDATION), yaml,
        "validation", "etag");
    self->_validation = _ParseValidation(validationStr);

    std::string region = _GetConfigStr(
        TfGetEnvSetting(S3_RESOLVER_REGION), yaml,
        "aws_region", "");
    std::string endpoint = _GetConfigStr(
        TfGetEnvSetting(S3_RESOLVER_ENDPOINT_URL), yaml,
        "endpoint_url", "");
    std::string profile = _GetConfigStr(
        TfGetEnvSetting(S3_RESOLVER_PROFILE), yaml,
        "aws_profile", "");
    int maxConn = _GetConfigInt(
        TfGetEnvSetting(S3_RESOLVER_MAX_CONNECTIONS), yaml,
        "max_connections", 128);
    int connTimeout = _GetConfigInt(
        TfGetEnvSetting(S3_RESOLVER_CONNECT_TIMEOUT_MS), yaml,
        "connect_timeout_ms", 10000);
    int reqTimeout = _GetConfigInt(
        TfGetEnvSetting(S3_RESOLVER_REQUEST_TIMEOUT_MS), yaml,
        "request_timeout_ms", 30000);

    self->_cache = std::make_shared<S3Cache>(cacheDir,
        static_cast<size_t>(maxCacheMB));
    self->_s3Client = std::make_shared<S3Client>(
        region, endpoint, profile, maxConn, connTimeout, reqTimeout);

    const char* validNames[] = {"etag", "last-modified", "none"};
    TF_STATUS("S3Resolver v3.0: initialized (cache=%s, region=%s, validation=%s)",
        cacheDir.c_str(), region.c_str(),
        validNames[static_cast<int>(self->_validation)]);

    // --- System MDL index (for post-crawl symlink fixup) ---
    //
    // MDL base modules (OmniUe4Base, OmniPBR, etc.) ship with Isaac Sim.
    // We index them by filename so _FixupMissingMdlModules() can quickly
    // look up and symlink any missing imports.
    //
    // Discovery: S3_RESOLVER_MDL_SYSTEM_PATH env > config.yaml > ISAACSIM_PATH fallback
    self->_systemMdlIndex.clear();

    std::string mdlPath = _GetConfigStr(
        TfGetEnvSetting(S3_RESOLVER_MDL_SYSTEM_PATH), yaml,
        "mdl_system_path", "");
    mdlPath = _ExpandHome(mdlPath);

    // Fallback: try ISAACSIM_PATH/kit/mdl/core
    if (mdlPath.empty()) {
        const char* isPath = std::getenv("ISAACSIM_PATH");
        if (isPath && isPath[0]) {
            auto candidate = std::filesystem::path(isPath) / "kit" / "mdl" / "core";
            if (std::filesystem::is_directory(candidate))
                mdlPath = candidate.string();
        }
    }

    // Index all .mdl files by filename for O(1) lookup
    if (!mdlPath.empty() && std::filesystem::is_directory(mdlPath)) {
        std::error_code ec;
        for (auto& entry : std::filesystem::recursive_directory_iterator(
                 mdlPath,
                 std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".mdl") {
                std::string basename = entry.path().filename().string();
                // First-found wins (don't overwrite)
                if (self->_systemMdlIndex.find(basename) ==
                    self->_systemMdlIndex.end()) {
                    self->_systemMdlIndex[basename] = entry.path();
                }
            }
        }
        TF_STATUS("S3Resolver: indexed %zu system MDL modules from %s",
                  self->_systemMdlIndex.size(), mdlPath.c_str());
    }
}

// ---------------------------------------------------------------------------
// Identifier operations
//
// v3.0: _Resolve returns local paths, so anchors from resolved paths are
// local filesystem paths.  We need to detect when an anchor is inside our
// cache directory and reverse-map it back to an s3:// URI for anchoring.
// ---------------------------------------------------------------------------

std::string S3Resolver::_CreateIdentifier(
    const std::string& assetPath,
    const ArResolvedPath& anchorAssetPath) const
{
    if (assetPath.empty()) return assetPath;

    // Absolute s3:// URI — normalise and return
    if (_IsS3Uri(assetPath)) {
        return _NormaliseS3Uri(assetPath);
    }

    // If anchor is an s3:// URI (shouldn't happen in v3.0 but handle anyway)
    if (!anchorAssetPath.IsEmpty()) {
        const std::string& anchor = anchorAssetPath.GetPathString();
        if (_IsS3Uri(anchor)) {
            return _AnchorS3Path(anchor, assetPath);
        }
    }

    // For relative paths with local anchors: the default filesystem resolver
    // handles this naturally since our cache mirrors S3 directory structure.
    // No special logic needed — relative refs just work.
    return assetPath;
}

std::string S3Resolver::_CreateIdentifierForNewAsset(
    const std::string& assetPath,
    const ArResolvedPath& anchorAssetPath) const
{
    return _CreateIdentifier(assetPath, anchorAssetPath);
}

// ---------------------------------------------------------------------------
// Cache validation
// ---------------------------------------------------------------------------

bool S3Resolver::_IsCacheValid(const CacheEntry& entry,
                                const S3ObjectMeta& meta) const
{
    switch (_validation) {
        case CacheValidation::ETag:
            return !entry.etag.empty() && entry.etag == meta.etag;
        case CacheValidation::LastModified:
            return !entry.lastModified.empty() &&
                   entry.lastModified == meta.lastModified;
        case CacheValidation::None:
            return true;  // If file exists, it's valid
    }
    return false;
}

// ---------------------------------------------------------------------------
// Download / validate a single file (called per S3 key)
// ---------------------------------------------------------------------------

std::string S3Resolver::_DownloadOrValidate(
    const std::string& bucket,
    const std::string& key,
    const std::string& s3Uri) const
{
    // 1. Check local cache
    CacheEntry entry = _cache->lookup(bucket, key);

    if (entry.valid) {
        // 2. Validate via HEAD request (unless validation=none)
        if (_validation == CacheValidation::None) {
            return entry.localPath;
        }

        auto meta = _s3Client->headObject(bucket, key);
        if (meta.has_value() && _IsCacheValid(entry, *meta)) {
            return entry.localPath;
        }
        // Cache stale — re-download below
    }

    // 3. HEAD to get metadata (skip if we already have it from validation)
    auto meta = _s3Client->headObject(bucket, key);
    if (!meta.has_value()) {
        TF_WARN("S3Resolver: object not found: %s", s3Uri.c_str());
        return {};
    }

    // 4. Download from S3
    std::string localPath = _cache->localPath(bucket, key);

    if (meta->contentLength > 8 * 1024 * 1024) {
        _s3Client->downloadObjectParallel(bucket, key, localPath);
    } else {
        _s3Client->downloadObject(bucket, key, localPath);
    }

    // 5. Update cache metadata
    _cache->store(bucket, key, meta->etag, meta->lastModified);

    TF_STATUS("S3Resolver: downloaded %s (%lld bytes)",
              s3Uri.c_str(), static_cast<long long>(meta->contentLength));

    return localPath;
}

// ---------------------------------------------------------------------------
// DFS dependency crawl
//
// Downloads the file at bucket/key if needed, then if it's a USD layer,
// parses ALL dependencies (composition arcs + asset-path attributes like
// MDL files and textures) and recursively downloads them.
//
// The visited set prevents cycles and redundant work across the entire
// resolve call.  Even cache-hit files are parsed for children since their
// dependencies might not be cached yet.
// ---------------------------------------------------------------------------

void S3Resolver::_CrawlDependencies(
    const std::string& bucket,
    const std::string& key,
    std::unordered_set<std::string>& visited) const
{
    std::string s3Uri = "s3://" + bucket + "/" + key;

    // Skip if already visited in this crawl
    if (!visited.insert(s3Uri).second) {
        return;
    }

    // Download or validate this file
    std::string localPath = _DownloadOrValidate(bucket, key, s3Uri);
    if (localPath.empty()) {
        return;  // File not found on S3 — skip
    }

    // Parse dependencies based on file type and recurse
    std::vector<std::string> childKeys;

    if (_IsUsdExtension(key)) {
        // USD layers: composition arcs + asset-path attributes
        childKeys = _ParseUsdDependencies(localPath, key);
    } else if (key.size() > 4 &&
               key.compare(key.size() - 4, 4, ".mdl") == 0) {
        // MDL files: `using .::Module` imports
        childKeys = _ParseMdlImports(localPath, key);
    }

    for (const auto& childKey : childKeys) {
        _CrawlDependencies(bucket, childKey, visited);
    }
}

// ---------------------------------------------------------------------------
// Parse a local USD file for ALL asset dependencies
//
// Uses SdfLayer::FindOrOpen() to parse the file and extract:
//   - Sublayer paths
//   - References (on all prims, recursively)
//   - Payloads (on all prims, recursively)
//   - Asset-path attributes (MDL files, textures, images, etc.)
//
// Returns a list of S3 keys (relative to the same bucket) that this
// layer depends on.  Only returns paths that look like relative asset
// references (not absolute filesystem paths or empty strings).
// ---------------------------------------------------------------------------

namespace {

/// Helper: if \p assetPath looks followable, resolve it against
/// \p parentDir (S3-key space) and append the resulting key to \p outKeys.
void _MaybeAddDep(
    const std::string& assetPath,
    const std::filesystem::path& parentDir,
    std::vector<std::string>& outKeys)
{
    if (!_IsFollowableRef(assetPath)) return;
    if (_IsS3Uri(assetPath)) {
        std::string b, k;
        if (_ParseS3Uri(assetPath, b, k)) {
            outKeys.push_back(k);
        }
    } else {
        auto resolved = (parentDir / assetPath).lexically_normal();
        outKeys.push_back(resolved.string());
    }
}

/// Extract SdfAssetPath values from a VtValue.
/// Handles both singular SdfAssetPath and VtArray<SdfAssetPath>.
void _CollectAssetPathsFromValue(
    const VtValue& val,
    const std::filesystem::path& parentDir,
    std::vector<std::string>& outKeys)
{
    if (val.IsHolding<SdfAssetPath>()) {
        const auto& ap = val.UncheckedGet<SdfAssetPath>();
        _MaybeAddDep(ap.GetAssetPath(), parentDir, outKeys);
    } else if (val.IsHolding<VtArray<SdfAssetPath>>()) {
        for (const auto& ap : val.UncheckedGet<VtArray<SdfAssetPath>>()) {
            _MaybeAddDep(ap.GetAssetPath(), parentDir, outKeys);
        }
    }
}

/// Recursively collect ALL dependencies from a prim spec and
/// all of its descendant prim specs:
///   - Composition arcs (references, payloads)
///   - Asset-path attributes (MDL files, textures, etc.)
void _CollectPrimDeps(
    const SdfPrimSpecHandle& prim,
    const std::filesystem::path& parentDir,
    std::vector<std::string>& outKeys)
{
    if (!prim) return;

    // References
    if (prim->HasReferences()) {
        const SdfReferencesProxy refs = prim->GetReferenceList();
        for (const auto& ref : refs.GetAddedOrExplicitItems()) {
            _MaybeAddDep(ref.GetAssetPath(), parentDir, outKeys);
        }
    }

    // Payloads
    if (prim->HasPayloads()) {
        const SdfPayloadsProxy payloads = prim->GetPayloadList();
        for (const auto& payload : payloads.GetAddedOrExplicitItems()) {
            _MaybeAddDep(payload.GetAssetPath(), parentDir, outKeys);
        }
    }

    // Attribute default values — catch MDL files, textures, etc.
    for (const auto& attr : prim->GetAttributes()) {
        if (!attr) continue;
        VtValue defVal = attr->GetDefaultValue();
        if (!defVal.IsEmpty()) {
            _CollectAssetPathsFromValue(defVal, parentDir, outKeys);
        }
    }

    // Recurse into child prims
    for (const auto& child : prim->GetNameChildren()) {
        _CollectPrimDeps(child, parentDir, outKeys);
    }
}

}  // anonymous namespace

std::vector<std::string> S3Resolver::_ParseUsdDependencies(
    const std::string& localPath,
    const std::string& parentKey) const
{
    std::vector<std::string> keys;

    // Open the layer (read-only, no edits)
    SdfLayerRefPtr layer = SdfLayer::FindOrOpen(localPath);
    if (!layer) {
        TF_WARN("S3Resolver: failed to open layer for dep scan: %s", localPath.c_str());
        return keys;
    }

    // Parent directory in S3 key space (for resolving relative paths)
    std::filesystem::path parentDir = std::filesystem::path(parentKey).parent_path();

    // 1. Sublayers
    const std::vector<std::string>& sublayers = layer->GetSubLayerPaths();
    for (const auto& sublayer : sublayers) {
        if (!_IsFollowableRef(sublayer)) continue;
        if (_IsS3Uri(sublayer)) {
            std::string b, k;
            if (_ParseS3Uri(sublayer, b, k)) {
                keys.push_back(k);
            }
        } else {
            auto resolved = (parentDir / sublayer).lexically_normal();
            keys.push_back(resolved.string());
        }
    }

    // 2. References and payloads from all prims (recursive traversal)
    SdfPrimSpecHandle rootPrim = layer->GetPseudoRoot();
    if (rootPrim) {
        for (const auto& child : rootPrim->GetNameChildren()) {
            _CollectPrimDeps(child, parentDir, keys);
        }
    }

    if (!keys.empty()) {
        TF_STATUS("S3Resolver: found %zu dependencies in %s",
                  keys.size(), parentKey.c_str());
    }

    return keys;
}

// ---------------------------------------------------------------------------
// Parse MDL files for `using .::ModuleName` imports
//
// MDL materials often import shared base modules like OmniUe4Base or
// OmniUe4Function via `using .::ModuleName import *`.  These are resolved
// by the MDL compiler relative to the importing file's directory.
//
// We parse the MDL source for these imports and return S3 keys for the
// imported modules, placed in the same directory as the importing MDL.
// The DFS crawler will then try to download them from S3.
//
// If the module doesn't exist at the expected S3 key, _DownloadOrValidate
// returns empty and the crawler moves on — the MDL compiler will use its
// own fallback search paths (or fail gracefully with a warning).
// ---------------------------------------------------------------------------

std::vector<std::string> S3Resolver::_ParseMdlImports(
    const std::string& localPath,
    const std::string& parentKey) const
{
    std::vector<std::string> keys;

    std::ifstream file(localPath);
    if (!file.is_open()) return keys;

    // Parent directory in S3 key space
    std::filesystem::path parentDir = std::filesystem::path(parentKey).parent_path();

    // Match patterns like:
    //   using .::ModuleName import *;
    //   import .::ModuleName::*;
    //   using .::ModuleName;
    // The .:: prefix means "current package" (same directory as this file)
    static const std::regex re(
        R"((?:using|import)\s+\.::(\w+))",
        std::regex::optimize);

    std::unordered_set<std::string> seen;
    std::string line;
    while (std::getline(file, line)) {
        std::sregex_iterator it(line.begin(), line.end(), re);
        std::sregex_iterator end;
        for (; it != end; ++it) {
            std::string moduleName = (*it)[1].str();
            if (seen.insert(moduleName).second) {
                auto mdlKey = (parentDir / (moduleName + ".mdl")).lexically_normal();
                keys.push_back(mdlKey.string());
            }
        }
    }

    if (!keys.empty()) {
        TF_STATUS("S3Resolver: found %zu MDL imports in %s",
                  keys.size(), parentKey.c_str());
    }

    return keys;
}


// ---------------------------------------------------------------------------
// Post-crawl MDL fixup — symlink system MDL modules into cache directories
//
// After the DFS crawl, scan all cached .mdl files for `using .::Module`
// imports.  If the imported module doesn't exist in the same cache directory
// but IS a system MDL (shipped with Isaac Sim / Kit), create a symlink
// from the cache directory to the system installation.
//
// This handles standard MDL base modules (OmniUe4Base, OmniUe4Function,
// OmniPBR, etc.) that are imported via `using .::ModuleName` but aren't
// in the S3 asset tree — they're part of the runtime.
//
// Symlinks are used instead of copies to:
//   - Avoid duplicating large module trees
//   - Automatically pick up system updates
//   - Mirror the v2.2 approach
// ---------------------------------------------------------------------------

void S3Resolver::_FixupMissingMdlModules(const std::string& bucket) const
{
    if (_systemMdlIndex.empty()) return;  // No system MDLs discovered

    std::filesystem::path cacheRoot = _cache->cacheDir() / bucket;
    if (!std::filesystem::exists(cacheRoot)) return;

    // Collect all cached .mdl files
    std::vector<std::filesystem::path> allMdlFiles;
    std::error_code ec;
    for (auto& entry : std::filesystem::recursive_directory_iterator(
             cacheRoot, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".mdl") {
            allMdlFiles.push_back(entry.path());
        }
    }

    // Scan each .mdl file for `using .::Module` imports
    static const std::regex re(
        R"((?:using|import)\s+\.::(\w+))",
        std::regex::optimize);

    int fixups = 0;
    for (const auto& mdlPath : allMdlFiles) {
        std::ifstream file(mdlPath);
        if (!file.is_open()) continue;

        std::filesystem::path mdlDir = mdlPath.parent_path();
        std::string line;
        while (std::getline(file, line)) {
            std::sregex_iterator it(line.begin(), line.end(), re);
            std::sregex_iterator end;
            for (; it != end; ++it) {
                std::string moduleName = (*it)[1].str();
                std::string moduleFile = moduleName + ".mdl";
                std::filesystem::path targetPath = mdlDir / moduleFile;

                // Skip if already present (real file or existing symlink)
                if (std::filesystem::exists(targetPath)) continue;

                // Look up in system MDL index
                auto sysIt = _systemMdlIndex.find(moduleFile);
                if (sysIt != _systemMdlIndex.end()) {
                    std::filesystem::create_symlink(
                        sysIt->second, targetPath, ec);
                    if (!ec) {
                        ++fixups;
                        TF_STATUS("S3Resolver: symlinked system MDL %s -> %s",
                                  targetPath.string().c_str(),
                                  sysIt->second.string().c_str());
                    }
                }
            }
        }
    }

    if (fixups > 0) {
        TF_STATUS("S3Resolver: MDL fixup completed — %d system modules symlinked", fixups);
    }
}
// ---------------------------------------------------------------------------
// Resolution (with in-flight deduplication + DFS crawl)
//
// v3.0: Always returns a LOCAL filesystem path.  The DFS crawl ensures
// all composition arc dependencies are pre-downloaded to cache before
// USD's composition engine tries to resolve them as relative paths.
// ---------------------------------------------------------------------------

ArResolvedPath S3Resolver::_Resolve(const std::string& assetPath) const {
    if (assetPath.empty() || !_IsS3Uri(assetPath)) {
        return ArResolvedPath();
    }

    std::string bucket, key;
    if (!_ParseS3Uri(assetPath, bucket, key)) {
        TF_WARN("S3Resolver: malformed S3 URI: %s", assetPath.c_str());
        return ArResolvedPath();
    }

    _EnsureInitialized();

    // --- In-flight deduplication ---
    //
    // When multiple USD threads resolve the same s3:// URI concurrently,
    // only one download+crawl happens.  Other threads wait on the same future.

    std::string s3Uri = "s3://" + bucket + "/" + key;
    std::shared_future<std::string> future;
    bool isInitiator = false;
    std::shared_ptr<std::promise<std::string>> promise;

    {
        std::lock_guard<std::mutex> lock(_inflightMutex);
        auto it = _inflight.find(s3Uri);
        if (it != _inflight.end()) {
            future = it->second;
        } else {
            promise = std::make_shared<std::promise<std::string>>();
            future = promise->get_future().share();
            _inflight[s3Uri] = future;
            isInitiator = true;
        }
    }

    if (isInitiator) {
        try {
            // DFS crawl: download this file + all its USD/MDL dependencies
            std::unordered_set<std::string> visited;
            _CrawlDependencies(bucket, key, visited);

            // Post-crawl MDL fixup: resolve missing MDL base modules.
            // MDL files use `using .::ModuleName` (same-directory import).
            // Shared modules like OmniUe4Base.mdl may only exist in one S3
            // directory but are needed in many.  After all downloads finish,
            // scan for missing .mdl imports and copy from wherever they
            // exist in the cache.
            _FixupMissingMdlModules(bucket);

            // The local path for the originally requested file
            std::string localPath = _cache->localPath(bucket, key);

            if (!std::filesystem::exists(localPath)) {
                promise->set_value({});
            } else {
                promise->set_value(localPath);
            }
        } catch (...) {
            promise->set_exception(std::current_exception());
        }

        // Clean up inflight entry
        {
            std::lock_guard<std::mutex> lock(_inflightMutex);
            _inflight.erase(s3Uri);
        }
    }

    // All threads get the result here
    try {
        std::string localPath = future.get();
        if (localPath.empty()) {
            return ArResolvedPath();
        }
        return ArResolvedPath(localPath);
    } catch (const std::exception& ex) {
        TF_WARN("S3Resolver: failed to resolve %s: %s",
                 s3Uri.c_str(), ex.what());
        return ArResolvedPath();
    }
}

ArResolvedPath S3Resolver::_ResolveForNewAsset(
    const std::string& assetPath) const
{
    if (!_IsS3Uri(assetPath)) {
        return ArResolvedPath();
    }

    std::string bucket, key;
    if (!_ParseS3Uri(assetPath, bucket, key)) {
        return ArResolvedPath();
    }

    _EnsureInitialized();
    return ArResolvedPath(_cache->localPath(bucket, key));
}

// ---------------------------------------------------------------------------
// Context operations (unchanged — no custom context needed)
// ---------------------------------------------------------------------------

ArResolverContext S3Resolver::_CreateDefaultContext() const {
    return ArResolverContext();
}

ArResolverContext S3Resolver::_CreateDefaultContextForAsset(
    const std::string& /*assetPath*/) const {
    return ArResolverContext();
}

ArResolverContext S3Resolver::_CreateContextFromString(
    const std::string& /*contextStr*/) const {
    return ArResolverContext();
}

void S3Resolver::_RefreshContext(const ArResolverContext& /*context*/) {
    // Invalidate in-memory state.  Disk cache remains valid.
}

ArResolverContext S3Resolver::_GetCurrentContext() const {
    return ArResolverContext();
}

bool S3Resolver::_IsContextDependentPath(
    const std::string& /*assetPath*/) const {
    return false;
}

// ---------------------------------------------------------------------------
// File/asset operations
//
// v3.0: Resolved paths are always local, so these are straightforward.
// No reverse map needed.
// ---------------------------------------------------------------------------

std::string S3Resolver::_GetExtension(const std::string& assetPath) const {
    return _GetFileExtension(assetPath);
}

ArAssetInfo S3Resolver::_GetAssetInfo(
    const std::string& /*assetPath*/,
    const ArResolvedPath& /*resolvedPath*/) const {
    return ArAssetInfo();
}

ArTimestamp S3Resolver::_GetModificationTimestamp(
    const std::string& /*assetPath*/,
    const ArResolvedPath& resolvedPath) const
{
    const std::string& path = resolvedPath.GetPathString();
    if (path.empty()) return ArTimestamp();

    try {
        auto ftime = std::filesystem::last_write_time(path);
        auto dur = ftime.time_since_epoch();
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(dur);
        return ArTimestamp(static_cast<double>(secs.count()));
    } catch (...) {
        return ArTimestamp();
    }
}

std::shared_ptr<ArAsset> S3Resolver::_OpenAsset(
    const ArResolvedPath& resolvedPath) const
{
    // v3.0: resolved paths are always local — just open them
    return ArFilesystemAsset::Open(resolvedPath);
}

bool S3Resolver::_CanWriteAssetToPath(
    const ArResolvedPath& /*resolvedPath*/,
    std::string* whyNot) const
{
    if (whyNot) {
        *whyNot = "S3Resolver does not support writing assets. "
                  "Use aws-cli or SDK directly to upload to S3.";
    }
    return false;
}

std::shared_ptr<ArWritableAsset> S3Resolver::_OpenAssetForWrite(
    const ArResolvedPath& /*resolvedPath*/,
    ArResolver::WriteMode /*writeMode*/) const
{
    TF_WARN("S3Resolver: write operations are not supported.");
    return nullptr;
}

PXR_NAMESPACE_CLOSE_SCOPE
