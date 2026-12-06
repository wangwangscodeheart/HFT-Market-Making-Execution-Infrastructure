#include "p03/journal_worker.hpp"
#include <exception>
#include <new>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>

namespace p03 {
namespace {
// A JournalBatchBoundary carries a std::string writer identity, so copying it may
// allocate/throw, while moving it cannot. ACK copies first, then commits by move.
static_assert(std::is_nothrow_move_constructible_v<JournalBatchBoundary>,
    "ACK commit requires a non-throwing boundary move");
static_assert(std::is_nothrow_move_assignable_v<JournalBatchBoundary>,
    "ACK commit requires a non-throwing boundary move-assign");
static_assert(std::is_nothrow_move_constructible_v<std::optional<JournalBatchBoundary>>,
    "publish commit requires a non-throwing optional move");
static_assert(std::is_nothrow_move_assignable_v<std::optional<JournalBatchBoundary>>,
    "publish commit requires a non-throwing optional move-assign");
JournalWriterFault internal_fault(){
    return {JournalAppendError::InternalFailure,JournalFormatError::None,false,0,0,0,0};
}
}
JournalWorker::JournalWorker(JournalFile file,JournalWorkerConfig config)
    :file_(std::move(file)),sink_(file_),
     writer_(sink_,{config.admission.writer,3,config.admission.header}),
     identity_(config.admission.writer),
     admission_(std::move(config.admission)),
     after_take_hook_(std::move(config.after_take_hook)),
     before_take_hook_(std::move(config.before_take_hook)),
     fault_hook_(std::move(config.fault_hook)),
     before_durable_publish_hook_(std::move(config.before_durable_publish_hook)),
     publish_prepare_hook_(std::move(config.publish_prepare_hook)){}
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
    bool accepted{};
    JournalAdmissionResult result;
    {
        std::lock_guard lock(state_mutex_);
        result=admission_.admit(std::move(batch));
        accepted=result.accepted;
        if(accepted)++snapshot_version_;
    }
    if(accepted)wake_.notify();
    return result;
}
void JournalWorker::publish_writer(const JournalWriterSnapshot& snapshot) {
    // Prepare: all possibly-throwing work, with no state lock and no shared mutation.
    if(publish_prepare_hook_)publish_prepare_hook_(0);
    std::optional<JournalBatchBoundary> next_written=snapshot.last_written;
    if(publish_prepare_hook_)publish_prepare_hook_(1);
    std::optional<JournalBatchBoundary> next_durable=snapshot.last_durable;
    // Commit: nothrow moves and scalar stores under the state lock.
    std::lock_guard lock(state_mutex_);
    writer_produced_=snapshot.produced_sequence;
    written_=snapshot.written_sequence;
    durable_=snapshot.durable_sequence;
    last_written_=std::move(next_written);
    last_durable_=std::move(next_durable);
    ++snapshot_version_;
    state_cv_.notify_all();
}
void JournalWorker::set_fault_locked(JournalWriterFault fault) noexcept {
    fault_=fault;
    state_=JournalWorkerState::Faulted;
    phase_=JournalWorkerStopPhase::Failed;
    ++snapshot_version_;
    state_cv_.notify_all();
}
void JournalWorker::fail_closed(JournalWriterFault fault,std::exception_ptr exception) noexcept {
    if(exception){
        std::lock_guard lock(state_mutex_);
        if(!worker_exception_)worker_exception_=exception;
    }
    admission_.close();
    try{wake_.close();}catch(...){}
    {
        std::lock_guard lock(state_mutex_);
        set_fault_locked(fault);
    }
    if(fault_hook_){try{fault_hook_(*this);}catch(...){}}
}
void JournalWorker::begin_stop(){
    if(stop_started_)return;
    stop_started_=true;
    {
        std::lock_guard lock(state_mutex_);
        phase_=JournalWorkerStopPhase::ClosingAdmission;
        ++snapshot_version_;
        state_cv_.notify_all();
    }
    admission_.close();
    wake_.close();
    {
        std::lock_guard lock(state_mutex_);
        phase_=JournalWorkerStopPhase::Draining;
        ++snapshot_version_;
        state_cv_.notify_all();
    }
}
JournalWorkerStopResult JournalWorker::finish_stop(bool timed_out){
    {
        std::lock_guard lock(state_mutex_);
        phase_=JournalWorkerStopPhase::ClosingFile;
        ++snapshot_version_;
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
        ++snapshot_version_;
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
            if(before_take_hook_)before_take_hook_();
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
                    state_cv_.notify_all();
                    return ok;
                };
                try{
                    if(after_take_hook_)after_take_hook_();
                    auto appended=writer_.append(std::move(taken.value->batch));
                    if(appended.error!=JournalAppendError::None){
                        auto ws=writer_.snapshot();
                        fail_closed(ws.fault?*ws.fault:internal_fault());
                        (void)complete_item();
                        return;
                    }
                    {
                        auto ws=writer_.snapshot();
                        publish_writer(ws);
                    }
                    const auto synced=writer_.sync_durable();
                    if(synced.error!=JournalSyncError::None){
                        auto ws=writer_.snapshot();
                        fail_closed(ws.fault?*ws.fault:internal_fault());
                        (void)complete_item();
                        return;
                    }
                    if(before_durable_publish_hook_)before_durable_publish_hook_();
                    {
                        auto ws=writer_.snapshot();
                        publish_writer(ws);
                    }
                    if(!complete_item()){
                        fail_closed(internal_fault());
                        return;
                    }
                    {
                        std::lock_guard lock(state_mutex_);
                        ++processed_;
                        state_cv_.notify_all();
                    }
                }catch(...){
                    fail_closed(internal_fault(),std::current_exception());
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
            ++snapshot_version_;
            state_cv_.notify_all();
        }
        const auto final=writer_.sync_durable();
        if(final.error!=JournalSyncError::None){
            auto ws=writer_.snapshot();
            fail_closed(ws.fault?*ws.fault:internal_fault());
            return;
        }
        {
            std::lock_guard lock(state_mutex_);
            if(state_==JournalWorkerState::Running)state_=JournalWorkerState::Stopped;
            ++snapshot_version_;
            state_cv_.notify_all();
        }
    }catch(...){
        fail_closed(internal_fault(),std::current_exception());
    }
}
JournalWorkerSnapshot JournalWorker::snapshot() const {
    JournalWorkerSnapshot value;
    {
        std::lock_guard lock(state_mutex_);
        value.state=state_;
        value.phase=phase_;
        value.snapshot_version=snapshot_version_;
        value.identity=identity_;
        value.writer_produced=writer_produced_;
        value.written=written_;
        value.durable=durable_;
        value.acknowledged_sequence=acknowledged_sequence_;
        value.last_written=last_written_;
        value.last_durable=last_durable_;
        value.last_acknowledged=last_acknowledged_;
        value.processed_batches=processed_;
        value.max_in_flight=max_in_flight_;
        value.fault=fault_;
        value.admission=admission_.snapshot();
        value.admitted_sequence=value.admission.produced_sequence;
    }
    return value;
}
JournalWorkerAckResult JournalWorker::acknowledge(const JournalDurabilityAcknowledgement& ack){
    std::lock_guard lock(state_mutex_);
    if(ack.writer.journal!=identity_.journal)
        return {JournalAckStatus::WrongIdentity,state_,acknowledged_sequence_,snapshot_version_};
    if(ack.writer.writer_epoch!=identity_.writer_epoch)
        return {JournalAckStatus::WrongEpoch,state_,acknowledged_sequence_,snapshot_version_};
    if(ack.batch.value==0 || ack.durable_seq.value==0)
        return {JournalAckStatus::InvalidBoundary,state_,acknowledged_sequence_,snapshot_version_};
    if(!last_durable_)
        return {JournalAckStatus::NotDurable,state_,acknowledged_sequence_,snapshot_version_};
    if(ack.batch>last_durable_->batch || ack.durable_seq>last_durable_->last)
        return {JournalAckStatus::FutureBoundary,state_,acknowledged_sequence_,snapshot_version_};
    if(ack.batch==last_durable_->batch && ack.durable_seq!=last_durable_->last)
        return {JournalAckStatus::InvalidBoundary,state_,acknowledged_sequence_,snapshot_version_};
    if(ack.batch<last_durable_->batch && ack.durable_seq>last_durable_->last)
        return {JournalAckStatus::InvalidBoundary,state_,acknowledged_sequence_,snapshot_version_};
    if(ack.batch<last_durable_->batch)
        return {JournalAckStatus::Stale,state_,acknowledged_sequence_,snapshot_version_};
    if(last_acknowledged_ && last_acknowledged_->batch==last_durable_->batch &&
       last_acknowledged_->last==last_durable_->last)
        return {JournalAckStatus::Duplicate,state_,acknowledged_sequence_,snapshot_version_};
    // Prepare the only potentially-throwing step before touching committed state.
    JournalBatchBoundary committed=*last_durable_;
    // Commit: nothrow move, then plain scalar stores under the held state lock.
    last_acknowledged_.emplace(std::move(committed));
    acknowledged_sequence_=last_durable_->last.value;
    ++snapshot_version_;
    return {JournalAckStatus::Accepted,state_,acknowledged_sequence_,snapshot_version_};
}
bool JournalWorker::wait_for_processed(std::size_t count,std::chrono::steady_clock::time_point deadline){
    std::unique_lock lock(state_mutex_);
    state_cv_.wait_until(lock,deadline,[&]{
        return processed_>=count || state_!=JournalWorkerState::Running;
    });
    return processed_>=count;
}
}
