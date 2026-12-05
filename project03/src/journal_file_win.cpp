#include "p03/journal_file.hpp"
#include <algorithm>
#include <limits>
#include <new>
#include <utility>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace p03 {
namespace {
JournalFileError map_create_error(std::uint32_t error){
    switch(error){
        case ERROR_FILE_EXISTS:return JournalFileError::FileAlreadyExists;
        case ERROR_SHARING_VIOLATION:return JournalFileError::ExclusiveOpenFailed;
        case ERROR_PATH_NOT_FOUND:return JournalFileError::PathNotFound;
        case ERROR_INVALID_NAME:
        case ERROR_INVALID_PARAMETER:return JournalFileError::InvalidPath;
        case ERROR_ACCESS_DENIED:return JournalFileError::AccessDenied;
        default:return JournalFileError::CreateFailed;
    }
}
class Win32JournalFileIo final : public detail::JournalFileIo {
public:
    detail::JournalIoCreate create_new(const std::filesystem::path& path,std::uint32_t& os_error) override {
        if(path.empty()){
            os_error=ERROR_INVALID_NAME;
            return {{},JournalFileError::InvalidPath,ERROR_INVALID_NAME};
        }
        const HANDLE handle=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);
        if(handle==INVALID_HANDLE_VALUE){
            const auto error=static_cast<std::uint32_t>(GetLastError());
            os_error=error;
            return {{},map_create_error(error),error};
        }
        os_error=0;
        return {handle,JournalFileError::None,0};
    }
    bool write(void* handle,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        const auto chunk=static_cast<DWORD>(std::min<std::size_t>(data.size(),
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        DWORD count{};
        if(!WriteFile(static_cast<HANDLE>(handle),data.data(),chunk,&count,nullptr)){
            written=0;
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        if(static_cast<std::size_t>(count)>data.size()){
            written=0;
            os_error=ERROR_INVALID_PARAMETER;
            return false;
        }
        written=count;
        os_error=0;
        return true;
    }
    bool flush(void* handle,std::uint32_t& os_error) override {
        if(!FlushFileBuffers(static_cast<HANDLE>(handle))){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error=0;
        return true;
    }
    bool close(void* handle,std::uint32_t& os_error) override {
        if(!CloseHandle(static_cast<HANDLE>(handle))){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error=0;
        return true;
    }
};
class HandleOwner {
public:
    HandleOwner(detail::JournalFileIo& io,void* handle) noexcept :io_(io),handle_(handle){}
    ~HandleOwner(){close();}
    HandleOwner(const HandleOwner&)=delete;
    HandleOwner& operator=(const HandleOwner&)=delete;
    void* release() noexcept {auto* value=handle_;handle_=nullptr;return value;}
private:
    void close() noexcept {
        if(handle_!=nullptr){
            std::uint32_t os_error{};
            try{io_.close(handle_,os_error);}catch(...){}
            handle_=nullptr;
        }
    }
    detail::JournalFileIo& io_;
    void* handle_;
};
}

JournalFile::~JournalFile() noexcept {
    if(handle_!=nullptr && io_){
        std::uint32_t os_error{};
        try{io_->close(handle_,os_error);}catch(...){}
        handle_=nullptr;
    }
}
JournalFile::JournalFile(JournalFile&& other) noexcept
    :io_(std::move(other.io_)),max_zero_progress_retries_(other.max_zero_progress_retries_),
     handle_(other.handle_),state_(other.state_),error_(other.error_),os_error_(other.os_error_),
     bytes_written_(other.bytes_written_){other.reset();}
JournalFile& JournalFile::operator=(JournalFile&& other) noexcept {
    if(this!=&other){
        close();
        io_=std::move(other.io_);
        max_zero_progress_retries_=other.max_zero_progress_retries_;
        handle_=other.handle_;
        state_=other.state_;
        error_=other.error_;
        os_error_=other.os_error_;
        bytes_written_=other.bytes_written_;
        other.reset();
    }
    return *this;
}
void JournalFile::reset() noexcept {
    io_.reset();
    max_zero_progress_retries_=3;
    handle_=nullptr;
    state_=JournalFileState::Invalid;
    error_=JournalFileError::None;
    os_error_=0;
    bytes_written_=0;
}
JournalFileResult JournalFile::fail(JournalFileError error,JournalFileStage stage,std::uint32_t os_error) noexcept {
    state_=JournalFileState::Failed;
    error_=error;
    os_error_=os_error;
    return {error,os_error,stage,state_,bytes_written_};
}
JournalFileResult JournalFile::write_bytes(std::span<const std::byte> bytes,JournalFileStage stage){
    if(handle_==nullptr || !io_)return fail(JournalFileError::Poisoned,stage,0);
    std::size_t offset{},zero_progress{};
    while(offset<bytes.size()){
        std::size_t written{};
        std::uint32_t os_error{};
        bool ok{};
        try{ok=io_->write(handle_,bytes.subspan(offset),written,os_error);}catch(...){
            return fail(JournalFileError::InternalFailure,stage,os_error);
        }
        if(!ok)return fail(JournalFileError::WriteFailed,stage,os_error);
        if(written==0){
            if(++zero_progress>max_zero_progress_retries_)
                return fail(JournalFileError::ZeroProgress,stage,0);
            continue;
        }
        zero_progress=0;
        if(written>bytes.size()-offset)
            return fail(JournalFileError::InternalFailure,stage,os_error);
        offset+=written;
        bytes_written_+=written;
    }
    return {JournalFileError::None,0,stage,state_,bytes_written_};
}
JournalFileCreateResult JournalFile::create_new(std::filesystem::path path,JournalFileHeader header,JournalFileOptions options){
    if(options.max_zero_progress_retries==0 || options.max_zero_progress_retries>1000)
        return {{JournalFileError::InvalidOptions,0,JournalFileStage::None,JournalFileState::Invalid,0},{}};
    if(validate_journal_file_header(header)!=JournalFormatError::None)
        return {{JournalFileError::InvalidHeader,0,JournalFileStage::None,JournalFileState::Invalid,0},{}};
    std::vector<std::byte> encoded;
    try{encoded=encode_journal_file_header(header);}catch(const std::bad_alloc&){
        return {{JournalFileError::AllocationFailure,0,JournalFileStage::None,JournalFileState::Invalid,0},{}};
    }catch(...){
        return {{JournalFileError::InternalFailure,0,JournalFileStage::None,JournalFileState::Invalid,0},{}};
    }
    if(encoded.size()!=journal_file_header_size)
        return {{JournalFileError::InternalFailure,0,JournalFileStage::None,JournalFileState::Invalid,0},{}};
    std::shared_ptr<detail::JournalFileIo> io;
    try{io=options.io?std::move(options.io):std::make_shared<Win32JournalFileIo>();}catch(const std::bad_alloc&){
        return {{JournalFileError::AllocationFailure,0,JournalFileStage::Create,JournalFileState::Invalid,0},{}};
    }catch(...){
        return {{JournalFileError::InternalFailure,0,JournalFileStage::Create,JournalFileState::Invalid,0},{}};
    }
    const auto retries=options.max_zero_progress_retries;
    std::uint32_t os_error{};
    detail::JournalIoCreate created;
    try{created=io->create_new(path,os_error);}catch(...){
        return {{JournalFileError::InternalFailure,os_error,JournalFileStage::Create,JournalFileState::Invalid,0},{}};
    }
    HandleOwner owner(*io,created.handle);
    if(created.error!=JournalFileError::None || created.handle==nullptr){
        const auto error=created.error!=JournalFileError::None?created.error:JournalFileError::CreateFailed;
        return {{error,os_error,JournalFileStage::Create,JournalFileState::Invalid,0},{}};
    }
    std::unique_ptr<JournalFile> file;
    try{
        auto* object=new JournalFile(io,retries,owner.release());
        file.reset(object);
    }catch(const std::bad_alloc&){
        return {{JournalFileError::AllocationFailure,0,JournalFileStage::Create,JournalFileState::Invalid,0},{}};
    }catch(...){
        return {{JournalFileError::InternalFailure,0,JournalFileStage::Create,JournalFileState::Invalid,0},{}};
    }
    auto written=file->write_bytes(encoded,JournalFileStage::HeaderWrite);
    if(written.error!=JournalFileError::None)return {written,std::move(file)};
    file->state_=JournalFileState::HeaderWritten;
    if(file->bytes_written_!=encoded.size())
        return {file->fail(JournalFileError::InternalFailure,JournalFileStage::HeaderWrite,0),std::move(file)};
    bool flushed{};
    try{flushed=file->io_->flush(file->handle_,os_error);}catch(...){
        return {file->fail(JournalFileError::InternalFailure,JournalFileStage::HeaderSync,os_error),std::move(file)};
    }
    if(!flushed)return {file->fail(JournalFileError::SyncFailed,JournalFileStage::HeaderSync,os_error),std::move(file)};
    file->state_=JournalFileState::HeaderSynced;
    if(file->bytes_written_!=journal_file_header_size)
        return {file->fail(JournalFileError::InternalFailure,JournalFileStage::HeaderSync,0),std::move(file)};
    file->state_=JournalFileState::Ready;
    return {{JournalFileError::None,0,JournalFileStage::None,JournalFileState::Ready,file->bytes_written_},std::move(file)};
}
JournalFileResult JournalFile::write_all(std::span<const std::byte> bytes){
    if(state_!=JournalFileState::Ready)return fail(JournalFileError::Poisoned,JournalFileStage::Write,0);
    if(bytes.empty())return {JournalFileError::None,0,JournalFileStage::Write,state_,bytes_written_};
    return write_bytes(bytes,JournalFileStage::Write);
}
JournalFileResult JournalFile::sync(){
    if(state_!=JournalFileState::Ready)return fail(JournalFileError::Poisoned,JournalFileStage::Sync,0);
    std::uint32_t os_error{};
    bool ok{};
    try{ok=io_->flush(handle_,os_error);}catch(...){
        return fail(JournalFileError::InternalFailure,JournalFileStage::Sync,os_error);
    }
    if(!ok)return fail(JournalFileError::SyncFailed,JournalFileStage::Sync,os_error);
    return {JournalFileError::None,0,JournalFileStage::Sync,state_,bytes_written_};
}
JournalFileResult JournalFile::close() noexcept {
    if(state_==JournalFileState::CloseFailed)
        return {JournalFileError::CloseFailed,os_error_,JournalFileStage::Close,state_,bytes_written_};
    if(state_==JournalFileState::CloseUnknown)
        return {JournalFileError::CloseUnknown,os_error_,JournalFileStage::Close,state_,bytes_written_};
    if(handle_==nullptr || state_==JournalFileState::Closed || state_==JournalFileState::Invalid)
        return {JournalFileError::None,0,JournalFileStage::Close,state_,bytes_written_};
    std::uint32_t os_error{};
    bool ok{};
    try{ok=io_->close(handle_,os_error);}catch(...){
        handle_=nullptr;
        state_=JournalFileState::CloseUnknown;
        error_=JournalFileError::CloseUnknown;
        os_error_=os_error;
        return {JournalFileError::CloseUnknown,os_error,JournalFileStage::Close,state_,bytes_written_};
    }
    if(!ok){
        handle_=nullptr;
        state_=JournalFileState::CloseFailed;
        error_=JournalFileError::CloseFailed;
        os_error_=os_error;
        return {JournalFileError::CloseFailed,os_error,JournalFileStage::Close,state_,bytes_written_};
    }
    handle_=nullptr;
    state_=JournalFileState::Closed;
    error_=JournalFileError::None;
    os_error_=0;
    return {JournalFileError::None,0,JournalFileStage::Close,state_,bytes_written_};
}
}
