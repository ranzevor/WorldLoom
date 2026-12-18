const parts=[
  ["tick","刻度"],["cycle","周期序号"],["position","周期位置"],["period","周期长度"],["phase","时段标识"],
  ["ordinal","时段序号"],["elapsed","段内位置"],["length","时段长度"],["ratio","周期进度"],
  ["phase_ratio","时段进度"],["entered","进入时段"],["changed","刻度改变"]
];

function add(p,tag,text,cls) {
  const node=document.createElement(tag);
  if (text!==undefined) node.textContent=text;
  if (cls) node.className=cls;
  p.append(node);
  return node;
}
const box=p=>add(p,"div",undefined,"agent-item");
const line=p=>add(p,"div",undefined,"agent-grid");
const note=(p,msg)=>add(p,"p",msg,"wl-hint");
function edit(p,title,value,number=false) {
  const field=add(add(p,"label",title),"input");
  if (number) {
    field.type="number";field.step=1;
  }
  field.value=value??"";
  const read=()=>{
    if (!field.value.trim() || number && !Number.isSafeInteger(field.valueAsNumber)) {
      field.focus();throw Error("请填写"+title+(number?"，需要精确整数。":"。"));
    }
    return number?field.valueAsNumber:field.value.trim();
  };
  read.element=field;
  return read;
}
function select(p,title,rows,key) {
  const field=add(add(p,"label",title),"select");
  field.append(...rows.map(([id,label])=>new Option(label,id)));
  if (rows.some(([id])=>id===key)) field.value=key;
  return field;
}
function command(p,title,run,primary=false) {
  const control=add(p,"button",title,primary?"btn btn-primary":"wl-text-btn");
  control.type="button";
  control.onclick=run;
  return control;
}
function idOf(read,prior) {
  const name=read();
  if (!/^[a-zA-Z0-9_.-]{1,64}$/.test(name) || prior.has(name)) {
    read.element.focus();
    throw Error("标识需要唯一，可用英文、数字、下划线、连字符和点。");
  }
  return name;
}
function remap(proposal,from,to,renamed) {
  const port=source=>{
    if (typeof source!=="string") return source;
    const before=source.startsWith("before:")?"before:":"";
    const key=source.slice(before.length);
    return key.startsWith("clock:"+from+":")?before+"clock:"+to+":"+key.slice(7+from.length):source;
  };
  const timing=schedule=>{
    if (schedule?.domain!==from) return;
    schedule.domain=to;
    if (schedule.phase && renamed.has(schedule.phase)) schedule.phase=renamed.get(schedule.phase);
  };
  const graph=program=>{
    if (!program) return;
    for (const row of [...program.bindings||[],...program.layers||[],...program.constraints||[]]) {
      row.inputs=row.inputs.map(port);
      if (row.guard) row.guard=port(row.guard);
      timing(row.schedule);
    }
  };
  for (const trigger of [proposal,...proposal.actions||[]]) {
    graph(trigger.computation);
    for (const change of trigger.population||[]) {
      graph(change.computation);
      timing(change);
    }
  }
  for (const item of proposal.laws||[]) timing(item.schedule);
  for (const role of proposal.gameplay?.roles||[]) for (const task of role.directives||[]) timing(task.schedule);
  graph(proposal.semantics);
  for (const domain of proposal.clock?.domains||[]) if (domain.parent===from) domain.parent=to;
}

export function separateWindows(left,right) {
  if ((left?.domain||"")!==(right?.domain||"")) return false;
  if (left?.phase && right?.phase && left.phase!==right.phase) return true;
  let a=left?.every||1,b=right?.every||1;
  while (b) [a,b]=[b,a%b];
  return ((left?.offset||0)-(right?.offset||0))%a!==0;
}

