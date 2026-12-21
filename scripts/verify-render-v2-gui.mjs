// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Reproducible hidden-window Electron integration check for the opt-in v2
// preview panel and preload/IPC lease protocol. Requires installed locked
// dependencies, Electron, and `pnpm build:ui`; it is not a visible-desktop or
// human visual acceptance test, and does not open a native RAW document.
import {spawn,spawnSync} from 'node:child_process';
import {existsSync} from 'node:fs';
import {mkdir,rm,writeFile} from 'node:fs/promises';
import {dirname,join,resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {chromium} from '@playwright/test';

const root=resolve(dirname(fileURLToPath(import.meta.url)),'..');
const electron=resolve(root,'node_modules/electron/dist/electron.exe');
const renderer=resolve(root,'apps/desktop/dist/renderer/index.html');
if(!existsSync(electron)||!existsSync(renderer)||!existsSync(join(root,'node_modules/@playwright/test'))){
  throw new Error('Run pnpm install, pnpm prepare:electron and pnpm build:ui before this check');
}
const portIndex=process.argv.indexOf('--port');
const port=portIndex>=0?Number(process.argv[portIndex+1]):9444;
if(!Number.isInteger(port)||port<1024||port>65000)throw new Error('invalid --port');
const userData=resolve(root,`.captraw-gui-verify-user-${process.pid}`);
const leaseDir=resolve(root,`.captraw-gui-verify-lease-${process.pid}`);
const leaseId='lease-fit-1';
await mkdir(userData);
await mkdir(leaseDir);
await writeFile(join(leaseDir,`${leaseId}.bin`),Buffer.alloc(512,3));
const env={...process.env,CAPTRAW_E2E_BACKGROUND:'1',CAPTRAW_E2E_USER_DATA:userData,
  CAPTRAW_RENDER_V2_BINARY:process.execPath,
  CAPTRAW_RENDER_V2_ARGS:JSON.stringify([resolve(root,'tests/support/fake-render-v2-engine.mjs')]),
  CAPTRAW_RENDER_V2_LEASE_DIR:leaseDir};
delete env.ELECTRON_RUN_AS_NODE;
delete env.CAPTRAW_DEV_URL;
const child=spawn(electron,['--no-sandbox','--disable-gpu',`--remote-debugging-port=${port}`,'.'],
  {cwd:root,env,detached:true,stdio:'ignore'});
child.unref();
let browser;
let code=1;
try{
  let ready=false;
  for(let attempt=0;attempt<80;attempt++){
    try{const response=await fetch(`http://127.0.0.1:${port}/json/version`);if(response.ok){ready=true;break;}}catch{}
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
  const pageErrors=[],consoleErrors=[];
  page.on('pageerror',error=>pageErrors.push(String(error)));
  page.on('console',message=>{if(message.type()==='error')consoleErrors.push(message.text());});
  await page.getByRole('heading',{name:'从光线，开始。'}).waitFor({timeout:30000});
  const panel=page.getByRole('region',{name:'Render v2 预览'});
  await panel.waitFor({state:'visible',timeout:15000});
  const button=page.getByRole('button',{name:'生成 v2 预览',exact:true});
  const canvas=panel.getByLabel('v2 租约帧预览');
  const panelState={visible:await panel.isVisible(),buttonVisible:await button.isVisible(),
    buttonDisabled:await button.isDisabled(),canvasVisible:await canvas.isVisible(),box:await panel.boundingBox()};
  const flow=await page.evaluate(async leaseId=>{
    const events=[];
    const unsubscribe=window.captrawV2.onEvent(event=>events.push(event));
    const initial=await window.captrawV2.status();
    const result=await window.captrawV2.submitIntent({sessionId:'session-ui-1',generation:1,
      adjustments:{exposure:0.25},view:{kind:'fit'},displayColorSpace:'srgb'});
    for(let i=0;i<100&&events.length===0;i++)await new Promise(resolvePromise=>setTimeout(resolvePromise,50));
    const terminal=events[0]??null;
    const beforeAck=await window.captrawV2.status();
    let http=null,bytes=null,ack=null,after=null,after404=null;
    if(terminal){
      const response=await fetch(`captraw://lease/${leaseId}`);
      http=response.status;
      const raw=new Uint8Array(await response.arrayBuffer());
      bytes={length:raw.length,all3:raw.every(value=>value===3)};
      ack=await window.captrawV2.ackLease(terminal.leases[0]);
      after=await window.captrawV2.status();
      after404=(await fetch(`captraw://lease/${leaseId}`)).status;
    }
    unsubscribe();
    return {initial,result,eventCount:events.length,leaseIds:terminal?.leases?.map(lease=>lease.leaseId),
      beforeAck,http,bytes,ack,after,after404};
  },leaseId);
  const unexpectedConsole=consoleErrors.filter(message=>
    !/Failed to load resource: the server responded with a status of 404/.test(message));
  const ok=panelState.visible&&panelState.buttonVisible&&panelState.buttonDisabled&&
    panelState.canvasVisible&&panelState.box&&panelState.box.width>0&&panelState.box.height>0&&
    flow.initial.available===true&&flow.initial.leases===0&&
    flow.result.sessionId==='session-ui-1'&&flow.result.generation===1&&
    flow.eventCount===1&&flow.leaseIds?.[0]===leaseId&&flow.beforeAck.leases===1&&
    flow.http===200&&flow.bytes?.length===512&&flow.bytes?.all3===true&&
    flow.ack?.acknowledged===true&&flow.after.leases===0&&flow.after404===404&&
    pageErrors.length===0&&unexpectedConsole.length===0;
  console.log(JSON.stringify({ok,panelState,flow,pageErrors,expected404Console:unexpectedConsole},null,2));
  if(ok)code=0;
}catch(error){
  console.error(`verify-render-v2-gui: ${String(error)}`);
}finally{
  if(browser)await browser.close().catch(()=>{});
  if(process.platform==='win32')spawnSync('taskkill',['/F','/T','/PID',String(child.pid)],{stdio:'ignore'});
  else try{child.kill('SIGTERM');}catch{}
  await new Promise(resolvePromise=>setTimeout(resolvePromise,500));
  await rm(userData,{recursive:true,force:true});
  await rm(leaseDir,{recursive:true,force:true});
}
process.exitCode=code;
