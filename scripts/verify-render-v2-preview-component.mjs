// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Mounts the real React RenderV2Preview component into an extra test container
// in a hidden Electron renderer and clicks through its real button. Uses a fake
// captrawV2/fetch transport, not the production bridge or a native document.
import {build} from 'esbuild';
import {spawn,spawnSync} from 'node:child_process';
import {existsSync} from 'node:fs';
import {mkdir,rm} from 'node:fs/promises';
import {dirname,resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {chromium} from '@playwright/test';

const root=resolve(dirname(fileURLToPath(import.meta.url)),'..');
const electron=resolve(root,'node_modules/electron/dist/electron.exe');
if(!existsSync(electron)||!existsSync(resolve(root,'apps/desktop/dist/renderer/index.html'))){
  throw new Error('Run pnpm install, pnpm prepare:electron and pnpm build:ui before this check');
}
const portIndex=process.argv.indexOf('--port');
const port=portIndex>=0?Number(process.argv[portIndex+1]):9470;
if(!Number.isInteger(port)||port<1024||port>65000)throw new Error('invalid --port');
const built=await build({
  stdin:{contents:[
    "import React from 'react';",
    "import {createRoot} from 'react-dom/client';",
    "import {RenderV2Preview} from './apps/desktop/src/components/RenderV2Preview';",
    'let root,host;',
    'globalThis.__renderV2PreviewMount={mount(props){if(!root){host=document.createElement("div");host.dataset.testHost="1";document.body.appendChild(host);root=createRoot(host);}root.render(React.createElement(RenderV2Preview,props));return true;},unmount(){root?.unmount();host?.remove();root=null;}};',
  ].join('\n'),resolveDir:root,loader:'tsx'},
  bundle:true,write:false,format:'iife',platform:'browser',jsx:'automatic',
  nodePaths:[resolve(root,'apps/desktop/node_modules')],
});
const source=built.outputFiles[0].text;
const userData=resolve(root,`.captraw-preview-verify-${process.pid}`);
await mkdir(userData);
const env={...process.env,CAPTRAW_E2E_BACKGROUND:'1',CAPTRAW_E2E_USER_DATA:userData};
delete env.ELECTRON_RUN_AS_NODE;
const child=spawn(electron,['--no-sandbox','--disable-gpu',`--remote-debugging-port=${port}`,'.'],
  {cwd:root,env,detached:true,stdio:'ignore'});
child.unref();
let browser,code=1;
const diagnostics=[];
try{
  let ready=false;
  for(let i=0;i<80;i++){
    try{if((await fetch(`http://127.0.0.1:${port}/json/version`)).ok){ready=true;break;}}catch{}
    await new Promise(r=>setTimeout(r,250));
  }
  if(!ready)throw new Error('Electron CDP not ready');
  browser=await chromium.connectOverCDP(`http://127.0.0.1:${port}`);
  let page;
  for(let i=0;i<80&&!page;i++){
    page=browser.contexts().flatMap(c=>c.pages()).find(p=>p.url().includes('captraw://app'));
    if(!page)await new Promise(r=>setTimeout(r,250));
  }
  if(!page)throw new Error('captraw://app page did not appear');
  page.on('pageerror',error=>diagnostics.push(`pageerror:${String(error)}`));
  page.on('console',message=>{if(message.type()==='error')diagnostics.push(`console:${message.text()}`);});
  await page.getByRole('heading',{name:'从光线，开始。'}).waitFor({timeout:30000});
  await page.evaluate(()=>{
    const bytes=new Uint8Array(16);
    for(let i=0;i<16;i++)bytes[i]=i%4===3?255:(i*13+7)&255;
    const p3Values=new Float16Array([1,0.5,0,1,-1,0.25,0,1,0.5,-0.5,0.25,1,2,0,0,1]);
    const p3Bytes=new Uint8Array(32),p3View=new DataView(p3Bytes.buffer);
    new Uint16Array(p3Values.buffer).forEach((bits,index)=>p3View.setUint16(index*2,bits,true));
    const linValues=new Float16Array([0.5,-0.5,0.001,1,2,0.25,-0.001,1,
      0.5,-0.5,0.001,1,2,0.25,-0.001,1]);
    const recValues=new Float16Array([1,0,0,1,0,1,0,1,0,0,1,1,0.5,0.25,0.125,1]);
    const halfBytes=values=>{const raw=new Uint8Array(values.length*2),view=new DataView(raw.buffer);
      new Uint16Array(values.buffer).forEach((bits,index)=>view.setUint16(index*2,bits,true));return raw;};
    const linBytes=halfBytes(linValues),recBytes=halfBytes(recValues);
    const state={listeners:new Set(),log:[],deferred:[],ackStarted:0,deferAck:false,failAckOnce:false,responseBytes:bytes};
    window.__r54={state,bytes,p3Values};
    state.api={
      async status(){return {available:true,leases:0};},
      onEvent(fn){state.listeners.add(fn);return()=>state.listeners.delete(fn);},
      async submitIntent(intent){
        state.log.push(`submit:${intent.sessionId}`);
        const space=intent.displayColorSpace,half=space!=='srgb';
        state.responseBytes=space==='rec709-linear'?recBytes:space==='display-p3-linear'?linBytes:half?p3Bytes:bytes;
        const lease={leaseId:`lease-${intent.sessionId}`,sessionId:intent.sessionId,
          generation:intent.generation,kind:'fit',role:'base',x:0,y:0,width:4,height:1,
          rowBytes:half?32:16,encoding:half?'rgba16float-le':'rgba8',colorSpace:half?space:'srgb'};
        for(const fn of [...state.listeners])fn({event:'render.terminal',sessionId:intent.sessionId,
          generation:intent.generation,jobId:'job-1',kind:'fit',fullWidth:4,fullHeight:1,leases:[lease]});
        return {sessionId:intent.sessionId,generation:intent.generation,artProfile:''};
      },
      async ackLease(record){
        state.log.push(`ack:${record.leaseId}`);state.ackStarted++;
        const result={leaseId:record.leaseId,acknowledged:true};
        if(state.failAckOnce){state.failAckOnce=false;throw new Error('ack failed');}
        if(!state.deferAck)return result;
        return new Promise(resolve=>state.deferred.push(()=>resolve(result)));
      },
    };
    const original=window.fetch.bind(window);
    window.fetch=(url,options)=>String(url).startsWith('captraw://lease/')
      ? Promise.resolve(new Response(state.responseBytes.slice())) : original(url,options);
  });
  await page.evaluate(source);
  const mount=(sessionId,extra={})=>page.evaluate(({id,extra})=>window.__renderV2PreviewMount.mount({
    sessionId:id,adjustments:{exposure:0.25},busy:false,api:window.__r54.state.api,...extra}),{id:sessionId,extra});
  await mount('session-ok');
  const host=page.locator('[data-test-host="1"]');
  const button=host.getByRole('button',{name:'生成 v2 预览',exact:true});
  await button.waitFor({state:'visible'});
  await page.waitForFunction(()=>!document.querySelector('[data-test-host="1"] button')?.disabled);
  await button.click();
  await host.getByRole('status').waitFor({state:'visible'});
  const success=await page.evaluate(()=>{
    const c=document.querySelector('[data-test-host="1"] canvas'),d=c.getContext('2d').getImageData(0,0,4,1).data;
    return {status:document.querySelector('[data-test-host="1"] [role=status]')?.textContent,
      width:c.width,height:c.height,exact:Array.from(d).every((v,i)=>v===window.__r54.bytes[i]),
      log:[...window.__r54.state.log]};
  });
  await page.evaluate(()=>{window.__r54.state.ackStarted=0;window.__r54.state.deferAck=true;});
  await mount('session-race');
  await page.waitForFunction(()=>!document.querySelector('[data-test-host="1"] button')?.disabled);
  await host.getByRole('button',{name:'生成 v2 预览',exact:true}).click();
  await page.waitForFunction(()=>window.__r54.state.ackStarted===1);
  await mount('session-after');
  await page.waitForFunction(()=>document.querySelector('[data-test-host="1"] canvas')?.width===0);
  await page.evaluate(()=>{for(const resolve of window.__r54.state.deferred)resolve();});
  await new Promise(r=>setTimeout(r,200));
  const race=await page.evaluate(()=>{
    const c=document.querySelector('[data-test-host="1"] canvas');
    return {width:c.width,height:c.height,status:document.querySelector('[data-test-host="1"] [role=status]')?.textContent??null,
      alert:document.querySelector('[data-test-host="1"] [role=alert]')?.textContent??null,
      log:[...window.__r54.state.log]};
  });
  await page.evaluate(()=>{window.__r54.state.deferAck=false;window.__r54.state.failAckOnce=true;
    window.__r54.state.log.length=0;});
  await mount('session-retry');
  await page.waitForFunction(()=>!document.querySelector('[data-test-host="1"] button')?.disabled);
  await host.getByRole('button',{name:'生成 v2 预览',exact:true}).click();
  await host.getByRole('alert').waitFor({state:'visible'});
  await page.waitForFunction(()=>!document.querySelector('[data-test-host="1"] button')?.disabled);
  const failure=await page.evaluate(()=>{
    const c=document.querySelector('[data-test-host="1"] canvas');
    return {width:c.width,height:c.height,
      alert:document.querySelector('[data-test-host="1"] [role=alert]')?.textContent??null,
      status:document.querySelector('[data-test-host="1"] [role=status]')?.textContent??null,
      log:[...window.__r54.state.log]};
  });
  await host.getByRole('button',{name:'生成 v2 预览',exact:true}).click();
  await host.getByRole('status').waitFor({state:'visible'});
  const retry=await page.evaluate(()=>{
    const c=document.querySelector('[data-test-host="1"] canvas'),d=c.getContext('2d').getImageData(0,0,4,1).data;
    return {width:c.width,height:c.height,exact:Array.from(d).every((v,i)=>v===window.__r54.bytes[i]),
      alert:document.querySelector('[data-test-host="1"] [role=alert]')?.textContent??null,
      status:document.querySelector('[data-test-host="1"] [role=status]')?.textContent??null,
      log:[...window.__r54.state.log]};
  });
  await page.evaluate(()=>{window.__r54.state.log.length=0;});
  await mount('session-p3',{displayColorSpace:'display-p3'});
  await page.waitForFunction(()=>!document.querySelector('[data-test-host="1"] button')?.disabled);
  await host.getByRole('button',{name:'生成 v2 预览',exact:true}).click();
  await host.getByRole('status').waitFor({state:'visible'});
  const p3=await page.evaluate(()=>{
    const c=document.querySelector('[data-test-host="1"] canvas');
    const ctx=c.getContext('2d',{colorSpace:'display-p3',colorType:'float16'});
    const attrs=ctx.getContextAttributes(),data=ctx.getImageData(0,0,4,1,{colorSpace:'display-p3',pixelFormat:'rgba-float16'}).data;
    return {width:c.width,height:c.height,colorSpace:attrs.colorSpace,colorType:attrs.colorType,
      exact:Array.from(data).every((v,i)=>v===window.__r54.p3Values[i]),
      data:Array.from(data),status:document.querySelector('[data-test-host="1"] [role=status]')?.textContent,
      alert:document.querySelector('[data-test-host="1"] [role=alert]')?.textContent??null,
      log:[...window.__r54.state.log]};
  });
  const renderSpace=async(sessionId,space)=>{
    await page.evaluate(()=>{window.__r54.state.log.length=0;});
    await mount(sessionId,{displayColorSpace:space});
    await page.waitForFunction(()=>!document.querySelector('[data-test-host="1"] button')?.disabled);
    await host.getByRole('button',{name:'生成 v2 预览',exact:true}).click();
    await page.waitForFunction(()=>{
      const h=document.querySelector('[data-test-host="1"]');
      return Boolean(h?.querySelector('[role=status],[role=alert]'));
    },{timeout:5000});
    return page.evaluate(()=>{const c=document.querySelector('[data-test-host="1"] canvas');
      const ctx=c.getContext('2d',{colorSpace:'display-p3',colorType:'float16'}),attrs=ctx.getContextAttributes();
      const data=Array.from(ctx.getImageData(0,0,4,1,{colorSpace:'display-p3',pixelFormat:'rgba-float16'}).data);
      return {width:c.width,height:c.height,colorSpace:attrs.colorSpace,colorType:attrs.colorType,data,
        status:document.querySelector('[data-test-host="1"] [role=status]')?.textContent,
        alert:document.querySelector('[data-test-host="1"] [role=alert]')?.textContent??null,
        log:[...window.__r54.state.log]};});
  };
  const linear=await renderSpace('session-linear','display-p3-linear');
  const rec709=await renderSpace('session-rec709','rec709-linear');
  const linearExpected=[0.735356983, -0.735356983, 0.012925224, 1, 1.353256046, 0.53709873, -0.012925224, 1,
    0,0,0,0];
  const recExpected=[0.917487557,0.200286808,0.138560591,1,0.45840159,0.985264583,0.298294708,1,0,0,0.959588027,1,
    0.705329476,0.545210073,0.410650943,1];
  const near=(got,want,i,expected)=>Math.abs(got-expected[i])<=0.001*(1+Math.abs(expected[i]));
  const expectedLog=['submit:session-ok','ack:lease-session-ok'];
  const ok=success.status?.includes('4 × 1')&&success.width===4&&success.height===1&&success.exact===true&&
    JSON.stringify(success.log)===JSON.stringify(expectedLog)&&race.width===0&&race.height===0&&
    race.status===null&&race.alert===null&&race.log.includes('ack:lease-session-race')&&
    !race.log.includes('submit:session-after')&&failure.width===0&&failure.height===0&&
    failure.alert?.includes('v2 lease acknowledgements failed')&&failure.status===null&&
    JSON.stringify(failure.log)===JSON.stringify(['submit:session-retry','ack:lease-session-retry','ack:lease-session-retry'])&&
    retry.width===4&&retry.height===1&&retry.exact===true&&retry.alert===null&&retry.status?.includes('4 × 1')&&
    p3.width===4&&p3.height===1&&p3.colorSpace==='display-p3'&&p3.colorType==='float16'&&
    p3.exact===true&&p3.alert===null&&p3.data[1]===0.5&&p3.data[4]===-1&&p3.status?.includes('4 × 1')&&
    JSON.stringify(p3.log)===JSON.stringify(['submit:session-p3','ack:lease-session-p3'])&&
    linear.width===4&&linear.height===1&&linear.colorSpace==='display-p3'&&linear.colorType==='float16'&&
    linear.alert===null&&linear.data.slice(0,8).every((v,i)=>near(v,8,i,linearExpected))&&
    JSON.stringify(linear.log)===JSON.stringify(['submit:session-linear','ack:lease-session-linear'])&&
    rec709.width===4&&rec709.height===1&&rec709.colorSpace==='display-p3'&&rec709.colorType==='float16'&&
    rec709.alert===null&&rec709.data.every((v,i)=>near(v,16,i,recExpected))&&
    JSON.stringify(rec709.log)===JSON.stringify(['submit:session-rec709','ack:lease-session-rec709']);
  console.log(JSON.stringify({ok,success,race,failure,retry,p3,linear,rec709},null,2));
  await page.evaluate(()=>window.__renderV2PreviewMount.unmount());
  if(ok)code=0;
}catch(error){
  console.error(`verify-render-v2-preview-component: ${String(error)}`);
  console.error(JSON.stringify({diagnostics}));
}finally{
  if(browser)await browser.close().catch(()=>{});
  if(process.platform==='win32')spawnSync('taskkill',['/F','/T','/PID',String(child.pid)],{stdio:'ignore'});
  else try{child.kill('SIGTERM');}catch{}
  await new Promise(r=>setTimeout(r,500));
  await rm(userData,{recursive:true,force:true});
}
process.exitCode=code;
