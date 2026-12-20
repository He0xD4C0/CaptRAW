import {test} from 'node:test';
import assert from 'node:assert/strict';
import {mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {spawnSync} from 'node:child_process';

// Exercises the bench driver and its trace parsing without a native build.
// A tiny fake engine speaks the same newline-delimited JSON protocol as
// captraw-engine; this is a script test, not a rendering performance result.
const root=resolve(import.meta.dirname,'../..');
const fakeEngine=[
    'import {createInterface} from "node:readline";',
    'const send=message=>process.stdout.write(JSON.stringify(message)+"\\n");',
    'send({event:"ready",engineVersion:"fake"});',
    'const trace=extra=>({stopWaitMs:1,rtMs:2,floatConvertMs:.5,floatWriteMs:.5,pngMs:.25,histMs:.1,totalMs:5,...extra});',
    'createInterface({input:process.stdin}).on("line",line=>{',
    '  const {id,method,params}=JSON.parse(line);',
    '  if(method==="open")return send({id,result:{adjustments:{exposure:0},artProfile:""}});',
    '  if(method==="update"){send({id,result:{artProfile:"fake"}});setTimeout(()=>send({event:"preview",frame:{sessionId:"bench",revision:params.revision,kind:"fit",width:8,height:8,fullWidth:8,fullHeight:8,file:"fit.png",elapsedMs:5,trace:trace({})}}),1);return;}',
    '  if(method==="viewport"){send({id,result:{}});setTimeout(()=>send({event:"preview",frame:{sessionId:"bench",revision:params.revision,kind:"detail",width:4,height:4,fullWidth:8,fullHeight:8,x:0,y:0,file:"detail.png",elapsedMs:3,trace:trace({rtMs:3,totalMs:3})}}),1);return;}',
    '  send({id,result:{}});',
    '});',
].join('\n');

test('preview-trace bench runs fit updates and detail against a fake JSONL engine',()=>{
    const dir=mkdtempSync(join(tmpdir(),'captraw-preview-bench-'));
    try{
        const fake=join(dir,'fake-engine.mjs'),report=join(dir,'report.json');
        writeFileSync(fake,fakeEngine);
        const env={...process.env,CAPTRAW_ENGINE:process.execPath,CAPTRAW_RESOURCES:fake,CAPTRAW_BENCH_SOURCE:'fake-input.nef',CAPTRAW_BENCH_ROUNDS:'2',CAPTRAW_BENCH_OUT:report};
        delete env.CAPTRAW_SANDBOX_PROFILE;
        const result=spawnSync(process.execPath,['tests/bench/preview-trace.mjs'],{cwd:root,env,encoding:'utf8',timeout:30000});
        assert.equal(result.status,0,result.stderr);
        const data=JSON.parse(readFileSync(report,'utf8'));
        assert.equal(data.rows.length,4); // initial + two exposure updates + one detail request
        assert.deepEqual(data.rows.map(row=>row.label),['initial','exposure-1','exposure-2','detail']);
        assert.equal(data.rows.at(-1).kind,'detail');
        assert.equal(data.summary.exposure.rtMs.p95,2);
        assert.equal(data.summary.exposure.pngMs.p95,.25);
        assert.equal(data.summary.initial.rtMs.n,1);
        assert.equal(data.summary.detail.rtMs.p95,3); // totalMs fallback when a fake frame has no separate ready value
    }finally{rmSync(dir,{recursive:true,force:true});}
});
