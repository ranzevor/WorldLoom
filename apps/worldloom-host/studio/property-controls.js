const comparisons=[["eq","等于"],["ne","不等于"],["lt","低于"],["lte","至多"],["gt","高于"],["gte","至少"]];
export function node(p,tag,text,cls) {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (cls) el.className=cls;
  p.append(el);
  return el;
}
export const line=p=>node(p,"div",null,"compose-line");
export const stack=p=>node(p,"div",null,"tool-stack");
export const note=(p,t)=>node(p,"p",t,"wl-hint");
export function control(p,caption,current,options) {
  const label=node(p,"label",caption);
  const el=node(label,options?"select":"input");
  if (options) el.replaceChildren(...options.map(([id,text])=>new Option(text,String(id))));
  if (current!=null) el.value=String(current);
  return el;
}
export function int(el) {
  const value=Number(el.value);
  if (!Number.isSafeInteger(value) || !el.value.trim() || (el.min!=="" && value<Number(el.min)))
    throw Error("请填写有效整数。");
  return value;
}
export function scalar(p,caption,type,initial) {
  if (type==="bool") {
    const flag=control(p,caption,initial??false,[[true,"开启"],[false,"关闭"]]);
    return ()=>flag.value==="true";
  }
  const field=control(p,caption,initial);
  return ()=>{
    if (type==="text") return field.value;
    if (type==="int") return int(field);
    const value=Number(field.value);
    if (!field.value.trim() || !Number.isFinite(value)) throw Error("请填写有限的数值。");
    return value;
  };
}
export function typedFilter(p,data,env) {
  const field=control(p,"筛选属性",data?.field||"",[["","无条件"],...env.fields]);
  const fields=line(p);
  let read;
  field.onchange=()=>{
    fields.replaceChildren();
    read=null;
    if (!field.value) return;
    const kind=env.kind(field.value);
    const op=control(fields,"比较",data?.op||"eq",["bool","text"].includes(kind)?comparisons.slice(0,2):comparisons);
    const literal=scalar(fields,"目标值",kind,data?.value);
    const tolerance=kind==="real"?control(fields,"容差",data?.tolerance):null;
    read=()=>{
      const rule={field:Number(field.value),op:op.value,value:literal()};
      if (tolerance?.value) {
        rule.tolerance=Number(tolerance.value);
        if (!Number.isFinite(rule.tolerance)||rule.tolerance<0) throw Error("容差应为非负数。");
      }
      return rule;
    };
  };
  field.onchange();
  return ()=>read?.();
}
