// Validates bounded queue, WorkSignal and LocalRuntimeRunner measurements.
// Does not write files; does not call LocalSimulator an exchange and does not
// add component times to claim an end-to-end latency.
const fs=require('node:fs'),assert=require('node:assert/strict');
const runtimeSpecs=[
    ['accept','start_step','direct'],['accept','submit_step','direct'],['accept','ready','direct'],
    ['accept','post_submit_inferred','inferred_post_submit_wait'],['accept','pump_step','direct'],
    ['accept','roundtrip','direct'],['fill','submit_step','direct'],['fill','ready','direct'],
    ['fill','post_submit_inferred','inferred_post_submit_wait'],['fill','pump_step','direct'],
    ['fill','roundtrip','direct'],['finish','step','direct']
];
function expectedSpecs(s){
    const queue=[
        {component:'queue',scenario:'1p1c',metric:'enqueue',kind:'direct',count:4*s,capacity:64,operations:4*s,p:1,c:1,high:[1,64]},
        {component:'queue',scenario:'1p1c',metric:'dequeue',kind:'direct',count:4*s,capacity:64,operations:4*s,p:1,c:1,high:[1,64]},
        {component:'queue',scenario:'1p1c',metric:'residence',kind:'direct',count:4*s,capacity:64,operations:4*s,p:1,c:1,high:[1,64]},
        {component:'queue',scenario:'2p1c',metric:'enqueue',kind:'direct',count:4*s,capacity:64,operations:4*s,p:2,c:1,high:[1,64]},
        {component:'queue',scenario:'2p1c',metric:'dequeue',kind:'direct',count:4*s,capacity:64,operations:4*s,p:2,c:1,high:[1,64]},
        {component:'queue',scenario:'2p1c',metric:'residence',kind:'direct',count:4*s,capacity:64,operations:4*s,p:2,c:1,high:[1,64]},
        {component:'queue',scenario:'full',metric:'reject',kind:'direct',count:s,capacity:8,operations:s,p:0,c:0,high:[8,8]},
        {component:'queue',scenario:'timeout',metric:'empty_pop',kind:'direct',count:s,capacity:1,operations:s,p:0,c:0,high:[1,1]},
        {component:'queue',scenario:'timeout',metric:'full_push',kind:'direct',count:s,capacity:1,operations:s,p:0,c:0,high:[1,1]},
        {component:'queue',scenario:'close',metric:'call',kind:'direct',count:s,capacity:8,operations:s,p:0,c:0,high:[8,8]},
        {component:'queue',scenario:'close',metric:'drain',kind:'direct',count:s,capacity:8,operations:s,p:0,c:0,high:[8,8]},
        {component:'queue',scenario:'wait',metric:'pop',kind:'direct',count:s,capacity:1,operations:s,p:1,c:1,high:[1,1]},
        {component:'queue',scenario:'wait',metric:'wake_to_pop',kind:'direct',count:s,capacity:1,operations:s,p:1,c:1,high:[1,1]},
        {component:'waitsignal',scenario:'notify',metric:'wake',kind:'direct',count:s,capacity:0,operations:s,p:1,c:1,high:[0,0]},
        {component:'waitsignal',scenario:'close',metric:'no_notification_wake',kind:'direct',count:s,capacity:0,operations:s,p:1,c:1,high:[0,0]},
        {component:'waitsignal',scenario:'notify',metric:'immediate_wait',kind:'direct',count:s,capacity:0,operations:s,p:0,c:0,high:[0,0]},
        {component:'waitsignal',scenario:'close',metric:'call',kind:'direct',count:s,capacity:0,operations:s,p:0,c:0,high:[0,0]}
    ];
    for(const [scenario,metric,kind] of runtimeSpecs)
        queue.push({component:'runtime',scenario,metric,kind,count:s,capacity:0,operations:s,p:1,c:1,high:[0,0]});
    return queue;
}
function key(profile){return `${profile.component}:${profile.scenario}:${profile.metric}`;}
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
function validate(data){
    assert.ok(data&&typeof data==='object','Probe data must be an object');
    assert.equal(data.schema,'p03.queue-signal-runtime-probe.v1');
    assert.equal(data.origin,'LocalFixture');
    assert.equal(data.execution_origin,'LocalSimulator');
    assert.equal(data.clock,'steady_clock');
    assert.equal(data.unit,'nanoseconds');
    assert.equal(data.nearest_rank_percentiles,true);
    assert.equal(data.p999_supported,false);
    assert.equal(data.values_additive,false);
    assert.equal(data.local_sim_is_not_exchange,true);
    assert.equal(data.setup_included,false);
    assert.equal(data.external_checks_included,false);
    assert.equal(data.timer_overhead_subtracted,false);
    integer(data.clock_period_num,1,Number.MAX_SAFE_INTEGER,'clock numerator');
    integer(data.clock_period_den,1,Number.MAX_SAFE_INTEGER,'clock denominator');
    integer(data.samples_per_profile,1,5000,'sample count');
    assert.equal(data.profile_count,29);
    assert.equal(data.total_samples,47*data.samples_per_profile);
    assert.ok(Array.isArray(data.profiles));assert.equal(data.profiles.length,29);
    const keys=data.profiles.map(key);assert.equal(new Set(keys).size,29,'Duplicate profile');
    const expected=expectedSpecs(data.samples_per_profile);
    assert.deepEqual([...keys].sort(),expected.map(key).sort(),'Component/scenario/metric matrix differs');
    for(const spec of expected){
        const profile=data.profiles.find(p=>key(p)===key(spec));
        assert.ok(profile,`${key(spec)}: missing profile`);
        assert.equal(profile.measurement_kind,spec.kind,`${key(spec)}: measurement kind`);
        assert.equal(profile.capacity,spec.capacity,`${key(spec)}: capacity`);
        assert.equal(profile.operations,spec.operations,`${key(spec)}: operations`);
        assert.equal(profile.producer_threads,spec.p,`${key(spec)}: producer threads`);
        assert.equal(profile.consumer_threads,spec.c,`${key(spec)}: consumer threads`);
        integer(profile.high_water,spec.high[0],spec.high[1],`${key(spec)}: high water`);
        assert.equal(profile.final_size,0,`${key(spec)}: final size`);
        assert.equal(profile.closed,true,`${key(spec)}: closed`);
        assert.equal(profile.fifo_ok,true,`${key(spec)}: fifo`);
        assert.equal(profile.checks_passed,true,`${key(spec)}: check flag`);
        assert.ok(typeof profile.thread_roles==='string'&&profile.thread_roles.length>0,`${key(spec)}: thread roles`);
        assert.ok(typeof profile.completion==='string'&&profile.completion.length>0,`${key(spec)}: completion`);
        if(spec.kind==='inferred_post_submit_wait')
            assert.ok(typeof profile.derivation==='string'&&profile.derivation.length>0,`${key(spec)}: derivation`);
        distribution(profile,spec.count,key(spec));
    }
    assert.equal(data.waitsignal_timeout.status,'not_applicable');
    assert.ok(data.waitsignal_timeout.reason.includes('no timed wait'));
    assert.ok(Array.isArray(data.direct_measurements)&&data.direct_measurements.length>0);
    assert.ok(data.direct_measurements.some(x=>x.includes('queue enqueue/dequeue/residence')));
    assert.ok(data.direct_measurements.some(x=>x.includes('runtime owner-observed ready/roundtrip')));
    assert.ok(Array.isArray(data.inferred_measurements)&&data.inferred_measurements.some(x=>x.includes('runtime post-submit')));
    assert.ok(Array.isArray(data.not_directly_measured)&&data.not_directly_measured.includes('worker execution duration'));
    assert.ok(data.not_directly_measured.includes('exchange/CTP latency'));
    assert.ok(data.runtime_boundary.includes('LocalSimulator')&&data.runtime_boundary.includes('not a real exchange'));
    return {profiles:29,queue_profiles:17,signal_profiles:4,runtime_profiles:12,total_samples:data.total_samples,
        samples_per_profile:data.samples_per_profile,p999_supported:false,
        boundary:'bounded queue/WorkSignal measurements and owner-observed LocalSimulator runtime roundtrip; component values are not additive'};
}
function checkControls(data){
    let controls=0;
    function reject(label,change){
        const copy=JSON.parse(JSON.stringify(data));change(copy);
        assert.throws(()=>validate(copy),undefined,`Missed negative control: ${label}`);++controls;
    }
    const first=d=>d.profiles[0];
    const find=(d,component,scenario,metric)=>d.profiles.find(p=>p.component===component&&p.scenario===scenario&&p.metric===metric);
    reject('wrong schema',d=>d.schema='unsupported');
    reject('mislabelled origin',d=>d.origin='CTP');
    reject('mislabelled execution origin',d=>d.execution_origin='RealExchange');
    reject('wrong clock',d=>d.clock='wall-clock');
    reject('wrong unit',d=>d.unit='microseconds');
    reject('missing clock denominator',d=>delete d.clock_period_den);
    reject('false near-rank claim',d=>d.nearest_rank_percentiles=false);
    reject('tail support claim',d=>d.p999_supported=true);
    reject('additive claim',d=>d.values_additive=true);
    reject('exchange claim',d=>d.local_sim_is_not_exchange=false);
    reject('included setup',d=>d.setup_included=true);
    reject('included external checks',d=>d.external_checks_included=true);
    reject('timer subtraction claim',d=>d.timer_overhead_subtracted=true);
    reject('zero samples',d=>d.samples_per_profile=0);
    reject('too many samples',d=>d.samples_per_profile=5001);
    reject('wrong profile count',d=>d.profile_count--);
    reject('wrong total samples',d=>d.total_samples--);
    reject('missing profile',d=>d.profiles.pop());
    reject('duplicate profile',d=>d.profiles[1]=JSON.parse(JSON.stringify(d.profiles[0])));
    reject('wrong component',d=>first(d).component='unknown');
    reject('wrong scenario',d=>first(d).scenario='unknown');
    reject('wrong metric',d=>first(d).metric='unknown');
    reject('wrong measurement kind',d=>first(d).measurement_kind='inferred_post_submit_wait');
    reject('missing thread roles',d=>first(d).thread_roles='');
    reject('missing completion',d=>first(d).completion='');
    reject('missing inferred derivation',d=>find(d,'runtime','accept','post_submit_inferred').derivation='');
    reject('wrong capacity',d=>first(d).capacity=63);
    reject('wrong operations',d=>first(d).operations--);
    reject('wrong producer count',d=>first(d).producer_threads=2);
    reject('wrong consumer count',d=>first(d).consumer_threads=2);
    reject('wrong high water',d=>find(d,'queue','full','reject').high_water=7);
    reject('wrong final size',d=>first(d).final_size=1);
    reject('queue not closed',d=>first(d).closed=false);
    reject('fifo failure',d=>first(d).fifo_ok=false);
    reject('failed self-check',d=>first(d).checks_passed=false);
    reject('missing sample',d=>first(d).samples_ns.pop());
    reject('negative sample',d=>first(d).samples_ns[0]=-1);
    reject('noninteger sample',d=>first(d).samples_ns[0]=0.5);
    reject('nonfinite sample',d=>first(d).samples_ns[0]=Infinity);
    for(const field of ['min_ns','p50_ns','p95_ns','p99_ns','p999_ns','max_ns'])
        reject(`changed ${field}`,d=>first(d)[field]++);
    reject('profile tail support claim',d=>first(d).p999_supported=true);
    reject('timeout measured claim',d=>d.waitsignal_timeout.status='measured');
    reject('timeout reason erased',d=>d.waitsignal_timeout.reason='none');
    reject('direct list erased',d=>d.direct_measurements=[]);
    reject('inferred list erased',d=>d.inferred_measurements=[]);
    reject('worker boundary erased',d=>d.not_directly_measured=[]);
    reject('exchange boundary erased',d=>d.runtime_boundary='');
    reject('inferred runtime relabelled direct',d=>find(d,'runtime','fill','post_submit_inferred').measurement_kind='direct');
    return controls;
}
module.exports={validate,checkControls};
if(require.main===module){
    if(process.argv.length!==3){console.error('usage: node check-queue-signal-runtime-probe.cjs RAW_JSON_FILE');process.exitCode=2;}
    else try{
        const file=process.argv[2];assert.ok(fs.statSync(file).size<=64*1024*1024,'Probe JSON exceeds 64 MiB');
        const data=JSON.parse(fs.readFileSync(file,'utf8'));
        const result=validate(data),controls=checkControls(data);
        console.log(`PASS: ${result.profiles} profiles (${result.queue_profiles} queue, ${result.signal_profiles} WorkSignal, ${result.runtime_profiles} runtime) / ${result.total_samples} raw samples; ${controls} negative controls. LocalSimulator is not an exchange; P99.9 is NOT claimed.`);
    }catch(error){console.error(`FAIL: ${error.message}`);process.exitCode=1;}
}
