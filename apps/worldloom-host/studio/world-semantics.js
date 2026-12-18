import {namedActors} from "./blueprint-actions.js";
import {clockPorts} from "./chronology.js";
import {Composition} from "./composition.js";
import {modelVersion,nextVersion,uses,relationMetrics} from "./computation-graph.js";
function element(tag,text,cls) {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (cls) el.className=cls;
  return el;
}
function button(text,click,cls="wl-text-btn") {
  const el=element("button",text,cls);
  el.type="button";
  el.onclick=click;
  return el;
}
function control(parent,title,value,choices) {
  const label=element("label",title);
  const el=element(choices?"select":"input");
  if (choices) el.replaceChildren(...choices.map(([key,text])=>new Option(text,key)));
  if (value!=null) el.value=String(value);
  label.append(el);
  parent.append(label);
  return el;
}
function box(parent) {
  const el=element("div",null,"compose-group");
  parent.append(el);
  return el;
}
const key=model=>model.id+"@"+model.version;
const matches=uses;
const identifier=/^[a-zA-Z0-9_.-]{1,96}$/;

function change(next,index,constraint,model) {
  const graph=next.semantics ||= {models:[],constraints:[]};
  if (index!=null) graph.constraints.splice(index,1);
  if (constraint) {
    if (graph.constraints.some(c=>c.id===constraint.id)) throw Error("已有同名语义约束。");
    const existing=graph.models.find(m=>key(m)===key(model));
    if (existing && JSON.stringify(existing)!==JSON.stringify(model))
      throw Error("同名同版本的语义模型内容不同，请修改版本号。");
    if (!existing) graph.models.push(structuredClone(model));
    graph.constraints.splice(index ?? graph.constraints.length,0,constraint);
  }
  graph.models=graph.models.filter(m=>graph.constraints.some(c=>matches(c,m)));
  if (!graph.constraints.length && !graph.types?.length) delete next.semantics;
  return constraint?.id;
}

