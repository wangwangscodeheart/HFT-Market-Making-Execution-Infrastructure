// Read-only evidence verification. This is traceability, not semantic or user acceptance.
const fs=require('node:fs'),path=require('node:path'),assert=require('node:assert/strict');
const {verifyRun,hash}=require('./verify-run.cjs');
const definitionPath='scripts/m1a-contracts.json';
const requiredContracts=['A01','A04','A05','A06','A07','A08',
    ...Array.from({length:9},(_,i)=>`O0${i+1}`),...Array.from({length:6},(_,i)=>`P0${i+1}`),
    'J_TYPES','K_TYPES','Q_TYPES'];
const namePattern=/^[A-Za-z0-9_]+$/;
function unique(values,label){
    assert.ok(Array.isArray(values)&&values.length>0,`${label}: empty list`);
    assert.equal(new Set(values).size,values.length,`${label}: duplicate`);
}
function sameNames(actual,expected,label){
    unique(actual,label);unique(expected,label);
    assert.deepEqual([...actual].sort(),[...expected].sort(),`${label}: names differ`);
}
function count(text,label){
    assert.match(text,/^\d+$/,`${label}: invalid count`);
    const value=Number(text);assert.ok(Number.isSafeInteger(value),`${label}: count overflow`);return value;
}
function parseAggregate(text,label){
    assert.ok(!/^FAIL /m.test(text),`${label}: failure output`);
    const passed=[...text.matchAll(/^PASS (\w+) checks=(\d+)\r?$/gm)]
        .map(m=>({name:m[1],checks:count(m[2],label)}));
    unique(passed.map(t=>t.name),label);
    assert.ok(passed.every(t=>t.checks>0),`${label}: zero checks`);
    const summaries=[...text.matchAll(/^RESULT cases=(\d+) failed=(\d+) assertions=(\d+)\r?$/gm)];
    assert.equal(summaries.length,1,`${label}: missing/duplicate RESULT`);
    const summary=summaries[0],cases=count(summary[1],label),failed=count(summary[2],label),checks=count(summary[3],label);
    assert.equal(failed,0,`${label}: nonzero failures`);
    assert.equal(cases,passed.length,`${label}: case count differs`);
    assert.equal(checks,passed.reduce((n,t)=>n+t.checks,0),`${label}: assertion sum differs`);
    return {passed,cases,checks};
}
function attributes(text){
    const result={};let end=0;
    for(const m of text.matchAll(/([A-Za-z_][A-Za-z0-9_.:-]*)="([^"]*)"/g)){
        assert.ok(!text.slice(end,m.index).trim(),'Malformed CTest attributes');
        assert.ok(!Object.hasOwn(result,m[1]),'Duplicate CTest attribute');result[m[1]]=m[2];end=m.index+m[0].length;
    }
    assert.ok(!text.slice(end).trim(),'Malformed CTest attribute tail');return result;
}
function decodeOutput(text){
    return text.replace(/&lt;/g,'<').replace(/&gt;/g,'>').replace(/&quot;/g,'"')
        .replace(/&apos;/g,"'").replace(/&amp;/g,'&');
}
// Deliberately accepts the repository's single-suite CTest format, not arbitrary XML.
function parseCtest(xml){
    assert.ok(!/<!DOCTYPE|<!ENTITY|<(?:failure|error|skipped)\b/.test(xml),'Failed/skipped/unsupported CTest XML');
    const suites=[...xml.matchAll(/<testsuite\b([^>]*)>([\s\S]*?)<\/testsuite>/g)];
    assert.equal(suites.length,1,'Expected one CTest suite');
    const document=xml.replace(/^\uFEFF?\s*<\?xml\b[^?]*\?>/,'').trim();
    assert.equal(document,suites[0][0],'Unexpected content outside the single CTest suite');
    const suite=attributes(suites[0][1]);
    for(const field of ['failures','disabled','skipped'])assert.equal(count(suite[field],`CTest ${field}`),0,`CTest ${field}`);
    if(suite.errors!==undefined)assert.equal(count(suite.errors,'CTest errors'),0,'CTest errors');
    const cases=[...suites[0][2].matchAll(/<testcase\b([^>]*)>([\s\S]*?)<\/testcase>/g)].map(m=>{
        const a=attributes(m[1]);assert.match(a.name,namePattern,'Invalid CTest name');
        assert.equal(a.status,'run','CTest case was not run');
        const outputs=[...m[2].matchAll(/<system-out>([\s\S]*?)<\/system-out>/g)];
        assert.equal(outputs.length,1,'Missing/duplicate per-case CTest output');
        const result=parseAggregate(decodeOutput(outputs[0][1]),`CTest ${a.name}`);
        assert.equal(result.cases,1,'CTest selected case ran a different count');
        assert.equal(result.passed[0].name,a.name,'CTest case output belongs to a different test');
        return {name:a.name,checks:result.checks};
    });
    unique(cases.map(t=>t.name),'CTest');assert.equal(count(suite.tests,'CTest tests'),cases.length,'CTest suite count differs');
    return cases;
}
function validateDefinition(definition,sourcePaths,declarations){
    assert.equal(definition.schema,'p03.m1a-contract-map.v1');
    assert.equal(definition.scope,'local_m1a_business_and_value_contracts');
    assert.equal(definition.formal_acceptance,'not_claimed');assert.equal(definition.external_validation,'not_claimed');
    assert.ok(Array.isArray(definition.contracts));
    sameNames(definition.contracts.map(c=>c.id),requiredContracts,'Required contract IDs');
    const available=new Set(sourcePaths),tests=new Set(declarations.map(t=>t.name));
    for(const c of definition.contracts){
        assert.equal(c.level,c.id.endsWith('_TYPES')?'value_shape_only':'local_business','Contract level changed');
        for(const field of ['claim','limits'])assert.ok(typeof c[field]==='string'&&c[field].trim().length>10,`Missing ${c.id} ${field}`);
        unique(c.sources,`${c.id} sources`);unique(c.tests,`${c.id} tests`);
        for(const file of c.sources){
            assert.match(file,/^(?:include|src)\/[A-Za-z0-9_/.]+$/,'Invalid business source path');
            assert.ok(!file.split('/').includes('..'),'Escaping source path');
            assert.ok(available.has(file),`Unbuilt source reference: ${file}`);
        }
        for(const name of c.tests){assert.match(name,namePattern);assert.ok(tests.has(name),`Unbuilt test reference: ${name}`);}
    }
}
function validateContractEvidence(definition,evidence){
    const declared=evidence.declarations.map(t=>t.name);
    unique(declared,'Source declarations');
    for(const t of evidence.declarations){assert.match(t.name,namePattern);assert.ok(Number.isSafeInteger(t.line)&&t.line>0);}
    validateDefinition(definition,evidence.sourcePaths,evidence.declarations);
    sameNames(evidence.registered,declared,'Compiled registry');
    const aggregate=parseAggregate(evidence.aggregate,'Aggregate');
    sameNames(aggregate.passed.map(t=>t.name),declared,'Aggregate passes');
    const ctest=parseCtest(evidence.junit);sameNames(ctest.map(t=>t.name),declared,'CTest names');
    const checks=new Map(aggregate.passed.map(t=>[t.name,t.checks]));
    for(const t of ctest)assert.equal(t.checks,checks.get(t.name),`CTest/aggregate assertion count differs: ${t.name}`);
    assert.deepEqual(evidence.negativeControls,{assertion_failure_exit:1,unknown_case_exit:2},'Runner failure controls invalid');
    const byName=new Map(evidence.declarations.map(t=>[t.name,t]));
    const linked=new Set(definition.contracts.flatMap(c=>c.tests));
    return {
        result:'LOCAL_CONTRACT_TRACEABILITY_CHECK_PASSED',
        cases:aggregate.cases,assertions:aggregate.checks,failed:0,skipped:0,
        linked_unique_tests:linked.size,
        linked_test_assertions:[...linked].reduce((n,name)=>n+checks.get(name),0),
        contracts:definition.contracts.map(c=>({...c,tests:c.tests.map(name=>({...byName.get(name),checks:checks.get(name)}))})),
        boundaries:{formal_acceptance:'not_claimed',external_validation:'not_claimed',
            semantic_coverage:'Reviewed source/test mapping; automation proves evidence consistency, not completeness of business semantics',
            assertion_counts:'Whole-test counts, not contract-specific counts; linked unique tests are counted once',
            runtime:'J_TYPES/K_TYPES/Q_TYPES are value checks, not full J01-J07/K01-K07/Q01-Q09 runtime acceptance'}
    };
}
function readEvidence(verified){
    const {dir,sources}=verified,declarations=[];
    for(const record of sources.filter(r=>/^tests\/[^/]+_tests\.cpp$/.test(r.path))){
        fs.readFileSync(path.join(dir,'source',record.path),'utf8').split(/\r?\n/).forEach((line,i)=>{
            const match=line.match(/^TEST_CASE\(([A-Za-z0-9_]+)\)/);
            if(match)declarations.push({name:match[1],source:record.path,line:i+1});
        });
    }
    return {sourcePaths:sources.map(r=>r.path),declarations,
        registered:fs.readFileSync(path.join(dir,'test-list.log'),'utf8').trim().split(/\r?\n/),
        aggregate:fs.readFileSync(path.join(dir,'tests.log'),'utf8'),
        junit:fs.readFileSync(path.join(dir,'ctest-junit.xml'),'utf8'),
        negativeControls:JSON.parse(fs.readFileSync(path.join(dir,'negative-controls.json'),'utf8'))};
}
function verifyContractRun(root,run){
    const verified=verifyRun(root,run); // Current-source comparison is mandatory; no historical shortcut.
    assert.ok(verified.sources.some(r=>r.path===definitionPath),'Definition was not in build source archive');
    const definitionFile=path.join(verified.dir,'source',definitionPath);
    const definition=JSON.parse(fs.readFileSync(definitionFile,'utf8')),evidence=readEvidence(verified);
    const result=validateContractEvidence(definition,evidence);
    return {report:{schema:'p03.m1a-contract-evidence.v1',generated_utc:new Date().toISOString(),run,
        configuration:verified.status.configuration,source_manifest_sha256:verified.status.source_manifest_sha256,
        definition_sha256:hash(definitionFile),run_status_sha256:hash(path.join(verified.dir,'run-status.json')),
        verified_artifacts:verified.artifacts.length,...result},definition,evidence};
}
module.exports={validateContractEvidence,verifyContractRun};
if(require.main===module){
    try{
        const args=process.argv.slice(2);assert.ok(args.length===1||(args.length===3&&args[1]==='--output'),
            'usage: node m1a-contract-gate.cjs RUN [--output NEW_JSON_FILE]');
        const {report}=verifyContractRun(path.resolve(__dirname,'..'),args[0]);
        if(args.length===3)fs.writeFileSync(path.resolve(args[2]),JSON.stringify(report,null,2)+'\n',{flag:'wx'});
        console.log(`PASS: ${report.contracts.length} scoped contracts; ${report.cases} tests / ${report.assertions} checks; source/registry/aggregate/per-case CTest match. No formal acceptance claimed.`);
    }catch(error){console.error(`FAIL: ${error.message}`);process.exitCode=1;}
}
