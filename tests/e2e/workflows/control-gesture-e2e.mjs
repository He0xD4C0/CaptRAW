import assert from 'node:assert/strict';
import {expect} from '@playwright/test';
import {electron,closeElectron} from '../../support/electron-background.mjs';
import {EngineClient} from '../../support/engine-client.mjs';
import {Documents} from '@captraw/desktop-core/documents';
import {XMP} from '@captraw/desktop-core/documents';
import {mkdtempSync,mkdirSync,copyFileSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join,resolve,basename} from 'node:path';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';

const work=mkdtempSync(join(tmpdir(),'captraw-control-gesture-'));
const documents=new Documents(new XMP(resolve('build/xmp/captraw-xmp'))),checks=[],failures=[],errors=[];
const hash=bytes=>createHash('sha256').update(bytes).digest('hex');
let app,page,core,passed=false,template,fixtureHash;
const button=name=>page.getByRole('button',{name,exact:true}),input=name=>page.getByRole('spinbutton',{name,exact:true});
async function idle(){
 await expect(button('打开')).toBeEnabled();await expect(page.locator('.workbench')).not.toHaveAttribute('inert','');
 // Drain the actual 90 ms preview debounce, then require its displayed frame.
 await page.waitForTimeout(180);await page.locator('.rendering').waitFor({state:'hidden'});
 await page.waitForFunction(()=>document.querySelector('canvas')?.dataset.frame===window.__controlFrames.filter(f=>f.kind==='fit').at(-1)?.url);
}
async function pixels(){return hash(await page.locator('canvas').evaluate(c=>c.toDataURL()));}
async function latest(){return app.evaluate(()=>globalThis.__controlUpdates.at(-1)?.adjustments);}
async function inspect(label){return {value:await input(label).isVisible()?await input(label).inputValue():null,dirty:await page.locator('.document-title .dirty-dot').count(),undo:await button('撤销').isEnabled(),redo:await button('重做').isEnabled(),adjustments:await latest()};}
async function number(label,value){const field=input(label);await field.scrollIntoViewIfNeeded();await expect(field).toBeInViewport();await field.fill(String(value));await field.press('Tab');await idle();await expect(field).toHaveValue(String(value));}
async function maskPanel(){await button('蒙版 M').click();await idle();const overlay=page.getByRole('checkbox',{name:'显示蒙版组覆盖层',exact:true});if(await overlay.isChecked())await overlay.uncheck();await idle();}
async function snapshot(){return {pixels:await pixels(),adjustments:await latest()};}
async function cancelled(label,value,before){
 await idle();const state=await inspect(label);console.log('ESC state',JSON.stringify({label,value:state.value,dirty:state.dirty,undo:state.undo,redo:state.redo,mask:state.adjustments?.masks?.[0]}));
 await expect(input(label)).toBeVisible();await expect(input(label)).toHaveValue(String(value));
 assert.deepEqual(state.adjustments,before.adjustments,'Esc must restore the complete adjustment object, including omitted fields');
 expect(state.dirty).toBe(0);expect(state.undo).toBe(false);expect(state.redo).toBe(true);expect(await pixels()).toBe(before.pixels);
}
async function drag(label,{cancel=false}={}){
 const thumb=page.getByRole('slider',{name:`${label}滑杆`,exact:true});await thumb.scrollIntoViewIfNeeded();await expect(thumb).toBeInViewport();
 const track=thumb.locator('xpath=ancestor::*[contains(concat(" ",normalize-space(@class)," ")," slider ")][1]'),box=await track.boundingBox(),start=await thumb.boundingBox();assert(box&&start);
 const y=box.y+box.height/2;await page.mouse.move(start.x+start.width/2,start.y+start.height/2);await page.mouse.down();
 await page.mouse.move(box.x+box.width*.68,y,{steps:8});await idle();
 if(cancel){await page.keyboard.press('Escape');await idle();await page.mouse.move(box.x+box.width*.83,y,{steps:8});await idle();}
 await page.mouse.up();await idle();
}
async function save(path){
 await app.evaluate(({dialog})=>{dialog.showMessageBox=async()=>({response:1});});await button('保存').click();await idle();await expect(page.locator('.document-title .dirty-dot')).toHaveCount(0);return documents.read(path);
}
async function launchCase(name,count=1){
 const dir=join(work,name);mkdirSync(dir);const files=[];
 for(let i=0;i<count;i++){
  const file=join(dir,`照片 ${i}.tif`);copyFileSync(join(work,'fixture.tif'),file);files.push(file);
  const adjustments={...structuredClone(template.adjustments),exposure:i*.35};
  writeFileSync(file.replace(/\.tif$/,'.xmp'),await documents.serialize({source:{path:basename(file),size:readFileSync(file).length,sha256:fixtureHash},artProfile:template.artProfile,adjustments}));
 }
 app=await electron.launch({env:{CAPTRAW_E2E_USER_DATA:join(dir,'userdata')}});page=await app.firstWindow();page.setDefaultTimeout(15000);page.on('pageerror',e=>errors.push(String(e)));
 await page.evaluate(()=>{window.__controlFrames=[];window.captraw.onEvent(e=>{if(e.event==='preview')window.__controlFrames.push(e.frame);});});
 await app.evaluate(({ipcMain,dialog},paths)=>{
  globalThis.__controlUpdates=[];globalThis.__controlHold=null;globalThis.__controlHeld=null;globalThis.__controlSettled=[];
  const update=ipcMain._invokeHandlers.get('image:update');ipcMain.removeHandler('image:update');
  ipcMain.handle('image:update',async(...args)=>{
   const request=structuredClone(args[1]);globalThis.__controlUpdates.push(request);
   const hold=globalThis.__controlHold;
   // Test-only one-shot gate: park the next update only when it carries the exact target mask value.
   if(!hold||request?.adjustments?.masks?.find(mask=>mask.id===hold.maskId)?.brightness!==hold.brightness)return update(...args);
   globalThis.__controlHold=null;
   const held={updateIndex:globalThis.__controlUpdates.length-1,revision:request.revision,maskId:hold.maskId,brightness:hold.brightness};
   globalThis.__controlHeld=held;
   try{
    await new Promise(done=>{globalThis.__releaseControlUpdate=()=>{globalThis.__releaseControlUpdate=null;done();};});
    const result=await update(...args);globalThis.__controlSettled.push({...held,ok:true});return result;
   }catch(error){globalThis.__controlSettled.push({...held,ok:false,error:String(error)});throw error;}
   finally{globalThis.__controlHeld=null;}
  });
  dialog.showOpenDialog=async()=>({canceled:false,filePaths:paths});
 },files);
 await button('打开').click();await idle();if(count>1){await page.locator('.film-item').filter({hasText:basename(files[0])}).locator('.film-open').click();await idle();await button('选择全部').click();await expect(page.locator('.film-open[aria-pressed=true]')).toHaveCount(count);}
 return files;
}
async function run(name,test){
 try{await test();assert.deepEqual(errors,[]);checks.push(name);console.log('PASS',name);}
 catch(error){failures.push({name,error:String(error)});console.error('FAIL',name,String(error));if(page)await page.screenshot({path:join(work,name+'-failure.png')}).catch(()=>{});}
 finally{if(page)await page.mouse.up().catch(()=>{});if(app)await app.evaluate(()=>{globalThis.__controlHold=null;globalThis.__releaseControlUpdate?.();}).catch(()=>{});if(app)await closeElectron(app);app=null;page=null;}
}
try{
 execFileSync(resolve('build/qa-venv/bin/python'),['-c',`from PIL import Image
import sys
im=Image.new('RGB',(320,240));im.putdata([(50+x%100,60+y%90,80+(x+y)%80) for y in range(240) for x in range(320)]);im.save(sys.argv[1])`,join(work,'fixture.tif')]);
 fixtureHash=hash(readFileSync(join(work,'fixture.tif')));core=new EngineClient({cache:join(work,'fixture-core'),env:{OMP_NUM_THREADS:'2'}});
 const image=await core.call('open',{path:join(work,'fixture.tif'),sessionId:'control-fixture'});
 const mask={id:'existing-mask',name:'已有蒙版',type:'linear',enabled:true,inverted:false,initialized:true,feather:25,brightness:0,contrast:0,saturation:0,points:[],start:{x:.2,y:.2},end:{x:.8,y:.8}};
 const adjustments={...image.adjustments,exposure:0,masks:[mask]},composed=await core.call('compose',{path:join(work,'fixture.tif'),width:320,height:240,artProfile:image.artProfile,adjustments});
 template={adjustments,artProfile:composed.artProfile};await core.stop();core=null;
 await run('global-number-escape-redo',async()=>{
  const files=await launchCase('global-number-escape-redo');await number('曝光',.5);await button('撤销').click();await idle();const before=await snapshot();
  await input('曝光').fill('1.25');await idle();await input('曝光').press('Escape');await cancelled('曝光',0,before);await button('重做').click();await idle();await expect(input('曝光')).toHaveValue('0.5');
 });
 for(const count of [1,2])await run(`global-slider-escape-held-${count}`,async()=>{
  const files=await launchCase(`global-slider-escape-held-${count}`,count);await number('曝光',.5);await button('撤销').click();await idle();const before=await snapshot();
  await drag('曝光',{cancel:true});await cancelled('曝光',0,before);
  if(count>1){
   await page.locator('.film-item').filter({hasText:basename(files[1])}).locator('.film-open').click();await idle();await expect(input('曝光')).toHaveValue('0.35');await expect(page.locator('.document-title .dirty-dot')).toHaveCount(0);await expect(button('重做')).toBeEnabled();
   await page.locator('.film-item').filter({hasText:basename(files[0])}).locator('.film-open').click();await idle();await button('选择全部').click();
  }
  await button('重做').click();await idle();await expect(input('曝光')).toHaveValue('0.5');
  if(count>1){await page.locator('.film-item').filter({hasText:basename(files[1])}).locator('.film-open').click();await idle();await expect(input('曝光')).toHaveValue('0.5');}
 });
 await run('local-number-escape-omitted-redo',async()=>{
  const files=await launchCase('local-number-escape-omitted-redo');await maskPanel();await number('局部亮度',.5);await button('撤销').click();await idle();const before=await snapshot();assert(!Object.hasOwn(before.adjustments.masks[0],'tone'));
  const field=input('局部高光');await field.scrollIntoViewIfNeeded();await field.fill('21');await idle();await field.press('Escape');await cancelled('局部高光',0,before);
  const saved=await save(files[0].replace(/\.tif$/,'.xmp'));assert(!Object.hasOwn(saved.adjustments.masks[0],'tone'));await button('重做').click();await idle();await expect(input('局部亮度')).toHaveValue('0.5');
 });
 await run('in-flight cancel releases busy and restores pixels',async()=>{
  await launchCase('in-flight-cancel-releases-busy-restores-pixels');await maskPanel();
  const field=input('局部亮度'),target=1,next=.5,before=await snapshot();
  await expect(field).toBeVisible();await field.scrollIntoViewIfNeeded();await expect(field).toBeInViewport();await expect(field).toBeEnabled();await expect(field).toHaveValue('0');
  const maskId=before.adjustments.masks[0].id,expected={...before.adjustments,masks:before.adjustments.masks.map(mask=>mask.id===maskId?{...mask,brightness:target}:mask)},updatesBefore=await app.evaluate(()=>globalThis.__controlUpdates.length);
  // Arm a one-shot test-only hold keyed to this exact mask value before editing.
  await app.evaluate((_,hold)=>{globalThis.__controlHold=hold;},{maskId,brightness:target});
  try{
   await field.fill(String(target));
   // Leading single-flight dispatches immediately; wait until that update is parked before the real handler.
   await expect.poll(()=>app.evaluate(()=>globalThis.__controlHeld!==null),{timeout:15000}).toBe(true);
   const held=await app.evaluate(()=>({...globalThis.__controlHeld}));
   assert.equal(held.updateIndex,updatesBefore,'hold must capture the next image:update only');
   const heldRequest=await app.evaluate((_,index)=>globalThis.__controlUpdates[index],held.updateIndex);
   assert.equal(heldRequest.revision,held.revision);assert.deepEqual(heldRequest.adjustments,expected,'held request must be the canceled target snapshot, not another update');
   assert.equal(await app.evaluate(()=>globalThis.__controlSettled.length),0,'held update must not reach the real handler before release');
   // Held = leading update is in flight: draft shows target, busy is visible, but no frame for it was adopted.
   await expect(page.locator('.rendering')).toBeVisible();await expect(field).toBeFocused();await expect(field).toHaveValue(String(target));
   expect(await page.evaluate(revision=>window.__controlFrames.some(frame=>frame.kind==='fit'&&frame.revision===revision),held.revision)).toBe(false);
   expect(await pixels()).toBe(before.pixels);
   // Escape on the focused mask value input (kept enabled while busy): Panels finish -> rollback -> ControlEditContext.cancelEdit
   // -> useEditing.cancelEdit -> gesture branch restores the snapshot, ++revision and setBusy(false).
   await field.press('Escape');
   await expect(field).toHaveValue('0');
   // Restored snapshot must dispatch and settle while the canceled request is still parked; permanent busy would time out here.
   await idle();
   assert.equal(await app.evaluate(()=>typeof globalThis.__releaseControlUpdate),'function','canceled request must still be held while restored render settles');
   assert.equal(await app.evaluate(()=>globalThis.__controlSettled.length),0,'restored render must not wait for the held request');
   const restored=await page.evaluate(()=>{const frames=window.__controlFrames.filter(frame=>frame.kind==='fit');return {count:frames.length,revision:frames.at(-1)?.revision??0,url:frames.at(-1)?.url??''};});
   assert(restored.revision>held.revision,'restored snapshot must be rendered under a newer revision');
   assert.equal(await app.evaluate(()=>globalThis.__controlUpdates.length),updatesBefore+2,'Escape must dispatch the restored snapshot exactly once');
   const restoredRequest=await app.evaluate((_,index)=>globalThis.__controlUpdates[index],updatesBefore+1);
   assert.deepEqual(restoredRequest.adjustments,before.adjustments,'restored render must carry the complete pre-edit adjustments');
   expect(await pixels()).toBe(before.pixels);
   // Release the parked request; it reaches the real engine and publishes a late frame whose revision is already stale.
   await app.evaluate(()=>{const release=globalThis.__releaseControlUpdate;if(typeof release!=='function')throw new Error('held image:update release is missing');release();});
   await expect.poll(()=>app.evaluate((_,revision)=>globalThis.__controlSettled.some(entry=>entry.revision===revision),held.revision),{timeout:15000}).toBe(true);
   const settled=await app.evaluate((_,revision)=>globalThis.__controlSettled.find(entry=>entry.revision===revision),held.revision);
   assert.equal(settled.ok,true,'released request must settle without a handler error');
   await expect.poll(()=>page.evaluate(revision=>window.__controlFrames.some(frame=>frame.kind==='fit'&&frame.revision===revision),held.revision),{timeout:15000}).toBe(true);
   // Late frame is ignored: busy stays clear, controls/adjustments/pixels remain restored, canvas keeps the newer frame.
   await expect(page.locator('.rendering')).toBeHidden();await expect(page.locator('.status-dot.busy')).toHaveCount(0);await expect(page.locator('.error-banner')).toHaveCount(0);await expect(field).toBeEnabled();
   const after=await snapshot();
   assert.deepEqual(after.adjustments,before.adjustments,'Escape must restore the complete pre-edit adjustment object');
   assert.equal(after.pixels,before.pixels,'canvas pixels must return to the pre-cancel frame');
   await expect(field).toHaveValue('0');
   const stale=await page.evaluate(revision=>{const frame=window.__controlFrames.find(frame=>frame.kind==='fit'&&frame.revision===revision);return {url:frame?.url??'',shown:document.querySelector('canvas')?.dataset.frame??''};},held.revision);
   assert.notEqual(stale.url,restored.url);assert.equal(stale.shown,restored.url,'late frame must not replace the restored canvas');
   // A normal edit afterwards still dispatches, renders and repaints.
   await number('局部亮度',next);
   const edited=await snapshot();
   assert.equal(edited.adjustments.masks[0].brightness,next);assert.notEqual(edited.pixels,before.pixels,'post-cancel edit must repaint');
   await expect(page.locator('.rendering')).toBeHidden();await expect(page.locator('.error-banner')).toHaveCount(0);
  }finally{
   if(app)await app.evaluate(()=>{globalThis.__controlHold=null;globalThis.__releaseControlUpdate?.();}).catch(()=>{});
  }
 });
 await run('local-slider-escape-held-redo',async()=>{
  await launchCase('local-slider-escape-held-redo');await maskPanel();await number('局部亮度',.5);await button('撤销').click();await idle();const before=await snapshot();assert(!Object.hasOwn(before.adjustments.masks[0],'details'));
  await drag('局部纹理',{cancel:true});await cancelled('局部纹理',0,before);await button('重做').click();await idle();await expect(input('局部亮度')).toHaveValue('0.5');
 });
 for(const local of [false,true])await run(`${local?'local':'global'}-slider-one-history`,async()=>{
  await launchCase(`${local?'local':'global'}-slider-one-history`);if(local)await maskPanel();const label=local?'局部亮度':'曝光',before=await snapshot();await drag(label);const after=await snapshot(),value=await input(label).inputValue();expect(value).not.toBe('0');
  await button('撤销').click();await idle();await expect(input(label)).toHaveValue('0');expect(await pixels()).toBe(before.pixels);await expect(button('撤销')).toBeDisabled();
  await button('重做').click();await idle();await expect(input(label)).toHaveValue(value);expect(await pixels()).toBe(after.pixels);await expect(button('重做')).toBeDisabled();
 });
 console.log(JSON.stringify({checks,failures,errors}));if(failures.length)writeFileSync(join(work,'failure.json'),JSON.stringify({checks,failures,errors},null,2));assert.equal(failures.length,0,'Control gesture regressions');passed=true;
}finally{if(core)await core.stop();if(app)await closeElectron(app);if(passed)rmSync(work,{recursive:true,force:true});else console.error('Failure retained:',work);}
