import {termSource} from "./computation-graph.js";
function renumber(proposal,type,removed) {
  const entity = type==="entity";
  const label = entity ? "对象" : "属性";
  const list = entity ? proposal.entities : proposal.fields;
  if (!list.length || removed<1 || removed>list.length) throw Error("未选中"+label+"。");
  // All references in a proposal are one-based. The caller supplies an
  // isolated working copy, so a rejected removal cannot alter the editor.
  function shift(record,key,owner) {
    const id = Number(record[key]);
    if (entity && id>=2**31) return;
    if (id===removed) throw Error(owner+"正在使用这个"+label+"，请先调整引用。");
    if (id>removed) record[key] = typeof record[key] === "string" ? String(id-1) : id-1;
  }
  for (const law of proposal.laws) {
    const name = "「"+law.name+"」";
    if (entity && law.selector && law.selector!=="fixed") delete law.entity;
    else shift(law,entity ? "entity" : "field",name);
    if (!entity && law.op==="when") shift(law,"source",name);
  }
  if (!entity) for (const action of proposal.actions||[])
    if (action.reserve) shift(action.reserve,"field","资源预约「"+action.name+"」");
  for (const link of [...(proposal.step_links||[]),...(proposal.actions||[]).flatMap(a=>a.links||[])]) {
    if (entity) {
      shift(link,"from","关系变化「"+link.label+"」");
      shift(link,"to","关系变化「"+link.label+"」");
    }
    if (link.when) shift(link.when,entity?"entity":"field","关系条件「"+link.label+"」");
    for (const item of link.transfer||[]) shift(item,entity?"entity":"field","关系属性「"+item.name+"」");
  }
  for (const type of proposal.semantics?.types||[]) {
    if (entity) type.instances=type.instances.filter(entry=>entry.entity!==removed);
    for (const entry of type.instances) {
      if (entity) {if (entry.entity!=null) shift(entry,"entity",type.class_name);}
      else entry.fields.forEach((_,index)=>shift(entry.fields,index,"类型「"+type.class_name+"」"));
    }
  }
  if (proposal.semantics?.types) {
    proposal.semantics.types=proposal.semantics.types.filter(type=>type.instances.length);
    if (!proposal.semantics.types.length) delete proposal.semantics.types;
    if (!proposal.semantics.types && !proposal.semantics.constraints.length) delete proposal.semantics;
  }
  for (const action of proposal.actions||[]) for (const port of action.arguments||[]) if (port.write) {
    const where="行动「"+action.name+"」的输入 "+port.id;
    if (entity) {
      if (!["actor","target"].includes(port.write.to)) shift(port.write,"to",where);
    } else shift(port.write,"field",where);
  }
  const population=[...(proposal.population||[]),...(proposal.actions||[]).flatMap(action=>action.population||[])];
  for (const change of population) {
    const owner="对象变化「"+(change.name||change.category||change.op)+"」";
    if (change.op==="match") {
      const title="分配关系「"+change.label+"」";
      for (const side of [change.from,change.to]) {
        if (entity) side.objects?.forEach((_,i)=>shift(side.objects,i,title));
        else {
          if (side.key) shift(side,"key",title);
          if (side.capacity_field) shift(side,"capacity_field",title);
          if (side.where) shift(side.where,"field",title);
        }
      }
      if (!entity) for (const entry of change.computation?.inputs||[])
        for (const key of ["from","to"]) if (entry[key]) shift(entry,key,title);
      continue;
    }
    if (entity && change.entity) shift(change,"entity",owner);
    if (!entity && change.when) shift(change.when,"field",owner);
    if (!entity && change.pool) {
      for (const key of ["remaining","demand","preserve"]) if (change.pool[key]) shift(change.pool,key,owner);
      for (const resource of change.pool.resources||[]) for (const key of ["aggregate","individual"]) shift(resource,key,owner);
    }
    if (!entity && change.resolution) {
      const spec=change.resolution;
      for (const key of ["field","stamp"]) if (spec[key]) shift(spec,key,owner);
      if (spec.space) {
        for (const key of ["x_field","y_field","z_field"]) if (spec.space[key]) shift(spec.space,key,owner);
        if (spec.space.where) shift(spec.space.where,"field",owner);
      }
    }
    if (!entity) for (const slot of change.assign||[]) {
      shift(slot,"field",owner);
      if (slot.from) shift(slot,"from",owner);
    }
  }
  const graphs=[proposal.computation,...(proposal.actions||[]).map(a=>a.computation),...population.filter(x=>x.op!=="match").map(x=>x.computation)].filter(Boolean);
  if (!entity) for (const area of graphs.flatMap(g=>g.neighborhoods||[])) {
    const owner="空间邻域「"+area.id+"」";
    for (const axis of ["x_field","y_field","z_field"]) if (area[axis]) shift(area,axis,owner);
    if (area.where) shift(area.where,"field",owner);
  }
  for (const binding of [...graphs.flatMap(g=>[...g.bindings,...(g.layers||[])]),
      ...(proposal.semantics?.constraints||[])]) {
    const owner="计算或约束「"+binding.id+"」";
    if (binding.entity) shift(binding,entity?"entity":"field",owner);
    if (!entity && binding.adaptation) {
      const spec=binding.adaptation;
      for (const key of ["revision","observation","enabled","sample","consumed"]) if (spec[key]) shift(spec,key,owner);
      for (const term of spec.terms) shift(term,"field",owner);
    }
    for (const region of binding.regions||[]) {
      const name="局部区域「"+region.id+"」";
      if (entity && region.center.entity) shift(region.center,"entity",name);
      if (!entity && region.center.x_field) {shift(region.center,"x_field",name);shift(region.center,"y_field",name);}
      for (const reference of [region.value,region.extent]) if (reference?.field) {
        if (!entity) shift(reference,"field",name);
        else if (reference.entity) shift(reference,"entity",name);
      }
    }
    const rewrite=input=>{
      const parts=input.split(":");
      const offset=parts[0]==="before"?1:0;
      if (termSource(parts[offset]) || /^(in|out)\.(edge|scheduled)\./.test(parts[offset])) return parts.join(":");
      const kind=parts[offset].split(".")[0];
      if (kind==="entity") shift(parts,offset+(entity?1:2),owner);
      else if (!entity && kind==="sample") {shift(parts,offset+2,owner);shift(parts,offset+3,owner);}
      else if (!entity && ["self","actor","target","in","out","near","total","changed","present","population","with"].includes(kind)) shift(parts,offset+1,owner);
      return parts.join(":");
    };
    binding.inputs=binding.inputs.map(rewrite);
    if (binding.guard) binding.guard=rewrite(binding.guard);
    if (binding.scope?.startsWith(entity?"entity:":"with:")) binding.scope=rewrite(binding.scope);
  }
  if (!entity) for (const space of proposal.application?.spaces||[])
    for (const key of Object.keys(space.channels||{})) shift(space.channels,key,"空间「"+space.title+"」的坐标通道");
  for (const view of proposal.views||[]) for (const cue of view.feedback||[]) {
    const key=entity?"entity":"field";
    if (cue[key]!=null) shift(cue,key,"视图「"+view.title+"」的事件反馈");
  }
  for (const view of proposal.views||[]) for (const panel of view.panels) {
    const owner="作品视图「"+view.title+"」";
    const refs=entity?panel.objects:panel.fields;
    refs?.forEach((_,i)=>shift(refs,i,owner));
    if (!entity) {
      for (const name of ["order_by","group_by"]) if (panel[name]) shift(panel,name,owner);
      for (const key of Object.keys(panel.channels||{})) shift(panel.channels,key,owner);
      const graphics=record=>{
        if (!record || typeof record!=="object") return;
        for (const [name,value] of Object.entries(record)) {
          if (name==="field" || name==="reading") shift(record,name,owner);
          else graphics(value);
        }
      };
      graphics(panel.graphics);
      for (const button of panel.interactions||[]) for (const input of Object.values(button.inputs||{}))
        if (input.field!=null) shift(input,"field",owner+"中的「"+button.title+"」");
    }
  }
  const play = proposal.gameplay || {};
  if (!entity && play.initiative?.field) shift(play.initiative,"field","自主角色的结算顺序");
  if (entity) for (const control of play.controls||[]) shift(control,"actor_id","共享角色");
  for (const role of play.roles||[]) for (const channel of role.knowledge?.channels||[])
    shift(channel,entity?"subject_id":"field_id","消息通道「"+channel.title+"」");
  for (const role of play.roles||[]) for (const duty of role.directives||[]) {
    const key=entity?"entity_id":"field_id";
    const owner="职责「"+duty.title+"」";
    for (const condition of [...(duty.conditions||[]),...(duty.knowledge||[]),...(duty.goal.conditions||[])]) shift(condition,key,owner);
    for (const term of duty.goal.bindings||[]) if (term.source==="memory")
      shift(term,entity?"subject_id":"field_id",owner);
    for (const metric of duty.goal.metrics||[]) {
      if (entity) {
        for (const name of ["from","to","entity_id"]) if (metric[name]!=null) shift(metric,name,owner);
        metric.entities?.forEach((_,i)=>shift(metric.entities,i,owner));
      } else {
        if (metric.field_id!=null) shift(metric,"field_id",owner);
        if (metric.where) shift(metric.where,"field_id",owner);
      }
    }
    for (const probe of duty.goal.readings||[]) for (const location of [probe.at,probe.to]) if (location?.entity_id) {
      if (entity) shift(location,"entity_id",owner);
      else {shift(location,"x_field",owner);shift(location,"y_field",owner);}
    }
    if (entity) for (const relation of duty.goal.relations||[]) {
      shift(relation,"from",owner);shift(relation,"to",owner);
    }
    if (entity) for (const path of duty.goal.routes||[]) {
      const reason="职责「"+duty.title+"」的关系路径";
      shift(path,"from",reason);
      shift(path,"to",reason);
      path.exclude?.forEach((_,i)=>shift(path.exclude,i,reason));
    }
  }
  for (const role of play.roles||[]) {
    const view=role.vision;
    if (!view) continue;
    const name="角色视野「"+role.title+"」";
    const listInView=entity?view.objects:view.fields;
    listInView?.forEach((_,i)=>shift(listInView,i,name));
    if (!entity) for (const key of ["x_field","y_field","z_field"]) if (view[key]) shift(view,key,name);
  }
  if (!entity) for (const role of play.roles||[]) role.observed_fields?.forEach((_,i)=>shift(role.observed_fields,i,"角色记忆「"+role.title+"」"));
  if (entity) {
    for (const link of proposal.links) {
      shift(link,"from","关系「"+link.label+"」");
      shift(link,"to","关系「"+link.label+"」");
    }
    for (const role of play.roles || []) shift(role,"actor_id","角色「"+role.title+"」");
    for (const action of play.actions || [])
      action.targets?.forEach((_,i) => shift(action.targets,i,"行动的目标列表"));
  }
  for (const group of [play.actions,play.scenes,play.endings])
    for (const entry of group || [])
      for (const condition of entry.conditions || [])
        shift(condition,entity ? "entity_id" : "field_id",entry.title || "行动条件");
  list.splice(removed-1,1);
  if (!entity) for (const item of proposal.entities) item.values.splice(removed-1,1);
}

