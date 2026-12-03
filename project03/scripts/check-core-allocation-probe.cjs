// Read-only validation of scoped C++ allocation observations, not process memory or latency.
const fs=require('node:fs'),assert=require('node:assert/strict');
const scenarios=['ReferenceMark','SubmitOrder','DuplicateTrade','RiskReject'];
const sizes=[0,8,32,63];
const profileKeys=scenarios.flatMap(s=>sizes.map(n=>`${s}:unfilled:${n}`))
    .concat(sizes.map(n=>`ReferenceMark:filled:${n}`));
const counterFields=['allocation_calls','allocated_bytes','failed_calls','aligned_calls','zero_size_calls','deallocation_calls'];
const counterKeys=[...counterFields,'overflow'].sort();
const unsupportedMetrics=['samples_ns','p50_ns','p95_ns','p99_ns','p999_ns','latency_ns',
    'rss_bytes','peak_live_bytes','malloc_calls','all_process_allocations','throughput'];
function integer(value,low,high,label){
    assert.ok(Number.isSafeInteger(value)&&value>=low&&value<=high,`Invalid ${label}`);
}
function noUnsupportedMetrics(value,label){
    for(const key of unsupportedMetrics)assert.ok(!Object.hasOwn(value,key),`${label}: unsupported metric ${key}`);
}
function validateCounter(sample,label){
    assert.ok(sample&&typeof sample==='object'&&!Array.isArray(sample),`${label}: counter object required`);
    assert.deepEqual(Object.keys(sample).sort(),counterKeys,`${label}: unknown or missing counter fields`);
    for(const key of counterFields)integer(sample[key],0,Number.MAX_SAFE_INTEGER,`${label} ${key}`);
    assert.equal(sample.overflow,false,`${label}: counter overflow`);
    assert.equal(sample.failed_calls,0,`${label}: unexpected terminal allocation failure in a successful business fixture`);
    assert.ok(sample.aligned_calls<=sample.allocation_calls,`${label}: aligned calls exceed successful calls`);
    assert.ok(sample.zero_size_calls<=sample.allocation_calls,`${label}: zero-size calls exceed successful calls`);
    assert.ok(sample.allocated_bytes>=sample.allocation_calls-sample.zero_size_calls,`${label}: nonzero successful requests need bytes`);
    if(sample.allocation_calls===0)assert.equal(sample.allocated_bytes,0,`${label}: bytes without allocation`);
    // Deallocation may consume setup-owned memory: it is intentionally NOT balanced against this scope's new calls.
}
function expectedProfile(scenario,state,n){
    const duplicate=scenario==='DuplicateTrade',submit=scenario==='SubmitOrder',risk=scenario==='RiskReject';
    const filled=state==='filled',before=n+(duplicate?1:0),after=before+(submit?1:0);
    const booked=filled?n:duplicate?1:0,held=filled?0:n;
    return {target_quantity:scenario==='ReferenceMark'?0:risk?2:1,
        risk_max_order:risk?1:10,rejection_kind:risk?'configured_max_order':'none',
        error_name:duplicate?'Duplicate':risk?'QuantityRule':'None',applied:!duplicate&&!risk,admission:'BusinessInput',
        orders_before:before,orders_after:after,trades_before:booked,trades_after:booked,
        booked_lots_before:booked,booked_lots_after:booked,held_lots_before:held,held_lots_after:held+(submit?1:0),
        funds_before:102*before,funds_after:102*after,quarantine_before:0,quarantine_after:0,
        positions_after:[booked,0,0,0],frozen_positions:[0,0,0,0],
        target_parts_before:duplicate?[1,0,0,0,0]:[],
        target_parts_after:duplicate?[1,0,0,0,0]:submit?[0,0,1,0,0]:[],
        core_mode_after:'Ready',unknown_after:false,checks_passed:true,canonical_consistent:true,unscoped_control_matches:true};
}
function validate(data){
    assert.ok(data&&typeof data==='object'&&!Array.isArray(data),'Probe JSON object required');
    assert.equal(data.schema,'p03.core-allocation-probe.v1');assert.equal(data.origin,'LocalFixture');
    assert.equal(data.measurement,'replaceable_cpp_allocation_calls');
    assert.equal(data.measurement_scope,'current_thread_replaceable_cpp_new_delete');
    assert.equal(data.control_mode,'same_probe_allocator_scope_disabled');
    assert.equal(data.load_model,'fresh_local_fixture');assert.equal(data.passed,true);
    for(const key of ['owner_thread_only','replacement_allocators_executable_only','whole_step','destruction_before_return_included',
        'requested_bytes_not_live_heap','deallocations_not_leak_balance','compiler_allocation_elision_possible'])
        assert.equal(data[key],true,`Required scope statement: ${key}`);
    for(const key of ['latency_measured','malloc_counted','setup_included','external_checks_included','output_included','core_construction_included'])
        assert.equal(data[key],false,`Excluded scope statement: ${key}`);
    noUnsupportedMetrics(data,'Probe');
    integer(data.warmup_per_profile,1,1000,'warmup count');integer(data.samples_per_profile,1,1000,'sample count');
    assert.equal(data.profile_count,20);assert.equal(data.measured_steps,20*data.samples_per_profile);
    assert.ok(Array.isArray(data.profiles));assert.equal(data.profiles.length,20);
    const keys=data.profiles.map(p=>`${p.scenario}:${p.background_state}:${p.background_orders}`);
    assert.equal(new Set(keys).size,20,'Duplicate allocation profile');
    assert.deepEqual([...keys].sort(),[...profileKeys].sort(),'Scenario/state/size matrix differs');
    for(const p of data.profiles){
        const label=`${p.scenario}:${p.background_state}:${p.background_orders}`;
        integer(p.background_orders,0,63,`${label} background count`);noUnsupportedMetrics(p,label);
        for(const [key,value] of Object.entries(expectedProfile(p.scenario,p.background_state,p.background_orders)))
            assert.deepEqual(p[key],value,`${label}: ${key}`);
        assert.ok(Array.isArray(p.samples));assert.equal(p.samples.length,data.samples_per_profile,`${label}: sample count`);
        p.samples.forEach((sample,i)=>validateCounter(sample,`${label} sample ${i}`));
        const calls=p.samples.map(s=>s.allocation_calls),bytes=p.samples.map(s=>s.allocated_bytes);
        assert.deepEqual([p.min_allocation_calls,p.max_allocation_calls,p.min_allocated_bytes,p.max_allocated_bytes],
            [Math.min(...calls),Math.max(...calls),Math.min(...bytes),Math.max(...bytes)],`${label}: counter range differs`);
        const stable=p.samples.every(s=>counterFields.every(key=>s[key]===p.samples[0][key]));
        assert.equal(p.stable_within_profile,stable,`${label}: stability claim differs`);
    }
    return {profiles:20,measured_steps:data.measured_steps,samples_per_profile:data.samples_per_profile,
        boundary:'Owner-thread replaceable C++ new/delete calls and requested bytes only; not malloc/RSS/peak/live-heap/latency evidence'};
}
function checkControls(data){
    let controls=0;
    function reject(label,change){
        const copy=JSON.parse(JSON.stringify(data));change(copy);
        assert.throws(()=>validate(copy),undefined,`Missed negative control: ${label}`);++controls;
    }
    const select=(d,scenario)=>d.profiles.find(p=>p.scenario===scenario&&p.background_state==='unfilled'&&p.background_orders===0);
    reject('wrong schema',d=>d.schema='unsupported');
    reject('external origin',d=>d.origin='CTP');
    reject('failed probe',d=>d.passed=false);
    reject('all-process allocation claim',d=>d.measurement='all_process_allocations');
    reject('all-thread scope',d=>d.measurement_scope='all_threads');
    reject('latency claim',d=>d.latency_measured=true);
    reject('malloc claim',d=>d.malloc_counted=true);
    reject('no thread ownership',d=>d.owner_thread_only=false);
    reject('replacement linked into core claim',d=>d.replacement_allocators_executable_only=false);
    reject('setup included',d=>d.setup_included=true);
    reject('core construction included',d=>d.core_construction_included=true);
    reject('external checks included',d=>d.external_checks_included=true);
    reject('output included',d=>d.output_included=true);
    reject('partial step',d=>d.whole_step=false);
    reject('destruction excluded',d=>d.destruction_before_return_included=false);
    reject('live heap claim',d=>d.requested_bytes_not_live_heap=false);
    reject('leak balance claim',d=>d.deallocations_not_leak_balance=false);
    reject('no compiler elision claim',d=>d.compiler_allocation_elision_possible=false);
    reject('stock allocator comparison claim',d=>d.control_mode='stock_allocator_control');
    reject('wrong fixture load model',d=>d.load_model='production_open_loop');
    reject('zero warmup',d=>d.warmup_per_profile=0);
    reject('sample count beyond bound',d=>d.samples_per_profile=1001);
    reject('wrong measured count',d=>d.measured_steps++);
    reject('wrong profile count',d=>d.profile_count--);
    reject('missing profile',d=>d.profiles.pop());
    reject('duplicate profile',d=>d.profiles[1]=JSON.parse(JSON.stringify(d.profiles[0])));
    reject('unknown scenario',d=>d.profiles[0].scenario='UnmeasuredCase');
    reject('missing allocation observation',d=>d.profiles[0].samples.pop());
    reject('negative successful call count',d=>d.profiles[0].samples[0].allocation_calls=-1);
    reject('fractional byte count',d=>d.profiles[0].samples[0].allocated_bytes=0.5);
    reject('nonfinite byte count',d=>d.profiles[0].samples[0].allocated_bytes=Infinity);
    reject('unsafe integer count',d=>d.profiles[0].samples[0].allocation_calls=Number.MAX_SAFE_INTEGER+1);
    reject('terminal allocation failure',d=>d.profiles[0].samples[0].failed_calls=1);
    reject('counter overflow',d=>d.profiles[0].samples[0].overflow=true);
    reject('missing counter field',d=>delete d.profiles[0].samples[0].deallocation_calls);
    reject('unmeasured malloc counter',d=>d.profiles[0].samples[0].malloc_calls=0);
    reject('aligned calls exceed successes',d=>{const s=d.profiles[0].samples[0];s.aligned_calls=s.allocation_calls+1;});
    reject('zero-size calls exceed successes',d=>{const s=d.profiles[0].samples[0];s.zero_size_calls=s.allocation_calls+1;});
    reject('bytes without successful request',d=>{const s=d.profiles[0].samples[0];s.allocation_calls=0;s.allocated_bytes=1;s.aligned_calls=0;s.zero_size_calls=0;});
    reject('nonzero requests without bytes',d=>{const s=d.profiles[0].samples[0];s.allocation_calls=2;s.allocated_bytes=0;s.aligned_calls=0;s.zero_size_calls=0;});
    reject('negative delete count',d=>d.profiles[0].samples[0].deallocation_calls=-1);
    for(const field of ['min_allocation_calls','max_allocation_calls','min_allocated_bytes','max_allocated_bytes'])
        reject(`changed ${field}`,d=>d.profiles[0][field]++);
    reject('misreported counter stability',d=>d.profiles[0].stable_within_profile=!d.profiles[0].stable_within_profile);
    reject('wrong state count',d=>d.profiles[0].orders_after++);
    reject('wrong booked position',d=>d.profiles[0].positions_after[0]++);
    reject('wrong funds',d=>d.profiles[0].funds_after++);
    reject('false business check',d=>d.profiles[0].checks_passed=false);
    reject('canonical divergence',d=>d.profiles[0].canonical_consistent=false);
    reject('unscoped control divergence',d=>d.profiles[0].unscoped_control_matches=false);
    reject('duplicate incorrectly applied',d=>select(d,'DuplicateTrade').applied=true);
    reject('duplicate changed trade count',d=>select(d,'DuplicateTrade').trades_after=2);
    reject('risk rejection mislabeled',d=>select(d,'RiskReject').rejection_kind='contract_quantity_rule');
    reject('risk rejection limit absent',d=>select(d,'RiskReject').risk_max_order=10);
    reject('risk rejection wrong quantity',d=>select(d,'RiskReject').target_quantity=1);
    reject('latency aliases added',d=>d.samples_ns=[]);
    reject('RSS aliases added',d=>d.profiles[0].rss_bytes=1000);
    return controls;
}
const selftestChecks={
    disabled_scope:2,scalar_request:2,array_request:2,nothrow_requests:2,aligned_requests:2,aligned_nothrow_requests:2,
    sized_deletes:1,sized_aligned_deletes:1,zero_size_requests:9,null_deletes:1,nested_scope_rejected:3,
    finish_stops_counting:3,scope_destructor_disables:1,thread_local_isolation:3,malloc_not_counted:2,
    all_allocation_failure_forms:24,new_handler_retry:2,new_handler_throw:3,nothrow_handler_throw:3,counter_saturation:2
};
function validateSelftest(data){
    assert.ok(data&&typeof data==='object'&&!Array.isArray(data),'Self-test JSON object required');
    assert.deepEqual(Object.keys(data).sort(),['schema','passed','checks','control_count','controls'].sort(),
        'Self-test success contains unknown or missing fields');
    assert.equal(data.schema,'p03.allocation-meter-selftest.v1');assert.equal(data.passed,true);
    assert.equal(data.control_count,20);integer(data.checks,1,Number.MAX_SAFE_INTEGER,'self-test total checks');
    assert.ok(Array.isArray(data.controls));assert.equal(data.controls.length,20);
    for(const control of data.controls){
        assert.ok(control&&typeof control==='object'&&!Array.isArray(control),'Self-test control object required');
        assert.deepEqual(Object.keys(control).sort(),['name','passed','checks'].sort(),
            'Self-test control contains unknown or missing fields');
        assert.equal(typeof control.name,'string');assert.equal(control.passed,true);
        integer(control.checks,1,Number.MAX_SAFE_INTEGER,`${control.name} self-test checks`);
        assert.ok(Object.hasOwn(selftestChecks,control.name),`Unknown self-test control: ${control.name}`);
        assert.equal(control.checks,selftestChecks[control.name],`${control.name}: assertion count differs from source`);
    }
    const names=data.controls.map(c=>c.name);
    assert.equal(new Set(names).size,20,'Duplicate self-test control');
    assert.deepEqual([...names].sort(),Object.keys(selftestChecks).sort(),'Self-test control set differs');
    const total=data.controls.reduce((sum,c)=>sum+c.checks,0);
    assert.equal(total,70,'Self-test source assertion total differs');
    assert.equal(data.checks,total,'Self-test assertion total differs from controls');
    return {controls:20,checks:total};
}
function checkSelftestControls(data){
    let controls=0;
    function reject(label,change){
        const copy=JSON.parse(JSON.stringify(data));change(copy);
        assert.throws(()=>validateSelftest(copy),undefined,`Missed self-test negative control: ${label}`);++controls;
    }
    reject('wrong schema',d=>d.schema='p03.core-allocation-probe.v1');
    reject('failed meter self-test',d=>d.passed=false);
    reject('incorrect declared control count',d=>d.control_count--);
    reject('incorrect assertion total',d=>d.checks--);
    reject('fractional assertion total',d=>d.checks+=0.5);
    reject('missing assertion total',d=>delete d.checks);
    reject('missing control',d=>d.controls.pop());
    reject('duplicate control',d=>d.controls[1]=JSON.parse(JSON.stringify(d.controls[0])));
    reject('unknown control',d=>d.controls[0].name='unverified_control');
    reject('failed control',d=>d.controls[0].passed=false);
    reject('incorrect individual assertions',d=>d.controls[0].checks++);
    reject('incorrect compensated individual assertions',d=>{d.controls[0].checks++;d.controls[1].checks--;});
    reject('zero individual assertions',d=>d.controls[0].checks=0);
    reject('fractional individual assertions',d=>d.controls[0].checks+=0.5);
    reject('missing control name',d=>delete d.controls[0].name);
    reject('missing control disposition',d=>delete d.controls[0].passed);
    reject('missing control assertions',d=>delete d.controls[0].checks);
    reject('failure error attached to success',d=>d.error='ignored failure');
    reject('failed control attached to success',d=>d.failed_control='scalar_request');
    reject('unsupported latency attached',d=>d.latency_ns=0);
    reject('failure attached to successful control',d=>d.controls[0].error='ignored failure');
    reject('non-array controls',d=>d.controls={});
    reject('non-object control',d=>d.controls[0]=null);
    return controls;
}
module.exports={validate,checkControls,validateSelftest,checkSelftestControls};
if(require.main===module){
    const selftestMode=process.argv.length===4&&process.argv[2]==='--self-test-input';
    const profileMode=process.argv.length===3&&process.argv[2]!=='--self-test-input';
    if(!selftestMode&&!profileMode){
        console.error('usage: node check-core-allocation-probe.cjs RAW_JSON_FILE | --self-test-input RAW_JSON_FILE');process.exitCode=2;
    }
    else try{
        const file=process.argv[selftestMode?3:2];assert.ok(fs.statSync(file).size<=64*1024*1024,'Probe JSON exceeds 64 MiB');
        const data=JSON.parse(fs.readFileSync(file,'utf8'));
        if(selftestMode){
            const result=validateSelftest(data),controls=checkSelftestControls(data);
            console.log(`PASS: ${result.controls} allocation-meter controls / ${result.checks} source assertions; ${controls} self-test negative controls. Allocation instrumentation only; no latency claim.`);
        }else{
            const result=validate(data),controls=checkControls(data);
            console.log(`PASS: ${result.profiles} owner-thread allocation profiles / ${result.measured_steps} raw observations; fixture states and counter ranges verified; ${controls} negative controls. No latency, malloc, RSS or leak-balance claim.`);
        }
    }catch(error){console.error(`FAIL: ${error.message}`);process.exitCode=1;}
}