export function triggerWindow(parent,domains,entry) {
  const pane=add(parent,"details",undefined,"compose-group");
  add(pane,"summary","时间条件"+(entry.schedule?" · 已设置":""));
  const row=line(pane);
  const rate=edit(row,"刻度间隔",entry.schedule?.every??1,true);
  const offset=edit(row,"偏移",entry.schedule?.offset??0,true);
  rate.element.min=1;
  rate.element.max=4294967295;
  offset.element.min=0;
  const time=timeWindow(pane,domains,entry.schedule);
  const change=()=>{
    const selected=time.read();
    const step=rate.element.valueAsNumber,delay=offset.element.valueAsNumber;
    offset.element.max=Number.isInteger(step)?Math.max(0,step-1):0;
    if (step!==1 || delay!==0 || selected.domain) entry.schedule={every:step,offset:delay,...selected};
    else delete entry.schedule;
    pane.firstChild.textContent="时间条件"+(entry.schedule?" · 已设置":"");
  };
  pane.addEventListener("change",change);
  pane.addEventListener("input",change);
}

export function clockPorts(domains=[],typed=true,boolean=false) {
  return domains.flatMap(domain=>parts.filter(([id])=>{
    if (boolean) return id==="entered" || id==="changed";
    return typed || !["phase","ratio","phase_ratio"].includes(id);
  }).map(([id,title])=>["clock:"+domain.id+":"+id,domain.title+" · "+title]));
}
export function clockName(domains,name) {
  const [,id,metric]=name.split(":");
  const axis=domains?.find(row=>row.id===id);
  return (axis?.title||id)+" · "+(parts.find(([key])=>key===metric)?.[1]||metric);
}

export function timeWindow(parent,domains=[],initial) {
  const host=box(parent);
  host.hidden=!domains.length && !initial?.domain;
  const dimension=select(host,"基准时间",[["","世界时间"],...domains.map(d=>[d.id,d.title])]);
  const filters=line(host);
  const event=select(filters,"触发时机",[["sample","每次采样"],["tick","刻度改变"],["cycle","进入新周期"],["phase","进入时段"]]);
  const phase=select(filters,"限定时段",[["","任意时段"]]);
  const refresh=()=>{
    filters.hidden=!dimension.value;
    const domain=domains.find(d=>d.id===dimension.value);
    phase.replaceChildren(new Option("任意时段",""),...(domain?.phases||[]).map(part=>new Option(part.title,part.id)));
    phase.parentElement.hidden=phase.options.length<2;
  };
  const set=source=>{
    dimension.value=source?.domain||"";
    refresh();
    phase.value=source?.phase||"";
    event.value=source?.event||"sample";
  };
  dimension.onchange=refresh;
  set(initial);
  return {set,read:()=>dimension.value?{domain:dimension.value,event:event.value,...(phase.value?{phase:phase.value}:{})}:{}};
}

function rate(parent,prior={}) {
  const clock=line(parent);
  const at=edit(clock,"上游起点",prior.at??0,true),origin=edit(clock,"本地起点",prior.origin??0,true);
  const speed=line(parent);
  const n=edit(speed,"本地变化量",prior.numerator??1,true),d=edit(speed,"经过的上游刻度",prior.denominator??1,true);
  return ()=>{
    if (Math.abs(n())>1000000 || d()<1 || d()>1000000) throw Error("倍率分母应为 1 至 1000000。分子绝对值最多 1000000。");
    return {at:at(),origin:origin(),numerator:n(),denominator:d()};
  };
}