const kinds = {int:"整数",bool:"开关",real:"小数",text:"文字"};
const initial = field => field.kind === "bool" ? false : field.kind === "text" ? "" :
  Math.max(field.min_val ?? -Infinity,Math.min(0,field.max_val ?? Infinity));

export function editStructure(proposal,type,index,op,name,unit,kind="int") {
  const entity = type==="entity";
  const label = entity ? "对象" : "属性";
  const list = entity ? proposal.entities : proposal.fields;
  if (op==="add") {
    if (list.length >= (entity ? 512 : 128)) throw Error(label+"数量已达上限。");
    let n = list.length+1;
    while (list.some(item=>item.name===label+n)) n++;
    if (entity) list.push({name:label+n,values:proposal.fields.map(initial)});
    else {
      const field = {name:label+n,unit:""};
      if (kind !== "int") field.kind = kind;
      list.push(field);
      for (const item of proposal.entities) item.values.push(initial(field));
    }
    return list.length-1;
  }
  if (op==="remove") {
    renumber(proposal,type,index+1);
    return Math.min(index,list.length-1);
  }
  name = name.trim();
  if (!name || list.some((item,i)=>i!==index && item.name===name))
    throw Error(label+"名称不能为空或重复。");
  list[index].name = name;
  if (!entity) list[index].unit = unit.trim();
  return index;
}

