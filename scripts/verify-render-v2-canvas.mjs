// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Bundles the actual renderer frame client/decoder/presentation modules in
// memory and executes them in a real hidden Electron renderer against a real
// HTMLCanvasElement. Uses fake captrawV2/fetch transport, not the real bridge.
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
const port=portIndex>=0?Number(process.argv[portIndex+1]):9450;
if(!Number.isInteger(port)||port<1024||port>65000)throw new Error('invalid --port');
const bundle=await build({
  stdin:{contents:[
    "import {RenderV2FrameClient} from './apps/desktop/src/lib/renderV2FrameClient';",
    "import {decodeRenderV2Lease,createRenderV2ImageData,presentRenderV2Frame} from './apps/desktop/src/lib/renderV2LeaseImage';",
    'globalThis.__renderV2CanvasTest={RenderV2FrameClient,decodeRenderV2Lease,createRenderV2ImageData,presentRenderV2Frame};',
  ].join('\n'),resolveDir:root,loader:'ts'},
  bundle:true,write:false,format:'iife',platform:'browser',
});
const source=bundle.outputFiles[0].text;
const userData=resolve(root,`.captraw-canvas-verify-${process.pid}`);
await mkdir(userData);
const env={...process.env,CAPTRAW_E2E_BACKGROUND:'1',CAPTRAW_E2E_USER_DATA:userData};
delete env.ELECTRON_RUN_AS_NODE;
const child=spawn(electron,['--no-sandbox','--disable-gpu',`--remote-debugging-port=${port}`,'.'],
  {cwd:root,env,detached:true,stdio:'ignore'});
