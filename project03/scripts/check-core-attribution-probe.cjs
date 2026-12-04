// Validates component-proxy and state-copy measurements. Does not write files
// or claim that component times add up to a CoreLoop::step latency.
const fs=require('node:fs'),assert=require('node:assert/strict');
const sizes=[0,8,32,63];
const stateComponents=new Map([
    ['state_copy',{allocation:true,destruction:false}],
    ['state_copy_and_destroy',{allocation:true,destruction:true}],
    ['invariant',{allocation:true,destruction:false}],
    ['canonical_state',{allocation:true,destruction:false}],
    ['risk_calculate',{allocation:false,destruction:false}],
    ['risk_resources',{allocation:true,destruction:false}],
    ['risk_check',{allocation:false,destruction:false}],
    ['funds_view',{allocation:false,destruction:false}],
    ['funds_replace_resources',{allocation:true,destruction:false}],
    ['ledger_classify',{allocation:false,destruction:false}],
    ['ledger_insert',{allocation:true,destruction:false}],
    ['position_book',{allocation:false,destruction:false}],
    ['position_replace_freezes',{allocation:false,destruction:false}]
]);
const omsComponents=new Set(['order_parts','order_observe_cumulative','order_observe_terminal']);
const wholeStepSizes=[0,63];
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
function expectedState(filled,n){
    return {orders:n,trades:filled?n:0,booked_lots:filled?n:0,held_lots:filled?0:n,
        funds_required:102*n,core_mode:'Ready',unknown:false,checks_passed:true};
}
function expectedProfiles(){
    const result=[];
    for(const [component,meta] of stateComponents)for(const filled of [false,true])for(const n of sizes)
        result.push({component,filled,n,kind:'component_proxy',...meta});
    for(const component of omsComponents)
        result.push({component,filled:false,n:0,kind:'component_proxy',allocation:component==='order_observe_cumulative',destruction:false});
    for(const filled of [false,true])for(const n of wholeStepSizes)
        result.push({component:'whole_step_control',filled,n,kind:'whole_step_calibration',allocation:true,destruction:true});
    return result;
}
function key(profile){return `${profile.component}:${profile.background_state}:${profile.background_orders}`;}
function validate(data){
    assert.ok(data&&typeof data==='object','Attribution data must be an object');
    assert.equal(data.schema,'p03.core-attribution-probe.v1');
    assert.equal(data.origin,'LocalFixture');
    assert.equal(data.clock,'steady_clock');
    assert.equal(data.unit,'nanoseconds');
    assert.equal(data.measurement_model,'component_proxy_plus_state_copy');
    assert.equal(data.component_proxy,true);
    assert.equal(data.whole_step_control_included,true);
    assert.equal(data.whole_step_control_is_calibration_only,true);
    assert.equal(data.values_additive,false);
    assert.equal(data.setup_included,false);
    assert.equal(data.external_checks_included,false);
    assert.equal(data.timer_overhead_subtracted,false);
    assert.equal(data.nearest_rank_percentiles,true);
    assert.equal(data.p999_supported,false);
    assert.equal(data.passed,true);
    integer(data.clock_period_num,1,Number.MAX_SAFE_INTEGER,'clock numerator');
    integer(data.clock_period_den,1,Number.MAX_SAFE_INTEGER,'clock denominator');
    integer(data.warmup_per_profile,1,1000,'warmup count');
    integer(data.samples_per_profile,1,10000,'sample count');
    assert.deepEqual(data.background_sizes,sizes);
    assert.equal(data.profile_count,111);
    assert.equal(data.measured_samples,111*data.samples_per_profile);
    assert.ok(Array.isArray(data.profiles));
    assert.equal(data.profiles.length,111);
    const keys=data.profiles.map(key);
    assert.equal(new Set(keys).size,111,'Duplicate attribution profile');
    const expected=expectedProfiles();
    assert.deepEqual([...keys].sort(),expected.map(p=>`${p.component}:${p.filled?'filled':'unfilled'}:${p.n}`).sort(),
        'Component/state/size matrix differs');
    for(const profile of data.profiles){
        const filled=profile.background_state==='filled';
        const n=profile.background_orders;
        assert.ok(filled || profile.background_state==='unfilled',`${key(profile)}: invalid state label`);
        integer(n,0,63,`${key(profile)}: background order count`);
        const declaration=expected.find(p=>p.component===profile.component&&p.filled===filled&&p.n===n);
        assert.ok(declaration,`${key(profile)}: undeclared profile`);
        assert.equal(profile.measurement_kind,declaration.kind,`${key(profile)}: measurement kind`);
        assert.equal(profile.includes_allocation,declaration.allocation,`${key(profile)}: allocation inclusion`);
        assert.equal(profile.destruction_included,declaration.destruction,`${key(profile)}: destruction boundary`);
        assert.deepEqual({orders:profile.orders,trades:profile.trades,booked_lots:profile.booked_lots,
            held_lots:profile.held_lots,funds_required:profile.funds_required,core_mode:profile.core_mode,
            unknown:profile.unknown,checks_passed:profile.checks_passed},expectedState(filled,n),
            `${key(profile)}: fixture state`);
        distribution(profile,data.samples_per_profile,key(profile));
    }
    distribution(data.timer_overhead,500,'timer-overhead');
    return {profiles:111,measured_samples:data.measured_samples,samples_per_profile:data.samples_per_profile,
        state_components:stateComponents.size,oms_components:omsComponents.size,
        whole_step_profiles:4,p999_supported:false,
        boundary:'component proxies and state-copy measurements; whole-step profiles are calibration controls only; values are not additive'};
}
function checkControls(data){
    let controls=0;
    function reject(label,change){
        const copy=JSON.parse(JSON.stringify(data));change(copy);
        assert.throws(()=>validate(copy),undefined,`Missed negative control: ${label}`);++controls;
    }
    const first=d=>d.profiles[0];
    const unfilled63=d=>d.profiles.find(p=>p.component==='state_copy'&&
        p.background_state==='unfilled'&&p.background_orders===63);
    reject('wrong schema',d=>d.schema='unsupported');
    reject('mislabelled external origin',d=>d.origin='CTP');
    reject('failed result',d=>d.passed=false);
    reject('wrong clock',d=>d.clock='wall-clock');
    reject('wrong unit',d=>d.unit='microseconds');
    reject('missing clock denominator',d=>delete d.clock_period_den);
    reject('false component-proxy claim',d=>d.component_proxy=false);
    reject('false whole-step inclusion',d=>d.whole_step_control_included=false);
    reject('whole-step control mislabelled as decomposition',d=>d.whole_step_control_is_calibration_only=false);
    reject('additive cost claim',d=>d.values_additive=true);
    reject('included setup',d=>d.setup_included=true);
    reject('included external checks',d=>d.external_checks_included=true);
    reject('timer subtraction claim',d=>d.timer_overhead_subtracted=true);
    reject('tail support claim',d=>d.p999_supported=true);
    reject('wrong warmup',d=>d.warmup_per_profile=0);
    reject('wrong sample limit',d=>d.samples_per_profile=10001);
    reject('wrong background sizes',d=>d.background_sizes=[0,8,32,64]);
    reject('wrong profile count',d=>d.profile_count--);
    reject('wrong measured total',d=>d.measured_samples--);
    reject('missing profile',d=>d.profiles.pop());
    reject('duplicate profile',d=>d.profiles[1]=JSON.parse(JSON.stringify(d.profiles[0])));
    reject('wrong component label',d=>first(d).component='unmeasured_component');
    reject('wrong state label',d=>first(d).background_state='working');
    reject('wrong measurement kind',d=>first(d).measurement_kind='whole_step_calibration');
    reject('wrong allocation flag',d=>first(d).includes_allocation=false);
    reject('wrong destruction flag',d=>first(d).destruction_included=true);
    reject('missing sample',d=>first(d).samples_ns.pop());
    reject('negative sample',d=>first(d).samples_ns[0]=-1);
    reject('noninteger sample',d=>first(d).samples_ns[0]=0.5);
    reject('nonfinite sample',d=>first(d).samples_ns[0]=Infinity);
    for(const field of ['min_ns','p50_ns','p95_ns','p99_ns','p999_ns','max_ns'])
        reject(`changed ${field}`,d=>first(d)[field]++);
    reject('profile tail support claim',d=>first(d).p999_supported=true);
    reject('false profile check',d=>first(d).checks_passed=false);
    reject('wrong order count',d=>first(d).orders++);
    reject('wrong trade count',d=>first(d).trades=1);
    reject('wrong booked lots',d=>first(d).booked_lots=1);
    reject('wrong held lots',d=>unfilled63(d).held_lots=0);
    reject('wrong funds',d=>first(d).funds_required++);
    reject('wrong mode',d=>first(d).core_mode='Killed');
    reject('false unknown flag',d=>first(d).unknown=true);
    reject('missing timer sample',d=>d.timer_overhead.samples_ns.pop());
    reject('wrong timer rank',d=>d.timer_overhead.p99_ns++);
    reject('timer tail support claim',d=>d.timer_overhead.p999_supported=true);
    reject('whole-step control relabelled as proxy',d=>d.profiles.at(-1).measurement_kind='component_proxy');
    reject('OMS profile given a background',d=>d.profiles.find(p=>p.component==='order_parts').background_orders=8);
    return controls;
}
module.exports={validate,checkControls};
if(require.main===module){
    if(process.argv.length!==3){console.error('usage: node check-core-attribution-probe.cjs RAW_JSON_FILE');process.exitCode=2;}
    else try{
        const file=process.argv[2];assert.ok(fs.statSync(file).size<=64*1024*1024,'Attribution JSON exceeds 64 MiB');
        const data=JSON.parse(fs.readFileSync(file,'utf8'));
        const result=validate(data),controls=checkControls(data);
        console.log(`PASS: ${result.profiles} attribution profiles / ${result.measured_samples} raw samples; ${result.state_components} state components, ${result.oms_components} OMS proxies, ${result.whole_step_profiles} calibration controls; ${controls} negative controls. Values remain non-additive; P99.9 is NOT claimed.`);
    }catch(error){console.error(`FAIL: ${error.message}`);process.exitCode=1;}
}
