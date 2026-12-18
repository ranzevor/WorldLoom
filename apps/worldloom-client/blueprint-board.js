import {mountMarks} from "./mark-panel.js";
import {objectViews,panelViews} from "./presentations.js";
import {spatialViews} from "./field-presentation.js";

function node(tag,text,cls) {
  const child=document.createElement(tag);
  if (text!=null) child.textContent=text;
  if (cls) child.className=cls;
  return child;
}
const title=field=>field.label||field.name;
const measure=(item,key)=>item?.metrics.find(m=>m.key===key);
const numeric=field=>field?.kind==="int" || field?.kind==="real";
const number=new Intl.NumberFormat("zh-CN",{maximumSignificantDigits:9});
const compare=(a,b)=>typeof a==="number" && typeof b==="number"?a-b:
  String(a).localeCompare(String(b),"zh-CN",{numeric:true});
const list=(values,convert)=>new Set(values.map(convert));
function button(text,click) {
  const el=node("button",text);
  el.type="button";
  el.onclick=click;
  return el;
}

// Each panel starts with the participant projection and can only narrow it.
// IDs are local references to projected values, never property names supplied
// by a script or a template expression.
function sourceFor(scene,spec) {
  const index=new Map([...scene.fields.values()].map(field=>[String(field.field_id),field]));
  const field=id=>index.get(String(id));
  let selected=spec.fields?.map(field).filter(Boolean)??[...scene.fields.values()];
  const fields=new Map(selected.map(f=>[f.name,f]));
  let frames;
  if (spec.space) {
    frames=spatialViews(fields.values(),scene.layers,scene.application).filter(frame=>frame.id===spec.space);
  } else if (spec.projection) {
    for (const id of Object.values(spec.channels||{})) {
      const meta=field(id);
      if (meta) fields.set(meta.name,meta);
    }
    const panel={id:"panel",title:spec.title||"空间",projection:spec.projection,
      channels:spec.channels,layer:spec.layer};
    frames=spatialViews(fields.values(),scene.layers,{...scene.application,spaces:[panel]});
  }
  const allow=spec.objects && list(spec.objects,String);
  let rows=[...scene.objects.values()].filter(item=>(!allow||allow.has(item.id)) &&
    (!spec.category || spec.category===item.category));
  const order=field(spec.order_by), grouping=field(spec.group_by);
  if (order) rows.sort((a,b)=>{
    const av=measure(a,order.name)?.value,bv=measure(b,order.name)?.value;
    if (av==null||bv==null) return Number(av==null)-Number(bv==null);
    return (spec.descending?-1:1)*compare(av,bv);
  });
  if (spec.max_rows) rows=rows.slice(0,spec.max_rows);
  const objects=new Map(rows.map(item=>[item.id,{
    ...item,connections:[],group:grouping?measure(item,grouping.name)?.reading??"未分组":item.kind||"全部",
    metrics:item.metrics.filter(m=>fields.has(m.key))
  }]));
  const relations=[],scheduled=[];
  for (const link of [...scene.relations,...scene.scheduled||[]]) {
    const a=objects.get(link.from_entity),b=objects.get(link.to_entity);
    if (!a || !b || spec.relation && spec.relation!==link.label) continue;
    (link.stage==="scheduled"?scheduled:relations).push(link);
    const name=link.label+(link.stage==="scheduled"?" · "+link.begin+" 生效":"")+(link.until!=null?" · "+link.until+" 到期":"")+Object.entries(link.properties||{}).map(([k,v])=>" · "+k+" "+v).join("");
    a.connections.push({id:b.id,title:name+" → "+b.name});
    if (a!==b) b.connections.push({id:a.id,title:name+" ← "+a.name});
  }
  const actions=spec.actions && list(spec.actions,String);
  return {...scene,objects,fields,relations,scheduled,frames,panels:undefined,
    choices:scene.choices.filter(item=>!actions||actions.has(item.rule_id)),
    layers:scene.layers.filter(item=>!spec.layer || item.id===spec.layer)};
}

