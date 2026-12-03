// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/path_util.h"
#include "common/singleton.h"
#include "common/types.h"

#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace Storage {

enum class BlobType : u32 {
    ShaderMeta,
    ShaderBinary,
    PipelineKey,
    ShaderProfile,
};

class DataBase {
public:
    static DataBase& Instance() {
        return *Common::Singleton<DataBase>::Instance();
    }

    void Open();
    void Close();
    [[nodiscard]] bool IsOpened() const {
        return opened;
    }
    void FinishPreload();
    /// lbp3: removes every cached blob (an incompatible cache is rebuilt, not ignored).
    void Clear();

    bool Save(BlobType type, const std::string& name, std::vector<u8>&& data);
    bool Save(BlobType type, const std::string& name, std::vector<u32>&& data);
    /// lbppc (A10): a permutation's code and metadata as one write: the code first, the metadata
    /// only once the code is in place (see video_core/cache_pairing.h).
    bool SavePair(const std::string& code_name, std::vector<u32>&& code,
                  const std::string& meta_name, std::vector<u8>&& meta);
    /// lbppc (A10): false when another game holds this cache folder (nothing is saved then).
    [[nodiscard]] bool IsWriter() const;
    /// Why IsWriter() is false, for messages ("" when it is the writer).
    [[nodiscard]] const char* NotWriterReason() const;

    void Load(BlobType type, const std::string& name, std::vector<u8>& data);
    void Load(BlobType type, const std::string& name, std::vector<u32>& data);

    /// lbppc: waits until every Save so far is written (the first-start shader build saves
    /// blobs that the preload then reads back).
    void Flush();
    /// lbppc (A10): as Flush, for at most `timeout` (the game's exit): true when all were written.
    bool Drain(std::chrono::milliseconds timeout);
    /// lbppc (#68): removes one blob (in turn with the queued writes); folder caches only.
    void Remove(BlobType type, const std::string& name);

    /// bbport: the file for the Vulkan driver's pipeline cache, beside the blobs. It belongs to
    /// the GPU and driver, not to a build: Clear() keeps it.
    [[nodiscard]] std::filesystem::path DriverCachePath() const;

    /// lbp3: `stop` returning true ends the walk early (background warm-up at exit).
    void ForEachBlob(BlobType type, const std::function<void(std::vector<u8>&& data)>& func,
                     const std::function<bool()>& stop = {});
    /// lbp3: blobs are plain files written beside and renamed into place, so other threads
    /// may read them while the IO thread saves (the zip archive cannot).
    [[nodiscard]] bool ConcurrentReads() const;
    /// lbp3: number of blobs ForEachBlob visits (the loading screen's total).
    size_t CountBlobs(BlobType type);
    /// lbp3 F77 STAGECACHE: names (without extension) of the `type` blobs in the
    /// subdirectory `dir` of the store, which is created when missing. Empty for the zip archive.
    std::vector<std::string> ListBlobs(BlobType type, const std::string& dir);

private:
    std::jthread io_worker{};
    std::filesystem::path cache_path{};
    bool opened{};
};

} // namespace Storage
