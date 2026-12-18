export const families=[
  ["linear","线性回归"],["quadratic","二次曲面"],
  ["linear_spline","分段线性插值"],["monotone_cubic","单调三次插值"]
];
export const exterior=[["hold","保持边界值"],["extend","向外延伸"],["reject","拒绝域外取值"]];
export const outputs=[["real","小数"],["nearest","四舍五入"],["floor","向下取整"],["ceil","向上取整"],["flag","达到阈值时开启"]];
const curve=type=>["linear_spline","monotone_cubic"].includes(type);
const title=family=>families.find(([id])=>id===family)?.[1]||family;

function el(tag,value,style) {
  const n=document.createElement(tag);
  if (value!=null) n.textContent=value;
  if (style) n.className=style;
  return n;
}
function select(parent,caption,options,value) {
  const field=el("select"),label=el("label",caption);
  for (const [id,name] of options) field.add(new Option(name,id));
  if (value) field.value=value;
  label.append(field);
  parent.append(label);
  return field;
}
function number(parent,caption,value) {
  const label=el("label",caption),field=el("input");
  field.type="number";field.step="any";
  field.value=value??"";
  label.append(field);parent.append(label);
  return field;
}
function value(field) {
  const n=field.valueAsNumber;
  if (!Number.isFinite(n) || Math.abs(n)>Number.MAX_SAFE_INTEGER) throw Error("每个系数和坐标都需要有效数值。");
  return n;
}
function button(parent,label,fn) {
  const b=el("button",label,"wl-text-btn");
  b.type="button";b.onclick=fn;
  parent.append(b);
  return b;
}

export function responseCaption(model) {
  const data=model?.response;
  return data && title(data.family)+" · "+(data.x?data.x.length+" 个节点":data.coefficients.length+" 项系数");
}

function coefficients(names,quadratic) {
  const terms=["截距",...names];
  if (quadratic) names.forEach((name,i)=>{
    for (let j=i;j<names.length;j++) terms.push(name+" × "+names[j]);
  });
  return terms;
}

function scatter(parent,x,y) {
  if (!x.length) return;
  const canvas=el("canvas");
  canvas.width=640;canvas.height=265;
  canvas.style.width="100%";
  canvas.setAttribute("role","img");
  canvas.setAttribute("aria-label","输入与输出节点位置");
  const ctx=canvas.getContext("2d");
  ctx.fillStyle="#111d26";ctx.fillRect(0,0,640,265);
  const left=Math.min(...x),right=Math.max(...x),low=Math.min(...y),high=Math.max(...y);
  const tx=v=>30+(v-left)/(right-left||1)*580,ty=v=>204-(v-low)/(high-low||1)*163;
  ctx.strokeStyle="#314551";ctx.lineWidth=1;
  for (let i=0;i<=4;i++) {
    ctx.beginPath();ctx.moveTo(30,41+163*i/4);ctx.lineTo(610,41+163*i/4);ctx.stroke();
  }
  ctx.fillStyle="#adc0c9";ctx.font="20px monospace";
  ctx.fillText(Number(left.toPrecision(6)),25,244);
  ctx.textAlign="right";ctx.fillText(Number(right.toPrecision(6)),615,244);
  ctx.fillText(Number(low.toPrecision(6))+" … "+Number(high.toPrecision(6)),615,28);
  ctx.fillStyle="#70d9be";
  for (let i=0;i<x.length;i++) {
    ctx.beginPath();ctx.arc(tx(x[i]),ty(y[i]),x.length>160?2.5:5,0,2*Math.PI);ctx.fill();
  }
  parent.append(canvas);
}

export function showResponse(parent,model) {
  const data=model.response;
  if (!data) return;
  parent.append(el("strong",responseCaption(model)));
  const mode=outputs.find(([id])=>id===data.result)?.[1],bounds=exterior.find(([id])=>id===data.outside)?.[1];
  parent.append(el("small",[bounds,mode,data.result==="flag"?"阈值 "+data.threshold:""].filter(Boolean).join(" · ")));
  const details=el("details");
  if (curve(data.family)) {
    scatter(parent,data.x,data.y);
    details.append(el("summary","查看全部节点"),el("pre",data.x.map((n,i)=>n+" → "+data.y[i]).join("\n")));
  } else {
    const terms=coefficients(model.inputs,data.family==="quadratic");
    for (const [i,name] of model.inputs.entries())
      parent.append(el("small",name+" ∈ ["+data.lower[i]+", "+data.upper[i]+"]"));
    details.append(el("summary","查看系数"),
      el("pre",data.coefficients.map((n,i)=>terms[i]+"  "+n).join("\n")));
  }
  parent.append(details);
}

