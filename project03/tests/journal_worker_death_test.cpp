#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
struct ChildResult {bool exited{};int code{};};
#ifdef _WIN32
ChildResult run_child(const std::string& child,const std::string& mode,const std::string& marker){
    std::string command="\""+child+"\" "+mode+" \""+marker+"\"";
    std::vector<char> mutable_command(command.begin(),command.end());mutable_command.push_back('\0');
    STARTUPINFOA startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessA(child.c_str(),mutable_command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process))return {false,-1};
    if(WaitForSingleObject(process.hProcess,10000)!=WAIT_OBJECT_0){
        TerminateProcess(process.hProcess,999);WaitForSingleObject(process.hProcess,1000);
        CloseHandle(process.hThread);CloseHandle(process.hProcess);return {false,-1};
    }
    DWORD code=0;const bool got=GetExitCodeProcess(process.hProcess,&code)!=FALSE;
    CloseHandle(process.hThread);CloseHandle(process.hProcess);
    return {got,static_cast<int>(code)};
}
#else
ChildResult run_child(const std::string& child,const std::string& mode,const std::string& marker){
    const auto pid=fork();
    if(pid<0)return {false,-1};
    if(pid==0){
        execl(child.c_str(),child.c_str(),mode.c_str(),marker.c_str(),static_cast<char*>(nullptr));
        std::_Exit(127);
    }
    int status=0;
    if(waitpid(pid,&status,0)<0)return {false,-1};
    if(WIFEXITED(status))return {true,WEXITSTATUS(status)};
    return {false,-1};
}
#endif
bool marker_ok(const std::filesystem::path& marker){
    std::ifstream input(marker);std::string line;
    return static_cast<bool>(input)&&std::getline(input,line)&&line=="P03_JOURNAL_WORKER_TERMINATE";
}
int fail(const std::string& message){std::cerr<<"FAIL: "<<message<<"\n";return 1;}
}
int main(int argc,char** argv){
    if(argc!=2){std::cerr<<"usage: journal_worker_death_test CHILD\n";return 2;}
    const auto marker=std::filesystem::temp_directory_path()/("p03_journal_worker_death_"+std::to_string(
#ifdef _WIN32
        GetCurrentProcessId()
#else
        getpid()
#endif
    )+".marker");
    std::error_code error;std::filesystem::remove(marker,error);
    const auto normal=run_child(argv[1],"normal",marker.string());
    if(!normal.exited||normal.code!=0)return fail("normal worker stop did not exit 0");
    if(std::filesystem::exists(marker,error))return fail("normal worker wrote terminate marker");
    std::cout<<"PASS normal worker stop\n";
    std::filesystem::remove(marker,error);
    const auto unobserved=run_child(argv[1],"unobserved",marker.string());
    if(!unobserved.exited||unobserved.code!=42)return fail("unobserved worker failure did not terminate with 42");
    if(!marker_ok(marker))return fail("unobserved worker terminate marker missing");
    std::filesystem::remove(marker,error);
    std::cout<<"PASS unobserved worker failure fail-stop\n";
    const auto outer=run_child(argv[1],"unobserved_outer_exception",marker.string());
    if(!outer.exited||outer.code!=42)return fail("unobserved outer exception did not terminate with 42");
    if(!marker_ok(marker))return fail("unobserved outer exception terminate marker missing");
    std::filesystem::remove(marker,error);
    std::cout<<"PASS unobserved outer exception fail-stop\n";
    std::cout<<"RESULT scenarios=3 failed=0\n";
    return 0;
}
