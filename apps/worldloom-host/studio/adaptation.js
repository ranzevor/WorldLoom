function place(p,name,text,cls) {
  const node=document.createElement(name);
  if (text!=null) node.textContent=text;
  if (cls) node.className=cls;
  p.append(node);
  return node;
}
const line=p=>place(p,"div",null,"calc-row");
function select(parent,label,options,value) {
  const control=place(place(parent,"label",label),"select");
  control.replaceChildren(...options.map(([id,name])=>new Option(name,String(id))));
  if (value!=null) control.value=String(value);
  return control;
}
function input(p,title,initial) {
  const node=place(place(p,"label",title),"input");
  node.type="number";
  node.step="any";
  node.value=initial??"";
  return node;
}
function number(field) {
  const n=field.valueAsNumber;
  if (!Number.isFinite(n)) {field.focus();throw Error("请填写有效的校准数值。");}
  return n;
}
function button(p,text,handler) {
  const btn=place(p,"button",text,"wl-text-btn");
  btn.type="button";
  btn.onclick=handler;
  return btn;
}

export class AdaptationEditor {
  constructor(fields,kind,source) {
    const root=this.box=document.createElement("details");
    root.className="compose-group";
    root.open=!!source;
    place(root,"summary","运行校准");
    const enabled=this.enabled=place(place(root,"label","根据观测调整当前对象的权重","gp-toggle"),"input");
    enabled.type="checkbox";
    enabled.checked=!!source;
    const body=place(root,"div",null,"tool-stack");
    enabled.oninput=()=>body.hidden=!enabled.checked;
    body.hidden=!enabled.checked;
    const choices=type=>fields.filter(([id])=>type.includes(kind(Number(id))));
    const numbers=choices(["real","int"]),integers=choices(["int"]),weights=choices(["real"]);
    const optional=(label,list)=>[["",label],...list];
    place(body,"p","每次输出等于模型预测加上各权重与对应特征乘积的和。采用归一化最小均方更新。权重使用小数属性，修订使用从零开始的整数属性。","wl-hint");
    if (weights.length<2 || !integers.length) place(body,"p","请在对象表建好独立的输出、权重、观测值和状态修订属性。","gp-issue");
    const src=line(body);
    this.observe=select(src,"观测值",numbers,source?.observation);
    this.revision=select(src,"状态修订",integers,source?.revision);
    this.trigger=select(body,"学习开关",optional("每次执行都学习",choices(["bool"])),source?.enabled);
    const sample=line(body);
    this.sample=select(sample,"样本编号",optional("每步使用新样本",integers),source?.sample);
    this.consumed=select(sample,"已用编号",optional("请选择状态属性",integers),source?.consumed);
    this.sample.onchange=()=>this.consumed.parentElement.hidden=!this.sample.value;
    this.sample.onchange();
    place(body,"small","指定样本编号后，只在编号大于已用编号时学习。不开启学习或达到上限时，继续使用已有权重。","wl-hint");
    const rate=line(body);
    this.rate=input(rate,"学习率",source?.rate??0.1);
    this.epsilon=input(rate,"稳定项",source?.epsilon??1e-6);
    const bound=line(body);
    this.delta=input(bound,"单次权重变化上限",source?.max_delta??1);
    this.maximum=input(bound,"最大更新次数",source?.max_updates??1000);
    this.cutoff=input(body,"用于更新的残差上限 · 可选",source?.cutoff);
    this.output=select(body,"本轮输出",[["before","按调整前权重预测"],["after","采用本次调整结果"]],source?.output);
    this.rows=new Map();
    this.ports=[];
    const items=place(body,"div",null,"tool-stack");
    const change=()=>root.dispatchEvent(new Event("input",{bubbles:true}));
    const add=entry=>{
      const row=place(items,"div",null,"calc-card");
      const ref=line(row);
      const feature=select(ref,"特征",[],null);
      const field=select(ref,"权重属性",weights,entry?.field);
      const limits=line(row);
      const low=input(limits,"最小权重",entry?.min??-1),high=input(limits,"最大权重",entry?.max??1);
      const term={feature,field,low,high,prior:entry?.feature};
      this.rows.set(row,term);
      this.features(this.ports);
      button(row,"移除特征",()=>{row.remove();this.rows.delete(row);change();});
    };
    button(body,"＋ 可调权重",()=>{add();change();});
    for (const entry of source?.terms||[{}]) add(entry);
  }
  features(ports) {
    this.ports=ports;
    const list=[["bias","常量偏置"],["model","基准预测"],...ports.map(k=>["port:"+k,"输入 · "+k])];
    for (const term of this.rows.values()) {
      const selected=term.prior||term.feature.value;
      term.feature.replaceChildren(...list.map(([id,title])=>new Option(title,id)));
      if (selected && !list.some(([id])=>id===selected))
        term.feature.add(new Option("端口未匹配 · "+selected,selected));
      if (selected) term.feature.value=selected;
      term.prior=null;
    }
  }
  read(output,ports) {
    if (!this.enabled.checked) return;
    const used=new Set([Number(output)]);
    const ref=input=>{
      const id=Number(input.value);
      if (!id || used.has(id)) {this.box.open=true;input.focus();throw Error("校准状态、观测、权重和输出要选择不同的属性。");}
      used.add(id);
      return id;
    };
    const spec={method:"normalized_lms",observation:ref(this.observe),revision:ref(this.revision),
      rate:number(this.rate),epsilon:number(this.epsilon),max_delta:number(this.delta),max_updates:number(this.maximum),
      output:this.output.value,terms:[]};
    if (this.trigger.value) spec.enabled=ref(this.trigger);
    if (this.sample.value) {spec.sample=ref(this.sample);spec.consumed=ref(this.consumed);}
    if (this.cutoff.value!=="") spec.cutoff=number(this.cutoff);
    if (spec.rate<=0 || spec.rate>=2 || spec.epsilon<=0 || spec.max_delta<=0 || spec.cutoff<=0 ||
        !Number.isSafeInteger(spec.max_updates) || spec.max_updates<1) throw Error("需要 0 到 2 之间的学习率、正的学习参数和整数更新上限。");
    for (const term of this.rows.values()) {
      const feature=term.feature.value;
      if (feature.startsWith("port:") && ports && !ports.includes(feature.slice(5))) throw Error("模型中找不到 "+feature);
      if (spec.terms.some(t=>t.feature===feature)) throw Error("同一特征只能分配一次权重。");
      const min=number(term.low),max=number(term.high);
      if (max<=min) throw Error("权重上界需要高于下界。");
      spec.terms.push({feature,field:ref(term.field),min,max});
    }
    if (!spec.terms.length) throw Error("请选择一个或多个可调权重。");
    return spec;
  }
}

export function showAdaptation(parent,value) {
  if (!value) return;
  const message={updated:"已更新",limit:"达到更新上限",frozen:"学习开关已关闭",seen:"已处理此样本"};
  const heading="运行校准 · "+message[value.status]+" · 修订 "+value.revision;
  const group=place(parent,"details",null,"compose-group");
  place(group,"summary",heading);
  const format=v=>Number(v).toLocaleString("zh-CN",{maximumSignificantDigits:12});
  place(group,"p","观测 "+format(value.observed)+" · 基准 "+format(value.base));
  place(group,"p","预测 "+format(value.before)+" → "+format(value.after)+(value.output==="before"?" · 下轮生效":" · 本轮生效"));
  for (const term of value.terms)
    place(group,"p",term.feature+" · 权重 #"+term.field+"　"+format(term.before)+" → "+format(term.after));
}
