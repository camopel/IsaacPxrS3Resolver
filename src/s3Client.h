// Copyright 2025 camopel
// SPDX-License-Identifier: MIT
//
// s3Client.h — Thread-safe AWS S3 client wrapper using aws-sdk-cpp.
//
// Provides HeadObject, GetObject and parallel download support.

#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Forward-declare AWS SDK types to keep the header light.
namespace Aws { namespace S3 { class S3Client; } }
namespace Aws { namespace Utils { namespace Threading { class PooledThreadExecutor; } } }
namespace Aws { namespace Transfer { class TransferManager; } }

/// Metadata returned by a HEAD request on an S3 object.
struct S3ObjectMeta {
    std::string etag;           ///< ETag (quoted by S3, we strip the quotes)
    std::string lastModified;   ///< Last-Modified header value (RFC 7232)
    int64_t     contentLength;  ///< Size in bytes
};

/// High-level, thread-safe S3 client.
///
/// Uses the standard AWS credential chain:
///   Environment → ~/.aws/credentials → EC2 instance role → etc.
///
/// The underlying Aws::S3::S3Client is thread-safe by design; we wrap
/// it for convenience and to manage SDK lifecycle.
///
class S3Client {
public:
    /// Initialise the AWS SDK (if not already) and create an S3 client.
    ///
    /// \param region       AWS region (empty → use SDK default / env)
    /// \param endpointUrl  Custom S3-compatible endpoint (MinIO, LocalStack)
    /// \param profile      AWS credential profile name (empty → default)
    /// \param maxConnections  Maximum concurrent connections (default 128)
    /// \param connectTimeoutMs Connection timeout in milliseconds (default 10000)
    /// \param requestTimeoutMs Request timeout in milliseconds (default 30000)
    explicit S3Client(
        const std::string& region = "",
        const std::string& endpointUrl = "",
        const std::string& profile = "",
        int maxConnections = 128,
        int connectTimeoutMs = 10000,
        int requestTimeoutMs = 30000);

    ~S3Client();

    // Non-copyable
    S3Client(const S3Client&) = delete;
    S3Client& operator=(const S3Client&) = delete;

    // ---------------------------------------------------------------
    // Operations
    // ---------------------------------------------------------------

    /// HEAD an S3 object.  Returns nullopt on 404, throws on other errors.
    std::optional<S3ObjectMeta> headObject(
        const std::string& bucket,
        const std::string& key) const;

    /// Download an S3 object to a local file.
    /// Creates parent directories as needed.
    /// Throws on failure.
    void downloadObject(
        const std::string& bucket,
        const std::string& key,
        const std::string& localPath) const;

    /// Download an S3 object using the Transfer Manager for large files
    /// (multi-part parallel download).
    /// Throws on failure.
    void downloadObjectParallel(
        const std::string& bucket,
        const std::string& key,
        const std::string& localPath) const;

    /// List object keys under a prefix.
    /// Returns keys (without the prefix stripped).
    std::vector<std::string> listObjects(
        const std::string& bucket,
        const std::string& prefix) const;

private:
    /// Guard for lazy TransferManager initialization.
    mutable std::once_flag _transferInit;
    mutable std::shared_ptr<Aws::Utils::Threading::PooledThreadExecutor> _executor;
    mutable std::shared_ptr<Aws::Transfer::TransferManager> _transferMgr;

    std::shared_ptr<Aws::S3::S3Client> _client;

    /// SDK initialisation (once, never shut down — see s3Client.cpp).
    static std::once_flag _sdkInitFlag;
    void _initSdk();
    void _ensureTransferManager() const;

    /// Strip surrounding quotes from an ETag string.
    static std::string _stripQuotes(const std::string& s);
};
