function node(tag,text) {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  return el;
}

function group(...items) {
  const row=node("div");
  row.className="gp-row agent-goal-pair";
  row.append(...items);
  return row;
}

function label(title,input) {
  const field=node("label",title);
  field.append(input);
  return field;
}

function button(title,click) {
  const control=node("button",title);
  control.type="button";control.onclick=click;return control;
}

function select(title,items,chosen,set) {
  const control=node("select");control.required=true;
  for (const [id,name] of items) control.add(new Option(name,id));
  if (!items.some(([id])=>String(id)===String(chosen)))
    control.add(new Option("请重新选择",""),0);
  control.value=items.some(([id])=>String(id)===String(chosen))?String(chosen):"";
  control.oninput=()=>{const item=items.find(([id])=>String(id)===control.value);if(item)set(item[0]);};
  return label(title,control);
}

function number(title,value,set,min,max) {
  const input=node("input");
  input.type="number";input.required=true;input.step="any";input.value=value;
  if (min!=null) input.min=min;
  if (max!=null) input.max=max;
  input.oninput=()=>{if (input.validity.valid) set(input.valueAsNumber);};
  return label(title,input);
}

export function probeEditor(goal,{layers,objects,fields,actor}) {
  const root=node("div");
  root.className="probe-editor";
  const initial=()=>({u:.5,v:.5});
  const refresh=()=>{
    draw();
    root.dispatchEvent(new Event("input",{bubbles:true}));
  };
  const edit=(probe,key,title,layer)=>{
    const point=probe[key],fixed=point.entity_id==null;
    const block=node("div");
    const sources=[["fixed","固定位置"]];
    if ((fields.length && objects.length) || !fixed) sources.push(["subject","跟随对象"]);
    block.append(select(title,sources,fixed?"fixed":"subject",type=>{
      probe[key]=type==="fixed"?initial():{
        entity_id:objects.find(([id])=>String(id)===String(actor))?.[0]??objects[0][0],
        x_field:fields[0][0],y_field:(fields[1]||fields[0])[0]};
      refresh();
    }));
    const globe=layer?.projection==="sphere";
    if (fixed) {
      const rx=globe?180:layer?.radius,ry=globe?90:layer?.radius;
      const status=node("output");
      block.append(button("使用地图标记",()=>{
        const detail={layers:[probe.layer],positions:[]};
        for (const panel of document.querySelectorAll(".field-browser,.sphere-layer"))
          panel.dispatchEvent(new CustomEvent("worldloom-coordinate",{detail}));
        if (detail.positions.length!==1) {
          status.textContent=detail.positions.length?"同一图层有多个标记，请只打开需要的视图。":"先在这张连续场地图上点选一个位置。";
          return;
        }
        const {u,v}=detail.positions[0];
        probe[key]={u,v};refresh();
      }),status);
      if (!rx || !ry) {
        block.append(group(number("u",point.u,v=>point.u=v,0,1),number("v",point.v,v=>point.v=v,0,1)));
      } else {
        block.append(group(number(globe?"经度 °":"横坐标",Number(((point.u*2-1)*rx).toPrecision(14)),n=>point.u=(1+n/rx)/2,-rx,rx),
          number(globe?"纬度 °":"纵坐标",Number(((1-point.v*2)*ry).toPrecision(14)),n=>point.v=(1-n/ry)/2,-ry,ry)));
      }
    } else {
      const selected=objects.find(([id])=>String(id)===String(point.entity_id));
      const axes=selected?.[2]?fields.filter(([id])=>selected[2].includes(String(id))):fields;
      block.append(select("对象",objects,point.entity_id,id=>{point.entity_id=id;refresh();}),
        group(select(globe?"经度属性 · 毫度":"横轴属性",axes,point.x_field,id=>point.x_field=id),
          select(globe?"纬度属性 · 毫度":"纵轴属性",axes,point.y_field,id=>point.y_field=id)));
    }
    return block;
  };
  const draw=()=>{
    root.replaceChildren();
    const probes=goal.readings||[];
    for (const [i,probe] of probes.entries()) {
      const row=node("div");row.className="agent-goal-condition gp-item";
      const layer=layers.find(x=>x.id===probe.layer);
      row.append(node("strong","量测 "+(i+1)));
      row.append(group(select("图层",layers.map(l=>[l.id,l.title||l.id]),probe.layer,id=>{probe.layer=id;refresh();}),
          select("量测方式",[["point","场值"],["length","空间距离"]],probe.to?"length":"point",type=>{
            if (type==="point") delete probe.to;else probe.to=initial();
            refresh();
          })),
        edit(probe,"at",probe.to?"起点":"读取位置",layer));
      if (probe.to) row.append(edit(probe,"to","终点",layer));
      row.append(group(select("判断",[["gte","至少"],["lte","至多"],["eq","等于"],["ne","不等于"],["gt","高于"],["lt","低于"]],probe.op,v=>probe.op=v),
        number(probe.to?"距离":"场值"+(layer?.unit?" · "+layer.unit:""),probe.value,n=>probe.value=n)),
        group(number("绝对容差",probe.tolerance??0,n=>probe.tolerance=n,0),
          select("约束时机",[["finish","到达目标时"],["each","当前及每步后"]],probe.throughout?"each":"finish",v=>{
            if(v==="each")probe.throughout=true;else delete probe.throughout;
          })),button("移除量测",()=>{
            removeBoundSource(goal,"reading",i);
            probes.splice(i,1);
            if (!probes.length) delete goal.readings;
            refresh();
          }));
      root.append(row);
    }
    if (!layers.length || probes.length>=16) return;
    root.append(button("＋ 场值或距离",()=>{
      (goal.readings??=[]).push({layer:layers[0].id,at:initial(),op:"gte",value:0});
      refresh();
    }));
  };
  draw();
  return root;
}

