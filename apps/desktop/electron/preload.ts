import { contextBridge, ipcRenderer, webUtils } from 'electron';
import type { CaptRAWAPI } from '@captraw/contracts';
import type { CaptRAWAPIV2 } from '@captraw/contracts/render-v2';
const invoke=async(channel:string,...args:unknown[])=>{
  try{return await ipcRenderer.invoke(channel,...args);}
  catch(error){const message=error instanceof Error?error.message:String(error);throw new Error(message.replace(/^Error invoking remote method '[^']+': (?:Error(?: \[[^\]]+\])?: )?/,''));}
};
const api: CaptRAWAPI = {
  autoPerspective:request=>invoke('image:auto-perspective',request),
  cancelAutoPerspective:id=>invoke('image:auto-perspective-cancel',id),
  importInputProfile:sessionId=>invoke('profiles:import',sessionId),listInputProfiles:()=>invoke('profiles:list'),inspectInputProfile:reference=>invoke('profiles:inspect',reference),
  listPresets:()=>invoke('presets:list'),createPreset:input=>invoke('presets:create',input),
  updatePreset:(id,input)=>invoke('presets:update',{id,input}),renamePreset:(id,name,group)=>invoke('presets:rename',{id,name,group}),
  deletePreset:id=>invoke('presets:delete',id),importPreset:()=>invoke('presets:import'),exportPreset:id=>invoke('presets:export',id),
  applyPreset:(id,target)=>invoke('presets:apply',{id,target}),
  applyPresets:request=>invoke('presets:apply-many',request),
  previewPreset:request=>invoke('presets:preview',request),
  cancelPresetPreview:()=>invoke('presets:preview-cancel'),
  createISOPreset:input=>invoke('presets:create-iso',input),
  favoritePreset:(id,favorite)=>invoke('presets:favorite',{id,favorite}),
  duplicatePreset:(id,name,group)=>invoke('presets:duplicate',{id,name,group}),
  listPresetPacks:()=>invoke('presets:packs'),
  beginObject:(sessionId,adjustments,artProfile)=>invoke('object:begin',{sessionId,adjustments,artProfile}),
  prepareBrush:request=>invoke('brush:prepare',request),
  cancelBrush:id=>invoke('brush:cancel',id),
  predictObject:(id,prompts,box)=>invoke('object:predict',{id,prompts,box}),
  predictPersonParts:id=>invoke('object:parts',id),
  predictSemanticMasks:id=>invoke('object:semantic',id),
  predictSkyMask:id=>invoke('object:sky',id),
  commitObject:(id,revision,index)=>invoke('object:commit',{id,revision,index}),
  commitPersonPart:(id,revision,part)=>invoke('object:commit-part',{id,revision,part}),
  commitSemanticMask:(id,revision,part)=>invoke('object:commit-semantic',{id,revision,part}),
  commitSkyMask:(id,revision)=>invoke('object:commit-sky',{id,revision}),
  cancelObject:id=>invoke('object:cancel',id),
  exportBatch:request=>invoke('images:export',request),
  synchronize:request=>invoke('images:synchronize',request),
  cancelSynchronize:()=>invoke('images:synchronize-cancel'),
  parametricCurve: settings=>invoke('curve:parametric',settings),
  chooseFiles: () => invoke('files:choose'),
  droppedFiles: files => files.map(file => webUtils.getPathForFile(file)),
  open: (path,expectedSource) => invoke('image:open', path,expectedSource),
  update: (sessionId, revision, adjustments, artProfile, maskId, luminance, colorSampling) => invoke('image:update', { sessionId, revision, adjustments, artProfile, maskId, luminance, colorSampling }),
  previewOutput:(sessionId,revision,colorSpace)=>invoke('image:output-preview',{sessionId,revision,colorSpace}),
  viewport: (sessionId, revision, x, y, width, height) => invoke('image:viewport', { sessionId, revision, x, y, width, height }),
  coordinates:(sessionId,revision,from,to,points,referenceAngle,geometryReference)=>invoke('image:coordinates',{sessionId,revision,from,to,points,referenceAngle,geometryReference}),
  repairSource:request=>invoke('image:repair-source',request),
  straighten:(sessionId,revision,start,end)=>invoke('image:straighten',{sessionId,revision,start,end}),
  sampleColor:(sessionId,revision,start,end)=>invoke('image:color-sample',{sessionId,revision,start,end}),
  sampleLuminance:(sessionId,revision,start,end)=>invoke('image:luminance-sample',{sessionId,revision,start,end}),
  sampleCurve:request=>invoke('image:curve-sample',request),
  cancelCurveSample:id=>invoke('image:curve-sample-cancel',id),
  whiteBalance:(sessionId,request)=>invoke('image:white-balance',{sessionId,request}),
  comparison:(sessionId,revision,settings,linearPreview,monitorSpace)=>invoke('comparison:update',{sessionId,revision,settings,linearPreview,monitorSpace}),
  comparisonViewport:(sessionId,revision,x,y,width,height)=>invoke('comparison:viewport',{sessionId,revision,x,y,width,height}),
  save: (session, artProfile) => invoke('recipe:save', { session, artProfile }),
  saveSelected:request=>invoke('recipes:save',request),
  saveSession:request=>invoke('session:save',request),
  saveSessionAs:request=>invoke('session:save-as',request),
  forgetSession:sessionId=>invoke('session:forget',sessionId),
  confirmDiscardSession:names=>invoke('session:confirm-discard',names),
  cancelSave:()=>invoke('recipes:cancel'),
  export: request => invoke('image:export', request),
  cancel: () => invoke('job:cancel'),
  close: () => invoke('image:close'),
  confirmClose:name=>invoke('document:confirm-close',name),
  setDirty:paths=>invoke('documents:dirty',paths),
  onEvent: listener => {
    const handler = (_: unknown, event: Parameters<typeof listener>[0]) => listener(event);
    ipcRenderer.on('engine:event', handler); return () => ipcRenderer.removeListener('engine:event', handler);
  }
};
contextBridge.exposeInMainWorld('captraw', api);
const apiV2: CaptRAWAPIV2 = {
  status:()=>invoke('render-v2:status'),
  submitIntent:intent=>invoke('render-v2:intent',intent),
  onEvent:listener=>{
    const handler=(_event:unknown,event:Parameters<typeof listener>[0])=>listener(event);
    ipcRenderer.on('render-v2:event',handler);
    return()=>ipcRenderer.removeListener('render-v2:event',handler);
  },
  ackLease:lease=>invoke('render-v2:ack',lease),
};
contextBridge.exposeInMainWorld('captrawV2', apiV2);
