// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <memory>
#include "../library.h"

namespace band3::nx2 {

// Single UI caller. Only the newest requested scan can publish a result.
// Starting a scan replaces any queued request without waiting on filesystem I/O.
class LibraryWorker {
public:
    LibraryWorker();
    ~LibraryWorker();
    LibraryWorker(const LibraryWorker&) = delete;
    LibraryWorker& operator=(const LibraryWorker&) = delete;

    void Start(std::filesystem::path folder);
    bool Poll(Library& result);
    bool Busy() const;
    bool Failed() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace band3::nx2