const parts=[["current","当前值"],["goal","目标值"],["delta","目标减当前"],["gap","当前减目标"],
  ["course","起始航向 · 毫度"],["arc","球面圆心角 · 毫度"],["u","起点 u"],["v","起点 v"],
  ["end_u","终点 u"],["end_v","终点 v"]];
const sources=[["reading","场值或距离"],["metric","量度目标"],["condition","属性目标"],["memory","角色记忆"]];
const sourceName=(choices,id)=>choices.find(row=>row[0]===id)?.[1]||id;

export function describeBindings(step) {
  return (step.bindings||[]).map(({binding,input,value,clamped,origin})=>[
    binding.port+" ← "+sourceName(sources,binding.source)+" "+(binding.source==="memory"?
      "#"+binding.subject_id+" · 属性 "+binding.field_id:binding.index),
    origin?"通道 "+origin.channel+" · t "+origin.observed_time+" · 置信度 "+Number(origin.confidence).toLocaleString("zh-CN",{style:"percent"}):sourceName(parts,binding.part),String(input),"→ "+value,clamped?"已限幅":""
  ].filter(Boolean).join(" · ")).join("，");
}

export function removeBoundSource(goal,source,index) {
  for (const term of goal.bindings||[]) {
    if (term.source!==source) continue;
    if (term.index===index+1) term.index=0;
    else if (term.index>index+1) term.index--;
  }
}

export function memoryChoices(cognition) {
  const list=cognition?.observations||[];
  return {objects:[...new Map(list.map(row=>[row.subject_id,row.subject])).entries()],
    fields:[...new Map(list.map(row=>[row.field_id,row.field])).entries()]};
}

export function memoryBinding(term,memory={}) {
  const area=node("div");
  const identity=(title,options,key)=>{
    const list=options||[];
    if (list.length) {
      if (!term[key]) term[key]=list[0][0];
      return select(title,list,term[key],n=>term[key]=n);
    }
    const raw=node("input");
    raw.required=true;raw.inputMode="numeric";raw.pattern="[1-9][0-9]*";raw.value=term[key]||"";
    raw.oninput=()=>term[key]=raw.value;
    return label(title+"编号",raw);
  };
  const channel=node("input");
  channel.placeholder="不限";channel.value=term.channel||"";
  channel.oninput=()=>{if (channel.value.trim()) term.channel=channel.value.trim();else delete term.channel;};
  area.append(group(identity("记忆对象",memory.objects,"subject_id"),identity("记住的属性",memory.fields,"field_id")),
    select("有效来源",[["known","亲历或转述"],["observed","只用直接观察"],["reported","只用转述"],["asserted","只用主动声称"]],
      term.basis||"known",value=>term.basis=value),
    group(label("限定通道",channel),number("最低置信度",term.min_confidence??0,v=>term.min_confidence=v,0,1)));
  return area;
}