function bindings(parent,proposal,names,previous,phase,scope,typed) {
  const ports=[];
  const choices=[["","选择来源"],["time","世界时刻"],["entity_count","对象数量"],["relation_count","关系数量"]];
  choices.push(...clockPorts(proposal.clock?.domains,typed));
  if (scope!=="world") choices.push(["subject_id","当前对象编号"]);
  if (phase==="transition")
    choices.push(["rule_id","法则编号"],["actor_id","行动者编号"],["target_id","行动目标编号"],["elapsed","经过时长"]);
  for (const [i,field] of proposal.fields.entries()) {
    const name=field.label||field.name;
    if (scope!=="world") {
      choices.push(["self:"+(i+1),"当前对象 · "+name],["present:"+(i+1),"是否具有 · "+name]);
      if (phase==="transition") choices.push(["changed:"+(i+1),"是否改变 · "+name]);
    }
    choices.push(["population:"+(i+1),"具有此属性的对象数 · "+name]);
    if (field.kind!=="text") choices.push(["total:"+(i+1),"全世界合计 · "+name]);
  }
  if (scope!=="world") choices.push(["relation","关系读数"]);
  if (proposal.fields.length && proposal.entities.length) choices.push(["object","指定对象的属性"]);
  choices.push(["raw","常量或其他来源"]);
  parent.replaceChildren();
  for (const [index,name] of names.entries()) {
    const row=box(parent);
    const candidates=proposal.fields.map((f,i)=>[f,i+1]).filter(([f])=>f.semantic===name||f.name===name);
    const fallback=scope!=="world" && candidates.length===1 ? "self:"+candidates[0][1] :
      choices.some(([id])=>id===name) ? name : "";
    const old=previous[index]||fallback;
    const prior=old.startsWith("before:");
    const token=prior?old.slice(7):old;
    const term=/^(in|out)\.(degree|pending|age|wait|remaining|active|booked|expiring):(.+)$/.exec(token);
    const link=term?[term[0],term[1],term[2],null,term[3]]:/^(in|out)(?:\.(count|mean|min|max|any|all|sum))?:(\d+):(.+)$/.exec(token);
    const kind=choices.some(([id])=>id===token) ? token : token.startsWith("entity:")?"object":link && scope!=="world"?"relation":token?"raw":null;
    const source=control(row,name,kind,choices);
    const time=control(row,"取值时刻",prior?"before:":"",[["","变化后"],["before:","变化前"]]);
    const entity=control(row,"对象",kind==="object"?token.split(":")[1]:null,proposal.entities.map((e,i)=>[i+1,e.name]));
    const field=control(row,"属性",kind==="object"?token.split(":")[2]:link?.[3],proposal.fields.map((f,i)=>[i+1,f.name]));
    const direction=control(row,"方向",link?.[1],[["in","入向"],["out","出向"]]);
    const aggregate=control(row,"读数",link?.[2]||(link?"sum":"degree"),[...relationMetrics,
      ...(proposal.fields.length?[["sum","合计"],["mean","均值"],["count","数量"],
      ["min","最小值"],["max","最大值"],["any","任一成立"],["all","全部成立"]]:[])]);
    const relation=control(row,"关系名称",link?.[4]);
    const manual=control(row,"来源",kind==="raw"?token:"");
    manual.placeholder=typed?"来源或 literal:JSON":"来源或 const:整数";
    const update=()=>{
      entity.parentElement.hidden=source.value!=="object";
      field.parentElement.hidden=source.value!=="object" && (source.value!=="relation" || relationMetrics.has(aggregate.value));
      for (const el of [direction,aggregate,relation]) el.parentElement.hidden=source.value!=="relation";
      manual.parentElement.hidden=source.value!=="raw";
      time.parentElement.hidden=phase!=="transition" || /^(changed:|rule_id|subject_id|elapsed|actor_id|target_id)/.test(source.value);
    };
    source.onchange=aggregate.onchange=update;
    update();
    ports.push(()=>{
      const prefix=time.parentElement.hidden?"":time.value;
      if (source.value==="relation") {
        if (!relation.value.trim()) throw Error("请指定关系名。");
        if (relationMetrics.has(aggregate.value)) return prefix+direction.value+"."+aggregate.value+":"+relation.value.trim();
        return prefix+direction.value+(aggregate.value==="sum"?"":"."+aggregate.value)+":"+field.value+":"+relation.value.trim();
      }
      const text=source.value==="object"?"entity:"+entity.value+":"+field.value:
        source.value==="raw"?manual.value.trim():source.value;
      if (!text) throw Error("请为 "+name+" 选择输入。");
      return prefix+text;
    });
  }
  return ()=>ports.map(read=>read());
}

  const sameType=(a,b)=>!!b&&a.reference.content_id===b.reference.content_id &&
    a.reference.version===b.reference.version && a.reference.resource.id===b.reference.resource.id;
function classDirectory(proposal,classes) {
  const graph=proposal.semantics||{};
  const actors=namedActors(proposal);
  const categories=[...new Set([...proposal.entities.map(item=>item.category||"entity"),
    ...[proposal,...proposal.actions||[]].flatMap(owner=>(owner.population||[]).map(row=>row.kind))].filter(Boolean))];
  const types=[...classes];
  for (const entry of graph.types||[]) {
    if (!types.some(type=>sameType(type,entry))) {
      const {instances,...contract}=entry;
      types.push(contract);
    }
  }
  const scopeNames={initial:"仅手工开局对象",generated:"仅生成成员",all:"全部成员"};
  const matchField=(field,model)=>(field.kind||"int")===({integer:"int",number:"real",string:"text",boolean:"bool"})[model.type] &&
    (field.unit||"")===(model.unit||"");
  return {actors,categories,types,scopeNames,matchField};
}

