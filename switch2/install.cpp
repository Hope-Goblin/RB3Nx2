// SPDX-License-Identifier: GPL-2.0-only
#include "install.h"
#include "asset_sizes.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>
#if defined(__SWITCH2__)
#include <switch.h>
#include <sys/statvfs.h>
#else
#include <thread>
#endif

namespace band3::nx2 {
namespace {
namespace fs=std::filesystem;
using std::string;
using Bytes=std::span<const uint8_t>;
constexpr size_t kBlock=4<<20;
constexpr uint64_t kSpare=64<<20;       // left free on the card
constexpr size_t kProgramLimit=64<<20;

struct Problem:std::runtime_error {using std::runtime_error::runtime_error;};
struct Stopped {};
void need(bool ok,const char* sentence){if(!ok)throw Problem(sentence);}

constexpr const char* kNotTheDisc="This is not an Xbox 360 disc image of Rock Band 3.";
constexpr const char* kCutDisc="The disc image is not complete. Copy it to the SD card again.";
constexpr const char* kNotDeluxe="This is not RB3DX-Xbox.zip, the Xbox version of Rock Band 3 Deluxe.";
constexpr const char* kBadZip="The ZIP is damaged or not complete. Copy it to the SD card again.";
constexpr const char* kRead="Cannot read from the SD card.";
constexpr const char* kWrite="Cannot write to the SD card. It may be full.";

struct Closer {void operator()(std::FILE* f) const {std::fclose(f);}};
using File=std::unique_ptr<std::FILE,Closer>;
bool seek(std::FILE* f,uint64_t at,int origin=SEEK_SET){
#ifdef _WIN32
    return !_fseeki64(f,int64_t(at),origin);
#else
    return !fseeko(f,off_t(at),origin);
#endif
}
File openFile(const fs::path& path,bool write=false){
#ifdef _WIN32
    File f(_wfopen(path.c_str(),write?L"wb":L"rb"));
#else
    File f(std::fopen(path.c_str(),write?"wb":"rb"));
#endif
    // Whole blocks go straight to the card.
    if(f)std::setvbuf(f.get(),nullptr,_IONBF,0);
    return f;
}
class Source {
public:
    explicit Source(const fs::path& path):file(openFile(path)){
        need(bool(file) && seek(file.get(),0,SEEK_END),kRead);
#ifdef _WIN32
        const auto end=_ftelli64(file.get());
#else
        const auto end=ftello(file.get());
#endif
        need(end>=0,kRead);
        size=uint64_t(end);
    }
    void read(uint64_t at,std::span<uint8_t> out){
        need(at<=size && out.size()<=size-at,kCutDisc);
        if(at!=where)need(seek(file.get(),at),kRead);
        where=~0ull;
        need(std::fread(out.data(),1,out.size(),file.get())==out.size(),kRead);
        where=at+out.size();
    }
    std::vector<uint8_t> take(uint64_t at,size_t n){
        std::vector<uint8_t> out(n);
        read(at,out);
        return out;
    }
    uint64_t size=0;
private:
    File file;
    uint64_t where=~0ull;
};

uint32_t little(Bytes b,size_t at,int n=4){
    uint32_t v=0;
    for(int i=0;i<n;++i)v|=uint32_t(b[at+i])<<(8*i);
    return v;
}
string lower(string s){
    for(auto& c:s)if(c>='A' && c<='Z')c=char(c+32);
    return s;
}
// "main_xbox.hdr", "main_xbox_0.ark" and so on, without leading zeros.
bool archiveName(std::string_view name,std::string_view stem){
    if(!name.starts_with(stem))return false;
    name.remove_prefix(stem.size());
    if(name==".hdr")return true;
    if(!name.starts_with('_') || !name.ends_with(".ark") || name.size()<6 || name.size()>8)return false;
    name=name.substr(1,name.size()-5);
    return std::ranges::all_of(name,[](char c){return c>='0' && c<='9';}) &&
           (name.size()==1 || name[0]!='0') && (name.size()<3 || name<"128");
}
template<class Map> bool contiguous(const Map& files,const string& stem){
    if(!files.contains(stem+".hdr"))return false;
    int parts=0;
    for(const auto& [name,_]:files)if(name.starts_with(stem+"_"))++parts;
    for(int i=0;i<parts;++i)if(!files.contains(stem+"_"+std::to_string(i)+".ark"))return false;
    return parts>0;
}
// The title ID, and for Deluxe the build stamp of Title Update 5.
bool rightProgram(Bytes head,bool update){
    const auto word=[&](size_t at)->uint32_t{
        if(at+4>head.size())return 0;
        return uint32_t(head[at])<<24|uint32_t(head[at+1])<<16|uint32_t(head[at+2])<<8|head[at+3];
    };
    if(word(0)!=0x58455832 || !word(20) || word(20)>64)return false;
    uint32_t title=0,stamp=0;
    for(uint32_t i=0;i<word(20);++i){
        const uint32_t key=word(24+i*8),at=word(28+i*8);
        if(key==0x40006)title=word(size_t(at)+12);
        if(key==0x18002)stamp=word(size_t(at)+4);
    }
    return title==0x45410914 && (!update || stamp==0x4e60c7fe);
}

struct Extent {uint64_t at=0,size=0;};
// Reads the disc's own file system, XDVDFS. Tables are bounded and untrusted.
class Disc {
public:
    explicit Disc(const fs::path& path):file(path){
        for(const uint64_t start:{0x0ull,0xfd90000ull,0x2080000ull}){
            const uint64_t at=start+32*2048;
            if(at+2048>file.size)continue;
            const auto head=file.take(at,2048);
            constexpr char mark[]="MICROSOFT*XBOX*MEDIA";
            if(std::memcmp(head.data(),mark,20) || std::memcmp(head.data()+0x7ec,mark,20))continue;
            base=start;
            const auto root=folder(little(head,20),little(head,24));
            const auto exe=root.find("default.xex"),gen=root.find("gen");
            need(exe!=root.end() && !exe->second.folder && gen!=root.end() && gen->second.folder,kNotTheDisc);
            const auto spot=extent(exe->second);
            need(rightProgram(file.take(spot.at,size_t(std::min<uint64_t>(spot.size,65536))),false),kNotTheDisc);
            for(const auto& [name,entry]:folder(gen->second.sector,gen->second.size))
                if(archiveName(name,"main_xbox")){
                    need(!entry.folder && entry.size,kNotTheDisc);
                    files["gen/"+name]=extent(entry);
                }
            need(contiguous(files,"gen/main_xbox"),kNotTheDisc);
            return;
        }
        if(file.size>=4096){
            const auto head=file.take(2048,12);
            need(std::memcmp(head.data(),"PlayStation3",12),"This is the PlayStation 3 disc. The Xbox 360 one is needed.");
        }
        throw Problem(kNotTheDisc);
    }
    Source file;
    std::map<string,Extent> files;
private:
    struct Entry {uint32_t sector,size;bool folder;};
    Extent extent(const Entry& e) const {
        const uint64_t at=base+2048ull*e.sector;
        need(at<=file.size && e.size<=file.size-at,kCutDisc);
        return {at,e.size};
    }
    std::map<string,Entry> folder(uint32_t sector,uint32_t size){
        need(size>=14 && size<=1<<20,kNotTheDisc);
        const auto table=file.take(extent({sector,size,true}).at,size);
        std::map<string,Entry> out;
        std::vector<size_t> open{0};
        std::set<size_t> seen;
        while(!open.empty()){
            const auto at=open.back();open.pop_back();
            need(at+14<=table.size() && seen.insert(at).second,kNotTheDisc);
            const size_t n=table[at+13];
            need(n && at+14+n<=table.size(),kNotTheDisc);
            string name(reinterpret_cast<const char*>(table.data())+at+14,n);
            need(out.emplace(lower(std::move(name)),
                 Entry{little(table,at+4),little(table,at+8),(table[at+12]&16)!=0}).second,kNotTheDisc);
            for(int side:{0,2})if(const auto next=little(table,at+side,2))open.push_back(next*4);
        }
        return out;
    }
    uint64_t base=0;
};

struct Packed {
    uint64_t at=0;                      // of the local header
    uint32_t packed=0,size=0,crc=0;
    int method=0;
};
class Zip {
public:
    explicit Zip(const fs::path& path):file(path){
        // The directory's own record is at the end, before a comment.
        need(file.size>=22,kBadZip);
        const size_t n=size_t(std::min<uint64_t>(file.size,65557));
        const auto tail=file.take(file.size-n,n);
        size_t end=n-22;
        while(little(tail,end)!=0x06054b50 || end+22+little(tail,end+20,2)>n){need(end>0,kBadZip);--end;}
        const uint32_t count=little(tail,end+10,2),size=little(tail,end+12),start=little(tail,end+16);
        need(size<=1<<20 && uint64_t(start)+size<=file.size,kBadZip);
        const auto list=file.take(start,size);
        size_t at=0;
        for(uint32_t i=0;i<count;++i){
            need(at+46<=list.size() && little(list,at)==0x02014b50,kBadZip);
            const size_t name=little(list,at+28,2),more=little(list,at+30,2)+little(list,at+32,2);
            need(at+46+name+more<=list.size(),kBadZip);
            const auto key=lower(string(reinterpret_cast<const char*>(list.data())+at+46,name));
            if(key=="default.xex" || (key.starts_with("gen/") && archiveName(std::string_view(key).substr(4),"patch_xbox"))){
                const Packed e{little(list,at+42),little(list,at+20),little(list,at+24),
                               little(list,at+16),int(little(list,at+10,2))};
                need(!(little(list,at+8,2)&1) && (e.method==0 || e.method==8) && e.size && e.packed &&
                     e.size!=~0u && e.packed!=~0u && files.emplace(key,e).second,kBadZip);
            }
            at+=46+name+more;
        }
        const auto exe=files.find("default.xex");
        need(exe!=files.end() && exe->second.size<=kProgramLimit && contiguous(files,"gen/patch_xbox"),kNotDeluxe);
    }
    // Checks the length and the checksum at the end. write() may throw.
    void unpack(const Packed& e,const std::function<void(Bytes)>& write){
        const auto head=file.take(e.at,30);
        need(little(head,0)==0x04034b50,kBadZip);
        uint64_t at=e.at+30+little(head,26,2)+little(head,28,2);
        need(at+e.packed<=file.size,kBadZip);
        std::vector<uint8_t> block(std::min<size_t>(e.packed,1<<20));
        uint32_t left=e.packed;
        const auto next=[&]()->Bytes{
            const size_t n=std::min<size_t>(left,block.size());
            if(n)file.read(at,{block.data(),n});
            at+=n;left-=uint32_t(n);
            return {block.data(),n};
        };
        uint64_t size=0;
        uint32_t crc=~0u;
        const auto out=[&](Bytes b){
            size+=b.size();
            need(size<=e.size,kBadZip);
            crc=checksum(crc,b);
            write(b);
        };
        if(e.method==0)for(auto b=next();!b.empty();b=next())out(b);
        else need(InflateStream(next,out),kBadZip);
        need(size==e.size && ~crc==e.crc,kBadZip);
    }
    // Reads only the start of the program.
    bool deluxe(){
        std::vector<uint8_t> head;
        try{
            unpack(files.at("default.xex"),[&](Bytes b){
                head.insert(head.end(),b.begin(),b.end());
                if(head.size()>=65536)throw Stopped{};
            });
        }catch(const Stopped&){}
        return rightProgram(head,true);
    }
    Source file;
    std::map<string,Packed> files;
private:
    static uint32_t checksum(uint32_t crc,Bytes b){
        static const auto table=[]{
            std::array<std::array<uint32_t,256>,8> t{};
            for(uint32_t i=0;i<256;++i){
                uint32_t v=i;
                for(int k=0;k<8;++k)v=v>>1^(v&1?0xedb88320u:0);
                t[0][i]=v;
            }
            for(int k=1;k<8;++k)for(int i=0;i<256;++i)t[k][i]=t[k-1][i]>>8^t[0][t[k-1][i]&255];
            return t;
        }();
        size_t i=0;
        for(;i+8<=b.size();i+=8){
            const uint32_t a=crc^little(b,i),c=little(b,i+4);
            crc=table[7][a&255]^table[6][a>>8&255]^table[5][a>>16&255]^table[4][a>>24]^
                table[3][c&255]^table[2][c>>8&255]^table[1][c>>16&255]^table[0][c>>24];
        }
        for(;i<b.size();++i)crc=crc>>8^table[0][(crc^b[i])&255];
        return crc;
    }
};

std::optional<uint64_t> freeSpace(const fs::path& folder){
#if defined(__SWITCH2__)
    struct statvfs info{};
    if(statvfs(folder.c_str(),&info))return {};
    return uint64_t(info.f_bavail)*uint64_t(info.f_frsize?info.f_frsize:info.f_bsize);
#else
    std::error_code ec;
    const auto info=fs::space(folder,ec);
    if(ec)return {};
    return info.available;
#endif
}
uint64_t sizeOf(const fs::path& path){
    std::error_code ec;
    const auto n=fs::is_regular_file(path,ec)?fs::file_size(path,ec):0;
    return ec?0:uint64_t(n);
}
void makeFolder(const fs::path& path){
    std::error_code ec;
    if(fs::is_directory(path,ec))return;
    ec.clear();
    fs::create_directory(path,ec);
    need(!ec && fs::is_directory(path,ec),"Cannot create the game folder on the SD card.");
}
// Appears under its name only when it is complete.
class Output {
public:
    explicit Output(fs::path to):target(std::move(to)),part(target){
        part+=".part";
        file=openFile(part,true);
        need(bool(file),kWrite);
    }
    ~Output(){
        if(!file)return;
        file.reset();
        std::error_code ec;fs::remove(part,ec);
    }
    void write(Bytes b){need(std::fwrite(b.data(),1,b.size(),file.get())==b.size(),kWrite);}
    void finish(){
        const bool ok=!std::fflush(file.get()) && !std::fclose(file.release());
        std::error_code ec;
        if(ok){
            // The card's file system does not replace an existing name.
            fs::remove(target,ec);ec.clear();
            fs::rename(part,target,ec);
            if(!ec)return;
        }
        fs::remove(part,ec);
        throw Problem(kWrite);
    }
private:
    fs::path target,part;
    File file;
};
bool sameContents(const fs::path& path,Bytes want){
    if(sizeOf(path)!=want.size())return false;
    const auto f=openFile(path);
    std::vector<uint8_t> got(want.size());
    return f && std::fread(got.data(),1,got.size(),f.get())==got.size() && !std::memcmp(got.data(),want.data(),got.size());
}

struct Progress {
    std::atomic<bool> stop{};
    std::atomic<uint64_t> done{},total{},copied{};
    mutable std::mutex gate;
    string file;
    void begin(const string& name){std::lock_guard lock(gate);file=name;}
    void add(uint64_t n){
        if(stop)throw Stopped{};
        done+=n;copied+=n;
    }
};

void install(const InstallFiles& from,const fs::path& game,InstallProgram program,Progress& progress){
    progress.begin("default.xex");
    Zip zip(from.zip);
    std::vector<uint8_t> exe;
    const auto& packedExe=zip.files.at("default.xex");
    exe.reserve(packedExe.size);
    zip.unpack(packedExe,[&](Bytes b){
        if(progress.stop)throw Stopped{};
        exe.insert(exe.end(),b.begin(),b.end());
    });
    need(rightProgram(exe,true),kNotDeluxe);
    if(program.size){
        uint64_t value=14695981039346656037ull;
        for(const auto b:exe)value=(value^b)*1099511628211ull;
        need(exe.size()==program.size && value==program.fingerprint,
             "This is another version of Deluxe than the one this program was made with. It was tested with r1805.");
    }
    Disc disc(from.iso);
    std::map<string,uint64_t> sizes;
    for(const auto& [name,e]:disc.files)sizes[name]=e.size;
    for(const auto& [name,e]:zip.files)sizes[name]=e.size;
    uint64_t total=0;
    string list;
    for(const auto& [name,size]:sizes){
        total+=size;
        list+=std::to_string(size)+" "+name+"\n";
    }
    progress.total=total;

    makeFolder(game);
    makeFolder(game/"gen");
    // The disc never changes, so a finished part of it stays.
    uint64_t missing=0;
    std::vector<std::pair<string,Extent>> parts;
    for(const auto& [name,e]:disc.files){
        if(sizeOf(game/name)==e.size)progress.done+=e.size;
        else{parts.emplace_back(name,e);missing+=e.size-std::min(e.size,sizeOf(game/name));}
    }
    for(const auto& [name,e]:zip.files)missing+=e.size-std::min<uint64_t>(e.size,sizeOf(game/name));
    if(const auto space=freeSpace(game))if(*space<missing+kSpare){
        char text[96];
        std::snprintf(text,sizeof text,"The SD card needs %.1f GB more free space.",double(missing+kSpare-*space)/1e9+.05);
        throw Problem(text);
    }
    const Bytes sizesText(reinterpret_cast<const uint8_t*>(list.data()),list.size());
    if(!sameContents(game/"default.xex",exe) || !sameContents(game/"nx2-sizes.txt",sizesText)){
        std::error_code ec;
        fs::remove(game/"nx2-sizes.txt",ec);
        fs::remove(game/"default.xex",ec);
    }
    // In the order of the disc.
    std::ranges::sort(parts,{},[](const auto& p){return p.second.at;});
    std::vector<uint8_t> block(kBlock);
    for(const auto& [name,e]:parts){
        progress.begin(name);
        Output out(game/name);
        for(uint64_t at=0;at<e.size;){
            const std::span<uint8_t> piece(block.data(),size_t(std::min<uint64_t>(block.size(),e.size-at)));
            disc.file.read(e.at+at,piece);
            out.write(piece);
            at+=piece.size();
            progress.add(piece.size());
        }
        out.finish();
    }
    for(const auto& [name,e]:zip.files){
        if(name=="default.xex")continue;
        progress.begin(name);
        Output out(game/name);
        zip.unpack(e,[&](Bytes b){out.write(b);progress.add(b.size());});
        out.finish();
    }
    progress.begin("default.xex");
    {Output out(game/"default.xex");out.write(exe);progress.add(exe.size());out.finish();}
    {Output out(game/"nx2-sizes.txt");out.write(sizesText);out.finish();}
    const auto issues=CheckAssetSizes(game);
    if(!issues.empty())throw Problem(issues.front());
}
} // namespace

InstallFiles FindInstallFiles(const fs::path& folder){
    InstallFiles out;
    std::vector<fs::path> isos,zips;
    std::error_code ec;
    int seen=0;
    for(fs::directory_iterator it(folder,ec),end;!ec && it!=end && ++seen<=500;it.increment(ec)){
        std::error_code quiet;
        if(!it->is_regular_file(quiet))continue;
        const auto name=it->path().filename().string();
        const auto kind=lower(it->path().extension().string());
        if(name.starts_with('.'))continue;
        if(kind==".iso")isos.push_back(it->path());
        if(kind==".zip")zips.push_back(it->path());
    }
    std::ranges::sort(isos);std::ranges::sort(zips);
    // The first file that fits. Otherwise say what is wrong with the first.
    const auto pick=[](const std::vector<fs::path>& list,fs::path& file,string& problem,auto&& check){
        for(const auto& path:list){
            string why;
            try{check(path);}
            catch(const Problem& e){why=e.what();}
            catch(const std::exception&){why=kRead;}
            if(why.empty()){file=path;problem.clear();return;}
            if(file.empty()){file=path;problem=why;}
        }
    };
    uint64_t disc=0,deluxe=0;
    pick(isos,out.iso,out.isoProblem,[&](const fs::path& path){
        Disc d(path);
        disc=0;
        for(const auto& [_,e]:d.files)disc+=e.size;
    });
    pick(zips,out.zip,out.zipProblem,[&](const fs::path& path){
        Zip z(path);
        need(z.deluxe(),kNotDeluxe);
        deluxe=0;
        for(const auto& [_,e]:z.files)deluxe+=e.size;
    });
    if(out.ready())out.bytes=disc+deluxe;
    out.free=freeSpace(folder);
    return out;
}

struct InstallWorker::State {
    Progress progress;
    std::atomic<bool> running{};
    bool started=false;                 // UI thread only
    InstallResult result;
    InstallFiles files;
    fs::path game;
    InstallProgram program;
#if defined(__SWITCH2__)
    Thread thread{};
#else
    std::thread thread;
#endif
    void run(){
        InstallResult r;
        try{install(files,game,program,progress);r.ok=true;}
        catch(const Stopped&){r.stopped=true;}
        catch(const Problem& e){r.problem=e.what();}
        catch(...){r.problem="The install stopped unexpectedly.";}
        result=std::move(r);
        running=false;
    }
    bool launch(){
#if defined(__SWITCH2__)
        // Away from the launcher's own core, which draws the progress.
        auto entry=[](void* p){static_cast<State*>(p)->run();};
        if(R_FAILED(threadCreate(&thread,entry,this,nullptr,512*1024,0x2c,1)) &&
           R_FAILED(threadCreate(&thread,entry,this,nullptr,512*1024,0x30,-2)))return false;
        if(R_FAILED(threadStart(&thread))){threadClose(&thread);return false;}
#else
        try{thread=std::thread(&State::run,this);}
        catch(const std::system_error&){return false;}
#endif
        return true;
    }
    void join(){
        if(!started)return;
#if defined(__SWITCH2__)
        threadWaitForExit(&thread);threadClose(&thread);
#else
        thread.join();
#endif
        started=false;
    }
};
InstallWorker::InstallWorker():state(std::make_unique<State>()){}
InstallWorker::~InstallWorker(){Stop();state->join();}
bool InstallWorker::Start(const InstallFiles& files,fs::path game,InstallProgram program){
    auto& s=*state;
    if(s.running || s.started || !files.ready())return false;
    s.files=files;s.game=std::move(game);s.program=program;
    s.progress.stop=false;
    s.progress.done=s.progress.copied=0;
    s.progress.total=files.bytes;
    s.running=true;
    s.started=s.launch();
    if(!s.started)s.running=false;
    return s.started;
}
void InstallWorker::Stop(){state->progress.stop=true;}
bool InstallWorker::Running() const {return state->started;}
InstallStatus InstallWorker::Status() const {
    const auto& p=state->progress;
    std::lock_guard lock(p.gate);
    return {p.done,p.total,p.copied,p.file};
}
std::optional<InstallResult> InstallWorker::Poll(){
    if(!state->started || state->running)return {};
    state->join();
    return std::move(state->result);
}

namespace {
// Codes of up to kFast bits come from a table. Longer ones are rare.
constexpr int kFast=10;
struct Codes {
    std::array<uint16_t,1<<kFast> fast{};   // symbol<<4 | length
    std::array<uint16_t,16> count{};
    std::array<uint16_t,288> symbol{};
    bool make(const uint8_t* length,int n){
        fast.fill(0);count.fill(0);
        for(int i=0;i<n;++i)++count[length[i]];
        count[0]=0;
        std::array<uint16_t,17> first{},code{};
        int left=1;
        for(int b=1;b<16;++b){
            left=left*2-count[b];
            if(left<0)return false;             // more codes than bits
            first[b+1]=uint16_t(first[b]+count[b]);
            code[b+1]=uint16_t((code[b]+count[b])<<1);
        }
        for(int i=0;i<n;++i){
            const int b=length[i];
            if(!b)continue;
            symbol[first[b]++]=uint16_t(i);
            const uint32_t c=code[b]++;
            if(b>kFast)continue;
            uint32_t turned=0;
            for(int k=0;k<b;++k)turned|=(c>>k&1)<<(b-1-k);
            for(uint32_t k=turned;k<1u<<kFast;k+=1u<<b)fast[k]=uint16_t(i<<4|b);
        }
        return true;
    }
};
struct Damaged {};
class Inflater {
public:
    Inflater(const std::function<Bytes()>& next,const std::function<void(Bytes)>& write)
        :next(next),write(write),out(kWindow+kSpace){}
    void run(){
        for(bool last=false;!last;){
            last=take(1);
            switch(take(2)){
                case 0:stored();break;
                case 1:fixed();break;
                case 2:dynamic();break;
                default:throw Damaged{};
            }
        }
        flush();
    }
private:
    static constexpr size_t kWindow=32768,kSpace=1<<20;
    const std::function<Bytes()>& next;
    const std::function<void(Bytes)>& write;
    Bytes in;
    size_t at=0;
    uint64_t bits=0;
    int held=0;
    int past=0;                         // zero bytes after the real end
    std::vector<uint8_t> out;
    size_t pos=kWindow,sent=kWindow;
    uint64_t made=0;                    // output before out[kWindow] was reused
    Codes literal,distance;

