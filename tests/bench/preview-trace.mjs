import {mkdirSync,mkdtempSync,rmSync,writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname,join,resolve} from 'node:path';
import {EngineClient} from '../support/engine-client.mjs';

// Measures one completed engine request per update. This is the core-side trace
// only; Shell debounce, fetch, decode and GPU upload need the GUI trace layer.
const source=resolve(process.env.CAPTRAW_BENCH_SOURCE||'build/samples/nikon-d850.NEF');
const rounds=Number(process.env.CAPTRAW_BENCH_ROUNDS||12);
const out=process.env.CAPTRAW_BENCH_OUT?resolve(process.env.CAPTRAW_BENCH_OUT):undefined;
const work=mkdtempSync(join(tmpdir(),'captraw-preview-trace-'));
const rows=[];
let engine;
const traceFields=['stopWaitMs','rtMs','floatConvertMs','floatWriteMs','pngMs','histMs','totalMs'];

function quantile(values,q){
    const sorted=[...values].sort((a,b)=>a-b);
    return sorted[Math.min(sorted.length-1,Math.max(0,Math.ceil(sorted.length*q)-1))];
}
function summarize(rows){
    const summary={};
    for(const field of traceFields){
        const values=rows.map(row=>row.trace[field]);
        if(values.length)summary[field]={n:values.length,p50:quantile(values,.5),p95:quantile(values,.95),max:Math.max(...values)};
    }
    return summary;
}
function checkedTrace(trace){
    if(!trace||typeof trace!=='object')throw new Error('CAPTRAW_TRACE did not reach the frame event; rebuild captraw-engine with the current source.');
    for(const field of traceFields)if(!Number.isFinite(trace[field])||trace[field]<0)throw new Error('Frame trace.'+field+' is missing or not a finite non-negative number');
    return trace;
}

try{
    engine=new EngineClient({cache:join(work,'cache'),env:{CAPTRAW_TRACE:'1'},resources:process.env.CAPTRAW_RESOURCES||resolve('build/native/resources')});
    const image=await engine.call('open',{path:source,sessionId:'bench',baselineVersion:4});
    let revision=0,profile='';
    async function update(adjustments,label){
        const next=++revision,pending=engine.preview(next,'fit',120000);
        let result;
        try{result=await engine.call('update',{revision:next,adjustments,artProfile:profile,monitorPreview:'display-p3'});}
        catch(error){pending.catch(()=>{});throw error;}
        profile=result.artProfile;
        const frame=await pending;
        const row={label,kind:'fit',revision:next,width:frame.width,height:frame.height,elapsedMs:frame.elapsedMs,trace:checkedTrace(frame.trace)};
        rows.push(row);console.log(JSON.stringify(row));return frame;
    }
    await update(image.adjustments,'initial');
    for(let i=1;i<=rounds;i++){
        // Each accepted update changes exposure once, matching the app's main
        // ACR-style control. The profile is carried forward exactly as the host does.
        await update({...image.adjustments,exposure:i/10},'exposure-'+i);
    }
    const detailRevision=++revision,pendingDetail=engine.preview(detailRevision,'detail',120000);
    let detail;
    try{await engine.call('viewport',{revision:detailRevision,x:1024,y:768,width:512,height:384});detail=await pendingDetail;}
    catch(error){pendingDetail.catch(()=>{});throw error;}
    rows.push({label:'detail',revision:detailRevision,kind:'detail',width:detail.width,height:detail.height,elapsedMs:detail.elapsedMs,trace:checkedTrace(detail.trace)});
    console.log(JSON.stringify(rows.at(-1)));
    // Keep cold initial, the fit exposure series and the single detail request
    // separate: a mixed P95 would describe no real workload.
    const summary={
        initial:summarize(rows.filter(row=>row.label==='initial')),
        exposure:summarize(rows.filter(row=>row.label.startsWith('exposure-'))),
        detail:summarize(rows.filter(row=>row.kind==='detail')),
    };
    const report={schema:1,source,executable:process.env.CAPTRAW_ENGINE||'build/native/captraw-engine',rounds,rows,summary,scope:'core-side sequential requests only; excludes Shell debounce, IPC, fetch, decode and GPU upload'};
    if(out){mkdirSync(dirname(out),{recursive:true});writeFileSync(out,JSON.stringify(report,null,2)+'\n');}
    console.log(JSON.stringify({summary:report.summary}));
}catch(error){
    console.error(error.stack||String(error));
    process.exitCode=1;
}finally{
    if(engine)await engine.stop().catch(()=>{});
    rmSync(work,{recursive:true,force:true});
}