export function structureEditor(parent,source,commit) {
  const panel = document.createElement("details");
  panel.id = "compose-structure";
  panel.className = "compose-group";
  panel.innerHTML = `<summary></summary>
    <label>新属性类型<select id="compose-field-kind"></select></label>
    <div class="gp-structure-actions">
      <button type="button" id="compose-add-entity" class="wl-text-btn">＋ 添加对象</button>
      <button type="button" id="compose-add-field" class="wl-text-btn">＋ 添加属性</button>
    </div>
    <label>调整<select id="compose-structure-item"></select></label>
    <label>名称<input id="compose-structure-name" maxlength="48" autocomplete="off"></label>
    <label>单位<input id="compose-structure-unit" maxlength="24" autocomplete="off" placeholder="可留空"></label>
    <label>对象类别<input id="compose-category" maxlength="96" autocomplete="off"></label>
    <div id="compose-assigned">
      <strong>对象拥有的属性</strong>
      <div class="compose-line">
        <button id="compose-assign-all" type="button" class="wl-text-btn">全选</button>
        <button id="compose-assign-none" type="button" class="wl-text-btn">全部取消</button>
      </div>
      <div id="compose-presence"></div>
    </div>
    <label>显示名称<input id="compose-label" maxlength="96" autocomplete="off" placeholder="默认使用属性名"></label>
    <label>谁能看到<select id="compose-visibility">
      <option value="public">所有人</option><option value="affiliated">所属角色和作者</option>
      <option value="author_only">仅作者</option>
    </select></label>
    <label>语义标识<input id="compose-semantic" maxlength="96" autocomplete="off"></label>
        <div class="wl-hint" id="compose-semantic-info">语义标识用于模型和属性的含义匹配。空间与显示通道在「应用 · 表现与交互」里设置。</div>
        <div class="calc-row">
      <label>下限<input id="compose-lower" type="number" placeholder="不限"></label>
      <label>上限<input id="compose-upper" type="number" placeholder="不限"></label>
    </div>
    <div class="gp-structure-actions">
      <button type="button" id="compose-rename" class="wl-text-btn">更新名称与单位</button>
      <button type="button" id="compose-cancel-rename" class="wl-text-btn">取消</button>
      <button type="button" id="compose-remove" class="wl-text-btn gp-remove">移除</button>
    </div>
    <p role="status" class="gp-issue"></p>`;
  panel.querySelector("summary").textContent = "对象与属性 · "+source.entities.length+" 个对象，"+source.fields.length+" 个属性";
  const $ = id => panel.querySelector("#compose-"+id);
  const choice = $("structure-item"), name = $("structure-name"), unit = $("structure-unit");
  const kind = $("field-kind");
  const settings = {category:$("category"),label:$("label"),visibility:$("visibility"),
    semantic:$("semantic"),min_val:$("lower"),max_val:$("upper")};
  const original = (item,key) => String(item[key] ?? (key === "visibility" ? "public" : ""));
  function changeSpec(target) {
    for (const [key,el] of Object.entries(settings)) {
      if (el.parentElement.hidden) continue;
      if (!el.validity.valid) { el.reportValidity(); throw Error("请检查属性设置。"); }
      if (!el.value.trim() || key === "visibility" && el.value === "public") delete target[key];
      else if (el.type === "number") {
        if (!Number.isFinite(el.valueAsNumber) || ((!target.kind || target.kind === "int") && !Number.isSafeInteger(el.valueAsNumber)))
          throw Error("请输入与属性类型匹配的范围。");
        target[key] = el.valueAsNumber;
      } else target[key] = el.value.trim();
    }
    if (target.min_val != null && target.max_val != null && target.min_val > target.max_val) throw Error("下限不能大于上限。");
  }
  for (const [value,title] of Object.entries(kinds)) kind.add(new Option(title,value));
  const message = panel.querySelector("p");
  const entries = [];
  for (const [type,items,title] of [["entity",source.entities,"对象"],["field",source.fields,"属性"]]) {
    items.forEach((item,i) => {
      entries.push({type,index:i,...item});
      const typeName = type === "field" ? " · "+kinds[item.kind || "int"] : "";
      choice.add(new Option(title+" · "+item.name+typeName,type+"-"+i));
    });
  }
  const current = () => entries[choice.selectedIndex];
  const presence=source.fields.map(field=>{
    const box=document.createElement("input");
    box.type="checkbox";
    const label=document.createElement("label");
    label.append(box,document.createTextNode(field.label||field.name));
    $("presence").append(label);
    return box;
  });
  const assign=checked=>{
    for (const input of presence) input.checked=checked;
    presence[0]?.dispatchEvent(new Event("input",{bubbles:true}));
  };
  $("assign-all").onclick=()=>assign(true);
  $("assign-none").onclick=()=>assign(false);
  const select = () => {
    const item = current();
    for (const child of panel.children) {
      if (child.tagName==="SUMMARY" || child.contains(kind) || child.contains($("add-entity")) || child===message) continue;
      child.hidden=!item;
    }
    if (!item) {
      name.value=unit.value="";
      message.textContent="先添加对象或属性，也可以直接在模型工具中建立连续场。";
      panel.open=true;
      delete panel.dataset.dirty;
      return;
    }
    $("assigned").hidden=item.type!=="entity" || !presence.length;
    if (item.type==="entity") presence.forEach((box,i)=>box.checked=item.values[i]!==null);
    name.value = item.name;
    unit.value = item.unit || "";
    unit.parentElement.hidden = item.type==="entity";
    const isEntity = item.type === "entity", numeric = !item.kind || ["real","int"].includes(item.kind);
    for (const [key,el] of Object.entries(settings)) {
      el.value = original(item,key);
      el.parentElement.hidden = (key === "category") !== isEntity || el.type === "number" && !numeric;
      if (el.type === "number") el.step = item.kind === "real" ? "any" : "1";
    }
    $("semantic-info").hidden = isEntity;
    $("rename").textContent = isEntity ? "更新对象" : "更新属性";
    message.textContent = "";
    delete panel.dataset.dirty;
    choice.disabled = false;
    panel.dispatchEvent(new Event("proposal-dirty",{bubbles:true}));
  };
  // Typing alone does not commit a rename or re-run the simulation.
  panel.oninput = event => {
    event.stopPropagation();
    if (event.target === choice || event.target === kind) return;
    const record = current();
    if (!record) return;
    if (record.type==="entity" && presence.some((box,i)=>box.checked!==(record.values[i]!==null)) ||
        name.value !== record.name || (record.type === "field" && unit.value !== (record.unit || "")) ||
        Object.entries(settings).some(([key,el]) => !el.parentElement.hidden && el.value !== original(record,key)))
      panel.dataset.dirty = "true";
    else delete panel.dataset.dirty;
    choice.disabled = Boolean(panel.dataset.dirty);
    panel.dispatchEvent(new Event("proposal-dirty",{bubbles:true}));
  };
  panel.oncompositionend = event => event.stopPropagation();
  choice.onchange = select;
  $("cancel-rename").onclick = select;
  const edit = (op,type=current()?.type) => {
    if (!type) return;
    const dirty = panel.dataset.dirty;
    if (dirty && op !== "rename") {
      message.textContent = "请先确认名称或取消输入。";
      return;
    }
    delete panel.dataset.dirty;
    try {
      commit(proposal => {
        const i = editStructure(proposal,type,current()?.index ?? -1,op,name.value,unit.value,kind.value);
        if (op === "rename") {
          const record = (type === "entity" ? proposal.entities : proposal.fields)[i];
          changeSpec(record);
          if (type==="entity") {
            const population=[...(proposal.population||[]),...(proposal.actions||[]).flatMap(a=>a.population||[])];
            const graphs=[proposal.computation,...(proposal.actions||[]).map(a=>a.computation),
              ...population.filter(x=>x.op!=="match").map(x=>x.computation)].filter(Boolean);
            for (const [j,box] of presence.entries()) {
              const field=proposal.fields[j],fid=j+1,id=i+1;
              if (box.checked) {
                if (record.values[j]===null) record.values[j]=initial(field);
                continue;
              }
              if (record.values[j]===null) continue;
              const law=proposal.laws.find(l=>(l.selector||"fixed")==="fixed" && l.entity===id && (l.field===fid || l.source===fid));
              if (law) throw Error("「"+law.name+"」正在引用 "+field.name+"。请先调整法则。");
              const read=graphs.flatMap(g=>[...g.bindings,...(g.layers||[])]).find(b=>
                b.entity===id && b.field===fid || [...b.inputs,b.guard].some(v=>v==="entity:"+id+":"+fid ||
                  b.entity===id && v==="self:"+fid));
              if (read) throw Error("「"+read.id+"」正在引用 "+field.name+"。请先调整计算。");
              if (proposal.semantics?.types?.some(type=>type.instances.some(entry=>entry.entity===id&&entry.fields.includes(fid))))
                throw Error("类型实例正在引用 "+field.name+"。请先调整类型。");
              for (const graph of graphs) for (const layer of graph.layers||[]) for (const region of layer.regions||[]) {
                const position=region.center.entity===id && [region.center.x_field,region.center.y_field].includes(fid);
                if (position || [region.value,region.extent].some(item=>item?.field===fid && (item.entity??region.center.entity)===id))
                  throw Error("局部区域「"+region.id+"」正在使用 "+field.name+"。");
              }
              const owners=["actions","endings","scenes"].flatMap(key=>proposal.gameplay?.[key]||[]);
              for (const role of proposal.gameplay?.roles||[]) for (const duty of role.directives||[]) owners.push(duty,duty.goal);
              if (owners.some(o=>o.conditions?.some(c=>Number(c.entity_id)===id && Number(c.field_id)===fid)))
                throw Error("玩法条件正在使用 "+field.name+"。请先调整条件。");
              record.values[j]=null;
            }
          }
          if (type === "field") {
            for (const obj of proposal.entities) {
              const value = obj.values[i];
              if (value!==null && (value < record.min_val || value > record.max_val))
                throw Error("「"+obj.name+"」的开局值在此范围之外。请先调整开局值。");
            }
            const game = proposal.gameplay;
            if (record.visibility && game?.roles.some(r=>r.observed_fields?.some(fid=>Number(fid)===i+1)))
              throw Error("角色正在记忆此属性，请先调整记忆设置或保持公开。");
            if (record.visibility && [...game?.actions || [],...game?.scenes || [],...game?.endings || []]
              .some(owner => owner.conditions?.some(c => Number(c.field_id) === i+1)))
              throw Error("玩法条件引用了此属性，请先修改条件或保持公开。");
          }
        }
        return type+"-"+i;
      });
    } catch (error) {
      if (dirty) panel.dataset.dirty = dirty;
      message.textContent=error.message;
    }
  };
  $("add-entity").onclick = () => edit("add","entity");
  $("add-field").onclick = () => edit("add","field");
  $("rename").onclick = () => edit("rename");
  $("remove").onclick = () => edit("remove");
  panel.onkeydown = event => {
    if (event.key==="Enter" && !event.isComposing && (event.target===name || event.target===unit)) {
      event.preventDefault();
      edit("rename");
    }
  };
  select();
  parent.append(panel);
  return selection => {
    panel.open = true;
    choice.value = selection;
    if (choice.selectedIndex<0 && entries.length) choice.selectedIndex=0;
    select();
    if (current()) name.select();
    panel.scrollIntoView({block:"nearest"});
  };
}
