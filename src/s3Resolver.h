// Copyright 2025 camopel
// SPDX-License-Identifier: MIT
//
// s3Resolver.h — AR 2.0 URI resolver for s3:// URIs (v3.0)
//
// Architecture:
//   When _Resolve receives an s3:// URI, it:
//     1. Downloads the file to local cache (mirroring S3 bucket structure)
//     2. If the file is a USD layer, parses its composition arcs (sublayers,
//        references, payloads) and recursively downloads all dependencies (DFS)
//     3. Returns the LOCAL cache path
//
//   Since the cache mirrors the S3 directory structure exactly, all relative
//   paths within USD files remain valid against the local filesystem.
//   MDL, textures, and other non-USD assets are found naturally by their
//   consumers (NVIDIA MDL compiler, texture loaders) without any special
//   resolver logic.
//
//   The resolver is only invoked for explicit s3:// URIs. After the initial
//   resolve, relative references go through the default filesystem resolver.

#pragma once

#include "s3Cache.h"
#include "s3Client.h"

#include "pxr/pxr.h"
#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/ar/resolvedPath.h"
#include "pxr/usd/ar/resolverContext.h"
#include "pxr/usd/ar/asset.h"
#include "pxr/usd/ar/assetInfo.h"
#include "pxr/usd/ar/timestamp.h"

#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

// Forward declarations
class S3Cache;
class S3Client;

PXR_NAMESPACE_OPEN_SCOPE

/// \class S3Resolver
///
/// An ArResolver subclass that resolves s3:// URIs by downloading
/// assets from Amazon S3 and caching them on local disk.
///
/// v3.0 — DFS dependency crawl approach:
///   - Downloads USD file to local cache (mirroring S3 structure)
///   - Parses composition arcs and recursively downloads dependencies
///   - Returns local cache path (not s3:// URI)
///   - All relative references resolve naturally via filesystem
///   - No special MDL/texture handling needed
///
class S3Resolver final : public ArResolver
{
public:
    S3Resolver();
    ~S3Resolver() override;

    // Non-copyable
    S3Resolver(const S3Resolver&) = delete;
    S3Resolver& operator=(const S3Resolver&) = delete;

protected:
    // ---- Identifier operations ----

    std::string _CreateIdentifier(
        const std::string& assetPath,
        const ArResolvedPath& anchorAssetPath) const override;

    std::string _CreateIdentifierForNewAsset(
        const std::string& assetPath,
        const ArResolvedPath& anchorAssetPath) const override;

    // ---- Resolution ----

    ArResolvedPath _Resolve(
        const std::string& assetPath) const override;

    ArResolvedPath _ResolveForNewAsset(
        const std::string& assetPath) const override;

    // ---- Context operations ----

    ArResolverContext _CreateDefaultContext() const override;

    ArResolverContext _CreateDefaultContextForAsset(
        const std::string& assetPath) const override;

    ArResolverContext _CreateContextFromString(
        const std::string& contextStr) const override;

    void _RefreshContext(
        const ArResolverContext& context) override;

    ArResolverContext _GetCurrentContext() const override;

    bool _IsContextDependentPath(
        const std::string& assetPath) const override;

    // ---- File/asset operations ----

    std::string _GetExtension(
        const std::string& assetPath) const override;

    ArAssetInfo _GetAssetInfo(
        const std::string& assetPath,
        const ArResolvedPath& resolvedPath) const override;

    ArTimestamp _GetModificationTimestamp(
        const std::string& assetPath,
        const ArResolvedPath& resolvedPath) const override;

    std::shared_ptr<ArAsset> _OpenAsset(
        const ArResolvedPath& resolvedPath) const override;

    bool _CanWriteAssetToPath(
        const ArResolvedPath& resolvedPath,
        std::string* whyNot) const override;

    std::shared_ptr<ArWritableAsset> _OpenAssetForWrite(
        const ArResolvedPath& resolvedPath,
        ArResolver::WriteMode writeMode) const override;

private:
    /// Lazily-initialized S3 client and cache.  Shared across all threads.
    std::shared_ptr<S3Client> _s3Client;
    std::shared_ptr<S3Cache>  _cache;

    /// Cache validation strategy.
    CacheValidation _validation = CacheValidation::ETag;

    /// System MDL search directories (discovered from Isaac Sim / Kit).
    /// Indexed by basename for fast lookup.
    mutable std::unordered_map<std::string, std::filesystem::path> _systemMdlIndex;

    /// In-flight download deduplication.
    /// Key: "s3://bucket/key" → shared_future for the local path result.
    mutable std::mutex _inflightMutex;
    mutable std::unordered_map<std::string, std::shared_future<std::string>> _inflight;

    /// Initialise the client/cache singletons (thread-safe, idempotent).
    void _EnsureInitialized() const;

    /// Download a single file from S3 (with cache validation).
    /// Returns the local cache path, or empty string on failure.
    std::string _DownloadOrValidate(
        const std::string& bucket,
        const std::string& key,
        const std::string& s3Uri) const;

    /// Check if a cached entry is still valid based on the configured strategy.
    bool _IsCacheValid(const CacheEntry& entry, const S3ObjectMeta& meta) const;

    /// DFS dependency crawl: download a USD file's dependencies recursively.
    /// - Downloads the file if not already cached (or validates cache)
    /// - If it's a USD layer, parses composition arcs and recurses
    /// - Tracks visited set to avoid cycles and redundant work
    /// - Still parses cached files to discover un-cached children
    void _CrawlDependencies(
        const std::string& bucket,
        const std::string& key,
        std::unordered_set<std::string>& visited) const;

    /// Parse a local USD file and extract all referenced asset paths
    /// (sublayers, references, payloads, asset-path attributes).
    /// Returns S3 keys relative to the same bucket.
    std::vector<std::string> _ParseUsdDependencies(
        const std::string& localPath,
        const std::string& parentKey) const;

    /// Parse a local MDL file for `using .::ModuleName` imports.
    /// Returns S3 keys for the imported modules (relative to same bucket).
    std::vector<std::string> _ParseMdlImports(
        const std::string& localPath,
        const std::string& parentKey) const;

    /// Post-crawl fixup: find MDL files that import modules via `using .::X`
    /// where the imported module doesn't exist in the same directory, but does
    /// exist elsewhere in the cache.  Copy the module to the needing directory.
    void _FixupMissingMdlModules(const std::string& bucket) const;
};

PXR_NAMESPACE_CLOSE_SCOPE
