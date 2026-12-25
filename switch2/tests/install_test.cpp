// SPDX-License-Identifier: GPL-2.0-only
// Small steps for tests/install_test.py, which makes the files.
#include "install.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
using namespace band3::nx2;
namespace fs=std::filesystem;
int main(int argc,char** argv){
    if(argc<4)return 2;
    const std::string step=argv[1];
    if(step=="inflate"){
        // Input in pieces of every small size, output compared by the caller.
        std::ifstream in(argv[2],std::ios::binary);
        const std::vector<char> raw((std::istreambuf_iterator<char>(in)),{});
        const auto* p=reinterpret_cast<const uint8_t*>(raw.data());
        std::ofstream out(argv[3],std::ios::binary);
        size_t at=0,piece=1;
        const bool ok=InflateStream([&]()->std::span<const uint8_t>{
            const auto n=std::min(raw.size()-at,piece);
            piece=piece%4099*3+1;
            at+=n;
            return {p+at-n,n};
        },[&](std::span<const uint8_t> b){out.write(reinterpret_cast<const char*>(b.data()),std::streamsize(b.size()));});
        std::cout<<(ok?"ok":"damaged")<<"\n";
        return 0;
    }
    const auto files=FindInstallFiles(argv[2]);
    std::cout<<files.iso.filename().string()<<"|"<<files.isoProblem<<"|"
             <<files.zip.filename().string()<<"|"<<files.zipProblem<<"|"<<files.bytes<<"\n";
    if(step=="find")return 0;
    InstallProgram program;
    if(argc>=6)program={std::strtoull(argv[4],nullptr,10),std::strtoull(argv[5],nullptr,10)};
    InstallWorker worker;
    if(!worker.Start(files,argv[3],program)){std::cout<<"not started\n";return 0;}
    if(worker.Start(files,argv[3],program))return 3;
    uint64_t before=0;
    for(;;){
        const auto s=worker.Status();
        if(s.done<before || s.done>s.total)return 4;
        before=s.done;
        if(step=="stop" && s.copied)worker.Stop();
        if(const auto r=worker.Poll()){
            const auto end=worker.Status();
            if(r->ok && end.done!=end.total)return 5;
            std::cout<<(r->ok?"ok":r->stopped?"stopped":r->problem)<<"|"<<end.copied<<"\n";
            return worker.Running() || worker.Poll()?6:0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
