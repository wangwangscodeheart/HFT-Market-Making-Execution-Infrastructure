const fs=require('node:fs'),path=require('node:path'),assert=require('node:assert/strict');
const project=path.resolve(__dirname,'../..');
const capture=path.join(project,'evidence-local/2026-12-03-allocation-capture-01');
const {validate,validateSelftest}=require(path.join(project,'scripts/check-core-allocation-probe.cjs'));
const read=file=>JSON.parse(fs.readFileSync(file,'utf8'));
const status=read(path.join(capture,'capture-status.json'));
assert.equal(status.state,'completed');assert.equal(status.exit_code,0);assert.equal(status.repeats,5);
assert.ok(status.records.every(r=>r.exit_code===0));
const selftest=validateSelftest(read(path.join(capture,'meter-selftest.stdout')));
const runs=Array.from({length:5},(_,i)=>read(path.join(capture,`repeat-${String(i+1).padStart(2,'0')}.stdout`)));
runs.forEach(validate);
const fields=['allocation_calls','allocated_bytes','failed_calls','aligned_calls','zero_size_calls','deallocation_calls'];
const profiles=runs[0].profiles.map((p,index)=>{
    const observations=runs.flatMap(r=>r.profiles[index].samples);
    for(const r of runs)assert.deepEqual([r.profiles[index].scenario,r.profiles[index].background_state,r.profiles[index].background_orders],
        [p.scenario,p.background_state,p.background_orders]);
    const ranges=Object.fromEntries(fields.map(key=>[key,{min:Math.min(...observations.map(s=>s[key])),max:Math.max(...observations.map(s=>s[key]))}]));
    const variants=new Set(observations.map(s=>JSON.stringify(s)));
    return {scenario:p.scenario,background_state:p.background_state,background_orders:p.background_orders,
        observations:observations.length,stable_across_processes:variants.size===1,counter_variants:variants.size,ranges};
});
const summary={schema:'p03.allocation-summary.v1',source_manifest_sha256:status.source_manifest_sha256,
    binary_sha256:status.binary_sha256,repeats:5,profiles:20,measured_steps:runs.reduce((n,r)=>n+r.measured_steps,0),
    meter_selftest:selftest,all_profiles_stable_across_processes:profiles.every(p=>p.stable_across_processes),
    measurement:'Current-thread replaceable C++ allocation invocations and requested bytes per complete CoreLoop::step',
    not_measured:['latency','malloc calls','allocator overhead','live heap','peak heap','RSS','production throughput'],results:profiles};
fs.writeFileSync(path.join(capture,'summary.json'),JSON.stringify(summary,null,2)+'\n',{flag:'wx'});
console.log(JSON.stringify(summary,null,2));