function matrix({root,select,spec}) {
  const labels={sum:"合计",mean:"平均",min:"最小",max:"最大",count:"数量"};
  let markers=new Map(),selected,target,ordering=null,display;
  const updateSelection=()=>{
    for (const [id,item] of markers) {
      item.setAttribute("aria-pressed",String(id===selected));
      item.classList.toggle("target",Boolean(target?.ids.has(id)));
    }
  };
  const draw=()=>{
    const table=node("table",null,"bp-matrix");
    const columns=[...display.fields.values()];
    const grouped=spec.type==="summary";
    const values=grouped?columns.filter(numeric):columns;
    const key=spec.aggregate||"count",count=grouped&&key==="count";
    const list=[...display.objects.values()];
    markers=new Map();
    const head=table.createTHead().insertRow();
    const addHeader=(label,index)=>{
      const cell=node("th");
      const active=ordering?.index===index;
      cell.scope="col";
      if (active) cell.setAttribute("aria-sort",ordering.reverse?"descending":"ascending");
      if (grouped) cell.textContent=label;
      else cell.append(button(label+(active?ordering.reverse?" ↓":" ↑":""),()=>{
        ordering={index,reverse:active&&!ordering.reverse};
        draw();
      }));
      head.append(cell);
    };
    addHeader(grouped?"分组":"对象",-1);
    if (count) addHeader(labels.count,0);
    else values.forEach((f,i)=>addHeader(title(f)+(grouped?" · "+labels[key]:""),i));
    const body=table.createTBody();
    if (grouped) {
      const groups=new Map();
      for (const item of list) {
        if (!groups.has(item.group)) groups.set(item.group,[]);
        groups.get(item.group).push(item);
      }
      for (const [name,group] of groups) {
        const row=body.insertRow();
        row.append(node("th",name));
        if (count) row.insertCell().textContent=String(group.length);
        else for (const field of values) {
          const numbers=group.map(item=>measure(item,field.name)?.value).filter(Number.isFinite);
          const cell=row.insertCell();
          if (!numbers.length) {cell.textContent="—";continue;}
          const sum=numbers.reduce((a,b)=>a+b,0);
          const result=key==="min"?Math.min(...numbers):key==="max"?Math.max(...numbers):
            key==="mean"?sum/numbers.length:sum;
          cell.textContent=Number.isFinite(result)?number.format(result)+(field.unit?" "+field.unit:""):"超出数值范围";
        }
      }
    } else {
      if (ordering) {
        const meta=columns[ordering.index];
        const value=item=>meta?measure(item,meta.name)?.value??"":item.name;
        list.sort((a,b)=>(ordering.reverse?-1:1)*compare(value(a),value(b)));
      }
      for (const item of list) {
        const row=body.insertRow();
        const name=button(item.name,()=>select(item.id));
        name.title=item.seat || item.kind;
        markers.set(item.id,name);
        row.append(node("th"));
        row.firstChild.append(name);
        for (const field of values) row.insertCell().textContent=measure(item,field.name)?.reading??"—";
      }
    }
    const held=root.scrollLeft,top=root.scrollTop;
    root.replaceChildren(table);
    root.scrollLeft=held;root.scrollTop=top;
    updateSelection();
  };
  return {
    update(data,id){display=data;selected=id;draw();},
    select(id,reveal){selected=id;updateSelection();if(reveal)markers.get(id)?.scrollIntoView({block:"nearest"});},
    targeting(next){target=next;updateSelection();},
    marker(id){return markers.get(id);}
  };
}

function records({root,select,spec,choose}) {
  let display,selected,target;
  const markers=new Map();
  const highlight=()=>{
    for (const [id,el] of markers) {
      el.setAttribute("aria-pressed",String(selected===id));
      el.classList.toggle("target",Boolean(target?.ids.has(id)));
    }
  };
  const render=()=>{
    const section=node("div",null,"bp-reading");
    markers.clear();
    if (spec.type==="actions") {
      for (const action of display.choices) {
        const pick=button(action.title,()=>choose(action.rule_id,selected));
        pick.disabled=!action.available;
        pick.append(node("small",action.available?action.description:action.reason));
        section.append(pick);
      }
    } else {
      const items=spec.type==="record"?[display.objects.get(selected)||display.objects.values().next().value]:
        [...display.objects.values()];
      for (const item of items) {
        if (!item) continue;
        const card=node("article");
        const heading=button(item.name,()=>select(item.id));
        markers.set(item.id,heading);
        card.append(heading);
        for (const entry of item.metrics) {
          const line=node("p");
          line.append(node("small",entry.label),node("span",entry.reading));
          card.append(line);
        }
        for (const link of item.connections) card.append(button(link.title,()=>select(link.id)));
        section.append(card);
      }
    }
    if (!section.childElementCount) section.append(node("p",spec.type==="actions"?"当前没有可选行动。":"暂无可见内容。","bp-hint"));
    root.replaceChildren(section);
    highlight();
  };
  return {
    update(data,id){display=data;selected=id;render();},
    select(id,reveal){
      selected=id;
      if (spec.type==="record") render();
      else highlight();
      if (reveal) markers.get(id)?.scrollIntoView({block:"nearest"});
    },
    targeting(next){target=next;highlight();},
    marker(id){return markers.get(id);}
  };
}

