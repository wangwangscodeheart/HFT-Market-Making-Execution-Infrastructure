// Negative controls mutate copies only; no source, run or historical report is rewritten.
const path=require('node:path'),assert=require('node:assert/strict');
const {validateContractEvidence,verifyContractRun}=require('./m1a-contract-gate.cjs');
const clone=value=>JSON.parse(JSON.stringify(value));
function checkControls(definition,evidence){
    let controls=0;
    function reject(label,mutate){
        const d=clone(definition),e=clone(evidence);mutate(d,e);
        assert.throws(()=>validateContractEvidence(d,e),undefined,`Missed negative control: ${label}`);++controls;
    }
    reject('missing required contract',d=>d.contracts.pop());
    reject('duplicate contract',d=>d.contracts.push(clone(d.contracts[0])));
    reject('invented test',d=>d.contracts[0].tests.push('invented_successful_test'));
    reject('duplicate contract test',d=>d.contracts[0].tests.push(d.contracts[0].tests[0]));
    reject('unbuilt source',d=>d.contracts[0].sources.push('src/unbuilt_source.cpp'));
    reject('formal acceptance escalation',d=>d.formal_acceptance='accepted');
    reject('external validation escalation',d=>d.external_validation='passed');
    reject('value contract promoted to runtime',d=>d.contracts.find(c=>c.id==='J_TYPES').level='runtime');
    reject('unmapped implementation limits',d=>d.contracts[0].limits='');
    reject('duplicate source declaration',(d,e)=>e.declarations.push(clone(e.declarations[0])));
    reject('source missing compiled test',(d,e)=>e.declarations.pop());
    reject('compiled registry missing test',(d,e)=>e.registered.pop());
    reject('duplicate compiled registry',(d,e)=>e.registered.push(e.registered[0]));
    reject('aggregate missing PASS',(d,e)=>e.aggregate=e.aggregate.replace(/^PASS .*\r?\n/m,''));
    reject('aggregate duplicate PASS',(d,e)=>e.aggregate+='\n'+e.aggregate.match(/^PASS .*$/m)[0]+'\n');
    reject('aggregate failure',(d,e)=>e.aggregate+='\nFAIL broken test\n');
    reject('aggregate RESULT failed',(d,e)=>e.aggregate=e.aggregate.replace(/failed=0/,'failed=1'));
    reject('aggregate zero assertions',(d,e)=>e.aggregate=e.aggregate.replace(/checks=\d+/,'checks=0'));
    reject('aggregate sum differs',(d,e)=>e.aggregate=e.aggregate.replace(/assertions=\d+/,'assertions=1'));
    reject('aggregate duplicate RESULT',(d,e)=>e.aggregate+='\n'+e.aggregate.match(/^RESULT .*$/m)[0]+'\n');
    reject('JUnit test missing',(d,e)=>e.junit=e.junit.replace(/<testcase\b[\s\S]*?<\/testcase>/,''));
    reject('JUnit skipped',(d,e)=>e.junit=e.junit.replace('status="run"','status="notrun"'));
    reject('JUnit suite failure',(d,e)=>e.junit=e.junit.replace('failures="0"','failures="1"'));
    reject('JUnit duplicate name',(d,e)=>{const cases=[...e.junit.matchAll(/<testcase name="([^"]+)"/g)];
        e.junit=e.junit.replace(`<testcase name="${cases[1][1]}"`,`<testcase name="${cases[0][1]}"`);});
    reject('JUnit per-case wrong result',(d,e)=>e.junit=e.junit.replace(/checks=\d+/,'checks=1'));
    reject('JUnit internally consistent but different assertion count',(d,e)=>{
        e.junit=e.junit.replace(/<system-out>([\s\S]*?)<\/system-out>/,(whole,body)=>{
            const previous=Number(body.match(/checks=(\d+)/)[1]),different=previous===1?2:1;
            return '<system-out>'+body.replace(/checks=\d+/,`checks=${different}`)
                .replace(/assertions=\d+/,`assertions=${different}`)+'</system-out>';
        });
    });
    reject('JUnit no per-case result',(d,e)=>e.junit=e.junit.replace(/<system-out>[\s\S]*?<\/system-out>/,'<system-out></system-out>'));
    reject('JUnit suite count differs',(d,e)=>e.junit=e.junit.replace(/\btests="\d+"/,'tests="1"'));
    reject('JUnit disabled count',(d,e)=>e.junit=e.junit.replace('disabled="0"','disabled="1"'));
    reject('JUnit XML entity declaration',(d,e)=>e.junit='<!DOCTYPE testsuite>\n'+e.junit);
    reject('JUnit extra root content',(d,e)=>e.junit='<unrelated/>\n'+e.junit);
    reject('JUnit trailing testcase',(d,e)=>e.junit+='\n<testcase name="unrecorded" status="run"></testcase>');
    reject('wrong runner failure exit',(d,e)=>e.negativeControls.assertion_failure_exit=0);
    reject('wrong unknown-case exit',(d,e)=>e.negativeControls.unknown_case_exit=0);
    return controls;
}
module.exports={checkControls};
if(require.main===module){
    try{
        assert.equal(process.argv.length,3,'usage: node check-m1a-contract-gate.cjs RUN');
        const {definition,evidence,report}=verifyContractRun(path.resolve(__dirname,'..'),process.argv[2]);
        const controls=checkControls(definition,evidence);
        console.log(`PASS: ${controls} negative contract-evidence controls; positive ${report.cases}-test run unchanged. No files written.`);
    }catch(error){console.error(`FAIL: ${error.message}`);process.exitCode=1;}
}
