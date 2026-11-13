#include "engine/vss_intent_journal.hpp"
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <iostream>
int main(int argc, char** argv) {
    using namespace stsync::desktop::detail;
    if (argc != 3) return 2;
    const std::filesystem::path path(argv[2]);
    const std::string action(argv[1]);
    if (action == "inspect") {
        std::ifstream input(path, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)), {});
        return input.is_open() && VssIntentJournal::has_complete_terminal_record(bytes) ? 0 : 3;
    }
    VssSnapshotExpectation ids;
    ids.snapshot[0] = 1; ids.snapshot_set[0] = 2; ids.provider[0] = 3;
    ids.original_volume = L"\\\\?\\Volume{11111111-1111-1111-1111-111111111111}\\";
    if (action == "invalid") ids.snapshot = {};
    VssIntentJournal journal;
    if (!journal.begin(path, ids)) return 4;
    if (action == "crash") std::_Exit(19); // No destructors or normal close.
    if (action == "cancel") return 0; // Cancellation alone is not cleanup.
    if (!journal.record_confirmed_absent()) return 5;
    if (journal.record_confirmed_absent()) return 6;
    return 0;
}