export function goalBindings(goal,choices,memory={}) {
  const root=node("details"),legend=node("summary"),list=node("div");
  root.className="agent-item probe-editor";
  list.className="tool-stack";
  root.append(legend,list);
  const ports=choices.flatMap(rule=>(rule.arguments||[])
    .map(input=>({rule_id:rule.rule_id,port:input.id,numeric:["int","real"].includes(input.kind),title:rule.title+" · "+(input.label||input.id)})));
  const equal=(a,b)=>String(a.rule_id)===String(b.rule_id)&&a.port===b.port;
  const refresh=()=>{
    draw();
    root.dispatchEvent(new Event("input",{bubbles:true}));
  };
  const draw=()=>{
    const terms=goal.bindings||[];
    list.replaceChildren();
    root.hidden=!ports.length&&!terms.length;
    legend.textContent="按目标或角色记忆填写行动参数"+(terms.length?" · "+terms.length:"");
    list.append(node("small","每次行动前重新读取。目标序号从 1 开始，每类分别计数。同一行动已有固定候选组时请先移除。"));
    for (const [i,term] of terms.entries()) {
      const area=node("div");
      area.className="agent-goal-condition gp-item";
      const permitted=ports.filter(port=>!terms.some(other=>term!==other&&equal(port,other)));
      const index=number("目标序号",term.index||"",v=>term.index=v,1,term.source==="condition"?32:16);
      index.lastChild.step="1";
      const label=select("行动输入",permitted.map((port,n)=>[n,port.title]),permitted.findIndex(port=>equal(port,term)),n=>{
        const port=permitted[n];
        term.rule_id=port.rule_id;term.port=port.port;
        if (!port.numeric) {
          term.source="memory";
          for (const key of ["part","index","scale","offset","clamp"]) delete term[key];
        }
        refresh();
      });
      const port=ports.find(entry=>equal(entry,term));
      const numeric=port?.numeric;
      const source=select("参数来源",numeric?sources:sources.filter(([key])=>key==="memory"),term.source,key=>{
        for (const field of ["channel","basis","min_confidence","subject_id","field_id","index","part"]) delete term[field];
        term.source=key;
        if (key!=="memory") {term.index=1;term.part="current";}
        refresh();
      });
      area.append(label);
      if (term.source==="memory") area.append(source,memoryBinding(term,memory));
      else {
        const part=select("取值",term.source==="reading"?parts:parts.slice(0,4),term.part,value=>term.part=value);
        area.append(group(source,index),part);
      }
      if (numeric) area.append(group(number("倍数",term.scale??1,value=>term.scale=value),number("偏移",term.offset??0,value=>term.offset=value)),
        select("超出参数范围时",[["clip","取最近的边界"],["reject","跳过这项行动"]],
          term.clamp===false?"reject":"clip",v=>term.clamp=v==="clip"));
      area.append(
        button("移除动态输入",()=>{
          terms.splice(i,1);
          if (!terms.length) delete goal.bindings;
          refresh();
        }));
      list.append(area);
    }
    const free=ports.find(port=>!terms.some(entry=>equal(port,entry)));
    if (free && terms.length<64) list.append(button("＋ 动态参数",()=>{
      (goal.bindings??=[]).push({rule_id:free.rule_id,port:free.port,
        ...(free.numeric?{source:goal.readings?.length?"reading":goal.metrics?.length?"metric":"condition",index:1,part:"current"}:{source:"memory"})});
      refresh();
    }));
  };
  root.refresh=draw;
  draw();
  return root;
}
