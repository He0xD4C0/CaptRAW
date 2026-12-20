import test from 'node:test';
import assert from 'node:assert/strict';
import {errorGate,frameGate,renderGate} from '../../apps/desktop/src/lib/renderGate.ts';

// Mirrors the signature built by useWorkbench.ts:
// [document id, image id, profile id, adjustments, mask id, luminance, color sampling].
const signature=({id='doc-1',imageId='image-1',profileId=0,adjustments={exposure:0},maskId=null,luminance=0,colorSampling='srgb'}={})=>
  JSON.stringify([id,imageId,profileId,adjustments,maskId,luminance,colorSampling]);

const gate=(overrides={})=>renderGate({
  alreadyRendered:false,
  busy:false,
  signature:signature(),
  dispatchedSignature:'',
  ...overrides,
});

test('idle workbench dispatches immediately',()=>{
  assert.equal(gate(),'dispatch');
  assert.equal(gate({signature:signature({adjustments:{exposure:0.25}}),dispatchedSignature:signature()}),'dispatch');
});

test('busy workbench waits and leaves the in-flight signature untouched',()=>{
  const current=signature();
  // A newer snapshot while busy must wait for the in-flight render to settle.
  assert.equal(gate({busy:true,signature:signature({adjustments:{exposure:0.5}}),dispatchedSignature:current}),'wait');
  // Even when the snapshot equals the dispatched one, busy wins over skip.
  assert.equal(gate({busy:true,signature:current,dispatchedSignature:current}),'wait');
});

test('already rendered clears even while busy or matching the dispatched signature',()=>{
  const current=signature();
  assert.equal(gate({alreadyRendered:true}),'clear');
  assert.equal(gate({alreadyRendered:true,busy:true}),'clear');
  assert.equal(gate({alreadyRendered:true,signature:current,dispatchedSignature:current}),'clear');
});

test('same signature skips duplicate dispatch',()=>{
  const current=signature();
  assert.equal(gate({signature:current,dispatchedSignature:current}),'skip');
});

test('different signature dispatches even when a previous signature is recorded',()=>{
  const previous=signature();
  assert.equal(gate({signature:signature({adjustments:{exposure:0.25}}),dispatchedSignature:previous}),'dispatch');
});

test('updated inputs dispatch again once the workbench is idle',()=>{
  const dispatched=signature();
  for(const updated of [
    signature({adjustments:{exposure:0.25}}),
    signature({maskId:'mask-1'}),
    signature({luminance:1}),
    signature({colorSampling:'display-p3'}),
    signature({profileId:2}),
    signature({imageId:'image-2'}),
    signature({id:'doc-2'}),
  ]){
    assert.notEqual(updated,dispatched);
    assert.equal(gate({signature:updated,dispatchedSignature:dispatched}),'dispatch');
  }
});

test('recorded signature lifecycle skips races and retries, then clears after render',()=>{
  let dispatchedSignature='';
  const step=(overrides={})=>{
    const state={alreadyRendered:false,busy:false,signature:signature(),...overrides};
    const decision=renderGate({...state,dispatchedSignature});
    if(decision==='clear')dispatchedSignature='';
    else if(decision==='dispatch')dispatchedSignature=state.signature;
    return decision;
  };

  // Idle: the first snapshot is sent and remembered.
  assert.equal(step(),'dispatch');
  assert.equal(dispatchedSignature,signature());

  // Preview event (busy=false) before the RPC continuation stores rendered.current: no duplicate.
  assert.equal(step({signature:signature()}),'skip');
  // A failed request settles without rendering: no automatic retry loop for the same inputs.
  assert.equal(step({signature:signature()}),'skip');

  // New input while the first request is in flight: wait, keeping the in-flight signature.
  const latest=signature({adjustments:{exposure:0.5}});
  assert.equal(step({busy:true,signature:latest}),'wait');
  assert.equal(dispatchedSignature,signature());

  // Busy clears: the latest input is dispatched and remembered.
  assert.equal(step({busy:false,signature:latest}),'dispatch');
  assert.equal(dispatchedSignature,latest);
  assert.equal(step({signature:latest}),'skip');

  // Frame settled with the latest snapshot: clear, even if busy is still reported.
  assert.equal(step({alreadyRendered:true,busy:true,signature:latest}),'clear');
  assert.equal(dispatchedSignature,'');

  // After clearing, the same snapshot is dispatched again if the effect runs while not rendered.
  assert.equal(step({signature:latest}),'dispatch');
});

