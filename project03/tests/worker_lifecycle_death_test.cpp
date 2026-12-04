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
struct ChildResult {
    bool exited{};
    int code{};
    bool signaled{};
    int signal{};
};
#ifdef _WIN32
ChildResult run_child(const std::string& child,const std::string& mode,const std::string& marker){
    std::string command="\""+child+"\" "+mode+" \""+marker+"\"";
    std::vector<char> mutable_command(command.begin(),command.end());mutable_command.push_back('\0');
    STARTUPINFOA startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessA(child.c_str(),mutable_command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)){
        std::cerr<<"CreateProcess failed for "<<mode<<"\n";return {false,-1,false,0};
    }
    const auto waited=WaitForSingleObject(process.hProcess,10000);
    if(waited!=WAIT_OBJECT_0){
        TerminateProcess(process.hProcess,999);WaitForSingleObject(process.hProcess,1000);
        CloseHandle(process.hThread);CloseHandle(process.hProcess);
        std::cerr<<"Child timed out: "<<mode<<"\n";return {false,-1,false,0};
    }
    DWORD code=0;const bool got=GetExitCodeProcess(process.hProcess,&code)!=FALSE;
    CloseHandle(process.hThread);CloseHandle(process.hProcess);
    return {got,static_cast<int>(code),false,0};
}
#else
ChildResult run_child(const std::string& child,const std::string& mode,const std::string& marker){
    const auto pid=fork();
    if(pid<0){std::cerr<<"fork failed for "<<mode<<"\n";return {false,-1,false,0};}
    if(pid==0){
        execl(child.c_str(),child.c_str(),mode.c_str(),marker.c_str(),static_cast<char*>(nullptr));
        std::_Exit(127);
    }
    int status=0;
    if(waitpid(pid,&status,0)<0){std::cerr<<"waitpid failed for "<<mode<<"\n";return {false,-1,false,0};}
    if(WIFEXITED(status))return {true,WEXITSTATUS(status),false,0};
    if(WIFSIGNALED(status))return {false,-1,true,WTERMSIG(status)};
    return {false,-1,false,0};
}
#endif

bool marker_is_terminate(const std::filesystem::path& marker){
    std::ifstream input(marker);
    std::string line;
    return static_cast<bool>(input) && std::getline(input,line) && line=="P03_WORKER_TERMINATE";
}

int fail(const std::string& message){std::cerr<<"FAIL: "<<message<<"\n";return 1;}
} // namespace

int main(int argc,char** argv){
    if(argc!=2){std::cerr<<"usage: worker_lifecycle_death_test CHILD_EXECUTABLE\n";return 2;}
#ifdef _WIN32
    const auto marker=std::filesystem::temp_directory_path()/("p03_worker_lifecycle_"+std::to_string(GetCurrentProcessId())+".marker");
#else
    const auto marker=std::filesystem::temp_directory_path()/("p03_worker_lifecycle_"+std::to_string(getpid())+".marker");
#endif
    std::error_code error;
    std::filesystem::remove(marker,error);
    const auto normal=run_child(argv[1],"normal",marker.string());
    if(!normal.exited || normal.code!=0)return fail("normal destruction did not exit 0");
    if(std::filesystem::exists(marker,error))return fail("normal destruction wrote a terminate marker");
    std::cout<<"PASS normal destruction\n";

    std::filesystem::remove(marker,error);
    const auto observed=run_child(argv[1],"observed",marker.string());
    if(!observed.exited || observed.code!=0)return fail("observed worker failure did not exit 0 after finish()");
    if(std::filesystem::exists(marker,error))return fail("observed worker failure triggered terminate");
    std::cout<<"PASS observed worker failure and safe destruction\n";

    std::filesystem::remove(marker,error);
    const auto unobserved=run_child(argv[1],"unobserved",marker.string());
    if(!unobserved.exited || unobserved.code!=42)return fail("unobserved worker failure did not take the expected terminate path");
    if(!marker_is_terminate(marker))return fail("terminate sentinel marker is missing or wrong");
    std::filesystem::remove(marker,error);
    std::cout<<"PASS unobserved worker failure fail-stop (exit 42 + sentinel marker)\n";
    std::cout<<"RESULT scenarios=3 failed=0\n";
    return 0;
}
