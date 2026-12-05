#pragma once
#include "p03/journal_format.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace p03 {
enum class JournalFileState : std::uint8_t {
    Invalid, Created, HeaderWritten, HeaderSynced, Ready,
    Failed, CloseFailed, CloseUnknown, Closed
};
enum class JournalFileStage : std::uint8_t {
    None, Create, HeaderWrite, HeaderSync, Write, Sync, Close
};
enum class JournalFileError : std::uint8_t {
    None, InvalidOptions, InvalidHeader, InvalidPath, PathNotFound,
    AccessDenied, FileAlreadyExists, ExclusiveOpenFailed, CreateFailed,
    WriteFailed, ZeroProgress, SyncFailed, CloseFailed, CloseUnknown, AllocationFailure,
    InternalFailure, Poisoned
};

namespace detail {
struct JournalIoCreate {
    void* handle{};
    JournalFileError error{JournalFileError::None};
    std::uint32_t os_error{};
};
class JournalFileIo {
public:
    virtual ~JournalFileIo()=default;
    // Must return an owned handle or throw without leaving a live handle behind.
    // If creation succeeds and a later step fails, close the handle before throwing.
    virtual JournalIoCreate create_new(const std::filesystem::path&,std::uint32_t& os_error)=0;
    virtual bool write(void* handle,std::span<const std::byte>,std::size_t& written,std::uint32_t& os_error)=0;
    virtual bool flush(void* handle,std::uint32_t& os_error)=0;
    virtual bool close(void* handle,std::uint32_t& os_error)=0;
};
}

struct JournalFileOptions {
    std::size_t max_zero_progress_retries{3};
    std::shared_ptr<detail::JournalFileIo> io;
};
struct JournalFileResult {
    JournalFileError error{JournalFileError::None};
    std::uint32_t os_error{};
    JournalFileStage stage{JournalFileStage::None};
    JournalFileState state{JournalFileState::Invalid};
    std::uint64_t bytes_written{};
};
class JournalFile;
struct JournalFileCreateResult {
    JournalFileResult result;
    std::unique_ptr<JournalFile> file;
};

class JournalFile {
public:
    JournalFile() noexcept=default;
    ~JournalFile() noexcept;
    JournalFile(const JournalFile&)=delete;
    JournalFile& operator=(const JournalFile&)=delete;
    JournalFile(JournalFile&&) noexcept;
    JournalFile& operator=(JournalFile&&) noexcept;

    static JournalFileCreateResult create_new(std::filesystem::path path,JournalFileHeader header,JournalFileOptions options={});
    [[nodiscard]] bool ready() const noexcept {return state_==JournalFileState::Ready;}
    [[nodiscard]] JournalFileState state() const noexcept {return state_;}
    JournalFileResult write_all(std::span<const std::byte> bytes);
    JournalFileResult sync();
    JournalFileResult close() noexcept;

private:
    JournalFile(std::shared_ptr<detail::JournalFileIo> io,std::size_t max_zero_progress_retries,void* handle) noexcept
        :io_(std::move(io)),max_zero_progress_retries_(max_zero_progress_retries),handle_(handle),state_(JournalFileState::Created){}
    JournalFileResult fail(JournalFileError,JournalFileStage,std::uint32_t) noexcept;
    JournalFileResult write_bytes(std::span<const std::byte>,JournalFileStage);
    void reset() noexcept;
    std::shared_ptr<detail::JournalFileIo> io_;
    std::size_t max_zero_progress_retries_{3};
    void* handle_{};
    JournalFileState state_{JournalFileState::Invalid};
    JournalFileError error_{JournalFileError::None};
    std::uint32_t os_error_{};
    std::uint64_t bytes_written_{};
};
}
