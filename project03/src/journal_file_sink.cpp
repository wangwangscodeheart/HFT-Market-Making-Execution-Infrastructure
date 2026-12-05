#include "p03/journal_file_sink.hpp"
#include <stdexcept>

namespace p03 {
JournalFileSink::JournalFileSink(JournalFile& file):file_(file){
    if(!file_.ready())throw std::invalid_argument("ready JournalFile required");
}
JournalWriteResult JournalFileSink::write(std::span<const std::byte> bytes){
    const auto result=file_.write_all(bytes);
    if(result.error==JournalFileError::None)return {bytes.size(),0,false};
    return {static_cast<std::size_t>(result.bytes_written),static_cast<std::int32_t>(result.os_error),true};
}
JournalSyncResult JournalFileSink::sync(){
    const auto result=file_.sync();
    return {result.error==JournalFileError::None,static_cast<std::int32_t>(result.os_error)};
}
}