function typeForm(editor,proposal,{actors,categories,types,scopeNames,matchField},previous,prior) {
    const selectedType=control(editor,"类型版本",Math.max(0,types.findIndex(item=>
      sameType(item,previous))),types.map((item,index)=>[index,
      item.class_name+" @"+item.reference.version+" · "+item.reference.resource.id]));
    const scopes=[...(actors.length?[["entity","单个对象或具名成员"]]:[]),["category","按类别应用"]];
    const scope=control(editor,"绑定范围",prior?.category||!actors.length?"category":"entity",scopes);
    const entity=control(editor,"开局对象",prior?.entity??actors[0]?.[0],actors);
    const category=control(editor,"对象类别",prior?.category||categories[0]||"");
    const names=element("datalist");
    names.id=editor.closest(".class-binding-task")?"task-type-categories":"class-binding-categories";
    for (const name of categories) names.append(new Option(name,name));
    category.setAttribute("list",names.id);
    editor.append(names);
    const origin=control(editor,"成员来源",prior?.origin||"all",Object.entries(scopeNames));
    const fill=control(editor,"缺失的手工开局属性","preserve",[["preserve","保持不变"],["initialize","补入类型默认值"]]);
    const change=()=>{
      const one=scope.value==="entity";
      entity.parentElement.hidden=!one;
      origin.parentElement.hidden=category.parentElement.hidden=one;
      fill.parentElement.hidden=one?Number(entity.value)>=2**31:origin.value==="generated";
    };
    scope.onchange=origin.onchange=entity.onchange=change;
    change();
    const inputs=box(editor);
    const links=[];
    selectedType.onchange=()=>{
      const current=types[Number(selectedType.value)];
      links.length=0;
      inputs.replaceChildren(element("p","新成员优先使用已有初值，缺失时使用类型默认值。映射只显示类型和单位相符的属性。","wl-hint"));
      const ports=current.definition.content.value.effective_fields;
      for (const [index,field] of ports.entries()) {
        const name=field.component+"."+field.id;
        const options=proposal.fields.flatMap((f,i)=>matchField(f,field)?[[i+1,(f.label||f.name)+(f.unit?" · "+f.unit:"")]]:[]);
        const exact=options.filter(([id])=>{
          const property=proposal.fields[id-1];
          return property.name===field.id || property.name===name || property.semantic===name;
        });
        const old=sameType(current,previous)?prior?.fields[index]:null;
        const pick=control(inputs,name,old??(exact.length===1?exact[0][0]:""),[["","指定世界属性"],...options]);
        const condition=field.allowed?field.allowed.map(v=>JSON.stringify(v)).join("、"):
          field.min!=null||field.max!=null?(field.min??"−∞")+" 至 "+(field.max??"∞"):field.type;
        inputs.append(element("small",condition+(field.unit?" · "+field.unit:"")+" · 默认 "+JSON.stringify(field.default)));
        links.push({pick,name,field});
      }
    };
    selectedType.onchange();
    return {
      use(id,record) {
        if (!id) return false;
        if (actors.some(([n])=>String(n)===String(id))) {
          scope.value="entity";
          entity.value=String(id);
        } else if (record?.category) {
          scope.value="category";category.value=record.category;
          origin.value=record.generated?"generated":"initial";
        } else return false;
        change();
        return true;
      },
      read() {
      const selected=types[Number(selectedType.value)];
      const mapping=links.map(({pick,name})=>{
        if (!pick.value) throw Error("请选择 "+name+" 对应的世界属性。");
        return Number(pick.value);
      });
      if (mapping.length!==new Set(mapping).size) throw Error("请为每个端口分别指定独立属性。");
      const assignment=scope.value==="entity"?{entity:Number(entity.value),fields:mapping}:
        {category:category.value.trim(),origin:origin.value,fields:mapping};
      if (!assignment.category && !assignment.entity) throw Error("请选择开局对象或填写类别。");
        return {selected,assignment,links,fill};
      }
    };
}

