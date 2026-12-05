#pragma once
#include "p03/journal_file.hpp"
#include "p03/journal_writer.hpp"

namespace p03 {
// Adapter only. It borrows the JournalFile; it never closes or reopens it.
class JournalFileSink final : public JournalSyncSink {
public:
    explicit JournalFileSink(JournalFile& file);
    JournalWriteResult write(std::span<const std::byte>) override;
    JournalSyncResult sync() override;
    [[nodiscard]] bool ready() const noexcept override {return file_.ready();}
private:
    JournalFile& file_;
};
}
