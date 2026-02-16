// Copyright 2025 camopel
// SPDX-License-Identifier: MIT
//
// s3Cache.h — Persistent local disk cache with ETag + Last-Modified validation.
//
// Assets are stored on disk mirroring the S3 bucket/key hierarchy.
// A sidecar `.s3meta` JSON file stores the ETag and Last-Modified for each
// cached object.  Cache hits are virtually free (stat + string compare).

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>

/// Validation strategy for cache freshness checks.
enum class CacheValidation {
    ETag,          ///< Validate via ETag (default, most reliable)
    LastModified,  ///< Validate via Last-Modified header
    None           ///< Skip validation — use cache if file exists (offline mode)
};

/// Metadata stored alongside each cached file.
struct CacheMeta {
    std::string etag;          ///< ETag from last download
    std::string lastModified;  ///< Last-Modified header from last download
};

/// Value object returned from cache lookups.
struct CacheEntry {
    std::string localPath;     ///< Absolute local path to cached file
    std::string etag;          ///< ETag stored at last download
    std::string lastModified;  ///< Last-Modified stored at last download
    bool        valid;         ///< Whether the local file exists
};

/// Statistics about the cache state.
struct CacheStats {
    size_t   assetCount;     ///< Number of cached asset files
    size_t   metaCount;      ///< Number of .s3meta sidecar files
    uint64_t totalSizeBytes; ///< Total size of asset files in bytes
};

/// Thread-safe persistent disk cache for S3 objects.
///
/// Directory layout:
///   <cacheDir>/<bucket>/<key>           — the cached file
///   <cacheDir>/<bucket>/<key>.s3meta    — sidecar with {"etag":"...","lastModified":"..."}
///
class S3Cache {
public:
    /// Construct a cache rooted at \p cacheDir.
    /// \p maxSizeMB (0 = unlimited) triggers LRU eviction when exceeded.
    explicit S3Cache(
        const std::string& cacheDir = "",
        size_t maxSizeMB = 0);

    ~S3Cache() = default;

    // Non-copyable, movable
    S3Cache(const S3Cache&) = delete;
    S3Cache& operator=(const S3Cache&) = delete;

    /// Return the root cache directory.
    const std::filesystem::path& cacheDir() const { return _cacheDir; }

    // ---------------------------------------------------------------
    // Lookup / store
    // ---------------------------------------------------------------

    /// Look up an S3 URI in the cache.
    /// Returns a CacheEntry with `valid=true` if the file exists on disk.
    CacheEntry lookup(const std::string& bucket, const std::string& key) const;

    /// Record that we have successfully downloaded an S3 object.
    /// Writes the file's sidecar metadata (ETag + Last-Modified).
    void store(const std::string& bucket, const std::string& key,
               const std::string& etag, const std::string& lastModified = "");

    /// Return the local filesystem path that *would* be used for this object,
    /// regardless of whether the file currently exists.
    std::string localPath(const std::string& bucket, const std::string& key) const;

    // ---------------------------------------------------------------
    // Maintenance
    // ---------------------------------------------------------------

    /// Invalidate (delete) a cached file and its metadata.
    bool invalidate(const std::string& bucket, const std::string& key);

    /// Remove all cached files.  Returns count of files removed.
    size_t clearAll();

    /// Compute aggregate statistics about cached files.
    CacheStats stats() const;

private:
    std::filesystem::path _cacheDir;
    size_t _maxSizeBytes;

    /// Protects metadata writes (rare); reads use shared lock.
    mutable std::shared_mutex _mutex;

    /// Compute local filesystem path for bucket/key pair.
    std::filesystem::path _filePath(const std::string& bucket,
                                     const std::string& key) const;
    std::filesystem::path _metaPath(const std::filesystem::path& filePath) const;

    /// Read metadata from sidecar file.
    std::optional<CacheMeta> _readMeta(const std::filesystem::path& metaPath) const;

    /// Write metadata to sidecar file.
    void _writeMeta(const std::filesystem::path& metaPath,
                    const std::string& etag,
                    const std::string& lastModified) const;
};