export function classBindingTask(parent,proposal,classes,owner,send) {
  const group=element("details",null,"agent-item class-binding-task");
  parent.append(group);
  group.append(element("summary","为对象或类别接入类型"));
  const container=box(group);
  let form;
  const show=()=>{
    container.replaceChildren();
    const catalog=classDirectory(proposal,classes());
    if (!catalog.types.length) {
      container.append(element("p","请先在模型工作台登记类型，然后刷新创作能力目录。","wl-hint"));
      return;
    }
    const editor=box(container);
    form=typeForm(editor,proposal,catalog);
    const line=element("div",null,"compose-line");
    const selectContext=()=>{
      const focus=owner.selection;
      const row=owner.doc?.doc?.entities?.find(item=>String(item.id)===String(focus));
      return form.use(focus,row);
    };
    const selected=selectContext();
    const current=element("small",selected?"已定位当前选区":"可从画布选中对象，或直接选择类别。","wl-hint");
    line.append(button("使用当前选区",()=>{
      current.textContent=selectContext()?"已定位当前选区":"请选择当前世界中的对象。";
    }));
    const apply=queued=>{
      try {
        const {selected,assignment,links,fill}=form.read();
        const {fields,...conditions}=assignment;
        const plan={...conditions,class_ref:structuredClone(selected.reference),
          mapping:Object.fromEntries(links.map((link,n)=>[link.name,fields[n]]))};
        if (!fill.parentElement.hidden && fill.value==="initialize") plan.initialize=true;
        send(plan,queued);
      } catch(error) {owner.notice(error.message,true);}
    };
    line.append(button("加入任务",()=>apply(true),"btn"),button("规划类型绑定",()=>apply(false),"btn btn-primary"));
    container.append(current,line);
  };
  group.ontoggle=()=>{if (group.open && !form) show();};
  return group;
}

