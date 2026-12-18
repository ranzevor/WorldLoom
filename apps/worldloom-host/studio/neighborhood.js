import {typedFilter} from "./property-controls.js";

const create=(p,tag,cls)=>{
  const el=document.createElement(tag);
  if (cls) el.className=cls;
  p.append(el);
  return el;
};
function field(p,name,current,entries) {
  const label=create(p,"label");
  label.textContent=name;
  const el=create(label,entries?"select":"input");
  if (entries) for(const [value,text] of entries) el.add(new Option(text,String(value)));
  if (current!=null) el.value=String(current);
  return el;
}
function row(p) {return create(p,"div","calc-row");}
function flag(p,label,value) {
  const el=field(p,label);
  el.type="checkbox";el.checked=!!value;
  return el;
}
function numeric(p,label,value) {
  const el=field(p,label,value);
  el.type="number";el.min=0;el.step="any";
  return el;
}
export const operators=[
  ["sum","属性之和"],["count","对象数量"],["nearest","最近对象的属性"],["distance","最近对象的距离"],
  ["min","最小值"],["max","最大值"],["mean","均值"],["any","任一成立"],["all","全部成立"]
];

export function neighborhoodForm(root,fields,kind,prior={},options={}) {
  const box=create(root,"div","tool-stack");
  const axes=fields.filter(([id])=>["int","real"].includes(kind(id)));
  const top=row(box);
  const id=options.anonymous?null:field(top,"邻域标识",prior.id);
  if (id) {id.maxLength=96;id.disabled=!!prior.id;}
  const mode=field(top,"距离度量",prior.metric||"plane",
    [["plane","直线距离"],["torus","环面距离"],["sphere","大圆距离"],["poincare","圆盘双曲距离"]]);
  const coords=row(box);
  const x=field(coords,"横坐标",prior.x_field,axes);
  const y=field(coords,"纵坐标",prior.y_field??axes[1]?.[0],axes);
  const z=field(coords,"第三坐标",prior.z_field,[["","不用"],...axes]);
  const shape=row(box);
  const radius=numeric(shape,"半径",prior.radius),width=numeric(shape,"横向周期",prior.width),
    height=numeric(shape,"纵向周期",prior.height);
  const hint=create(box,"small","wl-hint");
  const update=()=>{
    z.parentElement.hidden=mode.value!=="plane";
    radius.parentElement.hidden=!["sphere","poincare"].includes(mode.value);
    width.parentElement.hidden=height.parentElement.hidden=mode.value!=="torus";
    hint.textContent={sphere:"经度、纬度使用毫度，距离与半径采用同一单位。",poincare:"坐标位于开放单位圆盘内，半径指定曲率尺度。",
      torus:"按横向与纵向周期计算最短距离。",plane:"选择两个或三个坐标属性，缺少坐标的对象不参与统计。"}[mode.value];
  };
  mode.onchange=update;update();
  const bounds=row(box);
  const distance=numeric(bounds,"距离上限",prior.distance);
  const limit=numeric(bounds,"最近对象数量上限 · 可留空",prior.limit);
  limit.step=1;
  if (options.nearest) {limit.value=1;limit.parentElement.hidden=true;}
  const flags=row(box);
  const self=flag(flags,"计入中心对象",prior.include_self);
  const generated=flag(flags,"只选演化产生的对象",prior.generated_only);
  const where=typedFilter(box,prior.where,{fields,kind:v=>kind(Number(v))});
  const positive=control=>{
    const v=control.valueAsNumber;
    if (!(v>0) || !Number.isFinite(v)) throw Error("请填写大于零的"+control.parentElement.firstChild.textContent+"。");
    return v;
  };
  return {box,read(){
    const result={metric:mode.value,x_field:Number(x.value),y_field:Number(y.value),distance:positive(distance)};
    if (id) {
      result.id=id.value.trim();
      if (!/^[A-Za-z0-9_.-]{1,96}$/.test(result.id)) throw Error("邻域标识需要字母、数字、点、下划线或短横线。");
    }
    if (mode.value==="plane" && z.value) result.z_field=Number(z.value);
    const dimensions=[result.x_field,result.y_field,...(result.z_field?[result.z_field]:[])];
    if (dimensions.includes(0) || new Set(dimensions).size!==dimensions.length) throw Error("请选择不同的数值坐标。");
    if (mode.value==="torus") {result.width=positive(width);result.height=positive(height);}
    if (mode.value==="sphere" || mode.value==="poincare") result.radius=positive(radius);
    if (limit.value) {
      result.limit=positive(limit);
      if (!Number.isInteger(result.limit) || result.limit>2147483647) throw Error("数量上限需要正整数。");
    }
    if (self.checked) result.include_self=true;
    if (generated.checked) result.generated_only=true;
    const rule=where();
    if (rule) result.where=rule;
    return result;
  }};
}

export function neighborhoodSource(parent,fields,kind,spaces,current) {
  const source=field(parent,"空间邻域",current||"",[["","新建邻域"],...spaces.map(s=>[s.id,s.id])]);
  const config=neighborhoodForm(parent,fields,kind);
  source.onchange=()=>config.box.hidden=source.value!=="";
  source.onchange();
  return ()=>source.value || config.read();
}
