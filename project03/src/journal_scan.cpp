#include "p03/journal_scan.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace p03 {
namespace {
constexpr std::size_t scan_read_chunk=1U*1024U*1024U;

JournalScanResult io_failure(JournalScanStatus status,std::uint32_t os_error,std::size_t scanned_bytes){
    JournalScanResult result;
    result.status=status;
    result.scanned_bytes=scanned_bytes;
    result.tail=JournalScanTail::Unknown;
    result.r2_eligible=false;
    result.first_failure=JournalScanFailure{JournalFormatError::None,0,os_error};
    return result;
}
JournalScanStatus continuity_status(const JournalBatchBoundary& boundary,
    const JournalBatchBoundary& previous){
    if(boundary.batch.value<previous.batch.value)return JournalScanStatus::DuplicateSequence;
    if(boundary.batch.value==previous.batch.value){
        if(boundary.last.value==previous.last.value &&
           boundary.previous_last.value==previous.previous_last.value)
            return JournalScanStatus::DuplicateSequence;
        return JournalScanStatus::SequenceConflict;
    }
    if(boundary.batch.value!=previous.batch.value+1)return JournalScanStatus::SequenceGap;
    if(boundary.previous_last.value!=previous.last.value)return JournalScanStatus::SequenceGap;
    return JournalScanStatus::Clean;
}
JournalScanStatus map_decode_error(JournalFormatError error){
    return error==JournalFormatError::WrongIdentity
        ? JournalScanStatus::IdentityMismatch
        : JournalScanStatus::Corrupt;
}
void set_content_failure(JournalScanResult& result,JournalScanStatus status,
    JournalFormatError format_error,std::size_t offset,JournalScanTail tail){
    result.status=status;
    result.tail=tail;
    result.complete_bytes=offset;
    result.r2_eligible=false;
    result.first_failure=JournalScanFailure{format_error,offset,0};
}
class Win32ScanSource final : public detail::JournalScanSource {
public:
    explicit Win32ScanSource(const std::filesystem::path& path,std::uint32_t& os_error){
        handle_=CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
        if(handle_==INVALID_HANDLE_VALUE){
            open_error_=static_cast<std::uint32_t>(GetLastError());
            os_error=open_error_;
            return;
        }
        LARGE_INTEGER size{};
        if(!GetFileSizeEx(handle_,&size)){
            open_error_=static_cast<std::uint32_t>(GetLastError());
            os_error=open_error_;
            return;
        }
        size_=static_cast<std::uint64_t>(size.QuadPart);
        BY_HANDLE_FILE_INFORMATION info{};
        if(GetFileInformationByHandle(handle_,&info)){
            write_time_=info.ftLastWriteTime;
            have_meta_=true;
        }
        os_error=0;
    }
    ~Win32ScanSource() override {
        if(handle_!=INVALID_HANDLE_VALUE)CloseHandle(handle_);
    }
    Win32ScanSource(const Win32ScanSource&)=delete;
    Win32ScanSource& operator=(const Win32ScanSource&)=delete;
    [[nodiscard]] bool valid() const noexcept {return handle_!=INVALID_HANDLE_VALUE && open_error_==0;}
    [[nodiscard]] std::uint32_t open_error() const noexcept {return open_error_;}
    bool size(std::uint64_t& bytes,std::uint32_t& os_error) override {
        if(!valid()){os_error=open_error_;return false;}
        bytes=size_;
        os_error=0;
        return true;
    }
    bool read(std::span<std::byte> buffer,std::size_t& read,std::uint32_t& os_error) override {
        if(!valid()){read=0;os_error=open_error_;return false;}
        DWORD got{};
        if(!ReadFile(handle_,buffer.data(),static_cast<DWORD>(buffer.size()),&got,nullptr)){
            read=0;
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        read=got;
        os_error=0;
        return true;
    }
    bool stable() override {
        if(!valid() || !have_meta_)return false;
        LARGE_INTEGER size{};
        if(!GetFileSizeEx(handle_,&size))return false;
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(handle_,&info))return false;
        return static_cast<std::uint64_t>(size.QuadPart)==size_ &&
            CompareFileTime(&write_time_,&info.ftLastWriteTime)==0;
    }
private:
    HANDLE handle_{INVALID_HANDLE_VALUE};
    std::uint64_t size_{};
    FILETIME write_time_{};
    std::uint32_t open_error_{};
    bool have_meta_{};
};
}
JournalScanResult journal_scan_bytes(std::span<const std::byte> bytes,const JournalScanLimits& limits){
    JournalScanResult result;
    result.scanned_bytes=bytes.size();
    if(bytes.size()>limits.max_file_bytes){
        result.status=JournalScanStatus::FileTooLarge;
        result.tail=JournalScanTail::Unknown;
        return result;
    }
    const auto header=decode_journal_file_header(bytes);
    if(header.error!=JournalFormatError::None){
        result.status=JournalScanStatus::InvalidHeader;
        result.tail=JournalScanTail::Unknown;
        result.first_failure=JournalScanFailure{header.error,0,0};
        return result;
    }
    result.header_ok=true;
    result.identity=JournalIdentity{header.header.journal,header.header.created_writer_epoch};
    if(bytes.size()==journal_file_header_size){
        result.status=JournalScanStatus::Empty;
        result.complete_bytes=bytes.size();
        result.tail=JournalScanTail::None;
        result.r2_eligible=true;
        return result;
    }
    std::size_t offset=journal_file_header_size;
    while(offset<bytes.size()){
        const auto decoded=decode_journal_batch(bytes.subspan(offset),header.header);
        if(decoded.error!=JournalFormatError::None){
            if(decoded.error==JournalFormatError::Truncated){
                set_content_failure(result,JournalScanStatus::TailIncomplete,
                    JournalFormatError::Truncated,offset,JournalScanTail::IncompleteFinal);
                result.r2_eligible=true;
            }else{
                set_content_failure(result,map_decode_error(decoded.error),decoded.error,
                    offset,JournalScanTail::Corruption);
            }
            return result;
        }
        if(decoded.consumed==0 || decoded.consumed>bytes.size()-offset){
            set_content_failure(result,JournalScanStatus::OffsetOverflow,
                JournalFormatError::IntegerOverflow,offset,JournalScanTail::Corruption);
            return result;
        }
        if(decoded.boundary.writer.journal!=header.header.journal){
            set_content_failure(result,JournalScanStatus::IdentityMismatch,
                JournalFormatError::WrongIdentity,offset,JournalScanTail::Corruption);
            return result;
        }
        if(decoded.boundary.writer.writer_epoch!=header.header.created_writer_epoch){
            set_content_failure(result,JournalScanStatus::EpochMismatch,
                JournalFormatError::WrongIdentity,offset,JournalScanTail::Corruption);
            return result;
        }
        if(result.last_verified_boundary){
            const auto status=continuity_status(decoded.boundary,*result.last_verified_boundary);
            if(status!=JournalScanStatus::Clean){
                set_content_failure(result,status,JournalFormatError::InvalidSequence,
                    offset,JournalScanTail::Corruption);
                return result;
            }
        }else if(decoded.boundary.batch.value!=1 || decoded.boundary.previous_last.value!=0){
            set_content_failure(result,JournalScanStatus::SequenceGap,
                JournalFormatError::InvalidSequence,offset,JournalScanTail::Corruption);
            return result;
        }
        result.last_verified_boundary=decoded.boundary;
        result.verified_sequence=decoded.boundary.last.value;
        ++result.verified_batches;
        offset+=decoded.consumed;
    }
    result.status=JournalScanStatus::Clean;
    result.complete_bytes=offset;
    result.tail=JournalScanTail::None;
    result.r2_eligible=true;
    return result;
}
namespace detail {
JournalScanResult journal_scan_source(JournalScanSource& source,const JournalScanLimits& limits){
    std::uint64_t size{};
    std::uint32_t os_error{};
    if(!source.size(size,os_error))return io_failure(JournalScanStatus::ReadFailed,os_error,0);
    if(size>static_cast<std::uint64_t>(limits.max_file_bytes))
        return io_failure(JournalScanStatus::FileTooLarge,0,0);
    std::vector<std::byte> bytes;
    try{
        bytes.resize(static_cast<std::size_t>(size));
    }catch(const std::bad_alloc&){
        return io_failure(JournalScanStatus::AllocationFailure,0,0);
    }catch(const std::length_error&){
        return io_failure(JournalScanStatus::AllocationFailure,0,0);
    }
    std::size_t offset{};
    while(offset<bytes.size()){
        const auto chunk=std::min<std::size_t>(bytes.size()-offset,scan_read_chunk);
        std::size_t read{};
        if(!source.read(std::span<std::byte>(bytes).subspan(offset,chunk),read,os_error))
            return io_failure(JournalScanStatus::ReadFailed,os_error,offset);
        if(read==0)return io_failure(JournalScanStatus::ZeroProgress,os_error,offset);
        if(read>chunk)return io_failure(JournalScanStatus::ReadFailed,os_error,offset);
        offset+=read;
    }
    const auto result=journal_scan_bytes(bytes,limits);
    if(!source.stable())return io_failure(JournalScanStatus::UnstableInput,0,bytes.size());
    return result;
}
}
JournalScanResult journal_scan_file(const std::filesystem::path& path,const JournalScanLimits& limits){
    std::uint32_t os_error{};
    Win32ScanSource source(path,os_error);
    if(!source.valid())return io_failure(JournalScanStatus::ReadFailed,source.open_error(),0);
    return detail::journal_scan_source(source,limits);
}
} // namespace p03
