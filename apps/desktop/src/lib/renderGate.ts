export type RenderGateDecision='clear'|'wait'|'skip'|'dispatch';

export type RenderGateInput={
  alreadyRendered:boolean;
  busy:boolean;
  signature:string;
  dispatchedSignature:string;
};

// Pure decision for the workbench render effect.
// - clear: the active snapshot is already rendered, so forget the dispatched signature.
// - wait: a render is in flight; leave the signature alone and rerun when busy clears.
// - skip: this exact snapshot was already dispatched and has not rendered yet.
// - dispatch: send this snapshot and record its signature.
export function renderGate({alreadyRendered,busy,signature,dispatchedSignature}:RenderGateInput):RenderGateDecision{
  if(alreadyRendered)return 'clear';
  if(busy)return 'wait';
  if(dispatchedSignature===signature)return 'skip';
  return 'dispatch';
}

export type FrameGateDecision='accept'|'drop'|'release';
export type FrameGateInput={
  request:{revision:number;signature:string}|undefined;
  desiredSignature:string;
  frameRevision:number;
  frameKind:string;
};

// A preview belongs to the signature recorded when its revision was dispatched.
// If the user has since moved to another snapshot, do not paint the old frame:
// release the busy wait for a fit frame so the render effect can send the
// current snapshot; a stale detail frame is dropped without releasing busy.
export function frameGate({request,desiredSignature,frameRevision,frameKind}:FrameGateInput):FrameGateDecision{
  if(!request||request.revision!==frameRevision)return 'drop';
  if(request.signature===desiredSignature)return 'accept';
  return frameKind==='detail'?'drop':'release';
}

export type ErrorGateDecision='ignore'|'show'|'show-release';
export type ErrorGateInput={
  attributed:boolean;
  errorSessionId?:string;
  errorRevision?:number;
  activeSessionId:string;
  currentRevision:number;
};

// Errors without request attribution belong to other Shell/main-process work:
// display them but never release a render that may still be in flight.
// Attributed Core errors are accepted only while their session/revision is
// still current; a current attributed error is terminal for that request and
// may release busy. Stale-session/stale-revision errors are ignored.
export function errorGate({attributed,errorSessionId,errorRevision,activeSessionId,currentRevision}:ErrorGateInput):ErrorGateDecision{
  if(!attributed)return 'show';
  if(errorSessionId!==activeSessionId||errorRevision!==currentRevision)return 'ignore';
  return 'show-release';
}