// These are actual samples received while the panel is open. A gap means
// the observer lost the value. Do not interpolate through it.
function trend({root}) {
  const samples=[];
  let display,selected;
  const render=()=>{
    const item=display.objects.get(selected)||display.objects.values().next().value;
    const body=node("div",null,"bp-trend");
    if (!item) {root.replaceChildren(node("p","当前没有可追踪对象。","bp-hint"));return;}
    body.append(node("strong",item.name+" · "+samples.length+" 次观察"));
    for (const field of display.fields.values()) {
      if (!numeric(field)) continue;
      const data=samples.map(sample=>sample.values.get(item.id)?.get(field.name));
      const values=data.filter(Number.isFinite);
      if (!values.length) continue;
      const min=Math.min(...values),max=Math.max(...values);
      const header=node("header");
      header.append(node("span",title(field)),node("strong",measure(item,field.name)?.reading??"—"));
      const ns="http://www.w3.org/2000/svg";
      const svg=document.createElementNS(ns,"svg");
      svg.setAttribute("viewBox","0 0 380 90");
      svg.setAttribute("role","img");
      svg.setAttribute("aria-label",title(field)+" 最低 "+min+" 最高 "+max);
      let d="",gap=true;
      data.forEach((value,i)=>{
        if (!Number.isFinite(value)) {gap=true;return;}
        const x=6+368*i/Math.max(1,data.length-1),y=max===min?45:82-74*(value-min)/(max-min);
        d+=(gap?" M":" L")+x+" "+y;
        gap=false;
        const marker=document.createElementNS(ns,"circle");
        marker.setAttribute("cx",x);marker.setAttribute("cy",y);
        marker.setAttribute("r",data.length>50?1.8:3);
        const note=document.createElementNS(ns,"title");
        note.textContent="世界时间 "+samples[i].time+" · "+number.format(value);
        marker.append(note);svg.append(marker);
      });
      const path=document.createElementNS(ns,"path");
      path.setAttribute("d",d);svg.prepend(path);
      body.append(header,svg,node("small","时刻 "+samples[0].time+" → "+samples.at(-1).time+
        "　范围 "+number.format(min)+" ～ "+number.format(max)));
    }
    if (body.childElementCount===1) body.append(node("p","没有观测到数值。","bp-hint"));
    root.replaceChildren(body);
  };
  return {
    update(data,id) {
      display=data;selected=id;
      if (samples.at(-1)?.revision!==data.revision) {
        const values=new Map();
        for (const item of data.objects.values()) {
          const metrics=new Map(item.metrics.filter(m=>Number.isFinite(m.value)).map(m=>[m.key,m.value]));
          if (metrics.size) values.set(item.id,metrics);
        }
        samples.push({revision:data.revision,time:data.time,values});
        const points=Math.max(1,values.size)*Math.max(1,data.fields.size);
        const size=Math.min(180,Math.max(2,Math.floor(100000/points)));
        if (samples.length>size) samples.splice(0,samples.length-size);
      }
      render();
    },
    select(id){selected=id;render();}
  };
}

for (const [id,label,mount] of [
  ["marks","自绘场景",mountMarks],["table","数据表",matrix],["summary","分组统计",matrix],["trend","观察趋势",trend],
  ["cards","条目",records],["record","所选对象",records],["actions","行动",records]
]) panelViews.register({id,label,mount,supports:()=>true});