export class ResponseEditor {
  constructor(model,names) {
    this.names=names;
    const data=model?.response||{};
    this.box=el("div",null,"agent-item");
    this.family=select(this.box,"响应函数",families,data.family);
    this.outside=select(this.box,"输入超出范围时",exterior,data.outside);
    this.output=select(this.box,"输出方式",outputs,data.result);
    this.threshold=number(this.box,"触发阈值",data.threshold);
    this.output.onchange=()=>this.threshold.parentNode.hidden=this.output.value!=="flag";
    this.output.onchange();
    this.fields=el("div",null,"agent-item");
    this.box.append(this.fields);
    this.terms=new Map();this.ranges=new Map();
    this.points=(data.x||[]).map((x,i)=>({x,y:data.y[i]}));
    (model?.inputs||[]).forEach((name,i)=>this.ranges.set(name,[data.lower?.[i],data.upper?.[i]]));
    const terms=coefficients(model?.inputs||[],data.family==="quadratic");
    (data.coefficients||[]).forEach((n,i)=>this.terms.set(terms[i],n));
    this.family.onchange=()=>this.refresh();
    this.refresh();
  }

  refresh() {
    const names=this.names();
    this.fields.replaceChildren();
    const quadratic=this.family.value==="quadratic";
    if (curve(this.family.value)) {
      this.fields.append(el("small","一个输入端口。按横坐标递增填写节点。"));
      const points=el("div",null,"agent-item");
      this.fields.append(points);
      this.coordinates=[];
      const add=point=>{
        const line=el("div",null,"compose-line");
        const x=number(line,names[0]||"横坐标",point.x),y=number(line,"输出",point.y);
        x.oninput=()=>point.x=x.value;
        y.oninput=()=>point.y=y.value;
        this.coordinates.push({x,y});
        button(line,"移除",()=>{
          this.points.splice(this.points.indexOf(point),1);
          this.refresh();this.changed();
        });
        points.append(line);
      };
      for (const p of this.points) add(p);
      button(this.fields,"＋ 添加节点",()=>{
        const next={};this.points.push(next);add(next);this.changed();
      });
    } else {
      this.fields.append(el("small","每个端口的输入先按上下限缩放到 [−1, 1]，再与系数相乘。"));
      this.limits=names.map(name=>{
        const line=el("div",null,"compose-line");
        const old=this.ranges.get(name)||[];
        const lower=number(line,name+" · 下限",old[0]),upper=number(line,"上限",old[1]);
        lower.oninput=upper.oninput=()=>this.ranges.set(name,[lower.value,upper.value]);
        this.fields.append(line);
        return {lower,upper};
      });
      this.parameters=coefficients(names,quadratic).map(term=>{
        const box=number(this.fields,term,this.terms.get(term));
        box.oninput=()=>this.terms.set(term,box.value);
        return box;
      });
    }
  }

  changed() {this.box.dispatchEvent(new Event("input",{bubbles:true}));}

  read() {
    const response={family:this.family.value,result:this.output.value,outside:this.outside.value};
    if (response.result==="flag") response.threshold=value(this.threshold);
    if (curve(response.family)) {
      if (this.names().length!==1 || this.coordinates.length<2 || this.coordinates.length>4096)
        throw Error("分段曲线需要一个输入端口和 2 至 4096 组节点。");
      response.x=this.coordinates.map(p=>value(p.x));
      response.y=this.coordinates.map(p=>value(p.y));
      if (response.x.some((n,i)=>i>0 && n<=response.x[i-1])) throw Error("请按横坐标从小到大排列不同的节点。");
    } else {
      if (!this.limits.length) throw Error("数值模型至少需要一个输入。");
      response.lower=this.limits.map(item=>value(item.lower));
      response.upper=this.limits.map(item=>value(item.upper));
      response.coefficients=this.parameters.map(value);
    }
    return {profile:"response",response};
  }
}
