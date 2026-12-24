// SPDX-License-Identifier: GPL-2.0-only
#include "guest/raster_worker.h"
#include <cassert>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>
#ifdef NDEBUG
#error Enable assertions for this test
#endif
using namespace band3::nx2;
using namespace std::chrono_literals;
namespace {
std::thread::id owner;
std::atomic<unsigned> polls{};
bool fail=false;
void pump(){
    assert(std::this_thread::get_id()==owner);
    ++polls;
    if(fail)throw std::runtime_error("mixer failed");
}
void waitForPump(){
    auto until=std::chrono::steady_clock::now()+3s;
    while(!polls && std::chrono::steady_clock::now()<until)
        std::this_thread::sleep_for(1ms);
    assert(polls);
}
}
int main(){
    static_assert(RasterCore(0,0)==-1 && RasterCore(1,0)==-1);
    static_assert(RasterCore(0x11,0)==-1 && RasterCore(0b1010,1)==3);
    static_assert(RasterCore(0x7,0)==1 && RasterCore(0x7,2)==0);
    owner=std::this_thread::get_id();
    mixerPoll=pump;
    for(int n=0;n<10;++n){
        RasterWorker worker;
        assert(!worker.canSplit());
        worker.draw([&]{assert(std::this_thread::get_id()==owner && !nativeRasterThread);});
        assert(worker.start() && worker.start());
        assert(worker.canSplit());
        std::atomic<bool> localReady{};
        bool completed=false;
        worker.draw([&]{
            assert(nativeRasterThread && !worker.canSplit());
            while(!localReady.load())std::this_thread::yield();
            completed=true;
        },[&]{
            assert(!nativeRasterThread && !worker.canSplit());
            localReady=true;
        });
        assert(completed && worker.canSplit());
        completed=false;
        try{
            worker.draw([&]{std::this_thread::sleep_for(3ms);completed=true;},
                        []{throw std::logic_error("owner failed");});
            assert(false);
        }catch(const std::logic_error&){}
        assert(completed && worker.canSplit());
        int count=0;
        polls=0;
        worker.draw([&]{
            assert(nativeRasterThread && std::this_thread::get_id()!=owner);
            MixerCheckpoint(); // no guest access from the raster thread
            waitForPump();
            ++count;
        });
        assert(count==1 && polls && !nativeRasterThread);
        polls=0;
        fail=true;
        bool caught=false;
        try{worker.draw([&]{waitForPump();std::this_thread::sleep_for(5ms);++count;});}
        catch(const std::runtime_error&){caught=true;}
        assert(caught && count==2);
        fail=false;
        caught=false;
        try{worker.draw([]{throw std::logic_error("renderer failed");});}
        catch(const std::logic_error&){caught=true;}
        assert(caught);
        // A slow venue cannot block a foreground tick or queue more work.
        std::atomic<bool> release{};
        auto venue=[&]{
            assert(nativeRasterThread);
            while(!release.load())std::this_thread::yield();
            count=17;
        };
        assert(worker.schedule(venue) && !worker.schedule(venue));
        assert(worker.occupied() && !worker.ready() && !worker.collect());
        assert(!worker.canSplit());
        worker.draw([&]{assert(!nativeRasterThread);release=true;});
        while(!worker.ready())std::this_thread::yield();
        assert(worker.collect() && count==17 && !worker.occupied());
        auto broken=[] { throw std::runtime_error("venue failure"); };
        assert(worker.schedule(broken));
        while(!worker.ready())std::this_thread::yield();
        try{worker.collect();assert(false);}catch(const std::runtime_error&){}
        assert(!worker.occupied());
        std::vector<int> pixels(1000);
        for(int i=0;i<150;++i){
            worker.draw([&]{for(auto& p:pixels)p+=i;});
            for(auto p:pixels)assert(p==i*(i+1)/2);
        }
    }
    mixerPoll=nullptr;
    bool drained=false;
    auto job=[&]{std::this_thread::sleep_for(5ms);drained=true;};
    {RasterWorker ending;assert(ending.start() && ending.schedule(job));}
    assert(drained);
    std::puts("PASS asynchronous venue handoff, foreground progress, errors and shutdown");
    std::puts("PASS 1500 frame handoffs, owner-only audio, synchronous fallback, exceptions and restart");
}
