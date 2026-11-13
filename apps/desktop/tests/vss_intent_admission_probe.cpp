#include "engine/vss_intent_admission.hpp"
#include <cstdlib>
#include <iostream>
int main(int argc, char** argv) {
    using namespace stsync::desktop::detail;
    if (argc != 3) return 2;
    const std::filesystem::path directory(argv[2]);
    const std::string action(argv[1]);
    std::string error;
    auto guard = VssIntentAdmission::acquire(directory, error);
    if (!guard) return 4;
    if (action == "check") return 0;
    if (action == "hold") {
        std::cout << "READY" << std::endl;
        std::string line; std::getline(std::cin, line);
        return 0;
    }
    if (action == "second") return VssIntentAdmission::acquire(directory, error) ? 8 : 0;
    VssSnapshotExpectation ids;
    ids.snapshot[0] = 1; ids.snapshot_set[0] = 2; ids.provider[0] = 3;
    ids.original_volume = L"\\\\?\\Volume{11111111-1111-1111-1111-111111111111}\\";
    VssIntentJournal journal;
    if (!journal.begin(directory / "fixture.intent", ids)) return 5;
    if (action == "crash") std::_Exit(19);
    if (action == "cancel") return 0;
    return journal.record_confirmed_absent() ? 0 : 6;
}
