import {removeBoundSource} from "./probe-editor.js";
const names=new Map([
  ["count","对象数量"],["sum","属性总量"],["mean","属性平均值"],["min","属性最小值"],["max","属性最大值"],
  ["all","全部成立"],["any","任一成立"],["relations","有效关系数"],["field","指定对象的属性"],
  ["present","对象在视野内"],["time","世界时刻"]
]);
const comparisons=new Map([["gte","至少"],["lte","至多"],["gt","高于"],["lt","低于"],["eq","等于"],["ne","不等于"]]);
const element=(tag,text,cls)=>{
  const item=document.createElement(tag);
  if (text!=null) item.textContent=text;
  if (cls) item.className=cls;
  return item;
};
const equal=(a,b)=>String(a)===String(b);
const isNumeric=kind=>kind==="int" || kind==="real";
const isAggregate=metric=>["count","sum","mean","min","max","all","any"].includes(metric);
const group=(...nodes)=>{
  const row=element("div",null,"agent-goal-pair agent-grid");
  row.append(...nodes);return row;
};
const titled=(name,node)=>{
  const label=element("label",name);
  label.append(node);return label;
};
function select(name,pairs,value,set) {
  const field=element("select");
  for (const [key,title] of pairs) field.append(new Option(title,String(key)));
  const match=pairs.find(([key])=>equal(key,value));
  if (match) field.value=String(match[0]);
  else if (value!=null && value!=="") {
    field.append(new Option("不在当前视野 · "+value,String(value)));
    field.value=String(value);
    field.setCustomValidity("请选择可见的对象或属性。");
  }
  field.onchange=()=>{field.setCustomValidity("");set(pairs[field.selectedIndex]?.[0]);};
  return titled(name,field);
}
function input(name,value,kind,set,optional=false) {
  if (kind==="bool") return select(name,[[true,"是"],[false,"否"]],value,set);
  const field=element("input");
  field.type=isNumeric(kind)?"number":"text";
  if (field.type==="number") field.step=kind==="int"?"1":"any";
  field.required=!optional && kind!=="text";
  field.value=value??"";
  field.oninput=()=>{
    const v=field.value;
    if (optional && !v.trim()) return set(undefined);
    if (kind==="int" && !Number.isSafeInteger(field.valueAsNumber)) {
      field.setCustomValidity("请输入能精确表示的整数。");return;
    }
    field.setCustomValidity("");
    if (!field.validity.valid) return;
    set(field.type==="number"?field.valueAsNumber:v);
  };
  return titled(name,field);
}
function flag(name,value,set) {
  const el=element("input");
  el.type="checkbox";el.checked=!!value;
  el.onchange=()=>set(el.checked);
  return titled(name,el);
}
function initial(kind) {return kind==="bool"?true:kind==="text"?"":0;}
function reset(row,kind) {
  row.op=isNumeric(kind)?"gte":"eq";
  row.value=initial(kind);
  delete row.tolerance;
}
function compare(parent,row,kind) {
  const ops=[...comparisons].filter(([key])=>isNumeric(kind) || key==="eq" || key==="ne");
  parent.append(group(select("比较",ops,row.op,v=>row.op=v),input("目标值",row.value,kind,v=>row.value=v)));
  if (isNumeric(kind)) {
    const tolerance=input("容差 · 可选",row.tolerance,"real",v=>{
      if (v==null) delete row.tolerance;else row.tolerance=v;
    },true);
    tolerance.lastChild.min=0;
    parent.append(tolerance);
  }
}
function action(text,fn) {
  const node=element("button",text,"btn");
  node.type="button";node.onclick=fn;return node;
}

