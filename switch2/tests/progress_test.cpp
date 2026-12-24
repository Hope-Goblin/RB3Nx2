// SPDX-License-Identifier: GPL-2.0-only
#include "guest/progress.h"
#include <cassert>
#include <cstdio>
#ifdef NDEBUG
#error Enable assertions for this test
#endif
using namespace band3::nx2;
using namespace std::chrono_literals;
int main(){
    Progress p;
    const Progress::Time now=Progress::Clock::now();
    assert(p.mark("no_session",now).empty());
    p.begin(now);
    p.firstMovie(now+100ms);
    p.firstMovie(now+200ms);
    p.initialized(2,"TestLoad",now+240ms);
    p.initialized(2,"Repeated",now+275ms);
    p.initialized(14,"Outside",now+380ms);
    p.initialized(10,"LastDirectory",now+150ms);
    p.initialized(10,"LastDirectory",now+230ms);
    assert(p.mark("first_movie",now+100ms)=="\nElapsed 100 ms at first_movie");
    RecordAudioProgress(1023,7);
    assert(p.mark("intro_movie_screen",now+500ms)==
        "\nElapsed 500 ms at intro_movie_screen\nFirst decoded movie to intro 400 ms"
        "\nBoot completed LastDirectory at 230 ms\nBoot completed TestLoad at 240 ms"
        "\nAudio at intro_movie_screen 1023 blocks, 7 drains");
    assert(p.mark("intro_movie_screen",now+600ms).find("First decoded")==std::string::npos);
    p.begin(now+700ms);
    assert(p.mark("intro_movie_screen",now+703ms)=="\nElapsed 3 ms at intro_movie_screen");
    puts("PASS first movie, repeated intro, audio counters and session reset");
}
