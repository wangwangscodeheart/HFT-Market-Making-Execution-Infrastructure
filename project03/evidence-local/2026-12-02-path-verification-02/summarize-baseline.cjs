const fs=require('node:fs'),path=require('node:path'),crypto=require('node:crypto'),assert=require('node:assert/strict');
const {validate}=require('../../scripts/check-core-path-benchmark.cjs');
assert.equal(process.argv.length,3,'usage: summarize-baseline.cjs CAPTURE_DIRECTORY');
const directory=path.resolve(process.argv[2]),read=name=>JSON.parse(fs.readFileSync(path.join(directory,name),'utf8'));
const hash=file=>crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex');
const status=read('capture-status.json');
assert.equal(status.schema,'p03.core-path-capture.v1');assert.equal(status.state,'completed');assert.equal(status.exit_code,0);
assert.equal(status.repeats,5);assert.equal(status.samples_per_profile,200);assert.equal(status.warmup,20);
const records=[];
for(let n=1;n<=5;n++){
    const label='repeat-'+String(n).padStart(2,'0');
    const processRecord=status.records.find(r=>r.label===label);assert.ok(processRecord);assert.equal(processRecord.exit_code,0);
    const file=path.join(directory,processRecord.stdout);assert.equal(hash(file),processRecord.stdout_sha256);
    const data=read(processRecord.stdout);validate(data);
    const validation=status.records.find(r=>r.label===label+'-validation');assert.ok(validation);assert.equal(validation.exit_code,0);
    assert.match(fs.readFileSync(path.join(directory,validation.stdout),'utf8'),/50 negative controls/);
    records.push({label,file:processRecord.stdout,sha256:hash(file),data,process:processRecord});
}
const extent=values=>({min:Math.min(...values),max:Math.max(...values)});
const rows=records[0].data.profiles.map((first,index)=>{
    const profiles=records.map(r=>r.data.profiles[index]);
    for(const profile of profiles)assert.deepEqual([profile.scenario,profile.background_state,profile.background_orders],
        [first.scenario,first.background_state,first.background_orders]);
    return {scenario:first.scenario,background_state:first.background_state,background_orders:first.background_orders,
        orders_before:first.orders_before,trades_before:first.trades_before,samples_per_run:200,
        p50_ns_range:extent(profiles.map(p=>p.p50_ns)),p95_ns_range:extent(profiles.map(p=>p.p95_ns)),
        p99_ns_range:extent(profiles.map(p=>p.p99_ns)),worst_observed_ns:Math.max(...profiles.map(p=>p.max_ns)),
        p999_supported:false,runs:profiles.map((p,i)=>({run:i+1,min_ns:p.min_ns,p50_ns:p.p50_ns,p95_ns:p.p95_ns,p99_ns:p.p99_ns,
            p999_rank_ns:p.p999_ns,max_ns:p.max_ns}))};
});
const machine=read('machine-before.json'),provenance=read('provenance.json');
const result={schema:'p03.core-path-five-run-summary.v1',generated_utc:new Date().toISOString(),
    source_manifest_sha256:status.source_manifest_sha256,binary_sha256:status.binary_sha256,git_head:provenance.head,
    build_run:status.build_run,processes:5,profiles_per_process:40,samples_per_profile_per_process:200,
    measured_step_samples:records.reduce((n,r)=>n+r.data.measured_steps,0),timer_pairs_per_process:500,
    unit:'nanoseconds',quantiles:'nearest rank per process; spans are min/max across five runs, not pooled percentiles',
    p999_supported:false,profile_observations_across_all_runs:1000,formal_SLO_or_optimization_claim:false,
    scope:'Complete CoreLoop::step invocation only; fresh local fixtures, closed loop; no throughput/allocation/profiling/queue/Journal/end-to-end evidence',
    machine,compiler_identity:provenance.compiler_identity,measurements:records.map(r=>({file:r.file,sha256:r.sha256,
        started_utc:r.process.started_utc,finished_utc:r.process.finished_utc,affinity_mask_observed:r.process.affinity_mask_observed,pinned_by_collector:false})),rows};
const output=path.join(directory,'summary.json');fs.writeFileSync(output,JSON.stringify(result,null,2)+'\n',{flag:'wx'});
console.log(JSON.stringify({processes:5,total_samples:result.measured_step_samples,selected:rows.filter(r=>
    (['ReferenceMark','SubmitOrder','UniqueTrade','DuplicateTrade','RiskReject'].includes(r.scenario))&&[0,63].includes(r.background_orders))
    .map(r=>({scenario:r.scenario,state:r.background_state,background:r.background_orders,p50_ns:r.p50_ns_range,p99_ns:r.p99_ns_range,worst_ns:r.worst_observed_ns})),machine},null,2));
