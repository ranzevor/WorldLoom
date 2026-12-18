const labels={select:"按条件选用",compare:"对照结果",require:"判定候选"};
function tag(parent,name,text,style) {
  const node=document.createElement(name);
  if (text!=null) node.textContent=text;
  if (style) node.className=style;
  parent.append(node);
  return node;
}
function option(parent,title,choices,initial) {
  const element=tag(tag(parent,"label",title),"select");
  element.replaceChildren(...choices.map(([value,label])=>new Option(label,value)));
  if (initial!=null) element.value=initial;
  return element;
}
function field(parent,title,value) {
  const element=tag(tag(parent,"label",title),"input");
  element.value=value??"";
  return element;
}
function control(parent,label,fn) {
  const button=tag(parent,"button",label,"wl-text-btn");
  button.type="button";button.onclick=fn;
  return button;
}
const versionOf=entry=>JSON.stringify([entry.model.id,entry.model.version,entry.content_id||entry.model]);

export class ModelParticipants {
  constructor(participants=[]) {
    this.box=document.createElement("details");
    this.box.className="compose-group";
    tag(this.box,"summary","模型协作 · 选择、对照与判定");
    this.available=tag(this.box,"small");
    this.body=tag(this.box,"div",null,"tool-stack");
    this.add=control(this.box,"＋ 添加协作模型",()=>this.insert({}));
    this.rows=[];
    this.source=participants;
    this.box.open=!!participants.length;
  }
  refresh(choices,ports) {
    this.ports=ports;
    this.models=choices.filter(row=>row.model && Array.isArray(row.model.inputs));
    this.available.textContent="输入 "+(ports.join("、")||"无")+"。各条件可读取这些输入。多项选用条件不能同时成立。";
    this.add.disabled=!this.models.length;
    if (this.source) {
      for (const row of this.source) this.insert(row);
      this.source=null;
    } else for (const entry of this.rows) entry.update();
    this.box.hidden=!this.models.length&&!this.rows.length;
  }
  insert(spec) {
    if (this.rows.length>=16) return;
    const card=tag(this.body,"div",null,"agent-item");
    const top=tag(card,"div",null,"compose-line");
    let n=1;
    while (this.rows.some(row=>row.name.value==="peer"+n)) n++;
    const name=field(top,"标识",spec.id||"peer"+n);
    const role=option(top,"协作方式",Object.entries(labels),spec.role||"compare");
    const model=option(card,"模型及版本",[]);
    const condition=field(card,"启用条件 · 开关表达式",spec.when);
    const wiring=tag(card,"div",null,"tool-stack");
    const limits=tag(card,"div",null,"compose-line");
    const absolute=field(limits,"绝对误差",spec.absolute??0);
    const relative=field(limits,"相对误差",spec.relative??0);
    const required=option(limits,"出现差异时",[["observe","记录差异"],["enforce","拒绝本次求值"]],spec.required?"enforce":"observe");
    const hint=tag(card,"small");
    let mapping=new Map(),chosen=this.models.find(entry=>entry.model.id===spec.model &&
      String(entry.model.version)===String(spec.version));
    const populate=()=>{
      limits.hidden=role.value!=="compare";
      condition.required=role.value==="select";
      condition.placeholder=condition.required?"选用它的条件":"留空则每次执行";
      const previous=mapping;
      wiring.replaceChildren();mapping=new Map();
      const ports=this.ports.map(name=>[name,name]);
      if (role.value==="require") ports.unshift(["$result","本次候选结果"]);
      const value=chosen?.model;
      hint.textContent=!value?"请选择一项可用的计算。":(value.description||"")+
        (role.value==="require"?" · 至少一个端口应读取候选，结果应为开关。":"");
      for (const port of value?.inputs||[]) {
        const key=previous.get(port)?.value??spec.inputs?.[port]??port;
        const selected=ports.some(([id])=>id===key)?key:"";
        mapping.set(port,option(wiring,port,[["","选择输入"],...ports],selected));
      }
    };
    const entry={name,update:()=>{
      const index=chosen?this.models.findIndex(item=>versionOf(item)===versionOf(chosen)):-1;
      model.replaceChildren(new Option("选择模型",""),...this.models.map((item,i)=>new Option(
        item.label||[item.model.id+" @"+item.model.version,item.project,item.content_id?.slice(-8)].filter(Boolean).join(" · "),i)));
      model.value=index<0?"":String(index);
      chosen=index<0?null:this.models[index];
      populate();
    },read:plan=>{
      if (!chosen || !name.value.trim()) throw Error("请选择协作模型并填写标识。");
      const node={id:name.value.trim(),model:chosen.model.id,version:chosen.model.version,role:role.value};
      if (plan && chosen.content_id) node.content_id=chosen.content_id;
      if (condition.value.trim()) node.when=condition.value.trim();
      if (role.value==="select" && !node.when) throw Error("按条件选用时需要给出启用条件。");
      if (role.value==="compare") {
        node.absolute=Number(absolute.value);node.relative=Number(relative.value);
        if (![node.absolute,node.relative].every(x=>Number.isFinite(x)&&x>=0)||node.relative>=1)
          throw Error("对照容差应非负，相对误差应小于 1。");
        node.required=required.value==="enforce";
      }
      node.inputs=Object.fromEntries(Array.from(mapping,([key,select])=>[key,select.value]));
      if (Object.values(node.inputs).some(v=>!v)) throw Error("请为 "+node.id+" 的全部端口选择输入。");
      if (role.value==="require" && !Object.values(node.inputs).includes("$result"))
        throw Error("请将候选结果连接到 "+node.id+" 的输入。");
      return [node,chosen.model];
    }};
    model.onchange=()=>{chosen=model.value===""?null:this.models[Number(model.value)];populate();};
    role.onchange=populate;
    control(card,"移除协作模型",()=>{this.rows.splice(this.rows.indexOf(entry),1);card.remove();this.add.disabled=!this.models.length;this.box.dispatchEvent(new Event("input",{bubbles:true}));});
    this.rows.push(entry);
    entry.update();
    this.add.disabled=this.rows.length>=16;
    this.box.dispatchEvent(new Event("input",{bubbles:true}));
  }
  apply(binding,plan=false) {
    const entries=this.rows.map(row=>row.read(plan));
    if (entries.length) binding.participants=entries.map(([spec])=>spec);
    return entries.map(([,value])=>value);
  }
}

export function collaborationSummary(parent,binding,trace) {
  if (!binding.participants?.length) return;
  const summary=tag(parent,"details",null,"compose-group");
  const actual=trace?.collaboration;
  tag(summary,"summary","协作模型 · "+binding.participants.length+(actual?" · 主模型执行 "+actual.primary_evaluations+" 次":""));
  for (const entry of binding.participants) {
    const observed=actual?.participants.find(item=>item.id===entry.id);
    tag(summary,"strong",labels[entry.role]+" · "+entry.model+" @"+entry.version+" · "+entry.id);
    if (entry.when) tag(summary,"code",entry.when);
    if (observed) tag(summary,"p",observed.evaluations?"求值 "+observed.evaluations+" 次 · 最近结果 "+JSON.stringify(observed.value)+
      (observed.mismatches==null?"":" · 超出容差 "+observed.mismatches+" 次")+
      (observed.max_difference==null?"":" · 最大差值 "+observed.max_difference):"本次未执行");
  }
}