export function roleMetrics(goal,{fields,objects,links=true,relation=""}) {
  const panel=element("details",null,"agent-item role-metrics");
  const legend=element("summary"),list=element("div",null,"tool-stack");
  panel.append(legend,list);
  const column=id=>fields.find(([key])=>equal(id,key));
  const available=metric=>fields.filter(([, ,kind])=>metric==="all" || metric==="any"?
    kind==="bool":metric==="count" || metric==="field" || isNumeric(kind));
  const options=[...names].filter(([metric])=>{
    if (metric==="relations") return links;
    if (metric==="present") return objects.length;
    if (metric==="field") return objects.length && fields.length;
    return ["count","time"].includes(metric) || available(metric).length;
  });
  const render=()=>{
    legend.textContent="量度目标与过程约束"+(goal.metrics?.length?" · "+goal.metrics.length:"");
    list.replaceChildren();
    const update=()=>{render();panel.dispatchEvent(new Event("input",{bubbles:true}));};
    for (const row of goal.metrics||[]) {
      const box=element("div",null,"agent-goal-condition agent-item");
      list.append(box);
      box.append(select("量度",options,row.metric,metric=>{
        const keep=row.throughout;
        for (const key of Object.keys(row)) delete row[key];
        row.metric=metric;
        if (keep) row.throughout=true;
        if (!["relations","time","present","count"].includes(metric)) row.field_id=available(metric)[0][0];
        if (metric==="field" || metric==="present") row.entity_id=objects[0][0];
        if (metric==="relations" && relation) row.label=relation;
        reset(row,metric==="field"?column(row.field_id)[2]:["all","any","present"].includes(metric)?"bool":"int");
        update();
      }));
      const all=[["","全部可见对象"],...objects];
      const set=(key,value)=>{if (value==null || value==="") delete row[key];else row[key]=value;};
      if (row.metric==="field" || row.metric==="present")
        box.append(select("对象",objects,row.entity_id,v=>row.entity_id=v));
      if (row.metric==="relations") {
        box.append(group(select("从",all,row.from??"",v=>set("from",v)),select("到",all,row.to??"",v=>set("to",v))));
        if (relation) box.append(element("small","可见关系 · "+relation));
        else box.append(input("关系名 · 可选",row.label,"text",v=>set("label",v),true));
        if (row.type_id!=null) box.append(element("small","关系类型编号 · "+row.type_id));
      }
      if (row.metric==="field" || isAggregate(row.metric)) {
        const columns=available(row.metric);
        if (row.metric==="count") columns.unshift(["","不限定属性"]);
        box.append(select(row.metric==="count"?"只统计具有此属性的对象":"属性",columns,row.field_id??"",v=>{
          set("field_id",v);
          if (row.metric==="field") reset(row,column(v)[2]);
          update();
        }));
      }
      if (isAggregate(row.metric)) {
        box.append(input("类别 · 可选",row.category,"text",v=>set("category",v),true),
          flag("只统计生成的对象",row.generated_only,v=>set("generated_only",v||undefined)));
        if (objects.length) {
          const subset=element("details");
          subset.append(element("summary",row.entities?.length?"指定对象 · "+row.entities.length:"统计全部可见对象"));
          for (const [id,name] of objects) subset.append(flag(name,row.entities?.some(n=>equal(id,n)),on=>{
            const remaining=(row.entities||[]).filter(n=>!equal(id,n));
            if (on) remaining.push(id);
            set("entities",remaining.length?remaining:undefined);
            subset.firstChild.textContent=remaining.length?"指定对象 · "+remaining.length:"统计全部可见对象";
          }));
          box.append(subset);
        }
        if (fields.length || row.where) box.append(select("筛选属性",[["","不筛选"],...fields],row.where?.field_id??"",v=>{
          if (v==="") delete row.where;
          else {row.where={field_id:v};reset(row.where,column(v)[2]);}
          update();
        }));
        if (row.where) compare(box,row.where,column(row.where.field_id)?.[2]??"int");
      }
      const kind=row.metric==="field"?column(row.field_id)?.[2]??"int":["all","any","present"].includes(row.metric)?"bool":
        ["count","relations","time"].includes(row.metric)?"int":"real";
      compare(box,row,kind);
      box.append(flag("从当前状态到每次行动后都须满足",row.throughout,v=>set("throughout",v||undefined)),
        action("移除量度",()=>{
          removeBoundSource(goal,"metric",goal.metrics.indexOf(row));
          goal.metrics=goal.metrics.filter(item=>item!==row);
          if (!goal.metrics.length) delete goal.metrics;
          update();
        }));
    }
    if ((goal.metrics?.length||0)<16) list.append(action("＋ 量度",()=>{
      (goal.metrics??=[]).push({metric:"count",op:"gte",value:1});update();
    }));
  };
  render();
  return panel;
}

export function metricResults(parent,rows) {
  for (const {condition,initial,predicted} of rows||[]) {
    const format=reading=>!reading.available?"未知":String(reading.value)+" · "+reading.included+" 项";
    const title=(condition.throughout?"全程":"目标")+" · "+names.get(condition.metric);
    const goal=comparisons.get(condition.op)+" "+condition.value;
    const output=element("details");
    output.append(element("summary",title+" · "+goal),
      element("p","当前 "+format(initial),"bp-hint"));
    if (predicted) output.append(element("p","预计 "+format(predicted)+(predicted.satisfied?" · 达到":" · 未达到"),"bp-hint"));
    if (condition.category) output.append(element("p","统计类别 · "+condition.category,"bp-hint"));
    if (condition.field_id) output.append(element("p","属性编号 · "+condition.field_id,"bp-hint"));
    if (condition.label) output.append(element("p","关系 · "+condition.label,"bp-hint"));
    parent.append(output);
  }
}
