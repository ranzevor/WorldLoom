import {node,stack,line,control,scalar,note} from "./property-controls.js";

const distributions=[["integer","均匀整数"],["uniform","均匀实数"],["bernoulli","概率开关"],["choice","加权选择"]];
const methods=new Map(distributions);
const keys=value=>[...new Set(value)];
const hasPort=v=>v!==null && typeof v==="object" && typeof v.input==="string";
const title=(model,key)=>hasPort(model[key])?"← "+model[key].input:String(model[key]);
export function drawCaption(model) {
  const spec=model?.distribution;
  if (!spec) return "";
  return methods.get(spec.kind)+" · "+spec.stream+" · "+(spec.kind==="choice"?
    spec.outcomes.length+" 项":spec.kind==="bernoulli"?"p "+title(spec,"probability"):
      title(spec,"min")+" 至 "+title(spec,"max"))+" · 抽取键 "+(spec.keys||model.inputs).join("、");
}
function command(parent,label,click) {
  const action=node(parent,"button",label,"wl-text-btn");
  action.type="button";action.onclick=click;
  return action;
}
function named(text,description,limit) {
  const value=text.value.trim();
  if (!value || [...value].length>limit) throw Error("请填写不超过 "+limit+" 字的"+description+"。");
  return value;
}
function change(parent) {parent.dispatchEvent(new Event("input",{bubbles:true}));}

export class DistributionEditor {
  constructor(model,ports) {
    this.ports=ports;
    const spec=model?.distribution;
    this.box=document.createElement("div");this.box.className="agent-item distribution-editor";
    this.kind=control(this.box,"分布",spec?.kind||"integer",distributions);
    const origin=line(this.box);
    this.seed=control(origin,"种子",spec?.seed||"");
    this.stream=control(origin,"流名称",spec?.stream||model?.id||"");
    this.seed.maxLength=256;
    this.stream.maxLength=96;
    command(this.box,"生成新种子",()=>{
      this.seed.value=Array.from(crypto.getRandomValues(new Uint8Array(16)),n=>n.toString(16).padStart(2,"0")).join("");
      change(this.box);
    });
    const selection=node(this.box,"details");
    node(selection,"summary","抽取键");
    note(selection,"同一组键对应同一次抽取。只想影响上下界或权重的输入可以取消勾选。");
    this.keyOptions=stack(selection);
    this.parameterBox=stack(this.box);
    this.keys=new Map();
    this.references=[];
    this.selected=spec?.keys;
    this.refresh();
    this.kind.onchange=()=>{
      this.parameterBox.replaceChildren();
      this.references=[];
      const data=spec?.kind===this.kind.value?spec:{};
      const type=this.kind.value;
      const box=this.parameterBox;
      if (type==="integer" || type==="uniform") {
        const kind=type==="integer"?"int":"real";
        const low=this.source(box,"下界 · 包含",kind,data.min);
        const high=this.source(box,type==="integer"?"上界 · 包含":"上界 · 不含",kind,data.max);
        this.values=()=>({min:low(),max:high()});
      } else if (type==="bernoulli") {
        const chance=this.source(box,"开启概率 · 0 至 1","real",data.probability);
        this.values=()=>({probability:chance()});
      } else {
        const items=stack(box),entries=[];
        const add=row=>{
          const host=stack(items);
          const record={host};
          entries.push(record);
          record.value=this.source(host,"结果值","scalar",row?.value);
          record.weight=this.source(host,"整数权重","int",row?.weight??1);
          command(host,"移除结果",()=>{
            entries.splice(entries.indexOf(record),1);
            this.references=this.references.filter(item=>!host.contains(item));
            host.remove();change(box);
          });
        };
        for (const row of data.outcomes||[]) add(row);
        command(box,"＋ 添加候选值",()=>{if (entries.length<256) {add();change(box);}});
        note(box,"固定结果值按 JSON 标量填写。整数权重决定相对概率，权重为零时该项不会被抽中。");
        this.values=()=>{
          if (!entries.length) throw Error("请添加至少一个候选值。");
          return {outcomes:entries.map(entry=>({value:entry.value(),weight:entry.weight()}))};
        };
      }
    };
    this.kind.onchange();
  }
  choices() {return [["","使用固定值"],...this.ports().map(s=>[s,"端口 · "+s])];}
  refresh() {
    const prior=this.keys;
    this.keys=new Map();
    this.keyOptions.replaceChildren();
    for (const id of keys(this.ports())) {
      const label=node(this.keyOptions,"label",null,"gp-toggle");
      const check=node(label,"input");check.type="checkbox";
      check.checked=prior.get(id)?.checked??(!this.selected||this.selected.includes(id));
      label.append(id);this.keys.set(id,check);
    }
    for (const ref of this.references) {
      const old=ref.value;
      const options=this.choices();
      if (old && !this.keys.has(old)) options.push([old,"已移除 · "+old]);
      ref.replaceChildren(...options.map(([id,title])=>new Option(title,id)));
      ref.value=old;
    }
  }
  source(parent,caption,kind,initial) {
    const group=line(parent);
    const use=control(group,caption,hasPort(initial)?initial.input:"",this.choices());
    this.references.push(use);
    const value=hasPort(initial)?null:initial;
    const constant=stack(group);
    const read=scalar(constant,kind==="scalar"?"值 · JSON":"值",kind==="scalar"?"text":kind,
      kind==="scalar" && value!=null?JSON.stringify(value):value);
    use.onchange=()=>constant.hidden=!!use.value;
    use.onchange();
    return ()=>{
      if (use.value) {
        if (!this.ports().includes(use.value)) throw Error("请重新选择「"+caption+"」的输入端口。");
        return {input:use.value};
      }
      if (kind!=="scalar") return read();
      let data;
      try {data=JSON.parse(read());} catch {throw Error("请为「"+caption+"」填写数值、带引号的文字或开关。");}
      if (data===null || typeof data==="object" || typeof data==="number" && !Number.isFinite(data))
        throw Error("结果需要有效标量。");
      return data;
    };
  }
  read() {
    this.refresh();
    const selected=[...this.keys].filter(([,box])=>box.checked).map(([key])=>key);
    if (!selected.length) throw Error("请指定至少一个抽取键。");
    const data={kind:this.kind.value,seed:named(this.seed,"种子",256),stream:named(this.stream,"流名",96),...this.values()};
    if (this.selected) selected.sort((a,b)=>{
      const first=this.selected.indexOf(a),second=this.selected.indexOf(b);
      return (first<0?100:first)-(second<0?100:second);
    });
    if (JSON.stringify(selected)!==JSON.stringify(this.ports())) data.keys=selected;
    return {profile:"distribution",distribution:data};
  }
}
