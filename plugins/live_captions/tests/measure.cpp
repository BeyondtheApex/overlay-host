#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <vector>
#include <cstdlib>

struct Sample { double cpu{}, working{}, committed{}; };
double seconds(FILETIME t) {
    return (double(t.dwHighDateTime)*4294967296.0+t.dwLowDateTime)/1e7;
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=3)return 2;
    const auto pid=DWORD(std::wcstoul(argv[1],nullptr,10));
    auto host=OpenProcess(SYNCHRONIZE,FALSE,pid);if(!host)return 3;
    std::ofstream out(std::filesystem::path(argv[2]),std::ios::binary);
    SYSTEM_INFO system{};GetSystemInfo(&system);
    std::map<DWORD,Sample> previous;
    auto last=std::chrono::steady_clock::now();
    bool first=true;out<<"[";
    while(WaitForSingleObject(host,0)==WAIT_TIMEOUT) {
        auto now=std::chrono::steady_clock::now();
        double wall=std::chrono::duration<double>(now-last).count();
        std::vector<PROCESSENTRY32W> processes;
        auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
        PROCESSENTRY32W p{};p.dwSize=sizeof(p);
        if(Process32FirstW(snapshot,&p))do{processes.push_back(p);}while(Process32NextW(snapshot,&p));
        CloseHandle(snapshot);
        std::set<DWORD> ids{pid};bool added;
        do{added=false;for(auto& proc:processes)if(ids.contains(proc.th32ParentProcessID))
            added|=ids.insert(proc.th32ProcessID).second;}while(added);
        double cpu=0,parent_cpu=0,working=0,commit=0,parent_commit=0;
        std::map<DWORD,Sample> current;
        for(auto id:ids){
            auto handle=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_VM_READ,FALSE,id);
            if(!handle)continue;
            FILETIME created{},ended{},kernel{},user{};
            PROCESS_MEMORY_COUNTERS_EX mem{};mem.cb=sizeof(mem);
            if(GetProcessTimes(handle,&created,&ended,&kernel,&user)&&
                GetProcessMemoryInfo(handle,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem))){
                Sample s{seconds(kernel)+seconds(user),double(mem.WorkingSetSize),double(mem.PrivateUsage)};
                current[id]=s;working+=s.working;commit+=s.committed;
                if(previous.contains(id)&&wall>0){double used=(s.cpu-previous[id].cpu)/wall;
                    cpu+=used;if(id==pid)parent_cpu=used;}
                if(id==pid)parent_commit=s.committed;
            }
            CloseHandle(handle);
        }
        if(!first)out<<",";first=false;
        auto at=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        out<<"{\"at\":"<<at<<",\"cpuPercent\":"<<100*cpu/system.dwNumberOfProcessors
            <<",\"hostCpuPercent\":"<<100*parent_cpu/system.dwNumberOfProcessors
            <<",\"workingMiB\":"<<working/1048576<<",\"privateMiB\":"<<commit/1048576
            <<",\"hostPrivateMiB\":"<<parent_commit/1048576<<",\"processes\":"<<current.size()<<"}";
        out.flush();previous=std::move(current);last=now;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    out<<"]\n";CloseHandle(host);
}
