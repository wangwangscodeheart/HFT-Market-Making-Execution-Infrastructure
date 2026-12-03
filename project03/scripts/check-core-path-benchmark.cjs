// Validates raw whole-step measurements. Does not write files or certify an SLO.
const fs=require('node:fs'),assert=require('node:assert/strict');
const scenarios=['ReferenceMark','SubmitOrder','WorkingReport','UniqueTrade','DuplicateTrade',
    'RequestCancel','ExactCancelTerminal','RiskReject','InvalidEvidence'];
const sizes=[0,8,32,63];
const dedicated=new Set(['WorkingReport','UniqueTrade','DuplicateTrade','RequestCancel','ExactCancelTerminal','InvalidEvidence']);
const profileKeys=scenarios.flatMap(s=>sizes.map(n=>`${s}:unfilled:${n}`))
    .concat(sizes.map(n=>`ReferenceMark:filled:${n}`));
function integer(value,low,high,label){
    assert.ok(Number.isSafeInteger(value)&&value>=low&&value<=high,`Invalid ${label}`);
}
function distribution(data,count,label){
    assert.ok(data&&Array.isArray(data.samples_ns),`${label}: missing samples`);
    assert.equal(data.samples_ns.length,count,`${label}: sample count`);
    for(const value of data.samples_ns)integer(value,0,Number.MAX_SAFE_INTEGER,`${label} sample`);
    const sorted=[...data.samples_ns].sort((a,b)=>a-b);
    const rank=p=>sorted[Math.ceil(count*p/1000)-1];
    assert.deepEqual([data.min_ns,data.p50_ns,data.p95_ns,data.p99_ns,data.p999_ns,data.max_ns],
        [sorted[0],rank(500),rank(950),rank(990),rank(999),sorted.at(-1)],`${label}: nearest-rank statistics`);
    assert.equal(data.p999_supported,false,`${label}: insufficient tail sample count cannot support P99.9`);
}
function expectedProfile(scenario,state,n){
    const filled=state==='filled',target=dedicated.has(scenario);
    const duplicate=scenario==='DuplicateTrade',unique=scenario==='UniqueTrade';
    const submit=scenario==='SubmitOrder',terminal=scenario==='ExactCancelTerminal';
    const invalid=scenario==='InvalidEvidence',risk=scenario==='RiskReject';
    const ordersBefore=n+(target?1:0),ordersAfter=ordersBefore+(submit?1:0);
    const bookedBefore=filled?n:duplicate?1:0;
    const tradesBefore=filled?n:duplicate?1:0;
    const heldBefore=filled?0:n+(target&&!duplicate?1:0);
    const partsBefore=target?(duplicate?[1,0,0,0,0]:[0,0,1,0,0]):[];
    const partsAfter=unique||duplicate?[1,0,0,0,0]:terminal?[0,0,0,1,0]:
        target||submit?[0,0,1,0,0]:[];
    return {target_quantity:scenario==='ReferenceMark'?0:risk?2:1,
        risk_max_order:risk?1:10,rejection_kind:risk?'configured_max_order':'none',
        error_name:duplicate?'Duplicate':risk?'QuantityRule':invalid?'InvalidInput':'None',
        applied:!duplicate&&!risk,admission:invalid?'RejectedEvidenceFact':'BusinessInput',
        orders_before:ordersBefore,orders_after:ordersAfter,
        trades_before:tradesBefore,trades_after:tradesBefore+(unique?1:0),
        booked_lots_before:bookedBefore,booked_lots_after:bookedBefore+(unique?1:0),
        held_lots_before:heldBefore,held_lots_after:heldBefore+(submit?1:0)-(unique||terminal?1:0),
        funds_before:102*ordersBefore,funds_after:102*(ordersAfter-(terminal?1:0)),
        quarantine_before:0,quarantine_after:invalid?1:0,
        positions_after:[bookedBefore+(unique?1:0),0,0,0],frozen_positions:[0,0,0,0],
        target_parts_before:partsBefore,target_parts_after:partsAfter,
        core_mode_after:invalid?'ConflictHalted':'Ready',unknown_after:invalid,
        checks_passed:true,canonical_consistent:true};
}
function validate(data){
    assert.ok(data&&typeof data==='object','Benchmark data must be an object');
    assert.equal(data.schema,'p03.core-path-benchmark.v1');assert.equal(data.origin,'LocalFixture');
    assert.equal(data.passed,true);assert.equal(data.clock,'steady_clock');assert.equal(data.unit,'nanoseconds');
    integer(data.clock_period_num,1,Number.MAX_SAFE_INTEGER,'clock numerator');
    integer(data.clock_period_den,1,Number.MAX_SAFE_INTEGER,'clock denominator');
    assert.equal(data.load_model,'closed_loop_fresh_fixture');
    for(const key of ['whole_step','internal_copy_validation_allocation_included',
        'destruction_before_return_included','single_thread','nearest_rank_percentiles'])
        assert.equal(data[key],true,`Required measurement boundary: ${key}`);
    for(const key of ['setup_included','external_checks_included','gateway_included','journal_included',
        'timer_overhead_subtracted','p999_supported'])
        assert.equal(data[key],false,`Excluded measurement boundary: ${key}`);
    integer(data.warmup_per_profile,1,1000,'warmup count');
    integer(data.samples_per_profile,1,10000,'sample count');
    assert.equal(data.profile_count,40);assert.equal(data.measured_steps,40*data.samples_per_profile);
    assert.ok(Array.isArray(data.profiles));assert.equal(data.profiles.length,40);
    const keys=data.profiles.map(p=>`${p.scenario}:${p.background_state}:${p.background_orders}`);
    assert.equal(new Set(keys).size,40,'Duplicate benchmark profile');
    assert.deepEqual([...keys].sort(),[...profileKeys].sort(),'Scenario/state/size matrix differs');
    for(const p of data.profiles){
        integer(p.background_orders,0,63,'background order count');
        const label=`${p.scenario}:${p.background_state}:${p.background_orders}`;
        const expected=expectedProfile(p.scenario,p.background_state,p.background_orders);
        for(const [key,value] of Object.entries(expected))assert.deepEqual(p[key],value,`${label}: ${key}`);
        distribution(p,data.samples_per_profile,label);
    }
    distribution(data.timer_overhead,500,'timer-overhead');
    return {profiles:40,measured_steps:data.measured_steps,samples_per_profile:data.samples_per_profile,
        p999_supported:false,boundary:'whole CoreLoop::step only; closed-loop fresh local fixture; not end-to-end, throughput or allocation evidence'};
}
function checkControls(data){
    let controls=0;
    function reject(label,change){
        const copy=JSON.parse(JSON.stringify(data));change(copy);
        assert.throws(()=>validate(copy),undefined,`Missed negative control: ${label}`);++controls;
    }
    const select=(d,scenario)=>d.profiles.find(p=>p.scenario===scenario&&p.background_state==='unfilled'&&p.background_orders===0);
    reject('wrong schema',d=>d.schema='unsupported');
    reject('mislabelled external origin',d=>d.origin='CTP');
    reject('failed result',d=>d.passed=false);
    reject('unsupported clock',d=>d.clock='wall-clock');
    reject('missing clock resolution',d=>delete d.clock_period_den);
    reject('zero warmup',d=>d.warmup_per_profile=0);
    reject('out-of-range sample count',d=>d.samples_per_profile=10001);
    reject('wrong measured total',d=>d.measured_steps++);
    reject('wrong profile total',d=>d.profile_count--);
    reject('missing profile',d=>d.profiles.pop());
    reject('duplicate profile',d=>d.profiles[1]=JSON.parse(JSON.stringify(d.profiles[0])));
    reject('wrong scenario label',d=>d.profiles[0].scenario='UnmeasuredScenario');
    reject('missing sample',d=>d.profiles[0].samples_ns.pop());
    reject('negative duration',d=>d.profiles[0].samples_ns[0]=-1);
    reject('noninteger duration',d=>d.profiles[0].samples_ns[0]=0.5);
    reject('nonfinite duration',d=>d.profiles[0].samples_ns[0]=Infinity);
    for(const field of ['min_ns','p50_ns','p95_ns','p99_ns','p999_ns','max_ns'])
        reject(`changed ${field}`,d=>d.profiles[0][field]++);
    reject('included setup',d=>d.setup_included=true);
    reject('excluded internal work',d=>d.internal_copy_validation_allocation_included=false);
    reject('partial step',d=>d.whole_step=false);
    reject('excluded old-state destruction',d=>d.destruction_before_return_included=false);
    reject('included external checks',d=>d.external_checks_included=true);
    reject('claims gateway measurement',d=>d.gateway_included=true);
    reject('claims durable journal measurement',d=>d.journal_included=true);
    reject('open-loop claim',d=>d.load_model='open_loop');
    reject('timer subtraction claim',d=>d.timer_overhead_subtracted=true);
    reject('tail support claim',d=>d.p999_supported=true);
    reject('profile tail support claim',d=>d.profiles[0].p999_supported=true);
    reject('missing timer sample',d=>d.timer_overhead.samples_ns.pop());
    reject('wrong timer rank',d=>d.timer_overhead.p99_ns++);
    reject('timer tail support claim',d=>d.timer_overhead.p999_supported=true);
    reject('wrong state count',d=>d.profiles[0].orders_after++);
    reject('wrong position',d=>d.profiles[0].positions_after[0]++);
    reject('funds not conserved',d=>d.profiles[0].funds_after++);
    reject('false self-check',d=>d.profiles[0].checks_passed=false);
    reject('canonical divergence',d=>d.profiles[0].canonical_consistent=false);
    reject('wrong duplicate disposition',d=>select(d,'DuplicateTrade').applied=true);
    reject('wrong unique trade count',d=>select(d,'UniqueTrade').trades_after=0);
    reject('cancel releases too much',d=>select(d,'RequestCancel').held_lots_after=0);
    reject('terminal failed to release',d=>select(d,'ExactCancelTerminal').target_parts_after=[0,0,1,0,0]);
    reject('risk rejection mislabeled',d=>select(d,'RiskReject').rejection_kind='contract_quantity_rule');
    reject('risk limit not active',d=>select(d,'RiskReject').risk_max_order=10);
    reject('bad evidence not quarantined',d=>select(d,'InvalidEvidence').quarantine_after=0);
    reject('bad evidence treated as ordinary input',d=>select(d,'InvalidEvidence').admission='BusinessInput');
    reject('false ready after invalid evidence',d=>select(d,'InvalidEvidence').core_mode_after='Ready');
    return controls;
}
module.exports={validate,checkControls};
if(require.main===module){
    if(process.argv.length!==3){console.error('usage: node check-core-path-benchmark.cjs RAW_JSON_FILE');process.exitCode=2;}
    else try{
        const file=process.argv[2];assert.ok(fs.statSync(file).size<=64*1024*1024,'Benchmark JSON exceeds 64 MiB');
        const data=JSON.parse(fs.readFileSync(file,'utf8'));
        const result=validate(data),controls=checkControls(data);
        console.log(`PASS: ${result.profiles} whole-step profiles / ${result.measured_steps} raw samples; all nearest-rank statistics and fixture states verified; ${controls} negative controls. P99.9 support is NOT claimed.`);
    }catch(error){console.error(`FAIL: ${error.message}`);process.exitCode=1;}
}