    void fill(){
        while(held<=56){
            if(at==in.size()){
                if(!past){in=next();at=0;}
                if(in.empty() || past){
                    // A decoder looks ahead a little. More means a cut file.
                    if(++past>8)throw Damaged{};
                    in={};at=0;
                    held+=8;
                    continue;
                }
            }
            bits|=uint64_t(in[at++])<<held;
            held+=8;
        }
    }
    uint32_t take(int n){
        if(held<n)fill();
        const auto v=uint32_t(bits&((1ull<<n)-1));
        bits>>=n;held-=n;
        return v;
    }
    // Needs 15 bits, or the zeros that follow the end.
    int decode(const Codes& c){
        if(const auto e=c.fast[bits&((1<<kFast)-1)]){
            bits>>=e&15;held-=e&15;
            return e>>4;
        }
        int code=0,first=0,index=0;
        for(int b=1;b<16;++b){
            code|=int(bits>>(b-1)&1);
            const int n=c.count[b];
            if(code-n<first){
                bits>>=b;held-=b;
                return c.symbol[index+code-first];
            }
            index+=n;first=(first+n)<<1;code<<=1;
        }
        throw Damaged{};
    }
    void flush(){
        if(pos>sent)write({out.data()+sent,pos-sent});
        made+=pos-sent;
        std::memmove(out.data(),out.data()+pos-kWindow,kWindow);
        pos=sent=kWindow;
    }
    void stored(){
        take(held&7);
        const uint32_t n=take(16);
        if((n^take(16))!=0xffff)throw Damaged{};
        for(uint32_t i=0;i<n;++i){
            if(pos==out.size())flush();
            out[pos++]=uint8_t(take(8));
        }
    }
    void fixed(){
        std::array<uint8_t,320> length{};
        for(int i=0;i<288;++i)length[i]=i<144?8:i<256?9:i<280?7:8;
        literal.make(length.data(),288);
        length.fill(5);
        distance.make(length.data(),30);
        block();
    }
    void dynamic(){
        const int literals=int(take(5))+257,distances=int(take(5))+1,n=int(take(4))+4;
        if(literals>286 || distances>30)throw Damaged{};
        constexpr uint8_t order[]={16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
        std::array<uint8_t,320> length{};
        for(int i=0;i<n;++i)length[order[i]]=uint8_t(take(3));
        if(!literal.make(length.data(),19))throw Damaged{};
        length.fill(0);
        for(int i=0;i<literals+distances;){
            fill();
            const int s=decode(literal);
            if(s<16){length[i++]=uint8_t(s);continue;}
            if(s==16 && !i)throw Damaged{};
            const uint8_t same=s==16?length[i-1]:0;
            const int times=s==16?3+int(take(2)):s==17?3+int(take(3)):11+int(take(7));
            if(i+times>literals+distances)throw Damaged{};
            for(int k=0;k<times;++k)length[i++]=same;
        }
        if(!length[256] || !literal.make(length.data(),literals) ||
           !distance.make(length.data()+literals,distances))throw Damaged{};
        block();
    }
    void block(){
        constexpr uint16_t base[]={3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
        constexpr uint8_t extra[]={0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
        constexpr uint16_t far[]={1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,
                                  4097,6145,8193,12289,16385,24577};
        for(;;){
            if(pos+258>out.size())flush();
            // One round uses up to 15+5+15+13 bits.
            if(held<48)fill();
            const int s=decode(literal);
            if(s<256){out[pos++]=uint8_t(s);continue;}
            if(s==256)return;
            if(s>285)throw Damaged{};
            const size_t n=base[s-257]+take(extra[s-257]);
            const int d=decode(distance);
            if(d>29)throw Damaged{};
            const size_t back=far[d]+take(d<4?0:d/2-1);
            if(back>made+(pos-sent))throw Damaged{};
            auto* to=out.data()+pos;
            const auto* from=to-back;
            if(back>=n)std::memcpy(to,from,n);
            else for(size_t i=0;i<n;++i)to[i]=from[i];
            pos+=n;
        }
    }
};
} // namespace
bool InflateStream(const std::function<Bytes()>& next,const std::function<void(Bytes)>& write){
    try{Inflater(next,write).run();return true;}
    catch(const Damaged&){return false;}
}
} // namespace band3::nx2