child.unref();
let browser,code=1;
try{
  let ready=false;
  for(let attempt=0;attempt<80;attempt++){
    try{if((await fetch(`http://127.0.0.1:${port}/json/version`)).ok){ready=true;break;}}catch{}
    await new Promise(resolvePromise=>setTimeout(resolvePromise,250));
  }
  if(!ready)throw new Error('Electron CDP endpoint did not become ready');
  browser=await chromium.connectOverCDP(`http://127.0.0.1:${port}`);
  let page;
  for(let attempt=0;attempt<80&&!page;attempt++){
    page=browser.contexts().flatMap(context=>context.pages()).find(candidate=>candidate.url().includes('captraw://app'));
    if(!page)await new Promise(resolvePromise=>setTimeout(resolvePromise,250));
  }
  if(!page)throw new Error('captraw://app page did not appear');
  await page.getByRole('heading',{name:'从光线，开始。'}).waitFor({timeout:30000});
  await page.evaluate(source);
  const result=await page.evaluate(async()=>{
    const mod=globalThis.__renderV2CanvasTest,log=[],acks=[];
    const bytes=new Uint8Array(32);
    for(let i=0;i<32;++i)bytes[i]=i%4===3?255:(i*7+3)&255;
    const lease={leaseId:'lease-fit-1',sessionId:'session-ui-1',generation:1,kind:'fit',
      role:'base',x:0,y:0,width:4,height:2,rowBytes:16,encoding:'rgba8',colorSpace:'srgb'};
    const listeners=new Set();
    const api={
      async status(){return {available:true,leases:0};},
      onEvent(listener){listeners.add(listener);return()=>listeners.delete(listener);},
      async submitIntent(intent){
        log.push('submit');
        for(const listener of [...listeners])listener({event:'render.terminal',
          sessionId:intent.sessionId,generation:intent.generation,jobId:'job-1',
          kind:'fit',fullWidth:4,fullHeight:2,leases:[lease]});
        return {sessionId:intent.sessionId,generation:intent.generation,artProfile:''};
      },
      async ackLease(record){log.push(`ack:${record.leaseId}`);acks.push(record);
        return {leaseId:record.leaseId,acknowledged:true};},
    };
    const client=new mod.RenderV2FrameClient(api,async url=>{
      log.push(`fetch:${url}`);return new Response(bytes.slice());
    });
    const frame=await client.request({sessionId:'session-ui-1',generation:1,
      adjustments:{exposure:0.25},view:{kind:'fit'},displayColorSpace:'srgb'});
    const canvas=document.createElement('canvas'),real=canvas.getContext('2d');
    const target={
      get width(){return canvas.width;},set width(v){canvas.width=v;},
      get height(){return canvas.height;},set height(v){canvas.height=v;},
      getContext(){return {putImageData(image,x,y){log.push('put');real.putImageData(image,x,y);}};},
    };
    await mod.presentRenderV2Frame(frame,target,async value=>{await client.acknowledge(value);});
    const read=real.getImageData(0,0,4,2);
    let exact=read.data.length===bytes.length;
    for(let i=0;i<bytes.length&&exact;++i)if(read.data[i]!==bytes[i])exact=false;
    const decoded=mod.decodeRenderV2Lease(lease,bytes);
    const halfBits=[0x3c00,0xbc00,0x3800,0x3c00,0x3400,0x4000,0,0x3c00];
    const halfBytes=new Uint8Array(16),halfView=new DataView(halfBytes.buffer);
    halfBits.forEach((value,index)=>halfView.setUint16(index*2,value,true));
    const halfLease={leaseId:'lease-float',sessionId:'session-ui-1',generation:2,kind:'fit',
      role:'base',x:0,y:0,width:2,height:1,rowBytes:16,encoding:'rgba16float-le',colorSpace:'display-p3'};
    const halfBundle={terminal:{leases:[halfLease]},result:{},leases:[{lease:halfLease,bytes:halfBytes}]};
    const halfCanvas=document.createElement('canvas');let halfReal=null,halfAck=false;
    const halfTarget={
      get width(){return halfCanvas.width;},set width(v){halfCanvas.width=v;},
      get height(){return halfCanvas.height;},set height(v){halfCanvas.height=v;},
      getContext(id,settings){halfReal=halfCanvas.getContext(id,settings);
        return {putImageData(image,x,y){halfReal.putImageData(image,x,y);}};},
    };
    await mod.presentRenderV2Frame(halfBundle,halfTarget,async()=>{halfAck=true;});
    const halfAttrs=halfReal.getContextAttributes();
    const halfRead=halfReal.getImageData(0,0,2,1,{colorSpace:'display-p3',pixelFormat:'rgba-float16'});
    const half=halfAck&&halfAttrs.colorSpace==='display-p3'&&halfAttrs.colorType==='float16'&&
      halfCanvas.width===2&&halfCanvas.height===1&&
      halfRead.data.length===8&&halfRead.data[0]===1&&halfRead.data[1]===-1&&
      halfRead.data[2]===0.5&&halfRead.data[3]===1&&halfRead.data[4]===0.25&&
      halfRead.data[5]===2&&halfRead.data[6]===0&&halfRead.data[7]===1&&
      Object.prototype.toString.call(halfRead.data)==='[object Float16Array]';
    const linValues=new Float16Array([0.5,-0.5,0.001,1,2,0.25,-0.001,1]);
    const linBytes=new Uint8Array(16),linView=new DataView(linBytes.buffer);
    new Uint16Array(linValues.buffer).forEach((bits,index)=>linView.setUint16(index*2,bits,true));
    const linLease={...halfLease,leaseId:'lease-linear',colorSpace:'display-p3-linear'};
    const linBundle={terminal:{leases:[linLease]},result:{},leases:[{lease:linLease,bytes:linBytes}]};
    const linCanvas=document.createElement('canvas');let linReal=null,linAck=false;
    const linTarget={
      get width(){return linCanvas.width;},set width(v){linCanvas.width=v;},
      get height(){return linCanvas.height;},set height(v){linCanvas.height=v;},
      getContext(id,settings){linReal=linCanvas.getContext(id,settings);
        return {putImageData(image,x,y){linReal.putImageData(image,x,y);}};},
    };
    await mod.presentRenderV2Frame(linBundle,linTarget,async()=>{linAck=true;});
    const linAttrs=linReal.getContextAttributes();
    const linRead=linReal.getImageData(0,0,2,1,{colorSpace:'display-p3',pixelFormat:'rgba-float16'});
    const encode=value=>Math.abs(value)<=0.0031308?12.92*value:
      Math.sign(value)*(1.055*Math.pow(Math.abs(value),1/2.4)-0.055);
    const linExpected=[0,1,2,3,4,5,6,7].map(i=>i%4===3?linValues[i]:encode(linValues[i]));
    const linearOk=linAck&&linAttrs.colorSpace==='display-p3'&&linAttrs.colorType==='float16'&&
      linRead.data.length===8&&linExpected.every((want,i)=>
        Math.abs(linRead.data[i]-want)<=0.001*(1+Math.abs(want)));
    const recValues=new Float16Array([1,0,0,1,0,1,0,1,0,0,1,1,0.5,0.25,0.125,1]);
    const recBytes=new Uint8Array(32),recView=new DataView(recBytes.buffer);
    new Uint16Array(recValues.buffer).forEach((bits,index)=>recView.setUint16(index*2,bits,true));
    const recLease={...halfLease,leaseId:'lease-rec709',width:4,rowBytes:32,colorSpace:'rec709-linear'};
    const recBundle={terminal:{leases:[recLease]},result:{},leases:[{lease:recLease,bytes:recBytes}]};
    const recCanvas=document.createElement('canvas');let recReal=null,recAck=false;
    const recTarget={
      get width(){return recCanvas.width;},set width(v){recCanvas.width=v;},
      get height(){return recCanvas.height;},set height(v){recCanvas.height=v;},
      getContext(id,settings){recReal=recCanvas.getContext(id,settings);
        return {putImageData(image,x,y){recReal.putImageData(image,x,y);}};},
    };
    await mod.presentRenderV2Frame(recBundle,recTarget,async()=>{recAck=true;});
    const recAttrs=recReal.getContextAttributes();
    const recRead=recReal.getImageData(0,0,4,1,{colorSpace:'display-p3',pixelFormat:'rgba-float16'});
    const recExpected=[
      0.9174875573251657,0.20028680774084695,0.1385605912111142,1,
      0.45840159019103005,0.9852645833250543,0.2982947078334584,1,
      0,0,0.9595880266758098,1,
      0.7053294763691517,0.5452100727743595,0.4106509430336216,1];
    const recOk=recAck&&recAttrs.colorSpace==='display-p3'&&recAttrs.colorType==='float16'&&
      recCanvas.width===4&&recCanvas.height===1&&recRead.data.length===16&&
      recExpected.every((want,i)=>Math.abs(recRead.data[i]-want)<=0.001*(1+Math.abs(want)));
    const reusedCanvas=document.createElement('canvas');
    reusedCanvas.width=7;reusedCanvas.height=7;
    reusedCanvas.getContext('2d',{colorSpace:'srgb'});
    let reusedAck=false,reuseRejected=false;
    try{await mod.presentRenderV2Frame(halfBundle,reusedCanvas,async()=>{reusedAck=true;});}
    catch(error){reuseRejected=/use a fresh canvas/.test(String(error));}
    const reuse={rejected:reuseRejected,ack:reusedAck,width:reusedCanvas.width,
      height:reusedCanvas.height,
      colorSpace:reusedCanvas.getContext('2d').getContextAttributes().colorSpace};
    client.dispose();
    return {log,ackCount:acks.length,bytesLength:frame.leases[0].bytes.length,
      width:canvas.width,height:canvas.height,exact,readLength:read.data.length,
      decodedEncoding:decoded.encoding,decodedColorSpace:decoded.colorSpace,
      listenersAfter:listeners.size,
      float:{ok:half,ack:halfAck,width:halfCanvas.width,height:halfCanvas.height,
        colorSpace:halfAttrs.colorSpace,colorType:halfAttrs.colorType,
        data:Array.from(halfRead.data.slice(0,8)),tag:Object.prototype.toString.call(halfRead.data)},
      linear:{ok:linearOk,ack:linAck,colorSpace:linAttrs.colorSpace,colorType:linAttrs.colorType,
        data:Array.from(linRead.data.slice(0,8)),expected:linExpected},
      rec709:{ok:recOk,ack:recAck,colorSpace:recAttrs.colorSpace,colorType:recAttrs.colorType,
        data:Array.from(recRead.data.slice(0,16)),expected:recExpected},
      reuse};
  });
  const expected=['submit','fetch:captraw://lease/lease-fit-1','ack:lease-fit-1','put'];
  const ok=JSON.stringify(result.log)===JSON.stringify(expected)&&
    result.ackCount===1&&result.bytesLength===32&&result.width===4&&result.height===2&&
    result.exact===true&&result.readLength===32&&result.decodedEncoding==='rgba8'&&
    result.decodedColorSpace==='srgb'&&result.listenersAfter===0&&result.float.ok===true&&
    result.linear.ok===true&&result.rec709.ok===true&&result.reuse.rejected===true&&
    result.reuse.ack===false&&result.reuse.width===7&&result.reuse.height===7&&
    result.reuse.colorSpace==='srgb';
  console.log(JSON.stringify({ok,result},null,2));
  if(ok)code=0;
}catch(error){
  console.error(`verify-render-v2-canvas: ${String(error)}`);
}finally{
  if(browser)await browser.close().catch(()=>{});
  if(process.platform==='win32')spawnSync('taskkill',['/F','/T','/PID',String(child.pid)],{stdio:'ignore'});
  else try{child.kill('SIGTERM');}catch{}
  await new Promise(resolvePromise=>setTimeout(resolvePromise,500));
  await rm(userData,{recursive:true,force:true});
}
process.exitCode=code;
