// Copyright 2025 camopel
// SPDX-License-Identifier: MIT
//
// s3Cache.cpp — Persistent local disk cache implementation.

#include "s3Cache.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

S3Cache::S3Cache(const std::string& cacheDir, size_t maxSizeMB)
    : _maxSizeBytes(maxSizeMB * 1024ULL * 1024ULL)
{
    if (cacheDir.empty()) {
        const char* home = std::getenv("HOME");
        if (home) {
            _cacheDir = std::filesystem::path(home) / ".cache";
        } else {
            _cacheDir = std::filesystem::path("/tmp");
        }
    } else {
        // Expand ~ at the beginning
        if (!cacheDir.empty() && cacheDir[0] == '~') {
            const char* home = std::getenv("HOME");
            _cacheDir = std::filesystem::path(
                std::string(home ? home : "/tmp") + cacheDir.substr(1));
        } else {
            _cacheDir = std::filesystem::path(cacheDir);
        }
    }

    // Create the directory if it doesn't exist
    std::error_code ec;
    std::filesystem::create_directories(_cacheDir, ec);
}

// ---------------------------------------------------------------------------
// Lookup
// ---------------------------------------------------------------------------

CacheEntry S3Cache::lookup(const std::string& bucket,
                           const std::string& key) const
{
    std::shared_lock lock(_mutex);

    auto fp = _filePath(bucket, key);
    auto mp = _metaPath(fp);

    CacheEntry entry;
    entry.localPath = fp.string();
    entry.valid = std::filesystem::exists(fp);

    if (entry.valid) {
        auto meta = _readMeta(mp);
        if (meta.has_value()) {
            entry.etag = meta->etag;
            entry.lastModified = meta->lastModified;
        }
    }

    return entry;
}

// ---------------------------------------------------------------------------
// Store
// ---------------------------------------------------------------------------

void S3Cache::store(const std::string& bucket, const std::string& key,
                    const std::string& etag, const std::string& lastModified)
{
    std::unique_lock lock(_mutex);

    auto fp = _filePath(bucket, key);
    auto mp = _metaPath(fp);

    _writeMeta(mp, etag, lastModified);
}

// ---------------------------------------------------------------------------
// Local path
// ---------------------------------------------------------------------------

std::string S3Cache::localPath(const std::string& bucket,
                                const std::string& key) const
{
    return _filePath(bucket, key).string();
}

// ---------------------------------------------------------------------------
// Invalidate
// ---------------------------------------------------------------------------

bool S3Cache::invalidate(const std::string& bucket, const std::string& key) {
    std::unique_lock lock(_mutex);

    auto fp = _filePath(bucket, key);
    auto mp = _metaPath(fp);

    std::error_code ec;
    bool removed = false;
    if (std::filesystem::remove(fp, ec)) removed = true;
    if (std::filesystem::remove(mp, ec)) removed = true;
    return removed;
}

// ---------------------------------------------------------------------------
// Clear all
// ---------------------------------------------------------------------------

size_t S3Cache::clearAll() {
    std::unique_lock lock(_mutex);

    size_t count = 0;
    std::error_code ec;
    for (auto& entry : std::filesystem::recursive_directory_iterator(_cacheDir, ec)) {
        if (entry.is_regular_file()) {
            ++count;
        }
    }

    std::filesystem::remove_all(_cacheDir, ec);
    std::filesystem::create_directories(_cacheDir, ec);
    return count;
}

// ---------------------------------------------------------------------------
// Stats
// ---------------------------------------------------------------------------

CacheStats S3Cache::stats() const {
    std::shared_lock lock(_mutex);

    CacheStats s{0, 0, 0};
    std::error_code ec;

    for (auto& entry : std::filesystem::recursive_directory_iterator(_cacheDir, ec)) {
        if (!entry.is_regular_file()) continue;

        auto name = entry.path().filename().string();
        if (name.size() > 7 &&
            name.substr(name.size() - 7) == ".s3meta") {
            ++s.metaCount;
        } else {
            ++s.assetCount;
            s.totalSizeBytes += entry.file_size();
        }
    }

    return s;
}

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

std::filesystem::path S3Cache::_filePath(const std::string& bucket,
                                          const std::string& key) const
{
    return _cacheDir / bucket / key;
}

std::filesystem::path S3Cache::_metaPath(
    const std::filesystem::path& filePath) const
{
    return std::filesystem::path(filePath.string() + ".s3meta");
}

std::optional<CacheMeta> S3Cache::_readMeta(
    const std::filesystem::path& metaPath) const
{
    if (!std::filesystem::exists(metaPath)) {
        return std::nullopt;
    }

    std::ifstream ifs(metaPath);
    if (!ifs.is_open()) return std::nullopt;

    std::string content((std::istreambuf_iterator<char>(ifs)),
                         std::istreambuf_iterator<char>());

    CacheMeta meta;

    // Parse "etag" value
    auto etagPos = content.find("\"etag\"");
    if (etagPos != std::string::npos) {
        auto colonPos = content.find(':', etagPos + 6);
        if (colonPos != std::string::npos) {
            auto openQuote = content.find('"', colonPos + 1);
            if (openQuote != std::string::npos) {
                auto closeQuote = content.find('"', openQuote + 1);
                if (closeQuote != std::string::npos) {
                    meta.etag = content.substr(openQuote + 1, closeQuote - openQuote - 1);
                }
            }
        }
    }

    // Parse "lastModified" value
    auto lmPos = content.find("\"lastModified\"");
    if (lmPos != std::string::npos) {
        auto colonPos = content.find(':', lmPos + 14);
        if (colonPos != std::string::npos) {
            auto openQuote = content.find('"', colonPos + 1);
            if (openQuote != std::string::npos) {
                auto closeQuote = content.find('"', openQuote + 1);
                if (closeQuote != std::string::npos) {
                    meta.lastModified = content.substr(openQuote + 1, closeQuote - openQuote - 1);
                }
            }
        }
    }

    if (meta.etag.empty() && meta.lastModified.empty()) {
        return std::nullopt;
    }

    return meta;
}

void S3Cache::_writeMeta(const std::filesystem::path& metaPath,
                          const std::string& etag,
                          const std::string& lastModified) const
{
    // Ensure parent directory exists
    std::error_code ec;
    std::filesystem::create_directories(metaPath.parent_path(), ec);

    std::ofstream ofs(metaPath, std::ios::trunc);
    if (ofs.is_open()) {
        ofs << "{\"etag\": \"" << etag
            << "\", \"lastModified\": \"" << lastModified
            << "\"}";
    }
}