test('decision depends only on its inputs and does not mutate them',()=>{
  const state=Object.freeze({alreadyRendered:false,busy:false,signature:'next',dispatchedSignature:'previous'});
  assert.equal(renderGate(state),'dispatch');
  assert.deepEqual(state,{alreadyRendered:false,busy:false,signature:'next',dispatchedSignature:'previous'});
});

test('frameGate accepts only frames whose snapshot is still the desired one',()=>{
  const request={revision:7,signature:'B'};
  assert.equal(frameGate({request,desiredSignature:'B',frameRevision:7,frameKind:'fit'}),'accept');
  assert.equal(frameGate({request:undefined,desiredSignature:'B',frameRevision:7,frameKind:'fit'}),'drop');
  assert.equal(frameGate({request,desiredSignature:'C',frameRevision:7,frameKind:'fit'}),'release');
  assert.equal(frameGate({request,desiredSignature:'C',frameRevision:7,frameKind:'detail'}),'drop');
  assert.equal(frameGate({request,desiredSignature:'B',frameRevision:8,frameKind:'fit'}),'drop');
  assert.equal(frameGate({request,desiredSignature:'C',frameRevision:8,frameKind:'fit'}),'drop');
  assert.equal(frameGate({request,desiredSignature:'C',frameRevision:8,frameKind:'detail'}),'drop');
});

test('stale fit frames release busy without being accepted; stale detail frames only drop',()=>{
  // This models: dispatch B at revision 7, user edits to C while busy, then B
  // arrives. The fit frame must not be painted; busy clears and the effect can
  // dispatch C (different signature) at the next revision.
  const state={busy:true,dispatchedSignature:'B',desired:'C'};
  const result=frameGate({request:{revision:7,signature:'B'},desiredSignature:state.desired,frameRevision:7,frameKind:'fit'});
  assert.equal(result,'release');
  state.busy=false;
  assert.equal(renderGate({alreadyRendered:false,busy:state.busy,signature:'C',dispatchedSignature:state.dispatchedSignature}),'dispatch');
  // A detail frame of the same stale request never releases the busy flag.
  assert.equal(frameGate({request:{revision:7,signature:'B'},desiredSignature:'C',frameRevision:7,frameKind:'detail'}),'drop');
});

test('errorGate never releases busy for unattributed or stale Core errors',()=>{
  // Main-process/menu/license errors carry no render attribution: show only.
  assert.equal(errorGate({attributed:false,activeSessionId:'image-1',currentRevision:4}),'show');
  // A current Core error is terminal for the current render request.
  assert.equal(errorGate({attributed:true,errorSessionId:'image-1',errorRevision:4,activeSessionId:'image-1',currentRevision:4}),'show-release');
  // Errors from an older revision or another session must not disturb busy.
  assert.equal(errorGate({attributed:true,errorSessionId:'image-1',errorRevision:3,activeSessionId:'image-1',currentRevision:4}),'ignore');
  assert.equal(errorGate({attributed:true,errorSessionId:'image-0',errorRevision:4,activeSessionId:'image-1',currentRevision:4}),'ignore');
  // A partial attribution is never treated as current/unattributed.
  assert.equal(errorGate({attributed:true,errorSessionId:'image-1',errorRevision:undefined,activeSessionId:'image-1',currentRevision:4}),'ignore');
  assert.equal(errorGate({attributed:true,errorSessionId:undefined,errorRevision:4,activeSessionId:'image-1',currentRevision:4}),'ignore');
});
