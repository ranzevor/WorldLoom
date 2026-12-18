function add(owner,tag,text,cls) {
  const node=document.createElement(tag);
  if (text!=null) node.textContent=text;
  if (cls) node.className=cls;
  owner.append(node);return node;
}
const line=parent=>add(parent,"div",null,"agent-grid");
function input(parent,title,initial,options) {
  const field=add(add(parent,"label",title),options?"select":"input");
  if (options) field.replaceChildren(...options.map(([id,text])=>new Option(text,id)));
  field.value=initial??"";
  return field;
}
function numeric(parent,title,initial,integral=false) {
  const field=input(parent,title,initial);
  field.type="number";field.step=integral?"1":"any";return field;
}
function read(field,label) {
  const n=field.valueAsNumber;
  if (field.value==="" || !Number.isFinite(n) || (field.step==="1" && !Number.isSafeInteger(n)) ||
      !field.validity.valid) throw Error(label+" 的数值或范围有误。");
  return n;
}
const names=[["number","数值"],["int","整数"],["real","实数"],["bool","开关"],["text","文字"]];

class Endpoint {
  constructor(label,source,output) {
    this.label=label;
    this.box=document.createElement("div");
    this.box.className="agent-item";
    add(this.box,"strong",label);
    const meta=line(this.box);
    this.type=input(meta,"数据类型",source?.kind||"number",names);
    this.meaning=input(meta,"语义标识",source?.semantic);
    this.unit=input(meta,"单位",source?.unit);
    this.numbers=line(this.box);
    this.low=numeric(this.numbers,"最小值",source?.min);
    this.high=numeric(this.numbers,"最大值",source?.max);
    this.multiple=numeric(this.numbers,"整除因子",source?.multiple,true);
    this.multiple.min="1";
    this.error=numeric(this.numbers,output?"绝对误差上界":"可接受的输入误差",source?.absolute_error);
    this.error.min="0";
    this.gain=output?null:numeric(this.numbers,"误差放大上界",source?.gain);
    if (this.gain) this.gain.min="0";
    this.type.oninput=()=>this.sync();
    this.sync();
  }
  sync() {
    const type=this.type.value;
    this.numbers.hidden=["text","bool"].includes(type);
    this.multiple.parentElement.hidden=type!=="int";
    this.low.step=this.high.step=type==="int"?"1":"any";
  }
  spec() {
    const item={kind:this.type.value};
    for (const [key,field] of [["semantic",this.meaning],["unit",this.unit]]) if (field.value.trim()) item[key]=field.value.trim();
    if (this.numbers.hidden) return item;
    const values={min:this.low,max:this.high,absolute_error:this.error,gain:this.gain};
    if (item.kind==="int") values.multiple=this.multiple;
    for (const [key,field] of Object.entries(values)) if (field && field.value!=="") item[key]=read(field,this.label);
    if (item.min!=null && item.max!=null && item.min>item.max) throw Error(this.label+" 的上下界相反。");
    return item;
  }
}

export class PortSheet {
  constructor(container,ports,model,caption="端口契约") {
    this.ports=ports;this.previous=model?.contract;
    this.nodes=new Map();
    this.box=add(container,"details",null,"tool-record port-contract");
    this.summary=add(this.box,"summary",caption);
    this.enabled=add(add(this.box,"label","声明输入和输出要求","gp-toggle"),"input");
    this.enabled.type="checkbox";
    this.enabled.checked=!!this.previous;
    this.enabled.onchange=()=>this.refresh();
    this.description=add(this.box,"p","单位按标识对应。数值范围包含端点。误差和放大系数使用模型提供方给出的上界。","wl-hint");
    this.body=add(this.box,"div",null,"tool-stack");
    this.output=new Endpoint("输出",model?.contract?.output,true);
    this.ratio=add(this.box,"div",null,"agent-item");
    add(this.ratio,"small","输入乘分子，除以分母，再加目标单位的偏移。输出为整数时要求换算结果能精确表示。");
    const ratio=line(this.ratio);
    this.top=numeric(ratio,"分子",model?.conversion?.numerator??1,true);
    this.bottom=numeric(ratio,"分母",model?.conversion?.denominator??1,true);this.bottom.min="1";
    this.offset=numeric(ratio,"偏移",model?.conversion?.offset??0,true);
    this.refresh(model?.profile);
  }
  refresh(type=this.type) {
    this.type=type;
    const ratio=type==="conversion";
    this.ratio.hidden=!ratio;
    if (ratio && !this.enabled.disabled) {
      this.openBefore=this.enabled.checked;
      this.enabled.checked=true;
      this.box.open=true;
    } else if (!ratio && this.enabled.disabled) this.enabled.checked=this.openBefore;
    this.enabled.disabled=ratio;
    this.body.hidden=this.description.hidden=!this.enabled.checked;
    const list=this.ports();
    const inputs=list.map(name=>{
      if (!this.nodes.has(name)) this.nodes.set(name,new Endpoint("输入 · "+name,this.previous?.inputs?.[name],false));
      return this.nodes.get(name).box;
    });
    this.body.replaceChildren(...inputs,this.output.box);
  }
  read() {
    this.refresh();
    if (!this.enabled.checked) return {};
    if (this.type==="conversion" && this.ports().length!==1) throw Error("单位换算只接受一个输入。");
    const ports=this.ports().map(name=>[name,this.nodes.get(name).spec()]);
    const output=this.output.spec();
    const contract={inputs:Object.fromEntries(ports),output};
    if (this.type!=="conversion") return {contract};
    const source=ports[0][1];
    if (!source.semantic || source.semantic!==output.semantic || !source.unit || !output.unit)
      throw Error("请为换算的两端指定相同的语义并分别填写单位。");
    if (!["int","real"].includes(output.kind) || (output.kind==="int" && source.kind!=="int"))
      throw Error("换算输出请选择整数或实数。输出整数时输入也需要整数。");
    const numerator=read(this.top,"分子"),denominator=read(this.bottom,"分母"),offset=read(this.offset,"偏移");
    if (!numerator) throw Error("分子不能为零。");
    return {profile:"conversion",conversion:{numerator,denominator,...(offset?{offset}:{})},contract};
  }
}
