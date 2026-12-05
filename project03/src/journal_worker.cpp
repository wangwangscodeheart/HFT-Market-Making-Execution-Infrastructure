#include "p03/journal_worker.hpp"
#include <exception>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace p03 {
namespace {
JournalWriterFault internal_fault(){
    return {JournalAppendError::InternalFailure,JournalFormatError::None,false,0,0,0,0};
}
}
JournalWorker::JournalWorker(JournalFile file,JournalWorkerConfig config)
    :file_(std::move(file)),sink_(file_),
     writer_(sink_,{config.admission.writer,3,config.admission.header}),
     admission_(std::move(config.admission)),
     after_take_hook_(std::move(config.after_take_hook)){}
void JournalWorker::start(){
    worker_=std::async(std::launch::async,[this]{run();});
}
JournalWorkerCreateResult JournalWorker::create_new(std::filesystem::path path,JournalWorkerConfig config){
    JournalFileOptions options;
    options.io=config.io;
    auto created=JournalFile::create_new(std::move(path),config.admission.header,std::move(options));
    if(created.result.error!=JournalFileError::None || !created.file || !created.file->ready()){
        return {JournalWorkerCreateError::FileCreateFailed,created.result.error,created.result.os_error,{}};
    }
    try{
        auto worker=std::unique_ptr<JournalWorker>(new JournalWorker(std::move(*created.file),std::move(config)));
        worker->start();
        return {JournalWorkerCreateError::None,JournalFileError::None,0,std::move(worker)};
    }catch(const std::invalid_argument&){
        return {JournalWorkerCreateError::InvalidConfig,JournalFileError::None,0,{}};
    }catch(const std::system_error& error){
        return {JournalWorkerCreateError::ThreadStartFailed,JournalFileError::None,
            static_cast<std::uint32_t>(error.code().value()),{}};
    }catch(const std::bad_alloc&){
        return {JournalWorkerCreateError::InternalFailure,JournalFileError::None,0,{}};
    }catch(...){
        return {JournalWorkerCreateError::InternalFailure,JournalFileError::None,0,{}};
    }
}
JournalWorker::~JournalWorker() noexcept {
    if(stop_result_)return;
    if(!worker_.valid()){
        try{(void)file_.close();}catch(...){}
        return;
    }
    const bool user_observed=observed_.load();
    try{
        const auto result=stop();
        if(!user_observed && !result.ok)std::terminate();
    }catch(...){
        std::terminate();
    }
}
JournalAdmissionResult JournalWorker::admit(JournalBatch batch){
    auto result=admission_.admit(std::move(batch));
    if(result.accepted)wake_.notify();
    return result;
}
void JournalWorker::publish_writer_locked(const JournalWriterSnapshot& snapshot) noexcept {
    writer_produced_=snapshot.produced_sequence;
    written_=snapshot.written_sequence;
    durable_=snapshot.durable_sequence;
}
void JournalWorker::set_fault_locked(JournalWriterFault fault) noexcept {
    fault_=fault;
    state_=JournalWorkerState::Faulted;
    phase_=JournalWorkerStopPhase::Failed;
    state_cv_.notify_all();
}
void JournalWorker::begin_stop(){
    if(stop_started_)return;
    stop_started_=true;
    {
        std::lock_guard lock(state_mutex_);
        phase_=JournalWorkerStopPhase::ClosingAdmission;
        state_cv_.notify_all();
    }
    admission_.close();
    wake_.close();
    {
        std::lock_guard lock(state_mutex_);
        phase_=JournalWorkerStopPhase::Draining;
        state_cv_.notify_all();
    }
}
JournalWorkerStopResult JournalWorker::finish_stop(bool timed_out){
    {
        std::lock_guard lock(state_mutex_);
        phase_=JournalWorkerStopPhase::ClosingFile;
        state_cv_.notify_all();
    }
    close_result_=file_.close();
    JournalWorkerSnapshot snapshot_value;
    std::exception_ptr exception;
    bool close_ok{};
    {
        std::lock_guard lock(state_mutex_);
        close_ok=close_result_.error==JournalFileError::None;
        if(!close_ok){
            state_=JournalWorkerState::Faulted;
            if(!fault_)fault_=internal_fault();
        }
        phase_=(close_ok && state_==JournalWorkerState::Stopped)
            ?JournalWorkerStopPhase::Joined:JournalWorkerStopPhase::Failed;
        exception=worker_exception_;
        state_cv_.notify_all();
    }
    snapshot_value=snapshot();
    JournalWorkerStopResult result;
    result.ok=snapshot_value.state==JournalWorkerState::Stopped && !snapshot_value.fault &&
        !exception && close_ok;
    result.timed_out=timed_out;
    result.joined=!timed_out;
    result.closed=close_ok;
    result.close_result=close_result_;
    result.exception=exception;
    result.snapshot=snapshot_value;
    return result;
}
JournalWorkerStopResult JournalWorker::stop(){
    std::lock_guard stop_lock(stop_mutex_);
    if(stop_result_)return *stop_result_;
    begin_stop();
    if(worker_.valid()){
        try{worker_.get();}catch(...){
            std::lock_guard lock(state_mutex_);
            worker_exception_=std::current_exception();
            set_fault_locked(internal_fault());
        }
    }
    auto result=finish_stop(false);
    stop_result_=result;
    observed_.store(true);
    return result;
}
JournalWorkerStopResult JournalWorker::stop_for(std::chrono::steady_clock::time_point deadline){
    std::lock_guard stop_lock(stop_mutex_);
    if(stop_result_)return *stop_result_;
    begin_stop();
    const auto now=std::chrono::steady_clock::now();
    const auto remaining=deadline>now?deadline-now:std::chrono::steady_clock::duration::zero();
    if(worker_.valid() && worker_.wait_for(remaining)!=std::future_status::ready){
        JournalWorkerStopResult result;
        result.timed_out=true;
        result.snapshot=snapshot();
        return result;
    }
    if(worker_.valid()){
        try{worker_.get();}catch(...){
            std::lock_guard lock(state_mutex_);
            worker_exception_=std::current_exception();
            set_fault_locked(internal_fault());
        }
    }
    auto result=finish_stop(false);
    stop_result_=result;
    observed_.store(true);
    return result;
}
JournalWorkerStopResult JournalWorker::shutdown_for_test(){
    return stop();
}
void JournalWorker::run() noexcept {
    try{
        for(;;){
            auto taken=admission_.try_take();
            if(taken.result==QueueResult::Success && taken.value){
                {
                    std::lock_guard lock(state_mutex_);
                    ++worker_in_flight_;
                    if(worker_in_flight_>max_in_flight_)max_in_flight_=worker_in_flight_;
                }
                bool completed=false;
                auto complete_item=[&]()->bool{
                    if(completed)return true;
                    completed=true;
                    const bool ok=admission_.complete(std::move(*taken.value));
                    std::lock_guard lock(state_mutex_);
                    --worker_in_flight_;
                    if(!ok)set_fault_locked(internal_fault());
                    state_cv_.notify_all();
                    return ok;
                };
                try{
                    if(after_take_hook_)after_take_hook_();
                    auto appended=writer_.append(std::move(taken.value->batch));
                    if(appended.error!=JournalAppendError::None){
                        auto ws=writer_.snapshot();
                        {
                            std::lock_guard lock(state_mutex_);
                            set_fault_locked(ws.fault?*ws.fault:internal_fault());
                        }
                        admission_.close();
                        wake_.close();
                        (void)complete_item();
                        return;
                    }
                    {
                        auto ws=writer_.snapshot();
                        std::lock_guard lock(state_mutex_);
                        publish_writer_locked(ws);
                        state_cv_.notify_all();
                    }
                    const auto synced=writer_.sync_durable();
                    if(synced.error!=JournalSyncError::None){
                        auto ws=writer_.snapshot();
                        {
                            std::lock_guard lock(state_mutex_);
                            set_fault_locked(ws.fault?*ws.fault:internal_fault());
                        }
                        admission_.close();
                        wake_.close();
                        (void)complete_item();
                        return;
                    }
                    {
                        auto ws=writer_.snapshot();
                        std::lock_guard lock(state_mutex_);
                        publish_writer_locked(ws);
                        state_cv_.notify_all();
                    }
                    if(!complete_item()){
                        admission_.close();
                        wake_.close();
                        return;
                    }
                    {
                        std::lock_guard lock(state_mutex_);
                        ++processed_;
                        state_cv_.notify_all();
                    }
                }catch(...){
                    {
                        std::lock_guard lock(state_mutex_);
                        worker_exception_=std::current_exception();
                        set_fault_locked(internal_fault());
                    }
                    admission_.close();
                    wake_.close();
                    (void)complete_item();
                    return;
                }
                continue;
            }
            if(taken.result==QueueResult::Closed)break;
            if(!wake_.wait())continue;
        }
        {
            std::lock_guard lock(state_mutex_);
            phase_=JournalWorkerStopPhase::FinalSync;
            state_cv_.notify_all();
        }
        const auto final=writer_.sync_durable();
        if(final.error!=JournalSyncError::None){
            auto ws=writer_.snapshot();
            std::lock_guard lock(state_mutex_);
            set_fault_locked(ws.fault?*ws.fault:internal_fault());
            return;
        }
        {
            std::lock_guard lock(state_mutex_);
            if(state_==JournalWorkerState::Running)state_=JournalWorkerState::Stopped;
            state_cv_.notify_all();
        }
    }catch(...){
        std::lock_guard lock(state_mutex_);
        worker_exception_=std::current_exception();
        set_fault_locked(internal_fault());
    }
}
JournalWorkerSnapshot JournalWorker::snapshot() const {
    std::lock_guard lock(state_mutex_);
    return {state_,admission_.snapshot(),writer_produced_,written_,durable_,
        processed_,max_in_flight_,fault_,phase_};
}
bool JournalWorker::wait_for_processed(std::size_t count,std::chrono::steady_clock::time_point deadline){
    std::unique_lock lock(state_mutex_);
    state_cv_.wait_until(lock,deadline,[&]{
        return processed_>=count || state_!=JournalWorkerState::Running;
    });
    return processed_>=count;
}
}
