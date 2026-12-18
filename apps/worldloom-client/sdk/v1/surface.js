// worldloom.surface/1. Modules own their subtree, subscriptions and input.
// Hosts own the transport, current identity, navigation and lifecycle.
export class SurfaceHost {
  #bar;
  #caller;
  #entry;
  #definitions=[];
  #events=null;
  #pending=null;
  #tree=null;
  #projection=null;
  #openedFor=null;
  #mounted=null;
  #session=null;
  #previousFocus=null;
  #disabled=false;
  constructor(bar,caller) {
    this.#bar=bar;
    this.#caller=caller;
    caller.signal?.addEventListener("abort",()=>this.dispose(),{once:true});
  }
  get opened() {return Boolean(this.#tree);}
  canLeave() {return !this.busy && this.#mounted?.canLeave?.()!==false;}
  get busy() {return Boolean(this.#pending || this.#session?.busy?.() || this.#mounted?.busy?.());}

  update(projection,key,showDefault=false) {
    this.#projection=projection;
    const entries=[];
    for (const view of projection?.views||[]) for (const panel of view.panels||[]) {
      const spec=panel.options?.surface;
      if (!spec || spec.modes && !spec.modes.includes(this.#caller.mode)) continue;
      const source=projection.surfaces?.find(binding=>binding.extension===spec.extension &&
        binding.id===spec.id && binding.api==="worldloom.surface/1");
      if (!source || !/^[a-z][a-z0-9_.-]*@\d+\.\d+\.\d+$/.test(source.extension) ||
          !/^(?:[a-zA-Z0-9_-]+\/)*[a-zA-Z0-9_.-]+\.js$/.test(source.module)) continue;
      entries.push({key:view.id+"/"+entries.length,title:spec.title||panel.title||view.title,
        spec,module:"/play/extensions/"+source.extension+"/"+source.module});
    }
    this.#definitions=entries;
    this.#bar.hidden=!entries.length;
    this.#bar.replaceChildren(...entries.map(entry=>{
      const open=document.createElement("button");
      open.textContent=entry.title;
      open.type="button";
      open.className=this.#caller.mode==="edit"?"btn":"bare";
      open.disabled=this.#disabled;
      open.onclick=()=>this.show(entry);
      return open;
    }));
    if (this.#entry && !entries.some(entry=>entry.key===this.#entry.key && entry.module===this.#entry.module)) {
      this.dispose();
      return;
    }
    this.#events?.dispatchEvent(new Event("change"));
    const first=entries.find(e=>e.spec.primary);
    if (showDefault && key && key!==this.#openedFor && first) {
      this.#openedFor=key;
      queueMicrotask(()=>{if (!this.#disabled && this.#definitions.includes(first)) this.show(first);});
    }
  }

  disable(disabled) {
    this.#disabled=disabled;
    for (const button of this.#bar.children) button.disabled=disabled;
  }

  async show(entry) {
    if (this.#pending || this.#tree || this.#disabled || this.#caller.signal?.aborted) return;
    const owner=this.#caller;
    const control=this.#pending=new AbortController();
    try {
      const module=await import(entry.module);
      if (control.signal.aborted || this.#disabled || !this.#definitions.some(
        item=>item.module===entry.module && item.key===entry.key)) return;
      if (typeof module.mount!=="function") throw Error("作品视图没有提供 mount 入口");
      this.#events=new EventTarget();
      const root=this.#tree=document.createElement("div");
      root.setAttribute("role","region");
      root.setAttribute("aria-label",entry.title);
      root.dataset.workSurface=entry.key;
      Object.assign(root.style,{position:"fixed",inset:"0",zIndex:"1000",isolation:"isolate"});
      this.#previousFocus=document.activeElement;
      document.body.append(root);
      this.#entry=entry;
      this.lifetime=control;
      const session=this.#session=owner.begin?.(control.signal)||owner;
      const api=workload(session,control.signal,owner.notify);
      const context=Object.freeze({
        api:"worldloom.surface/1",mode:owner.mode,root,signal:control.signal,
        options:structuredClone(entry.spec.config||{}),
        projection:()=>this.#projection,events:this.#events,
        revision:()=>session.revision(),
        sample:api.sample,
        workload:()=>workload(session,control.signal,owner.notify),
        grid:api.grid,pages:api.pages,
        save:session.save?.bind(session),act:session.act?.bind(session),
        definition:session.definition?.bind(session),define:session.define?.bind(session),
        close:async()=>{if (this.lifetime===control) await this.close();},roles:async()=>{if (this.lifetime===control) await this.close("roles");},
        notify:owner.notify,
      });
      const mounted=await module.mount(context);
      if (control.signal.aborted) {mounted?.dispose?.();return;}
      this.#mounted=mounted;
    } catch (e) {
      if (!control.signal.aborted) {
        this.dispose();
        owner.notify(e.message||"无法打开作品视图",true);
      }
    } finally {
      if (this.#pending===control) this.#pending=null;
    }
  }

  async close(reason="return") {
    if (!this.opened || !this.canLeave()) return;
    this.dispose();
    await this.#caller.onClose?.(reason);
  }
  dispose() {
    this.#pending?.abort();
    this.lifetime?.abort();
    try {this.#mounted?.dispose?.();}
    finally {
      this.#tree?.remove();
      this.#session=this.#mounted=this.#tree=this.#events=this.#entry=this.#pending=this.lifetime=null;
      this.#previousFocus?.focus?.({preventScroll:true});
      this.#previousFocus=null;
    }
  }
  reset() {
    this.dispose();
    this.#openedFor=null;
    this.update(null);
  }
}

function join(parent,child) {return child?AbortSignal.any([parent,child]):parent;}

// One view can use independent workloads for presentation and commit reads.
// A lease is never shared by a retired generation and a new one.
function workload(session,lifetime,notify) {
  let current=null,sequence=0;
  function stopTimers(group) {
    clearInterval(group.pulse);
    clearTimeout(group.idleTimer);
    group.pulse=group.idleTimer=null;
  }
  async function issue(group,op,id=++sequence) {
    if (!group) return;
    const query={workload:{group:group.id,op,sequence:String(id)}};
    for (let attempt=0;attempt<3;++attempt) {
      if (op!=="release" && current!==group) return;
      try {
        await session.sample(query,AbortSignal.timeout(5000),false);
        return;
      } catch (error) {
        const permanent=error.status>=400 && error.status<500 && ![408,429].includes(error.status);
        if (attempt===2 || permanent) {
          if (!lifetime.aborted && op!=="release") notify?.(error.message||"读取控制请求未完成",true);
          return;
        }
        await new Promise(resolve=>setTimeout(resolve,150*(1<<attempt)));
      }
    }
  }
  function release() {
    const group=current;
    if (!group) return;
    current=null;
    stopTimers(group);
    group.abort.abort();
    group.pending.clear();
    void issue(group,"release");
  }
  function acquire() {
    if (current && current.pending.size===0 && Date.now()>=current.expires) release();
    if (!current) current={id:crypto.randomUUID(),abort:new AbortController(),pending:new Map()};
    clearTimeout(current.idleTimer);
    return current;
  }
  lifetime.addEventListener("abort",release,{once:true});
  window.addEventListener("pagehide",release,{signal:lifetime});
  async function read(query,signal,priority="normal",binary=true,retry=true) {
    const user=join(lifetime,signal);
    user.throwIfAborted();
    const group=acquire(),id=++sequence;
    const combined=join(group.abort.signal,user);
    const work={group:group.id,op:"read",priority,sequence:String(id)};
    const abort=()=>{if (current===group) void issue(group,"cancel",id);};
    group.pending.set(id,signal);
    group.pulse??=setInterval(()=>{if (group.pending.size) void issue(group,"renew");},20000);
    combined.addEventListener("abort",abort,{once:true});
    try {
      const response=await session.sample({workload:work,read:query},combined,binary);
      combined.throwIfAborted();
      return response;
    } catch (error) {
      if (!retry || error.code!=="workload_expired" || combined.aborted) throw error;
      // Only reads are replayable. Parallel expired reads join the same new group.
      if (current===group) {current=null;stopTimers(group);}
      return read(query,signal,priority,binary,false);
    } finally {
      combined.removeEventListener("abort",abort);
      group.pending.delete(id);
      if (!group.pending.size) {
        stopTimers(group);
        if (current===group) {
          group.expires=Date.now()+45000;
          group.idleTimer=setTimeout(()=>{if (current===group && !group.pending.size) release();},45000);
        }
      }
    }
  }
  async function* scan({entity,field,first,last,stride=1,run=1,slots,limit=4096},signal,priority="normal") {
    let page=first,slot=0;
    const revision=String(session.revision());
    while (page<=last) {
      const pages={first,last,stride,run,page,slot,limit,slots};
      const data=await read({entity,field,pages},signal,priority);
      if (revision!==String(session.revision())) throw new DOMException("资源修订已更新","InvalidStateError");
      if (!(data instanceof ArrayBuffer) || data.byteLength%16) throw Error("资源记录不完整");
      if (!data.byteLength) break;
      const view=new DataView(data);
      page=view.getUint32(view.byteLength-16,true);
      slot=view.getUint32(view.byteLength-12,true)+1;
      if (slot===4294967296) {page++;slot=0;}
      const lastBlock=view.byteLength<limit*16;
      yield view;
      if (lastBlock) break;
    }
  }
  async function pages({entity,field,pages:ids},signal,priority) {
    const list=Array.from(new Set(ids)).sort((a,b)=>a-b);
    const rows=new Map(),revision=String(session.revision());
    for (let i=0;i<list.length;) {
      const first=list[i++];
      while (i<list.length && list[i]===list[i-1]+1) i++;
      for await (const view of scan({entity,field,first,last:list[i-1]},signal,priority)) {
        if (revision!==String(session.revision())) throw new DOMException("资源修订已更新","InvalidStateError");
        decodeRows(view.buffer,rows);
      }
    }
    return rows;
  }
  return Object.freeze({
    sample:(query,signal,priority)=>read(query,signal,priority,false),
    async grid(query,signal,priority) {return gridResult(query,await read(query,signal,priority));},
    pages,scan,
    promote(signal) {
      if (current) for (const [id,target] of current.pending)
        if (signal===target) void issue(current,"promote",id);
    },
    idle:()=>issue(current,"idle"),compact:()=>issue(current,"compact"),release
  });
}

function gridResult(query,buffer) {
  const values=decodeGrid(buffer);
  if (query.region.columns*query.region.rows!==values.length) throw Error("收到的空间网格长度不一致");
  return {layer:{id:query.layer},values,region:query.region};
}

function decodeGrid(buffer) {
  if (!(buffer instanceof ArrayBuffer) || buffer.byteLength%8) throw Error("网格数据不完整");
  if (new Uint8Array(new Uint16Array([1]).buffer)[0]) return new Float64Array(buffer);
  const bytes=new DataView(buffer);
  return Float64Array.from({length:buffer.byteLength/8},(_,i)=>bytes.getFloat64(i*8,true));
}

function decodeRows(buffer,result=new Map()) {
  if (!(buffer instanceof ArrayBuffer) || buffer.byteLength%16) throw Error("分页数据不完整");
  const rows=new DataView(buffer);
  for (let i=0;i<buffer.byteLength;i+=16) {
    const page=rows.getUint32(i,true),slot=rows.getUint32(i+4,true);
    let values=result.get(page);
    if (!values) result.set(page,values=new Map());
    values.set(slot,Number(rows.getBigInt64(i+8,true)));
  }
  return result;
}

export async function readField(endpoint,token,identity,query,signal,binary) {
  const response=await fetch(endpoint,{method:"POST",headers:{"Content-Type":"application/json",
    Authorization:"Bearer "+token},credentials:"omit",cache:"no-store",redirect:"error",
    keepalive:Boolean(query.workload && query.workload.op!=="read"),
    body:JSON.stringify({...identity,query,...(binary?{format:"binary"}:{})}),signal});
  if (binary && response.ok && response.headers.get("content-type")?.startsWith("application/octet-stream"))
    return response.arrayBuffer();
  const result=await response.json();
  if (!response.ok || !result.ok) {
    const error=Error(result.error?.message||result.error||"无法读取作品资源");
    error.status=response.status;
    error.code=result?.code||result?.error?.code;
    throw error;
  }
  return result;
}