export function semanticEditor(parent,proposal,commit,notify,library,classes=[]) {
  const graph=proposal.semantics || {models:[],constraints:[]};
  const panel=element("details",null,"compose-group");
  panel.append(element("summary","类型与世界语义 · "+(graph.constraints.length+(graph.types?.length||0))));
  panel.append(element("p","状态约束决定开局和变化后的合法状态。转移约束还能比较行动前后。","wl-hint"));
  parent.append(panel);
  const listing=box(panel);
  const editor=box(panel);
  editor.hidden=true;
  const problem=element("p",null,"gp-issue");
  panel.append(problem);
  const available=graph.models.map(model=>({model,project:"本作品"}));
  for (const entry of library||[]) {
    if (!available.some(item=>JSON.stringify(item.model)===JSON.stringify(entry.model))) available.push(entry);
  }
  const save=edit=>{
    try {
      problem.textContent="";
      panel.dataset.dirty="false";
      commit(edit);
    } catch (error) {
      panel.dataset.dirty=editor.hidden?"false":"true";
      problem.textContent=error.message;
    }
  };
  const close=()=>{
    panel.dataset.dirty="false";
    problem.textContent="";
    editor.hidden=true;
    editor.replaceChildren();
    listing.hidden=false;
    notify(false);
  };
  const open=(index,suggested)=>{
    listing.hidden=true;
    editor.hidden=false;
    problem.textContent="";
    panel.dataset.dirty="true";
    const previous=graph.constraints[index];
    const model=previous && graph.models.find(item=>matches(previous,item));
    const id=control(editor,"约束标识",previous?.id||"");
    const message=control(editor,"条件不满足时提示",previous?.message||"");
    message.maxLength=512;
    const phase=control(editor,"执行时机",previous?.phase||"state",[["state","状态约束"],["transition","转移约束"]]);
    const scopes=[["world","整个世界"],["all","逐一约束所有对象"],
      ...actors.map(([id,title])=>["entity:"+id,"对象 · "+title]),
      ...proposal.fields.map((f,i)=>["with:"+(i+1),"具有属性 · "+(f.label||f.name)]),
      ...categories.map(c=>["category:"+c,"类别 · "+c]),
      ["actor","行动者"],["target","行动目标"]];
    const scope=control(editor,"范围",previous?.scope||"world",scopes);
    const selected=model || suggested;
    let existing=selected ? available.findIndex(entry=>JSON.stringify(entry.model)===JSON.stringify(selected)) : null;
    if (existing===-1) existing=available.push({model:selected,project:"模型库"})-1;
    const provider=control(editor,"约束模型",existing??"new",[["new","编写布尔公式"],["composition","组合计算节点"],
      ...available.map(({model,project},i)=>[i,key(model)+" · "+project])]);
    const draft=box(editor);
    const modelId=control(draft,"模型标识",model?.id||"");
    const version=control(draft,"版本",model?nextVersion(model.version):1);
    version.placeholder="版本号或标签";
    const description=control(draft,"模型说明",model?.description||"");
    const argumentsList=control(draft,"端口名，以逗号分隔",model?.inputs.join(", ")||"");
    const formula=control(draft,"返回开关值的表达式",model?.profile==="typed"?model.expression:"");
    const note=element("p",null,"wl-hint");
    const sources=box(editor);
    editor.append(note);
    const names=()=>argumentsList.value.split(/[,，]/).map(x=>x.trim()).filter(Boolean);
    let read,composition,previousNames=[];
    const render=()=>{
      const chosen=available[Number(provider.value)]?.model;
      const compound=provider.value==="composition";
      const fresh=provider.value==="new" || compound;
      draft.hidden=!fresh;
      formula.parentElement.hidden=compound;
      if (compound && !composition) composition=new Composition(draft,{graph,library:available},model,names);
      if (composition) {composition.box.hidden=!compound;composition.refresh();}
      for (const option of scope.options)
        option.disabled=phase.value!=="transition" && ["actor","target"].includes(option.value);
      if (scope.selectedOptions[0]?.disabled) scope.value="world";
      const current=fresh?names():chosen.inputs;
      let old=[];
      try { old=read?.() || []; } catch {}
      const preferred=current.map(name=>{
        const idx=previousNames.indexOf(name);
        if (idx>=0 && old[idx]) return old[idx];
        const i=model?.inputs.indexOf(name)??-1;
        return i>=0?previous.inputs[i]:"";
      });
      previousNames=current;
      note.textContent=compound?"输出节点应返回开关值，整数接口用 1 或 0。":
        fresh ? "公式可以读取多个时刻的输入，必须返回 true 或 false。" : chosen.description;
      read=bindings(sources,proposal,current,preferred,phase.value,scope.value,fresh || ["typed","response","distribution","composition"].includes(chosen.profile));
    };
    for (const field of [phase,scope,provider,argumentsList]) field.onchange=render;
    render();
    const commands=element("div",null,"compose-line");
    commands.append(button("取消",close),button("接入语义约束",()=>{
      try {
        const chosen=available[Number(provider.value)]?.model || {id:modelId.value.trim(),version:modelVersion(version.value),
          description:description.value.trim(),inputs:names(),tests:[],...(provider.value==="composition" ?
            composition.read() : {profile:"typed",expression:formula.value.trim()})};
        if (!identifier.test(id.value.trim()) || !identifier.test(chosen.id) ||
            !message.value.trim() || !chosen.description || (chosen.profile==="typed" && !chosen.expression))
          throw Error("请填写有效的标识、版本、模型和拒绝原因。");
        const constraint={id:id.value.trim(),model:chosen.id,version:chosen.version,message:message.value.trim(),
          phase:phase.value,scope:scope.value,inputs:read()};
        save(next=>change(next,index,constraint,chosen));
      } catch (error) {problem.textContent=error.message;}
    },"btn btn-primary"));
    editor.append(commands);
    notify(true);
    id.focus();
  };
  const directory=classDirectory(proposal,classes);
  const {actors,categories,types,scopeNames}=directory;
  const typeEditor=(group=-1,reference=-1)=>{
    const previous=graph.types?.[group],prior=previous?.instances[reference];
    editor.replaceChildren();
    listing.hidden=true;
    editor.hidden=false;
    problem.textContent="";
    panel.dataset.dirty="true";
    notify(true);
    const form=typeForm(editor,proposal,directory,previous,prior);

    const commands=element("div",null,"compose-line");
    commands.append(button("取消",close),button("应用类型映射",()=>save(next=>{
      const {selected,assignment,links,fill}=form.read();
      const mapping=assignment.fields;
      const meaning=next.semantics??={models:[],constraints:[]};
      const catalog=meaning.types??=[];
      if (prior) catalog[group].instances.splice(reference,1);
      for (const binding of catalog) for (const active of binding.instances) {
        if (assignment.entity && active.entity===assignment.entity) throw Error("该对象已有类型，请编辑原有映射。");
        if (assignment.category && active.category===assignment.category && (assignment.origin==="all" ||
          !active.origin || active.origin==="all" || active.origin===assignment.origin))
          throw Error("同一类别的成员来源已被覆盖，请编辑原有映射。");
      }
      let entry=catalog.find(item=>sameType(item,selected));
      if (!entry) {
        entry={...structuredClone(selected),instances:[]};
        catalog.push(entry);
      }
      entry.instances.push(assignment);
      meaning.types=catalog.filter(type=>type.instances.length);
      if (fill.value==="initialize" && !fill.parentElement.hidden) next.entities.forEach((item,i)=>{
        if (assignment.entity?assignment.entity!==i+1:(item.category||"entity")!==assignment.category) return;
        for (const [n,id] of mapping.entries()) if (item.values[id-1]==null)
          item.values[id-1]=structuredClone(links[n].field.default);
      });
    }),"btn btn-primary"));
    editor.append(commands);
  };
  for (const [group,type] of (graph.types||[]).entries()) {
    const entry=box(listing);
    entry.append(element("strong",type.class_name+" @"+type.reference.version+" · "+type.instances.length+" 项绑定"));
    const fields=type.definition.content.value.effective_fields;
    for (const [index,mapping] of type.instances.entries()) {
      const row=box(entry);
      const title=mapping.category?mapping.category+" · "+scopeNames[mapping.origin||"all"]:
        actors.find(([id])=>String(id)===String(mapping.entity))?.[1]||"#"+mapping.entity;
      row.append(element("strong",title));
      for (const [n,fieldID] of mapping.fields.entries()) {
        const field=fields[n];
        const values=field.allowed ? field.allowed.map(v=>JSON.stringify(v)).join("、") :
          field.min!=null || field.max!=null ? (field.min??"−∞")+" 至 "+(field.max??"+∞") : field.type;
        row.append(element("small",(proposal.fields[fieldID-1]?.name||"#"+fieldID)+" ← "+field.component+"."+field.id+
          " · "+values+(field.unit?" · "+field.unit:"")));
      }
      row.append(button("编辑映射",()=>typeEditor(group,index)),button("解除类型约束",()=>save(next=>{
        const meaning=next.semantics;
        meaning.types[group].instances.splice(index,1);
        meaning.types=meaning.types.filter(version=>version.instances.length);
        if (!meaning.types.length) delete meaning.types;
        if (!meaning.types && !meaning.constraints.length) delete next.semantics;
      })));
    }
  }
  if (types.length) listing.append(button("为对象或类别绑定类型",()=>typeEditor(),"btn"));
  for (const [i,c] of graph.constraints.entries()) {
    const entry=box(listing);
    entry.dataset.constraint=c.id;
    entry.append(element("strong",c.id+" · "+(c.phase==="state"?"状态":"转移")),
      element("p",c.message),element("small",c.model+" @"+c.version+" · "+c.scope));
    const commands=element("div",null,"compose-line");
    commands.append(button("编辑",()=>open(i)),button("移除",()=>save(next=>change(next,i))));
    entry.append(commands);
  }
  listing.append(button("添加约束",()=>open(null),"btn"));
  return (focus,suggested)=>{
    panel.open=true;
    if (suggested && editor.hidden) open(null,suggested);
    const row=Array.from(listing.children).find(el=>el.dataset.constraint===focus);
    (row||panel).scrollIntoView({block:"nearest"});
  };
}
