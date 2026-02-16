// Copyright 2025 camopel
// SPDX-License-Identifier: MIT
//
// s3Client.cpp — AWS SDK for C++ S3 client wrapper.

#include "s3Client.h"

#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/client/ClientConfiguration.h>
#include <aws/core/utils/DateTime.h>
#include <aws/core/utils/threading/Executor.h>
#include <aws/s3/S3Client.h>
#include <aws/s3/S3ServiceClientModel.h>
#include <aws/s3/model/GetObjectRequest.h>
#include <aws/s3/model/HeadObjectRequest.h>
#include <aws/s3/model/ListObjectsV2Request.h>
#include <aws/transfer/TransferManager.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

// ---------------------------------------------------------------------------
// SDK lifecycle management
//
// InitAPI is called once on first use.  We intentionally SKIP ShutdownAPI:
//
// The resolver .so is loaded by USD's plugin system as a static singleton.
// At process exit, C++ static destructors run in unpredictable order.
// Calling Aws::ShutdownAPI while USD's TfType registry, logging, or curl
// are already torn down causes segfaults.
//
// Skipping ShutdownAPI is safe — the OS reclaims all memory and file
// descriptors on exit.  AWS SDK itself documents that ShutdownAPI is
// optional when the process is about to terminate.
// ---------------------------------------------------------------------------

std::once_flag S3Client::_sdkInitFlag;

void S3Client::_initSdk() {
    std::call_once(_sdkInitFlag, []() {
        Aws::SDKOptions options;
        Aws::InitAPI(options);
    });
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

S3Client::S3Client(const std::string& region,
                   const std::string& endpointUrl,
                   const std::string& profile,
                   int maxConnections,
                   int connectTimeoutMs,
                   int requestTimeoutMs)
{
    _initSdk();

    // New SDK uses S3ClientConfiguration (not plain ClientConfiguration)
    Aws::S3::S3ClientConfiguration config;

    if (!region.empty()) {
        config.region = region.c_str();
    }
    if (!endpointUrl.empty()) {
        config.endpointOverride = endpointUrl.c_str();
    }

    // Tunable connection parameters
    config.maxConnections = maxConnections;
    config.connectTimeoutMs = connectTimeoutMs;
    config.requestTimeoutMs = requestTimeoutMs;

    // Retry policy — use SDK default StandardRetryStrategy
    config.retryStrategy = nullptr;

    // Use the standard credential chain (env → file → instance role)
    // If a profile is specified, use profile-based credentials.
    if (!profile.empty()) {
        auto credProvider = Aws::MakeShared<Aws::Auth::ProfileConfigFileAWSCredentialsProvider>(
            "S3Resolver", profile.c_str());
        _client = Aws::MakeShared<Aws::S3::S3Client>(
            "S3Resolver", credProvider, nullptr, config);
    } else {
        _client = Aws::MakeShared<Aws::S3::S3Client>(
            "S3Resolver", config);
    }
}

S3Client::~S3Client() {
    // Release SDK objects in correct order.
    // We do NOT call ShutdownAPI — see comment above _initSdk.
    _transferMgr.reset();
    _executor.reset();
    _client.reset();
}

// ---------------------------------------------------------------------------
// HEAD object
// ---------------------------------------------------------------------------

std::optional<S3ObjectMeta> S3Client::headObject(
    const std::string& bucket,
    const std::string& key) const
{
    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(bucket.c_str());
    request.SetKey(key.c_str());

    auto outcome = _client->HeadObject(request);

    if (!outcome.IsSuccess()) {
        const auto& error = outcome.GetError();
        if (error.GetResponseCode() == Aws::Http::HttpResponseCode::NOT_FOUND) {
            return std::nullopt;
        }
        throw std::runtime_error(
            "S3 HEAD failed for s3://" + bucket + "/" + key + ": " +
            error.GetMessage());
    }

    const auto& result = outcome.GetResult();

    S3ObjectMeta meta;
    meta.etag = _stripQuotes(result.GetETag());
    meta.contentLength = result.GetContentLength();

    // Extract Last-Modified as an ISO 8601 string
    auto lastModified = result.GetLastModified();
    meta.lastModified = lastModified.ToGmtString(Aws::Utils::DateFormat::ISO_8601);

    return meta;
}

// ---------------------------------------------------------------------------
// Single-part download
// ---------------------------------------------------------------------------

void S3Client::downloadObject(
    const std::string& bucket,
    const std::string& key,
    const std::string& localPath) const
{
    // Ensure parent directories exist
    std::filesystem::create_directories(
        std::filesystem::path(localPath).parent_path());

    Aws::S3::Model::GetObjectRequest request;
    request.SetBucket(bucket.c_str());
    request.SetKey(key.c_str());

    // Stream directly to file
    request.SetResponseStreamFactory([&localPath]() {
        return Aws::New<std::fstream>(
            "S3Resolver",
            localPath.c_str(),
            std::ios_base::out | std::ios_base::binary | std::ios_base::trunc);
    });

    auto outcome = _client->GetObject(request);
    if (!outcome.IsSuccess()) {
        throw std::runtime_error(
            "S3 download failed for s3://" + bucket + "/" + key + ": " +
            outcome.GetError().GetMessage());
    }
}

// ---------------------------------------------------------------------------
// Multi-part parallel download via TransferManager
// ---------------------------------------------------------------------------

void S3Client::_ensureTransferManager() const {
    std::call_once(_transferInit, [this]() {
        _executor = Aws::MakeShared<Aws::Utils::Threading::PooledThreadExecutor>(
            "S3Resolver", 4 /* thread pool size */);

        Aws::Transfer::TransferManagerConfiguration tmConfig(_executor.get());
        tmConfig.s3Client = _client;

        _transferMgr = Aws::Transfer::TransferManager::Create(tmConfig);
    });
}

void S3Client::downloadObjectParallel(
    const std::string& bucket,
    const std::string& key,
    const std::string& localPath) const
{
    _ensureTransferManager();

    // Ensure parent directories exist
    std::filesystem::create_directories(
        std::filesystem::path(localPath).parent_path());

    auto handle = _transferMgr->DownloadFile(
        bucket.c_str(),
        key.c_str(),
        localPath.c_str());

    handle->WaitUntilFinished();

    if (handle->GetStatus() != Aws::Transfer::TransferStatus::COMPLETED) {
        throw std::runtime_error(
            "S3 parallel download failed for s3://" + bucket + "/" + key +
            " (status: " + std::to_string(static_cast<int>(handle->GetStatus())) + ")");
    }
}

// ---------------------------------------------------------------------------
// Utility
// ---------------------------------------------------------------------------

std::string S3Client::_stripQuotes(const std::string& s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

// ---------------------------------------------------------------------------
// List objects by prefix
// ---------------------------------------------------------------------------

std::vector<std::string> S3Client::listObjects(
    const std::string& bucket,
    const std::string& prefix) const
{
    std::vector<std::string> keys;

    Aws::S3::Model::ListObjectsV2Request request;
    request.SetBucket(bucket.c_str());
    request.SetPrefix(prefix.c_str());

    bool done = false;
    while (!done) {
        auto outcome = _client->ListObjectsV2(request);
        if (!outcome.IsSuccess()) {
            break;
        }
        const auto& result = outcome.GetResult();
        for (const auto& obj : result.GetContents()) {
            keys.push_back(obj.GetKey());
        }
        if (result.GetIsTruncated()) {
            request.SetContinuationToken(result.GetNextContinuationToken());
        } else {
            done = true;
        }
    }

    return keys;
}
