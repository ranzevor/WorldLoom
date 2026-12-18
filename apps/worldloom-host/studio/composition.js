import {parseProposal} from "./authoring-tools.js";

function el(tag,name,cls) {
  const node=document.createElement(tag);
  if (name!=null) node.textContent=name;
  if (cls) node.className=cls;
  return node;
}
function field(owner,title,options) {
  const label=el("label",title);
  const control=el(options?"select":"input");
  if (options) control.replaceChildren(...options.map(([id,name])=>new Option(name,id)));
  label.append(control);
  owner.append(label);
  return control;
}
function button(owner,name,run) {
  const b=el("button",name,"wl-text-btn");
  b.type="button";
  b.onclick=run;
  owner.append(b);
  return b;
}
function modelName(model) {return model.id+" @"+model.version+" · "+model.description;}
function refresh(choice,rows,key=choice.value) {
  choice.replaceChildren(...rows.map(([k,label])=>new Option(label,k)));
  if (rows.some(r=>String(r[0])===key)) choice.value=key;
}

export class Composition {
  constructor(container,scope,previous,names) {
    this.box=el("div",null,"composition-graph");
    this.names=names;
    this.sequence=0;
    this.nodes=[];
    this.models=[];
    const add=model=>{
      if (!this.models.some(m=>JSON.stringify(m)===JSON.stringify(model))) this.models.push(model);
    };
    const nodeList=previous?.nodes || [];
    nodeList.forEach(n=>add(n.model));
    for (const item of scope.graph.models) add(item);
    for (const entry of scope.library||[]) add(entry.model);
    this.list=el("div",null,"composition-nodes");
    this.box.append(this.list);
    this.append=button(this.box,"＋ 添加计算节点",()=>this.add());
    this.append.disabled=!this.models.length;
    if (!this.models.length) this.box.append(el("p","当前目录中没有可组合的计算定义。","wl-hint"));
    this.output=field(this.box,"使用哪个节点的结果",[]);
    container.append(this.box);
    for (const row of nodeList) this.add(row,true);
    this.refresh();
    for (const node of this.nodes) {
      for (const port of node.ports) {
        if (port.original?.node) port.select.value="node:"+this.nodes.find(item=>item.id.value===port.original.node)?.uid;
        port.refresh();
      }
    }
    const result=this.nodes.find(n=>n.id.value===previous?.output);
    if (result) this.output.value=result.uid;
  }
  signal() { this.box.dispatchEvent(new Event("input",{bubbles:true})); }
  add(row,loading=false) {
    if (this.nodes.length>=64 || !this.models.length) return;
    const box=el("section",null,"calc-card");
    const uid=String(++this.sequence);
    const id=field(box,"节点标识");
    let n=this.sequence;
    while (this.nodes.some(node=>node.id.value==="node_"+n)) n++;
    id.value=row?.id || "node_"+n;
    id.maxLength=96;
    const choose=field(box,"计算版本",this.models.map((m,i)=>[i,modelName(m)]));
    if (row) choose.selectedIndex=this.models.findIndex(m=>JSON.stringify(m)===JSON.stringify(row.model));
    const owner={uid,box,id,choose,ports:[]};
    this.nodes.push(owner);
    const controls=el("div",null,"composition-ports");
    box.append(controls);
    const setup=definition=>{
      const prior=new Map(owner.ports.map(p=>[p.key,p]));
      owner.ports=[];
      controls.replaceChildren();
      const model=this.models[choose.selectedIndex];
      for (const key of model.inputs) {
        const editor=el("div",null,"calc-row");
        const select=field(editor,key,[]);
        const constant=field(editor,"常量");
        constant.placeholder="JSON 标量";
        const original=definition?.arguments?.[key];
        const old=prior.get(key);
        constant.value=old?.constant.value ?? (original && Object.hasOwn(original,"literal")?JSON.stringify(original.literal):"");
        const refresh=()=>{constant.parentElement.hidden=select.value!=="literal";};
        const selected=old?.select.value || (original && Object.hasOwn(original,"literal") ? "literal":
          original?.input ? "input:"+original.input : this.names().includes(key) ? "input:"+key : "");
        select.onchange=refresh;
        controls.append(editor);
        owner.ports.push({key,select,constant,original,selected,refresh});
      }
    };
    choose.onchange=()=>{setup(null);this.refresh();};
    id.oninput=()=>this.refresh();
    button(box,"移除节点",()=>{
      if (this.nodes.some(other=>other.ports.some(p=>p.select.value==="node:"+uid))) {
        warning.textContent="请先调整依赖这个节点的输入。";
        return;
      }
      this.nodes.splice(this.nodes.indexOf(owner),1);
      box.remove();
      this.refresh();
      this.signal();
    });
    const warning=el("p",null,"gp-issue");
    box.append(warning);
    setup(row);
    this.list.append(box);
    if (!loading) {
      this.refresh();
      this.output.value=uid;
      this.signal();
      id.focus();
    }
  }
  refresh() {
    const nodes=this.nodes.map(n=>[n.uid,n.id.value+" · "+this.models[n.choose.selectedIndex].id]);
    refresh(this.output,nodes);
    this.append.disabled=!this.models.length || nodes.length>=64;
    const inputs=this.names().map(p=>["input:"+p,"输入 · "+p]);
    for (const node of this.nodes) for (const port of node.ports) {
      const selected=port.selected || port.select.value;
      port.selected="";
      refresh(port.select,[["","选择来源"],...inputs,
        ...nodes.filter(([id])=>id!==node.uid).map(([id,name])=>["node:"+id,"节点 · "+name]),["literal","常量"]],selected);
      port.refresh();
    }
  }
  read() {
    this.refresh();
    const all=new Set();
    const name=uid=>this.nodes.find(n=>n.uid===uid)?.id.value.trim();
    if (!this.nodes.length || !name(this.output.value)) throw Error("请添加计算节点并选择输出。");
    const nodes=this.nodes.map(node=>{
      const id=name(node.uid);
      if (!/^[A-Za-z0-9._-]{1,96}$/.test(id) || all.has(id)) throw Error("节点标识无效或重复。");
      all.add(id);
      const model=this.models[node.choose.selectedIndex],args=Object.create(null);
      for (const port of node.ports) {
        const source=port.select.value;
        if (source.startsWith("input:")) args[port.key]={input:source.slice(6)};
        else if (source.startsWith("node:")) args[port.key]={node:name(source.slice(5))};
        else if (source==="literal") {
          const value=parseProposal(port.constant.value);
          if (!["boolean","number","string"].includes(typeof value)) throw Error("常量需要数字、开关或文字。");
          args[port.key]={literal:value};
        } else throw Error("请选择节点「"+id+"」的 "+port.key+" 来源。");
      }
      return {id,model,arguments:args};
    });
    return {nodes,output:name(this.output.value),profile:"composition"};
  }
}
