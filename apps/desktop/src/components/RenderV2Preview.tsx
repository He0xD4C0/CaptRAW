import {useEffect,useRef,useState} from 'react';
import type {Adjustments} from '@captraw/contracts';
import type {CaptRAWAPIV2,DisplayColorSpaceV2} from '@captraw/contracts/render-v2';
import {RenderV2FrameClient,type RenderV2FrameBundle} from '../lib/renderV2FrameClient';
import {presentRenderV2Frame} from '../lib/renderV2LeaseImage';

const generations=new Map<string,number>();
function nextGeneration(sessionId:string):number{
  const next=Math.max(Date.now(),(generations.get(sessionId)??0)+1);
  generations.set(sessionId,next);
  return next;
}
function getApi():CaptRAWAPIV2|undefined{
  return (globalThis as unknown as {captrawV2?:CaptRAWAPIV2}).captrawV2;
}

interface Props{sessionId?:string;adjustments?:Adjustments;busy?:boolean;api?:CaptRAWAPIV2;displayColorSpace?:DisplayColorSpaceV2}

export function RenderV2Preview({sessionId,adjustments,busy,api:apiOverride,displayColorSpace='srgb'}:Props){
  const [available,setAvailable]=useState(false);
  const [loading,setLoading]=useState(false);
  const [shown,setShown]=useState('');
  const [error,setError]=useState('');
  const canvas=useRef<HTMLCanvasElement|null>(null);
  const clientRef=useRef<RenderV2FrameClient|null>(null);
  const requestId=useRef(0);

  useEffect(()=>{
    let active=true;
    const api=apiOverride??getApi();
    if(!api){setAvailable(false);return;}
    void api.status().then(status=>{if(active)setAvailable(status.available);})
      .catch(()=>{if(active)setAvailable(false);});
    return()=>{active=false;};
  },[apiOverride]);
  useEffect(()=>()=>{
    ++requestId.current;
    clientRef.current?.dispose();
    clientRef.current=null;
  },[]);
  useEffect(()=>{
    ++requestId.current;
    clientRef.current?.dispose();
    clientRef.current=null;
    setLoading(false);setShown('');setError('');
    if(canvas.current){canvas.current.width=0;canvas.current.height=0;}
  },[sessionId,displayColorSpace]);

  async function render(){
    const api=apiOverride??getApi(),target=canvas.current;
    if(!api||!sessionId||!adjustments||!target||loading)return;
    const req=++requestId.current;
    clientRef.current?.dispose();
    const client=new RenderV2FrameClient(api);
    clientRef.current=client;
    setLoading(true);setError('');setShown('');
    target.width=0;target.height=0;
    let bundle:RenderV2FrameBundle|undefined;
    let acknowledged=false;
    try{
      bundle=await client.request({sessionId,generation:nextGeneration(sessionId),
        adjustments:adjustments as unknown as Record<string,unknown>,
        view:{kind:'fit'},displayColorSpace});
      if(req!==requestId.current)return;
      const currentBundle=bundle;
      await presentRenderV2Frame(currentBundle,target,async value=>{
        if(req!==requestId.current)throw new Error('v2 预览请求已取消');
        await client.acknowledge(value);acknowledged=true;
        if(req!==requestId.current)throw new Error('v2 预览请求已取消');
      });
      if(req!==requestId.current)return;
      const base=currentBundle.leases.find(item=>item.lease.role==='base');
      setShown(`v2 fit 租约帧已绘制 · ${base?.lease.width??0} × ${base?.lease.height??0}`);
    }catch(failure){
      if(bundle&&!acknowledged)await client.acknowledge(bundle).catch(()=>{});
      if(req===requestId.current){
        target.width=0;target.height=0;
        setError(String(failure).replace(/^Error:\s*/,''));
      }
    }finally{
      if(req===requestId.current){
        setLoading(false);client.dispose();
        if(clientRef.current===client)clientRef.current=null;
      }
    }
  }

  if(!available)return null;
  return <section className="render-v2-preview" aria-label="Render v2 预览">
    <button type="button" disabled={loading||busy||!sessionId||!adjustments}
      onClick={()=>void render()}>
      {loading?'正在获取 v2 帧…':'生成 v2 预览'}
    </button>
    {shown&&<span role="status">{shown}</span>}
    {error&&<span role="alert">{error}</span>}
    <canvas key={displayColorSpace} ref={canvas} aria-label="v2 租约帧预览"/>
  </section>;
}