export function chronologyEditor(parent,proposal,commit) {
  const group=add(parent,"details",undefined,"compose-group");
  const domains=proposal.clock?.domains||[];
  add(group,"summary","时间域与历法 · "+domains.length);
  const list=box(group),editArea=box(group);
  note(list,"上游时间决定本地刻度。变化量为零可暂停，负值可倒序。发生活动时按该时刻读取时间。");
  const editDomain=index=>{
    const current=domains[index];
    list.hidden=true;
    group.dataset.dirty="true";
    group.dispatchEvent(new CustomEvent("proposal-dirty",{bubbles:true}));
    editArea.replaceChildren();
    const heading=line(editArea);
    const id=edit(heading,"时间域标识",current?.id),title=edit(heading,"名称",current?.title);
    const caption=line(editArea),unit=edit(caption,"刻度单位",current?.unit);
    const owner=select(caption,"上游",[["","世界时间"],...domains.filter(d=>d!==current).map(d=>[d.id,d.title])],current?.parent);
    const base=rate(editArea,current);
    const extra=add(editArea,"details");
    add(extra,"summary","变速与时间跳转");
    note(extra,"变速点在指定上游时刻生效，持续到下一变速点。");
    const epochs=box(extra),rates=new Set();
    const change=entry=>{
      const row=box(epochs);
      const read=rate(row,entry);
      rates.add(read);
      command(row,"移除变速点",()=>{rates.delete(read);row.remove();});
    };
    (current?.epochs||[]).forEach(change);
    command(extra,"＋ 变速点",()=>change());
    const period=edit(editArea,"周期长度",current?.period??1,true);
    const phases=box(editArea),segments=new Map();
    const phase=item=>{
      const row=box(phases);
      const names=line(row);
      const name=edit(names,"时段标识",item?.id),caption=edit(names,"时段名称",item?.title);
      const length=edit(row,"时段长度",item?.length??1,true);
      segments.set(row,{name,caption,length,prior:item?.id});
      const buttons=line(row);
      command(buttons,"上移",()=>row.previousElementSibling?.before(row));
      command(buttons,"移除",()=>{
        segments.delete(row);
        row.remove();
        period.element.parentElement.hidden=segments.size>0;
      });
      period.element.parentElement.hidden=true;
    };
    note(editArea,"添加时段后，一个周期等于所有时段的长度之和。");
    (current?.phases||[]).forEach(phase);
    command(editArea,"＋ 添加时段",()=>phase());
    const actions=line(editArea);
    const warning=add(editArea,"p","","input-error");
    const close=()=>{
      delete group.dataset.dirty;
      editArea.replaceChildren();list.hidden=false;
      group.dispatchEvent(new CustomEvent("proposal-dirty",{bubbles:true}));
    };
    const finish=fn=>{
      delete group.dataset.dirty;
      try {commit(fn);}
      catch (error) {warning.textContent=error.message;group.dataset.dirty="true";}
    };
    command(actions,"确认时间定义",()=>{
      try {
        const identity=idOf(id,new Set(domains.filter(d=>d!==current).map(d=>d.id)));
        const result={id:identity,title:title(),unit:unit(),...base()};
        if (owner.value) result.parent=owner.value;
        if (rates.size) result.epochs=Array.from(rates,read=>read()).sort((a,b)=>a.at-b.at);
        const renames=new Map();
        if (!segments.size) {
          result.period=period();
          if (result.period<=0) throw Error("周期长度必须为正数。");
        } else {
          const used=new Set();
          result.phases=Array.from(phases.children,row=>{
            const item=segments.get(row),key=idOf(item.name,used);
            used.add(key);
            if (item.prior) renames.set(item.prior,key);
            const length=item.length();
            if (length<=0) throw Error("时段长度必须为正数。");
            return {id:key,title:item.caption(),length};
          });
        }
        const parents=new Map(domains.map(d=>[d.id,d.parent]));
        parents.set(identity,result.parent);
        const seen=new Set();
        for (let at=identity;at;at=parents.get(at)) {
          if (seen.has(at) || (at===current?.id && identity!==at)) throw Error("时间域不能循环引用。");
          seen.add(at);
        }
        finish(next=>{
          next.clock??={};
          const parts=next.clock.domains??=[];
          if (current) {
            remap(next,current.id,identity,renames);
            parts[index]=result;
          } else parts.push(result);
          return identity;
        });
      } catch (error) {warning.textContent=error.message;}
    },true);
    command(actions,"取消",close);
    if (current) command(editArea,"移除时间域",()=>{
      if (domains.some(d=>d.parent===current.id)) {warning.textContent="请先调整下游时间域。";return;}
      finish(next=>{
        next.clock.domains.splice(index,1);
        if (!next.clock.domains.length) delete next.clock.domains;
        if (!Object.keys(next.clock).length) delete next.clock;
        return "";
      });
    });
    id.element.focus();
  };
  for (const [index,d] of domains.entries()) {
    const row=box(list);
    add(row,"strong",d.title+" · "+d.id);
    note(row,(d.parent||"世界时间")+" × "+d.numerator+"/"+d.denominator+" · "+
      (d.phases?.map(item=>item.title+" "+item.length).join(" / ")||"每周期 "+d.period)+" "+d.unit);
    command(row,"编辑时间域",()=>editDomain(index));
  }
  command(list,"＋ 新时间域",()=>editDomain(domains.length));
  return ()=>{group.open=true;group.scrollIntoView({block:"nearest"});};
}