function mountPanel(context,spec,columns) {
  const shell=node("section",null,"bp-board-panel");
  shell.style.setProperty("--span",Math.min(columns,spec.span||1));
  const header=node("h3",spec.title||spec.type);
  const root=node("div",null,"bp-board-body");
  root.dataset.view=spec.type;
  shell.append(header,root);
  context.root.append(shell);
  let component,selected,controller,implementation;
  let visibleObjects=null;
  const strip=node("div",null,"bp-interactions");
  const controls=(spec.interactions||[]).map(binding=>{
    const refs=Object.values(binding.inputs||{});
    const needsSelection=binding.target==="selection" || refs.some(origin=>["selection","selection_id"].includes(origin.source));
    const needsLocation=refs.some(origin=>["u","v"].includes(origin.source));
    const action=button(binding.title,()=>{
      const command={id:binding.id,view_id:context.viewId};
      if (needsSelection) {
        if (!selected || !visibleObjects?.has(selected)) return context.toast?.("请先选择对象。",true);
        command.selection=selected;
      }
      if (needsLocation) {
        const detail={layers:spec.point_layers,positions:[]};
        for (const source of root.querySelectorAll(".field-browser,.sphere-layer"))
          source.dispatchEvent(new CustomEvent("worldloom-coordinate",{detail}));
        if (detail.positions.length!==1) {
          message.textContent=detail.positions.length?"请在一个图层中保留标记。":"请在图层上点选一个位置。";
          return;
        }
        const {layer,u,v}=detail.positions[0];
        command.point={layer,u,v};
      }
      message.textContent="";
      context.choose(String(binding.rule_id),selected,command);
    });
    if (!binding.event || binding.event==="button") strip.append(action);
    return {action,binding,needsSelection};
  });
  const trigger=(event,key)=>{
    const control=controls.find(item=>item.binding.event===event && (!key || key===item.binding.key));
    if (!control || control.action.disabled) return false;
    control.action.click();
    return true;
  };
  if (controls.some(c=>c.binding.event==="key")) {
    root.tabIndex=0;
    root.addEventListener("keydown",e=>{
      if (e.defaultPrevented || e.repeat || e.isComposing || e.ctrlKey || e.metaKey || e.altKey ||
          e.target.closest("input,select,textarea,[contenteditable]")) return;
      if (trigger("key",e.key) || (e.code && trigger("key",e.code))) e.preventDefault();
    },{signal:context.signal,capture:true});
  }
  const message=node("small","","bp-hint");
  if (controls.length) {
    message.setAttribute("role","status");
    if (strip.childElementCount) shell.append(strip);
    shell.append(message);
  }
  let choices=[];
  const refreshButtons=()=>{
    for (const {action,binding,needsSelection} of controls) {
      const rule=choices.find(option=>String(option.rule_id)===String(binding.rule_id));
      const missing=needsSelection && (!selected || !visibleObjects?.has(selected));
      action.disabled=!rule?.available || missing;
      action.title=missing?"请先选择对象":rule?.available?"填入「"+rule.title+"」":rule?.reason||"当前不可操作";
    }
  };
  const unmount=()=>{
    controller?.abort();
    controller=null;
    try {component?.dispose?.();}
    finally {
      component=null;
      implementation=null;
      root.replaceChildren();
    }
  };
  const notice=text=>{unmount();root.append(node("p",text,"bp-hint"));};
  const invoke=operation=>{
    try {return operation();}
    catch (error) {notice(error.message||"组件无法显示。");}
  };
  return {
    update(scene,id) {
      invoke(()=>{
        const source=sourceFor(scene,spec);
        visibleObjects=source.objects;
        selected=visibleObjects.has(id)?id:visibleObjects.keys().next().value;
        choices=source.choices||[];
        refreshButtons();
        const entry=panelViews.entry(spec.type)||objectViews.entry(spec.type);
        if (!entry) {notice("客户端未安装「"+spec.type+"」组件。");return;}
        header.textContent=spec.title||entry.label;
        if (!entry.supports(source,spec)) {notice("当前视角没有这个组件需要的数据。");return;}
        if (entry!==implementation) {
          unmount();
          controller=new AbortController();
          const signal=AbortSignal.any([controller.signal,context.signal]);
          implementation=entry;
          component=entry.mount({...context,root,signal,spec,inPanel:true,trigger,
            select:key=>{if (!signal.aborted) {context.select(key);trigger("select");}}});
        }
        component.update(source,selected);
      });
    },
    select(id,reveal){
      selected=visibleObjects?.has(id)?id:undefined;
      message.textContent="";
      refreshButtons();
      invoke(()=>component?.select?.(id,reveal));
    },
    targeting(target){invoke(()=>component?.targeting?.(target));},
    marker(id){return invoke(()=>component?.marker?.(id));},
    dispose(){unmount();}
  };
}

function mountBoard(context,board) {
  const root=node("div",null,"bp-board");
  root.style.setProperty("--columns",board.columns||1);
  context.root.append(root);
  const panels=board.panels.map(spec=>mountPanel({...context,root,viewId:board.id},spec,board.columns||1));
  return {
    update(scene,id){for (const item of panels) item.update(scene,id);},
    select(id,reveal){for (const item of panels) item.select(id,reveal);},
    targeting(target){for (const item of panels) item.targeting(target);},
    marker(id){for (const item of panels) {const el=item.marker(id);if (el) return el;}},
    dispose(){for (const item of panels) item.dispose();}
  };
}

export function authoredViews(views) {
  return views.map(board=>({id:"board:"+board.id,label:board.title,mount:context=>mountBoard(context,board)}));
}
