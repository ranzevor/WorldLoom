const make=(tag,label)=>{
  const node=document.createElement(tag);
  if (label!=null) node.textContent=label;
  return node;
};
const text=value=>typeof value==="boolean"?value?"是":"否":value===""?"空文字":String(value);
export function argumentLabel(input,ports=[]) {
  if (!input || typeof input!=="object") return input??"";
  return Object.entries(input).map(([id,value])=>{
    const port=ports.find(p=>p.id===id);
    return (port?.label||id)+" "+text(value);
  }).join(" · ");
}

function mount(parent,port,seed) {
  const title=(port.label||port.id)+(port.unit?" · "+port.unit:"");
  const label=make("label",title);
  const choices=port.options||(port.kind==="bool"?[true,false]:null);
  const input=make(choices?"select":"input");
  const value=seed??port.default;
  label.append(input);
  parent.append(label);
  const numeric=port.kind==="int"||port.kind==="real";
  input.autocomplete="off";
  if (choices) {
    input.add(new Option("请选择…",""));
    choices.forEach((entry,n)=>input.add(new Option(text(entry),String(n))));
    const index=choices.findIndex(option=>option===value);
    input.value=index<0?"":String(index);
    input.required=true;
  } else {
    if (numeric) {
      input.type="number";
      if (port.min!=null) input.min=port.min;
      if (port.max!=null) input.max=port.max;
      input.step=port.kind==="int"?"1":"any";
      input.required=true;
      input.placeholder=[port.min??"不限",port.max??"不限"].join(" 至 ");
    } else {
      input.type="text";
      input.maxLength=port.max_bytes||1024;
    }
    input.value=value??"";
  }
  input.oninput=()=>input.setCustomValidity("");
  return {id:port.id,input,take(){
    let problem="";
    input.setCustomValidity("");
    if (!choices && numeric && port.kind==="int" && !Number.isSafeInteger(input.valueAsNumber))
      problem="请填写可精确表示的整数。";
    if (!choices && !numeric && new TextEncoder().encode(input.value).length>(port.max_bytes||1024))
      problem="文字长度超过 "+(port.max_bytes||1024)+" 字节。";
    input.setCustomValidity(problem);
    if (!input.reportValidity()) throw Error(problem||"请填写有效的"+title+"。");
    return choices?choices[Number(input.value)]:numeric?input.valueAsNumber:input.value;
  }};
}

export class ActionInputs {
  constructor() {
    this.root=make("div");
    this.root.className="action-inputs";
    this.root.hidden=true;
    this.controls=[];
  }
  show(ports=[],preserve=false,values={}) {
    const key=JSON.stringify(ports);
    if (this.key===key && preserve) return;
    this.key=key;
    this.root.replaceChildren();
    this.controls=ports.map(port=>mount(this.root,port,Object.hasOwn(values,port.id)?values[port.id]:undefined));
    this.root.hidden=!ports.length;
  }
  get first(){return this.controls[0]?.input;}
  read(bound={}){return Object.fromEntries(this.controls.filter(row=>!Object.hasOwn(bound,row.id)).map(row=>[row.id,row.take()]));}
}

export function candidateSets(parent,ports,initial=[],changed) {
  const host=make("details"),head=make("summary");
  parent.append(host);
  const blocks=make("div"),append=make("button","＋ 添加候选组合");
  append.type="button";
  append.className="bare";
  host.append(head,blocks,append);
  const sets=new Set();
  const read=()=>Array.from(sets,fields=>fields.read());
  const sync=()=>{
    head.textContent=sets.size?"候选参数 · "+sets.size+" 组":"候选参数 · 由 Agent 选择";
    append.disabled=sets.size>=256;
    if (changed) {
      try {changed(read());} catch {changed(null);}
    }
  };
  const add=values=>{
    const box=make("div"),item=new ActionInputs();
    item.show(ports,false,values);
    const remove=make("button","移除这一组");
    remove.type="button";remove.className="bare";
    remove.onclick=()=>{sets.delete(item);box.remove();sync();};
    item.root.addEventListener("change",sync);
    sets.add(item);
    box.append(item.root,remove);
    blocks.append(box);
  };
  for (const values of initial) add(values);
  append.onclick=()=>{add({});sync();};
  sync();
  return {read,host};
}
