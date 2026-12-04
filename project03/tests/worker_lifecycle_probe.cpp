#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "../examples/local_sim_scenario.hpp"
#include "p03/local_adapter_session.hpp"
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string_view>

namespace {
const char* marker_path=nullptr;

void terminate_handler() noexcept {
    if(marker_path){
        if(auto* file=std::fopen(marker_path,"wb")){
            std::fputs("P03_WORKER_TERMINATE\n",file);
            std::fclose(file);
        }
    }
    std::_Exit(42);
}

p03::CoreConfig core_config(){
    auto config=p03::example::standard_filled_order().config;
    config.trade_evidence_mode=p03::TradeEvidenceMode::Simulator;
    return config;
}

int normal_destruction(){
    p03::CoreLoop core(core_config());
    const auto peer=p03::example::simulator_config(core.config());
    {
        p03::LocalAdapterSession session(core,{peer});
        session.start();
    }
    return 0;
}

int observed_worker_failure(){
    p03::CoreLoop core(core_config());
    auto peer=p03::example::simulator_config(core.config());
    peer.model_epoch=0;
    {
        p03::LocalAdapterSession session(core,{peer});
        session.start();
        bool caught=false;
        try{(void)session.finish();}
        catch(const std::invalid_argument&){caught=true;}
        catch(...){return 31;}
        if(!caught)return 32;
    }
    return 0;
}

int unobserved_worker_failure(){
    std::set_terminate(terminate_handler);
    p03::CoreLoop core(core_config());
    auto peer=p03::example::simulator_config(core.config());
    peer.model_epoch=0;
    {
        p03::LocalAdapterSession session(core,{peer});
        session.start();
    }
    return 33;
}
} // namespace

int main(int argc,char** argv){
    if(argc!=3)return 2;
    const std::string_view mode=argv[1];
    marker_path=argv[2];
    if(mode=="normal")return normal_destruction();
    if(mode=="observed")return observed_worker_failure();
    if(mode=="unobserved")return unobserved_worker_failure();
    return 2;
}
