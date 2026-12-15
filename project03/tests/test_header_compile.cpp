#include "p03/journal_coordinator.hpp"
#include "p03/core.hpp"

int main() {
    p03::CoreConfig config{};
    p03::JournalCoordinator coordinator(config);
    return 0;
}