#include "stage_cache.hpp"
#include <meshoptimizer.h>
#include <fstream>
#include <algorithm>
#include <iostream>
#include <sstream>
#include <chrono>
#include <unordered_set>
#include <condition_variable>
#include <cstring>
#include <thread>
#include <cmath>
#include <cstdlib>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <spawn.h>
#include <unistd.h>
#include <sys/wait.h>
extern char **environ;
#endif

namespace vera::stage {
namespace {
using namespace std::chrono_literals;
void check(bool good,const char *what) { if(!good) throw std::runtime_error(std::string("USD stream: ")+what); }
fs::path shard(fs::path p,const char *suffix){ return p+=suffix; }
uint64_t bytes(const fs::path&p){
    std::error_code ec;
    auto n=fs::file_size(p,ec);
    return ec?0:n;
}
uint64_t ioBytes() {
    std::ifstream io("/proc/self/io");
    std::string label; uint64_t n;
    while(io>>label>>n) if(label=="read_bytes:")return n;
    return 0;
}
std::string extension(const fs::path&p){
    auto ext=p.extension().string();
    for(auto& c:ext)c=char(std::tolower((unsigned char)c));
    return ext;
}
bool isGltf(const fs::path&p){
    auto ext=extension(p);
    return ext==".gltf"||ext==".glb";
}
struct Importer {
#ifdef _WIN32
    intptr_t handle{};
#else
    pid_t handle{};
#endif
    fs::path signal;
    ~Importer(){
        if(handle){
#ifdef _WIN32
            TerminateProcess((HANDLE)handle,1);
            CloseHandle((HANDLE)handle);
#else
            kill(handle,SIGTERM);
            while(waitpid(handle,nullptr,0)<0 && errno==EINTR){}
#endif
        }
        if(!signal.empty()){std::error_code ec;fs::remove(signal,ec);}
    }
    uint64_t rss() const {
#ifdef __linux__
        uint64_t n=0;
        if(handle && std::ifstream("/proc/"+std::to_string(handle)+"/statm")>>n>>n)
            return n*sysconf(_SC_PAGESIZE);
#endif
        return 0;
    }
    bool running(){
        if(!handle)return false;
#ifdef _WIN32
        DWORD status;
        check(GetExitCodeProcess((HANDLE)handle,&status),"importer status");
        if(status==STILL_ACTIVE)return true;
        CloseHandle((HANDLE)handle);
        handle=0;
        bool ok=status==0;
#else
        int status=0;
        auto result=waitpid(handle,&status,WNOHANG);
        if(result==0||(result<0 && errno==EINTR))return true;
        handle=0;
        bool ok=result>0 && WIFEXITED(status) && WEXITSTATUS(status)==0;
#endif
        check(ok,"importer failed (check VERA_USD_PYTHON, usd-core and preceding diagnostics)");
        return false;
    }
    void start(const fs::path&source,const fs::path&dest,bool preview=false){
        check(fs::is_regular_file(source),"source file not found");
        check(dest.extension()==".vera","cache must end in .vera");
        if(!dest.parent_path().empty()) fs::create_directories(dest.parent_path());
        auto env=std::getenv("VERA_USD_IMPORTER");
        fs::path script=env ? env : VERA_USD_IMPORTER;
        if(!env && !fs::is_regular_file(script))script=VERA_USD_INSTALLED;
        // The glTF importer is installed beside the USD one and shares its helpers.
        if(isGltf(source))script.replace_filename("gltf_stream.py");
        check(fs::is_regular_file(script),"set VERA_USD_IMPORTER to the path of usd_stream.py");
        auto python=std::getenv("VERA_USD_PYTHON");
        std::string exe=python?python:(fs::is_regular_file(VERA_ASSET_PYTHON)?VERA_ASSET_PYTHON:"python3");
        signal=shard(dest,".ready-");
        signal+=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        std::vector<std::string> args={exe,"-B",script.string(),fs::absolute(source).string(),fs::absolute(dest).string(),"--ready",fs::absolute(signal).string()};
        if(preview)args.emplace_back("--preview");
        std::vector<char*> av;
#ifdef _WIN32
        for(auto& a:args)a="\""+a+"\"";
#endif
        for(auto& a:args)av.push_back(a.data());
        av.push_back(nullptr);
#ifdef _WIN32
        auto child=_spawnvp(_P_NOWAIT,exe.c_str(),av.data());
        check(child!=-1,"could not start Python importer");
#else
        pid_t child;
        check(posix_spawnp(&child,exe.c_str(),nullptr,nullptr,av.data(),environ)==0,"could not start Python importer");
#endif
        handle=child;
        while(running() && !fs::exists(signal))std::this_thread::sleep_for(20ms);
    }
};
}
bool isSource(const fs::path&p){
    auto ext=extension(p);
    return ext==".usd"||ext==".usda"||ext==".usdc"||isGltf(p);
}
bool isStage(const fs::path&p){
    if(isSource(p))return true;
    char header[8]{};
    return std::ifstream(p,std::ios::binary).read(header,8) && std::memcmp(header,"VERAAS03",8)==0;
}
Manifest inspect(const fs::path &p){
    Manifest m;
    std::ifstream in(p);
    in.imbue(std::locale::classic());
    std::string key;
    check((in>>key>>m.revision>>m.complete)&&key=="VERAAS03" && m.complete<=1,"invalid v3 header");
    uint64_t geo=bytes(shard(p,".geo")),instances=bytes(shard(p,".inst")),tex=bytes(shard(p,".tex"));
    auto vec=[&](auto&v){in>>v[0]>>v[1]>>v[2];};
    while(in>>key){
        if(key=="mesh"){
            uint32_t id{};Mesh a;
            in>>id>>a.offset>>a.vertices>>a.indices;
            check(id && a.vertices && a.indices && !(a.indices%3) && a.offset<=geo && a.geometryBytes()<=geo-a.offset &&
                  m.meshes.emplace(id,a).second,"invalid mesh range or duplicate mesh");
        }else if(key=="texture"||key=="impostor"){
            uint32_t id{};in>>id;
            check(m.meshes.contains(id),"texture without mesh");
            auto& a=m.meshes.at(id);
            a.cutout=key=="impostor";
            in>>a.texture>>a.width>>a.height;
            check(a.width&&a.height&&a.width<=32768&&a.height<=32768&&a.texture<=tex&&a.textureBytes()<=tex-a.texture,"invalid texture range");
        }else if(key=="cell"){
            Cell c{}; vec(c.center);in>>c.radius>>c.error>>c.coarse>>c.offset>>c.count;
            check(c.radius>=0&&c.error>=0 && c.offset<=instances && c.count*52ull<=instances-c.offset,"invalid spatial cell");
            m.cells.push_back(c);
        }else if(key=="groups") in>>m.groups>>m.total;
        else if(key=="camera"){
            VeraCamera c{};std::string name;in>>name;
            check(name.size()<sizeof(c.name),"camera name too long");
            std::memcpy(c.name,name.data(),name.size());
            vec(c.eye);vec(c.target);vec(c.up);in>>c.vertical_fov>>c.near_plane>>c.far_plane;
            check(c.vertical_fov>0&&c.vertical_fov<180&&c.near_plane>0&&c.far_plane>c.near_plane,"invalid camera lens");
            m.cameras.push_back(c);
        }else if(key=="sun"){vec(m.sun);vec(m.power);}
        else if(key=="rect"){
            std::string name;in>>name;Rect l{};vec(l.center);vec(l.normal);in>>l.center.w>>l.normal.w;vec(l.energy);m.lights.push_back(l);
        }else if(key=="sky")m.sky=true;
        else throw std::runtime_error("unknown v3 record "+key);
        check(bool(in),"incomplete manifest record");
    }
    check(!m.cells.empty()&&!m.cameras.empty(),"cache lacks geometry or camera");
    for(auto &c:m.cells)check(!c.coarse||m.meshes.contains(c.coarse),"missing coarse page");
    return m;
}
int streamTool(int argc,char**argv){
    std::string op=argv[1];
    if(op=="prepare"){
        check(argc==4||(argc==5&&std::string(argv[4])=="--preview"),"prepare SOURCE DEST.vera [--preview]");
        Importer process;process.start(argv[2],argv[3],argc==5);
        while(process.running())std::this_thread::sleep_for(100ms);
        check(argc==5||inspect(argv[3]).complete,"incomplete import");return 0;
    }
    check((op=="inspect"&&argc==3)||(op=="export"&&argc==4),"inspect CACHE.vera or export CACHE.vera DEST.vera");
    fs::path p=argv[2];auto m=inspect(p);
    if(op=="export"){
        check(m.complete,"cannot export partial cache");
        fs::path out=argv[3];
        check(out.extension()==".vera"&&!fs::exists(out),"expected a new .vera destination");
        if(!out.parent_path().empty())fs::create_directories(out.parent_path());
        for(auto suffix:{".geo",".inst",".tex",".sky",""}){
            auto src=shard(p,suffix);if(fs::exists(src))fs::copy_file(src,shard(out,suffix));
        }
    }
    std::cout<<"VERAAS03 revision="<<m.revision<<" complete="<<m.complete<<" groups="<<m.groups<<"/"<<m.total<<" cells="<<m.cells.size()<<" meshes="<<m.meshes.size()<<" rects="<<m.lights.size()<<"\n";
    for(auto& c:m.cameras)std::cout<<"camera "<<c.name<<" fov="<<c.vertical_fov<<"\n";
    return 0;
}
namespace {
void readRange(std::ifstream& file,uint64_t off,void* data,uint64_t n){
    file.clear();check(bool(file.seekg(off).read(static_cast<char*>(data),n)),"short page read");
}
void cluster(Page& p){
    auto v=p.info.vertices, n=p.info.indices;
    auto idx=p.data.data()+8ull*v;
    auto xyz=reinterpret_cast<const float*>(p.data.data());
    check(*std::max_element(idx,idx+n)<v,"index outside page");
    constexpr size_t width=128;
    std::vector<meshopt_Meshlet> list(meshopt_buildMeshletsBound(n,width,width));
    std::vector<unsigned> verts(n);
    std::vector<unsigned char> triangles(n+list.size()*3);
    list.resize(meshopt_buildMeshlets(list.data(),verts.data(),triangles.data(),idx,n,xyz,v,32,width,width,0));
    uint32_t offset=0;
    p.clusters.reserve(list.size());
    for(auto& b:list){
        glm::vec3 lo(1e30f),hi(-1e30f);
        for(unsigned i=0;i<b.vertex_count;i++){
            auto a=xyz+8ull*verts[b.vertex_offset+i];
            glm::vec3 pos(a[0],a[1],a[2]);
            lo=glm::min(lo,pos);hi=glm::max(hi,pos);
        }
        p.clusters.push_back({glm::vec4((lo+hi)*.5f,glm::length(hi-lo)*.5f),offset,b.triangle_count*3});
        for(unsigned i=0;i<3*b.triangle_count;i++)idx[offset++]=verts[b.vertex_offset+triangles[b.triangle_offset+i]];
    }
    check(offset==n,"cluster coverage");
}
}

struct Cache::Impl {
    fs::path file;
    Importer importer;
    uint64_t ramLimit,geoLimit,read{},evictions{},reloads{},initial=ioBytes();
    uint32_t maxInstances;
    std::shared_ptr<Manifest> manifest;
    std::shared_ptr<Snapshot> published;
    std::unordered_set<uint32_t> seen,active;
    std::mutex guard;
    std::condition_variable cv;
    struct View {glm::vec3 eye{},forward{0,0,-1},predicted{};float pixels{};} view;
    std::string error;
    bool paused{},dirty{},drop{},stop{};
    std::thread worker;
    std::ifstream geo,inst,texture;
    std::unordered_map<uint64_t,std::weak_ptr<const Texture>> shared;
    fs::file_time_type stamp;
    Impl(const char* scene,const char*dest,uint64_t ram,uint64_t gpu,uint32_t limit)
        :file(scene),ramLimit(ram),geoLimit(gpu),maxInstances(limit){
        if(isSource(file)){
            fs::path path=dest&&*dest ? fs::path(dest) : file.parent_path()/".vera-cache"/(file.filename().string()+".vera");
            importer.start(file,path);
            file=path;
        }
        refresh();
        update({},false,false);
        worker=std::thread([this]{run();});
    }
    ~Impl(){
        {std::lock_guard lock(guard);stop=true;}
        cv.notify_one();worker.join();
    }
    void refresh(){
        active.clear();stamp=fs::last_write_time(file);
        manifest=std::make_shared<Manifest>(inspect(file));
        geo=std::ifstream(shard(file,".geo"),std::ios::binary);
        inst=std::ifstream(shard(file,".inst"),std::ios::binary);
        texture=std::ifstream(shard(file,".tex"),std::ios::binary);
    }
    std::shared_ptr<const Page> load(uint32_t id,const Mesh&m,bool textured){
        auto page=std::make_shared<Page>();
        page->info=m;
        // Impostor cards are meaningless without their alpha, and their atlas is
        // small and shared, so they always carry it.
        if(!textured&&!m.cutout)page->info.width=page->info.height=0;
        auto n=m.geometryBytes(),t=m.cutout?0:page->info.textureBytes();
        if(m.cutout){
            auto&slot=shared[m.texture];
            auto tex=slot.lock();
            if(!tex){
                auto fresh=std::make_shared<Texture>();
                fresh->offset=m.texture;fresh->data.resize(m.textureBytes()/4);
                readRange(texture,m.texture,fresh->data.data(),m.textureBytes());
                read+=m.textureBytes();
                slot=tex=fresh;
            }
            page->texture=tex;
        }
        check(n+t<=geoLimit && n+t<=ramLimit,"page exceeds scene budget");
        page->data.resize((n+t)/4);
        readRange(geo,m.offset,page->data.data(),n);
        if(t)readRange(texture,m.texture,page->data.data()+n/4,t);
        read+=n+t;
        cluster(*page);
        if(!seen.insert(id).second)reloads++;
        return page;
    }
    void update(const View& camera,bool evict,bool allow){
        auto next=std::make_shared<Snapshot>();auto old=published;
        auto &m=*manifest;
        next->manifest=manifest;
        next->generation=old?old->generation+1:1;
        uint64_t used=0,instances=0,meshlets=0;
        std::unordered_set<uint64_t> atlases;
        auto page=[&](uint32_t id,bool detailed){
            if(next->pages.contains(id))return;
            auto &info=m.meshes.at(id);
            std::shared_ptr<const Page> p;
            if(old && old->pages.contains(id))p=old->pages.at(id);
            bool textured=detailed && used+info.geometryBytes()+info.textureBytes()<geoLimit*9/10;
            if(!p)p=load(id,info,textured);
            used+=p->bytes()+256;
            if(p->texture&&atlases.insert(p->texture->offset).second)used+=p->texture->data.size()*4+256;
            check(used<=geoLimit&&used<=ramLimit,"pinned geometry exceeds cache budget");
            next->pages.emplace(id,p);
        };
        for(auto& c:m.cells)if(c.coarse){
            page(c.coarse,false);
            meshlets+=next->pages.at(c.coarse)->clusters.size();
            instances++;
        }
        check(instances<=maxInstances && meshlets<=maxClusters,"too many pinned clusters");
        std::vector<std::pair<float,uint32_t>> candidates;
        if(!evict&&allow){
            for(uint32_t i=0;i<m.cells.size();i++){
                auto& cell=m.cells[i];if(!cell.count)continue;
                auto delta=cell.center-camera.eye;
                float d=glm::length(delta);
                float dist=std::max(.1f,std::min(d,glm::length(cell.center-camera.predicted))-cell.radius);
                float projected=camera.pixels*cell.error/dist;
                if(projected<(active.contains(i)?1.3f:2.f)&&cell.coarse)continue;
                auto cost=dist/std::max(cell.error,.001f);
                if(glm::dot(delta,camera.forward)<-cell.radius) cost*=8;
                if(active.contains(i))cost*=.85f;
                candidates.emplace_back(cost,i);
            }
            std::sort(candidates.begin(),candidates.end());
        }
        std::unordered_map<uint32_t,std::shared_ptr<const Detail>> previous;
        if(old && old->manifest==manifest)for(auto&d:old->detail)previous[d->cell]=d;
        active.clear();
        uint64_t tris=0,extra=0;
        for(auto [priority,i]:candidates){
            if(instances>=maxInstances || meshlets>=maxClusters || tris>=maxTriangles)break;
            auto& cell=m.cells[i];
            if(cell.count+instances>maxInstances) continue;
            std::shared_ptr<const Detail> d;
            if(previous.contains(i))d=previous.at(i);
            else{
                auto group=std::make_shared<Detail>();group->cell=i;group->instances.resize(cell.count);
                readRange(inst,cell.offset,group->instances.data(),cell.count*52ull);
                read+=cell.count*52ull;d=group;
            }
            uint64_t cost=0,tri=0;
            std::unordered_set<uint32_t> ids;
            for(auto&x:d->instances){
                auto&info=m.meshes.at(x.mesh);
                tri+=info.indices/3;
                if(!next->pages.contains(x.mesh)&&ids.insert(x.mesh).second)
                    cost+=info.geometryBytes()+256+info.indices/3*24ull;
            }
            if(tris+tri>maxTriangles||used+cost>geoLimit||used+extra+cost+cell.count*52ull>ramLimit)continue;
            uint64_t count=0;
            for(auto id:ids){
                auto& info=m.meshes.at(id);
                auto safeTexture=used+cost+info.textureBytes()<=geoLimit && used+cost+extra+info.textureBytes()<=ramLimit;
                if(old && old->pages.contains(id) && !safeTexture && old->pages.at(id)->info.textureBytes()){count=maxClusters+1;break;}
                page(id,safeTexture);
            }
            if(count>maxClusters)continue;
            for(auto& x:d->instances)count+=next->pages.at(x.mesh)->clusters.size();
            if(meshlets+count>maxClusters)continue;
            meshlets+=count;tris+=tri;instances+=cell.count;extra+=cell.count*52ull;
            next->detail.push_back(d);active.insert(i);
            if((next->detail.size()&7)==0){
                std::lock_guard lock(guard); if(stop)return;
                if(dirty && glm::length(view.eye-camera.eye)>10)break;
            }
        }
        if(old)for(auto&[id,p]:old->pages)if(!next->pages.contains(id))evictions++;
        next->pending=uint32_t(candidates.size()-active.size());
        next->ram=used+extra;next->read=read;next->evictions=evictions;next->reloads=reloads;
        next->physical=ioBytes()-initial;next->importer=importer.rss();
        if(old&&old->manifest==manifest && next->detail==old->detail)next->generation=old->generation;
        std::lock_guard lock(guard);published=std::move(next);
    }
    void run()try{
        for(;;){
            std::unique_lock lock(guard);
            cv.wait_for(lock,150ms,[&]{return stop||dirty||drop;});
            if(stop)return;
            auto camera=view;
            bool changed=dirty,evict=drop,allow=!paused;
            dirty=drop=false;lock.unlock();
            importer.running();
            if(!manifest->complete && stamp!=fs::last_write_time(file)){refresh();changed=true;}
            if(changed||evict)update(camera,evict,allow);
        }
    }catch(const std::exception&e){
        std::lock_guard lock(guard);error=e.what();
    }
};
Cache::Cache(const char*s,const char*d,uint64_t ram,uint64_t geo,uint32_t limit):impl(std::make_unique<Impl>(s,d,ram,geo,limit)){}
Cache::~Cache()=default;
fs::path Cache::path()const{return impl->file;}
std::shared_ptr<const Snapshot> Cache::snapshot()const{
    std::lock_guard lock(impl->guard);check(impl->error.empty(),impl->error.c_str());return impl->published;
}
void Cache::request(glm::vec3 eye,glm::vec3 forward,float pixels,bool cut){
    std::lock_guard lock(impl->guard);auto &v=impl->view;
    auto delta=eye-v.eye;
    float dist=glm::length(delta);
    if(!cut&&dist<.4f&&glm::dot(forward,v.forward)>.99f&&std::abs(v.pixels-pixels)<.01f)return;
    v={eye,forward,cut?eye:eye+delta*std::min(5.f,10.f/std::max(dist,.001f)),pixels};
    impl->dirty=true;impl->cv.notify_one();
}
void Cache::control(bool pause,bool evict){
    std::lock_guard lock(impl->guard);impl->paused=pause;impl->drop=evict;impl->dirty=true;impl->cv.notify_one();
}
}
