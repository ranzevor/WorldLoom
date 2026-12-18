import {classBindingTask} from "./world-semantics.js";
import {openWorkbench} from "./mcp-console.js";
import {ModelParticipants} from "./model-participants.js";
import {PortSheet} from "./port-contract.js";
import {contractForm} from "./model-workshop.js";
import {probeEditor} from "/play/probe-editor.js";
import {DistributionEditor} from "./distribution.js";
import {pairingEditor,showPairing,showPool} from "./population.js";
import {packageEditor} from "./work-editors.js";
import {AdaptationEditor} from "./adaptation.js";
import {neighborhoodSource,neighborhoodForm,operators} from "./neighborhood.js";
import {BriefBoard} from "./briefs.js";
import {clockPorts,timeWindow} from "./chronology.js";
import {families,exterior,outputs,showResponse} from "./response.js";
import {modelVersion,relationMetrics,edgeMetrics,usableMeasure} from "./computation-graph.js";
import {ObjectTable} from "./object-table.js";
import {ActionInputs} from "/play/action-inputs.js";
import {actionNames,actionFor,namedActors,hasParameter,hasTarget} from "./blueprint-actions.js";
import {creatorTool} from "./api.js";
import {CommissionEditor,commissioned,showCommission} from "./commission.js";

const $=id=>document.getElementById(id);
const run=(body,options)=>creatorTool("agent",body,options);
const requestID=()=>crypto.randomUUID?.() || Date.now().toString(36)+Math.random().toString(36).slice(2);

function item(tag,text,cls) {
  const node=document.createElement(tag);
  if (text!=null) node.textContent=text;
  if (cls) node.className=cls;
  return node;
}
function group(...children) {
  const box=item("div",null,"agent-grid");
  box.append(...children);
  return box;
}
function label(text,control) {
  const node=item("label",text);
  node.append(control);
  return node;
}
function button(text,click,style="btn") {
  const node=item("button",text,style);
  node.type="button";
  node.onclick=click;
  return node;
}
function select(rows,selected) {
  const node=item("select");
  node.replaceChildren(...rows.map(([key,text])=>new Option(text,String(key))));
  if (rows.some(([key])=>String(key)===String(selected))) node.value=String(selected);
  return node;
}
function input(hint="",value="") {
  const node=item("input");
  node.placeholder=hint;
  node.value=value;
  return node;
}
function parse(text) {
  return JSON.parse(text,(_,n)=>{
    if (Number.isInteger(n) && !Number.isSafeInteger(n)) throw Error("整数超出精确范围。");
    return n;
  });
}
function object(text) {
  const data=parse(text);
  if (data===null || typeof data!=="object" || Array.isArray(data)) throw Error("请使用 JSON 对象描述任务。");
  return data;
}
function detail(title,value) {
  const node=item("details");
  node.append(item("summary",title),item("pre",JSON.stringify(value,null,2)));
  return node;
}
function sourceKey(doc) {
  return doc.sourceKind==="instance" ? doc.key+"@"+doc.doc?.revision : doc.proposalJSON || "";
}

const fieldLabels=new Map(Object.entries({
  title:"名称",summary:"简介",fields:"属性",relation_fields:"关系属性",entities:"对象",links:"关系",laws:"法则",clock:"时间",
  gameplay:"参与方式",actions:"行动",step_links:"自动关系",semantics:"世界语义",computation:"计算",
  models:"模型",bindings:"计算绑定",population:"对象演化",views:"视图",application:"表现与交互",policy:"环境",params:"参数",
  layers:"连续场",structures:"结构",cells:"空间",roles:"角色",controls:"控制",directives:"职责",
  endings:"结局",scenes:"场景",inputs:"输入",source:"来源",conditions:"条件",values:"初始值",
  schedule:"时间安排",constraints:"约束",expression:"公式",name:"名称",field:"属性编号",
  amount:"数值",entity:"对象编号",label:"标签",visibility:"可见范围",period:"周期"
}));

function locate(root,path) {
  let current=root;
  for (const key of path) {
    const id=typeof key==="number"?key-1:key;
    if (current==null || !Object.hasOwn(current,id)) throw Error("无法定位 "+JSON.stringify(path));
    current=current[id];
  }
  return current;
}

function shortValue(value) {
  if (Array.isArray(value)) return value.length+" 项";
  if (value && typeof value==="object") return value.name || value.title || value.id || Object.keys(value).length+" 个设置";
  const text=JSON.stringify(value);
  return text?.length>96?text.slice(0,96)+"…":text;
}

function deliveryText(value) {
  const state={staged:"在独立试运行中",undone:"已撤销，可重做",superseded:"撤销后另有编辑",
    excluded:"应用时未选用",discarded:"已放弃试运行",applied:"已随编辑批次应用到原世界"}[value.state];
  return "第 "+value.batch+" 批 · "+state+" · 草稿 r"+value.revision+
    (value.runtime_revision!=null?" · 世界 r"+value.runtime_revision:"")+
    (value.retained?" · 保留当前值 "+value.retained+" 项":"");
}

function mergeConflicts(planner,pending,view) {
  const {result,request,offer,doc}=pending;
  const conflicts=result.conflicts;
  const rows=item("div",null,"proposal-lines");
  const counter=item("output");
  const choices=new Map((request.resolutions||[]).map(row=>[row.index,row.choice]));
  const pickers=[];
  const submit=button("按选择合并并试运行",()=>{
    if (planner.result!==pending || planner.job || planner.blocked) return;
    if (planner.surface.document!==doc || pending.key!==sourceKey(doc))
      return planner.notice("画布已改变，请重新打开提议。",true);
    return planner.plan({...request,base_id:result.base_id,
      resolutions:[...choices].map(([index,choice])=>({index,choice}))},offer,result.plan_id);
  },"btn btn-primary");
  const show=()=>{
    const unset=conflicts.filter(row=>!choices.has(row.index));
    counter.textContent=unset.length?"还需处理 "+unset.length+" 项":"已选择全部冲突项";
    submit.disabled=!!unset.length;
  };
  function side(entry,key,title) {
    const block=item("div",null,"offer-choice");
    block.append(item("strong",title));
    if (Object.hasOwn(entry,key)) {
      const value=entry[key];
      block.append(item("pre",JSON.stringify(value,null,2)));
    } else if (entry[key+"_detail"]) {
      const summary=entry[key+"_detail"];
      block.append(item("p",[summary.name,summary.size!=null?summary.size+" 项":null,summary.bytes+" 字节"].filter(Boolean).join(" · ")));
      if (key==="offer" && entry.op!=="remove") {
        const details=item("details");
        details.append(item("summary","展开内容"));
        details.ontoggle=()=>{
          if (details.open && details.childElementCount===1)
            details.append(item("pre",JSON.stringify(locate(offer.definition,entry.path),null,2)));
        };
        block.append(details);
      }
    } else block.append(item("small",key==="offer"?"删除此项":"当前没有此项"));
    return block;
  }
  for (const entry of conflicts) {
    const groupName=entry.path.map(key=>typeof key==="number"?"#"+key:fieldLabels.get(key)||key).join(" › ");
    const block=item("section",null,"proposal-line");
    const options=[["","选择要保留的内容"],["current","保留当前值"]];
    if (entry.available) options.push(["offer","使用提议值"]);
    const selectValue=select(options,choices.get(entry.index)||"");
    selectValue.setAttribute("aria-label",groupName);
    selectValue.onchange=()=>{
      if (selectValue.value) choices.set(entry.index,selectValue.value);
      else choices.delete(entry.index);
      show();
    };
    pickers.push(selectValue);
    block.append(item("strong",groupName),item("p",entry.reason),
      group(side(entry,"current","当前作品"),side(entry,"offer","创作提议")),selectValue);
    if (!entry.available) block.append(item("small","如需采用该项，请按当前结构重新规划。"));
    rows.append(block);
  }
  const keep=button("全部保留当前值",()=>{
    pickers.forEach((choice,i)=>{choice.value="current";choices.set(conflicts[i].index,"current");});
    show();
  },"wl-text-btn");
  view.hidden=false;
  view.replaceChildren(item("strong",offer.title+" · 合并提议"),
    item("p","其余改动将自动合并。选择后可查看结果，再决定是否接手。"),
    group(keep,button("重新读取",()=>planner.inspect(offer),"wl-text-btn")),rows,counter,submit);
  planner.notice("双方都修改了 "+conflicts.length+" 处内容。");
  show();
}

function offerDelta(view,result) {
  if (!result.merge_id) return;
  view.append(item("small",result.rebased?"已合入当前开局，保留了 "+result.retained+" 项冲突中的当前值。":"提议与当前开局一致。"));
  const changes=result.change_set||[];
  const pane=item("details",null,"proposal-diff"),rows=item("div",null,"proposal-lines");
  pane.append(item("summary","相对当前作品的改动 · "+changes.length),rows);
  for (const change of changes) {
    const {op,path}=change;
    const name=path.map(key=>typeof key==="number"?"#"+key:fieldLabels.get(key)||key).join(" › ");
    const row=item("div",null,"proposal-line");
    row.append(item("strong",name));
    const prior=Object.hasOwn(change,"previous")?shortValue(change.previous):
      change.previous_size!=null?change.previous_size+" 项":change.previous_bytes!=null?change.previous_bytes+" 字节":"";
    const next=op==="remove"?"删除":shortValue(locate(result.proposal,change.source_path||path));
    row.append(item("p",prior?prior+" → "+next:next));
    rows.append(row);
  }
  view.append(pane);
}

function replacementOffer(planner,view,pending) {
  const {doc,request,result,offer}=pending;
  view.append(item("p","合并结果需要按当前修订重新审核。原提议仍由提交者和作者处理。"));
  if (request.draft_id && !doc.clean) {
    view.append(item("small","请保存当前作品后重新打开此提议。"));
    return;
  }
  const publish=button("提交合并结果供审核",async()=>{
    if (planner.job || planner.result!==pending || sourceKey(doc)!==pending.key)
      return planner.notice("请重新读取当前提议。",true);
    const sections=new Set(result.change_set.map(edit=>edit.path[0]));
    if (sections.has("actions") || sections.has("laws") || sections.has("clock")) {
      for (const field of ["gameplay","views"]) if (result.proposal[field]) sections.add(field);
    }
    const edits=[...sections].map(key=>Object.hasOwn(result.proposal,key)?
      {op:"set",path:[key],value:result.proposal[key]}:{op:"remove",path:[key]});
    const target=request.world_key?{world_key:request.world_key}:request.draft_id?
      {draft_id:request.draft_id,expected_revision:request.expected_revision}:{proposal:request.proposal};
    const task={op:"offer",...target,base_id:result.base_id,steps:Number(result.steps),edits,
      request_id:pending.replacementID??=requestID()};
    if (offer.intent) task.intent=offer.intent;
    if (result.rehearsals?.length) task.rehearsals=result.rehearsals;
    if (result.assessment?.criteria) task.tune=result.assessment.criteria;
    if (offer.monitor) {
      const {when,outcome,active_id,objective}=offer.monitor;
      task.monitor={when,outcome,...(active_id?{active_id,expected_objective:objective}:{objective})};
    }
    publish.disabled=true;
    try {
      const replacement=await run(task);
      if (planner.result!==pending) return;
      planner.clearPlan();
      planner.notice("已提交合并提议 · "+replacement.offer.offer_id);
      await planner.refresh();
    } catch (error) {planner.notice(error.message,true);publish.disabled=false;}
  },"btn btn-primary");
  view.append(publish);
}

function reviewChanges(planner,view,pending) {
  const {result,request,doc,offer}=pending;
  const deltas=result.change_set;
  if (offer || !deltas?.length) return;
  const area=item("details",null,"proposal-diff"),summary=item("summary");
  const filters=select([["","全部改动"],...Array.from(new Set(deltas.map(change=>change.path[0])),key=>[key,fieldLabels.get(key)||key])]);
  const search=input("查找对象、改动、属性");
  search.type="search";
  const all=input();all.type="checkbox";
  const list=item("div",null,"proposal-lines"),footer=item("div",null,"agent-item");
  const notice=item("output");
  const apply=button("按选择重新规划",async()=>{
    if (planner.result!==pending || planner.job || planner.blocked) return;
    try {
      if (sourceKey(doc)!==pending.key || planner.surface.document!==doc) throw Error("作品已变化，请重新规划。");
      const edits=[];
      for (const row of rows) {
        if (!row.use.checked) continue;
        const {op,path}=row.change;
        const patch={op,path};
        if (op!=="remove") {
          patch.value=row.input?parse(row.input.value):row.value;
          if (op==="set" && Object.hasOwn(row.change,"previous") && JSON.stringify(patch.value)===JSON.stringify(row.change.previous))
            continue;
        }
        if (Object.hasOwn(row.change,"previous")) patch.expected=row.change.previous;
        edits.push(patch);
      }
      if (!edits.length) throw Error("没有可重新规划的改动。");
      const next={base_id:result.base_id,edits};
      for (const name of ["world_key","draft_id","expected_revision","seed","proposal","intent","steps","budget_ref",
                         "brief_id","expected_brief_revision"]) if (Object.hasOwn(request,name)) next[name]=request[name];
      if (!next.world_key && !next.draft_id && !next.proposal && !next.seed) throw Error("请重新打开所选作品。");
      notice.textContent="正在独立试运行…";
      await planner.plan(next,null,result.plan_id);
      if (view.isConnected && planner.result!==pending) view.scrollIntoView({block:"nearest"});
      if (planner.result===pending) notice.textContent=$("agent-message").textContent;
    } catch (error) {notice.textContent=error.message;}
  },"btn btn-primary");
  const rows=deltas.map(change=>{
    const {op,path}=change;
    const value=op==="remove"?undefined:locate(result.proposal,change.source_path||path);
    const row=item("div",null,"proposal-line");
    const use=input();use.type="checkbox";use.checked=true;
    const heading=path.map(key=>typeof key==="number"?"#"+key:fieldLabels.get(key)||key).join(" › ");
    const title=(op==="remove"?"删除":change.created?"新增":"修改")+" · "+heading;
    const header=item("label");
    header.append(use,item("strong",title));
    row.append(header);
    if (change.title) row.append(item("small",change.title));
    let previous="";
    if (Object.hasOwn(change,"previous")) previous=shortValue(change.previous);
    else if (change.previous_size!=null) previous=change.previous_size+" 项";
    else if (change.previous_bytes!=null) previous=change.previous_bytes+" 字节";
    const comparison=op==="remove"?"移除 "+previous:(previous?previous+" → ":"")+shortValue(value);
    row.append(item("div",comparison));
    const data={use,change,row,value,search:[title,change.title,comparison].join(" ").toLowerCase()};
    if (op!=="remove") {
      const details=item("details");
      details.append(item("summary","编辑此项"));
      details.ontoggle=()=>{
        if (!details.open || data.input) return;
        const editor=data.input=item("textarea");
        data.initial=editor.value=JSON.stringify(value,null,2);
        editor.rows=Math.min(10,Math.max(2,editor.value.split("\n").length));
        editor.spellcheck=false;
        editor.oninput=()=>{use.checked=true;update();};
        details.append(label("拟采用值 · JSON",editor));
      };
      row.append(details);
    }
    list.append(row);
    return data;
  });
  function update() {
    const selected=rows.filter(row=>row.use.checked);
    const visible=rows.filter(row=>!row.row.hidden);
    const active=visible.filter(row=>row.use.checked).length;
    pending.edited=selected.length!==rows.length || rows.some(r=>r.input && r.input.value!==r.initial);
    if (pending.adoption) pending.adoption.disabled=!!(pending.incompatible || pending.edited);
    all.checked=active>0 && active===visible.length;
    all.indeterminate=active>0 && active<visible.length;
    all.disabled=visible.length===0;
    apply.disabled=!selected.length || !pending.edited;
    summary.textContent="取舍开局改动 · "+selected.length+" / "+rows.length;
    notice.textContent=pending.edited?"已调整选择，重新规划后可接手。":"";
  }
  const show=()=>{
    const query=search.value.trim().toLowerCase();
    for (const row of rows) row.row.hidden=Boolean(filters.value && row.change.path[0]!==filters.value || query && !row.search.includes(query));
    update();
  };
  all.onchange=()=>{for (const row of rows) if (!row.row.hidden) row.use.checked=all.checked;update();};
  for (const row of rows) row.use.onchange=update;
  search.oninput=filters.onchange=show;
  footer.append(notice,apply);
  area.append(summary,group(filters,search),label("选择当前显示的改动",all),list,footer);
  view.append(area);
  update();
}

class DecisionTable {
  constructor(form) {
    this.form=form;
    this.box=item("div",null,"agent-item");
    this.rows=item("div",null,"agent-item");
    this.otherwise=input("JSON 标量或公式树");
    this.box.append(item("small","按顺序使用首个满足条件的结果。文字用双引号包围。"),
      this.rows,button("添加分支",()=>this.branch(),"wl-text-btn"),label("其余情况",this.otherwise));
    this.branch();
    this.box.hidden=true;
  }

  changed() {this.form.planner.clearPlan();}
  branch() {
    const row=item("div",null,"agent-item");
    const mode=select([["all","同时满足"],["any","任一满足"]]);
    const then=input("JSON 标量或公式树");
    const clauses=item("div",null,"agent-item");
    const addClause=()=>{
      const box=item("div",null,"agent-item");
      const port=select(this.form.names().map(name=>[name,name]));
      port.dataset.port="true";
      const comparison=select([["==","等于"],["!=","不等于"],["<","小于"],["<=","不超过"],[">","大于"],[">=","至少"]]);
      const value=input("比较值");
      box.append(group(label("端口",port),label("比较",comparison)),value,
        button("移除条件",()=>{box.remove();this.changed();},"wl-text-btn"));
      box.read=()=>{
        if (!port.value || !value.value.trim()) throw Error("请填写比较端口和值。");
        return {port:port.value,op:comparison.value,value:parse(value.value)};
      };
      clauses.append(box);
      this.changed();
    };
    addClause();
    row.append(mode,clauses,button("添加条件",addClause,"wl-text-btn"),label("满足时",then),
      group(button("上移",()=>{if (row.previousElementSibling) row.previousElementSibling.before(row);this.changed();},"wl-text-btn"),
        button("删除分支",()=>{row.remove();this.changed();},"wl-text-btn")));
    row.read=()=>{
      if (!clauses.childElementCount || !then.value.trim()) throw Error("分支需要条件和结果。");
      return {mode:mode.value,when:[...clauses.children].map(c=>c.read()),then:parse(then.value)};
    };
    this.rows.append(row);
    this.changed();
  }

  ports() {
    for (const slot of this.box.querySelectorAll("[data-port]")) {
      const current=slot.value,ports=this.form.names();
      slot.replaceChildren(...ports.map(name=>new Option(name,name)));
      if (ports.includes(current)) slot.value=current;
    }
  }

  read() {
    if (!this.rows.childElementCount || !this.otherwise.value.trim()) throw Error("请填写条件表分支和其余情况的输出。");
    return {cases:[...this.rows.children].map(row=>row.read()),otherwise:parse(this.otherwise.value)};
  }
}

function modelPointer(provider) {
  const value={model:provider.model.id,version:provider.model.version};
  if (provider.content_id) value.content_id=provider.content_id;
  return value;
}

class UnitPath {
  constructor(form,caption,previous) {
    this.box=item("details",null,"agent-item");
    this.box.append(item("summary",caption));
    this.form=form;
    this.entries=form.list.filter(({model})=>model.profile==="conversion" && model.contract?.output && model.inputs?.length===1);
    this.box.hidden=!this.entries.length;
    this.choices=[];
    if (!this.entries.length) return;
    const stack=item("div",null,"tool-stack");
    const text=({model,project,content_id})=>{
      const start=model.contract.inputs[model.inputs[0]],end=model.contract.output;
      return start.semantic+" · "+start.unit+" → "+end.unit+" · "+model.id+" @"+model.version+" · "+
        project+(content_id?" · "+content_id.slice(-7):"");
    };
    const choices=this.entries.map((entry,i)=>[String(i),text(entry)]);
    const add=entry=>{
      if (this.choices.length>=63) return;
      const index=entry?this.entries.findIndex(row=>JSON.stringify(row.model)===JSON.stringify(entry.model)):0;
      const choice=select([["","选择换算模型"],...choices],index<0?"":String(index));
      const row=item("div",null,"agent-item");
      const math=item("small");
      const refresh=()=>{
        if (choice.value==="") {math.textContent="";return;}
        const {numerator,denominator,offset=0}=this.entries[Number(choice.value)].model.conversion;
        math.textContent="× "+numerator+" ÷ "+denominator+(offset<0?" − "+(-offset):offset>0?" ＋ "+offset:"");
      };
      choice.onchange=refresh;
      refresh();
      this.choices.push(choice);
      row.append(group(choice,button("移除",()=>{
        this.choices.splice(this.choices.indexOf(choice),1);row.remove();form.planner.clearPlan();
      },"wl-text-btn")),math);
      stack.append(row);
    };
    this.box.append(item("small","按数据流动的顺序指定。留空时沿用上方的连接策略。"),stack,
      button("＋ 换算一步",()=>{add();form.planner.clearPlan();},"wl-text-btn"));
    if (previous) for (const choice of previous.choices)
      if (choice.value!=="") add(previous.entries[Number(choice.value)]);
    this.box.open=!!previous?.box.open;
  }
  values() {
    return this.choices.map(choice=>{
      if (!choice.value) throw Error("请选择换算模型或移除这一步。");
      return this.entries[Number(choice.value)];
    });
  }
  wrap(source) {
    for (const entry of this.values()) {
      const inputs=source===undefined?{}:{[entry.model.inputs[0]]:source};
      source={derive:{...modelPointer(entry),resolve:"properties",inputs}};
    }
    return source;
  }
  apply(goal) {
    const steps=this.values();
    if (steps.length) goal.via=steps.map(modelPointer);
    return goal;
  }
}

class SharedOutputs {
  constructor(form) {
    this.form=form;
    this.panel=item("details",null,"agent-item");
    this.panel.hidden=true;
    this.rows=[];
  }
  refresh(model,bindings) {
    this.panel.hidden=true;
    const form=this.form;
    if (!model) return;
    const signature=JSON.stringify(model.inputs);
    const choices=form.list.filter(entry=>JSON.stringify(entry.model.inputs)===signature);
    if (choices.length<2 || form.fields.length<2) return;
    this.panel.hidden=false;
    this.bindings=bindings;
    const key=JSON.stringify([model.id,model.version,form.field.value,form.target.value,form.action(),choices.map(entry=>entry.content_id||entry.model.id)]);
    if (this.key===key) return;
    this.key=key;
    this.rows=[];
    const body=item("div",null,"tool-stack");
    const summary=item("summary","共用这些输入，更新更多属性");
    const add=button("＋ 增加联动输出",()=>{
      const used=new Set([form.field.value,...this.rows.map(entry=>entry.field.value)]);
      const remaining=form.fields.filter(([field])=>!used.has(String(field)));
      if (!remaining.length || this.rows.length>=63) return form.planner.notice("没有其他可写入的属性。",true);
      const entry={};
      entry.field=select(form.fields.filter(([field])=>String(field)!==form.field.value));
      entry.model=select(choices.map(({model,project},i)=>[String(i),model.id+" @"+model.version+" · "+project]));
      const note=item("small");
      const action=item("input");action.type="checkbox";
      const replace=label("",action);
      const match=()=>{
        const spec=choices[Number(entry.model.value)].model;
        note.textContent=spec.description;
        const writer=this.bindings.find(binding=>!binding.candidate && Number(binding.field)===Number(entry.field.value) &&
          String(binding.entity)===(form.populationMode()?"actor":form.target.value));
        entry.replace=writer?.id;
        action.checked=false;
        replace.hidden=!writer;
        if (writer) replace.replaceChildren(action,"替换 "+writer.id);
      };
      entry.field.value=String(remaining[0][0]);
      const choose=()=>{
        const field=form.proposal.fields[Number(entry.field.value)-1];
        const suggested=choices.findIndex(entry=>fitsOutput(entry.model,field));
        if (suggested>=0) entry.model.value=String(suggested);
        match();
      };
      entry.field.onchange=choose;
      entry.model.onchange=match;
      const remove=button("移除",()=>{
        this.rows=this.rows.filter(row=>row!==entry);
        box.remove();
        form.planner.clearPlan();
      },"wl-text-btn");
      const box=item("div",null,"agent-item");
      const via=new UnitPath(form,"指定输出换算路径");
      box.append(group(label("输出属性",entry.field),label("计算模型",entry.model)),note,via.box,replace,remove);
      entry.read=()=>{
        if (entry.replace && !action.checked) throw Error("请确认是否替换联动属性的计算 "+entry.replace);
        return via.apply({...modelPointer(choices[Number(entry.model.value)]),field:Number(entry.field.value),
          ...(entry.replace?{replace:entry.replace}:{})});
      };
      body.append(box);
      this.rows.push(entry);
      choose();
      form.planner.clearPlan();
    },"wl-text-btn");
    this.panel.replaceChildren(summary,item("small","各项使用相同端口和步初状态，一次结算。"),body,add);
  }
  apply(goal) {
    if (this.panel.hidden || !this.rows.length) return;
    if (goal.read_mode==="current" || goal.combine || goal.adaptation)
      throw Error("使用联动输出时，请选择读取起始状态并关闭分别合成或校准。");
    goal.also=this.rows.map(entry=>entry.read());
    if (new Set([goal.field,...goal.also.map(entry=>entry.field)]).size!==goal.also.length+1)
      throw Error("每个联动输出需要选择不同的属性。");
  }
}

class Development {
  constructor(planner,name,changed) {
    this.planner=planner;
    this.box=item("div",null,"agent-item");
    this.name=input("模型标识",name);
    this.version=input("版本号或标签",1);
    this.description=input("此模型计算什么");
    this.slots=input("输入端口名，以逗号分隔");
    this.expression=item("textarea");
    this.expression.rows=2;
    this.expression.spellcheck=false;
    this.expression.placeholder="使用端口名编写表达式";
    this.method=select([["formula","公式"],["table","条件表"],["infer","从观测推导"],["distribution","创建概率模型"],["conversion","单位换算"],["code","开发源码扩展"],["commission","委托提供者开发"]]);
    this.signature=new PortSheet(this.box,()=>this.names());
    this.table=new DecisionTable(this);
    this.inference=new InferenceGrid(this);
    this.assignment=new CommissionEditor(this);
    this.publish=item("input");
    this.publish.type="checkbox";
    this.publishLine=label("登记为可复用的模型版本",this.publish);
    this.contract=item("div",null,"agent-item");
    this.contract.hidden=true;
    this.code=item("div",null,"agent-item");
    this.code.hidden=true;
    this.language=select([["wasm_c_subset","可移植 C 函数 · WebAssembly"],["native_cxx","C++ 动态库"],["worker_cxx","C++ 独立进程"]]);
    this.entry=input("导出函数名");
    this.program=item("textarea");
    this.program.spellcheck=false;this.program.rows=14;this.program.className="mono";
    this.code.append(this.language,label("执行入口",this.entry),label("源码",this.program));
    this.publication=()=>{
      const code=this.method.value==="code",commission=this.method.value==="commission";
      const active=code || !commission && this.publish.checked;
      this.publishLine.hidden=commission || code;
      this.code.hidden=!code;
      this.contract.hidden=!active;
      const toolchain=code?this.language.value:"worldloom_scalar";
      if (toolchain==="native_cxx") this.entry.value="worldloom_ext_query_i64";
      this.entry.readOnly=toolchain==="native_cxx";
      const ports=this.names();
      const key=JSON.stringify([ports,toolchain]);
      if (active && key!==this.contractKey) {
        this.contractKey=key;
        this.contract.replaceChildren(item("small","按端口顺序给出契约输入与期望结果。登记前可审阅源码和制品。"));
        this.cases=contractForm(this.contract,{ports,toolchain,test_inputs:[]});
      }
      if (planner.form?.run) planner.form.run.textContent=active||commission?"创建协作任务":"规划并试运行";
    };
    this.publish.onchange=this.language.onchange=()=>{this.publication();planner.clearPlan();};

    this.distribution=new DistributionEditor(null,()=>this.names());
    this.distribution.box.hidden=true;
    this.fixed=item("div",null,"agent-item");
    this.fixed.hidden=true;
    this.chooseModel=model=>{
      if (![...this.method.options].some(o=>o.value==="fixed"))
        this.method.add(new Option("已选模型组合","fixed"));
      this.locked=structuredClone(model);
      this.fixed.replaceChildren(item("strong","固定 "+model.nodes.length+" 个节点"),detail("模型版本和端口",model));
      this.method.value="fixed";this.method.onchange();
      planner.clearPlan();
    };
    this.method.onchange=()=>{
      this.fixed.hidden=this.method.value!=="fixed";
      this.signature.box.hidden=["fixed","infer","code","commission"].includes(this.method.value);
      this.signature.refresh(this.method.value);
      this.distribution.box.hidden=this.method.value!=="distribution";
      this.assignment.box.hidden=this.method.value!=="commission";
      this.description.parentElement.hidden=!this.assignment.box.hidden;
      if (!this.assignment.box.hidden) this.assignment.open();
      this.publication();
      this.table.box.hidden=this.method.value!=="table";
      this.expression.parentElement.hidden=this.method.value!=="formula";
      this.inference.box.hidden=this.method.value!=="infer";
      this.ports();
    };
    this.slots.onchange=()=>{this.ports();this.publication();changed();};
    this.box.append(group(label("标识",this.name),label("版本",this.version)),
      label("说明",this.description),label("输入",this.slots),this.method,label("公式",this.expression),this.table.box,this.inference.box,this.assignment.box,this.fixed,this.distribution.box,this.signature.box,this.code,this.publishLine,this.contract);
  }
  names() {return this.slots.value.split(/[,，]/).map(s=>s.trim()).filter(Boolean);}
  ports() {this.table.ports();this.inference.ports();this.distribution.refresh();this.signature.refresh(this.method.value);}
  read() {
    this.publication();
    if (this.method.value==="code") {
      const model=this.name.value.trim(),entry=this.entry.value.trim(),ports=this.names();
      if (!model || !this.version.value.trim() || !entry || !this.program.value.trim()) throw Error("请填写模型标识、版本、入口和源码。");
      if (!ports.length || this.language.value==="native_cxx" && ports.length!==2)
        throw Error("请声明输入端口，动态库需要两个端口。");
      return {model,version:modelVersion(this.version.value),commission:{ports,implementation:{
        source_code:this.program.value,toolchain:this.language.value,entry,description:this.description.value.trim(),cases:this.cases()}}};
    }
    const requested=this.definition();
    if (requested.commission || !this.publish.checked) return requested;
    const {model,version,develop}=requested;
    return {model,version,commission:{ports:develop.inputs,implementation:{definition:develop,cases:this.cases()}}};
  }
  definition() {
    const model=this.name.value.trim(),description=this.description.value.trim(),inputs=this.names();
    if (!model || !this.version.value.trim()) throw Error("请填写模型标识和版本。");
    if (this.method.value==="commission") return {model,version:modelVersion(this.version.value),commission:this.assignment.read()};
    if (!description) throw Error("请填写模型说明。");
    if (new Set(inputs).size!==inputs.length) throw Error(model+" 的输入端口有重复。");
    const interfaceSpec=this.signature.box.hidden?{}:this.signature.read();
    if (this.method.value==="conversion") return {model,version:modelVersion(this.version.value),
      develop:{description,inputs,...interfaceSpec}};
    if (this.method.value==="distribution") return {model,version:modelVersion(this.version.value),
      develop:{description,inputs,...this.distribution.read(),...interfaceSpec}};
    if (this.method.value==="fixed") {
      if (!this.locked || JSON.stringify(inputs)!==JSON.stringify(this.locked.inputs))
        throw Error("固定后的模型需要原端口顺序。请恢复端口或重新推导。");
      return {model,version:modelVersion(this.version.value),develop:{inputs,description,profile:"composition",
        nodes:structuredClone(this.locked.nodes),output:this.locked.output,tests:structuredClone(this.locked.tests||[])}};
    }
    const develop={description,profile:"typed",inputs,...interfaceSpec};
    if (this.method.value==="table") develop.decision_table=this.table.read();
    else if (this.method.value==="infer") develop.synthesize=this.inference.read();
    else {
      develop.expression=this.expression.value.trim();
      if (!develop.expression) throw Error("请为 "+model+" 填写计算公式。");
    }
    return {model,version:modelVersion(this.version.value),develop};
  }
}

function inputFields(proposal,name,spec) {
  return proposal.fields.filter(field=>{
    if (spec?.semantic ? spec.semantic!==field.semantic : field.name!==name && field.semantic!==name) return false;
    if (!spec) return true;
    const type=field.kind||"int";
    if (spec.kind!==type && !(spec.kind==="number"&&["int","real"].includes(type))) return false;
    if (spec.unit && spec.unit!==field.unit) return false;
    if (spec.min!=null && !(field.min_val!=null && field.min_val>=spec.min)) return false;
    if (spec.max!=null && !(field.max_val!=null && field.max_val<=spec.max)) return false;
    return !(spec.multiple>1);
  });
}

function fitsOutput(model,field) {
  if (!field?.semantic) return false;
  const result=model.contract?.output;
  if (!result) return model.id===field.semantic;
  return field.semantic===result.semantic && (!field.unit || result.unit===field.unit) &&
    result.kind===(field.kind||"int") &&
    (field.min_val==null || result.min!=null && result.min>=field.min_val) &&
    (field.max_val==null || result.max!=null && result.max<=field.max_val);
}

class PortSource {
  constructor(form,name,bindings,previous,depth=0,contract) {
    this.form=form;
    this.name=name;
    this.depth=depth;
    const {proposal,entities,fields}=form;
    const matched=inputFields(proposal,name,contract);
    const meaning=contract?.semantic||name;
    const provides=model=>model.contract?.output?
      model.contract.output.semantic===meaning && (!contract?.unit || contract.unit===model.contract.output.unit):
      model.id===meaning;
    this.exact=matched.length===1;
    const direct=this.exact?"匹配 · "+matched[0].name:!matched.length&&form.resolve.value==="dependencies"?"推导 · "+name:"指定来源";
    const dynamic=form.populationMode();
    const ports=form.trigger.value?proposal.actions?.find(a=>a.name===form.action())?.arguments:[];
    const rows=[["",direct],...(dynamic?[["actor_id","匹配对象编号"]]:[]),...(form.trigger.value?
      [...(ports?.length?ports.map(port=>["argument:"+port.id,"输入 · "+(port.label||port.id)]):[["argument","行动参数"]]),
       ["target_id","目标编号"],...fields.map(([i,text])=>["target:"+i,"目标 · "+text]),
       ...(!dynamic?[["actor_id","行动者编号"],...fields.map(([i,text])=>["actor:"+i,"行动者 · "+text])]:[])]:[]),
       ...fields.map(([i,text])=>["self:"+i,"自身 · "+text]),["time","世界时间"],["self_id","写入对象编号"],["revision","世界修订"],...clockPorts(proposal.clock?.domains),
       ...bindings.map(b=>["result:"+b.id,"同一步 · "+b.id]),["external","其他对象"],
       ...(depth<63 ? [...(form.list.length?[["derive","用另一模型计算"]]:[]),["develop","按需开发上游模型"]] : []),
       ...(proposal.computation?.layers?.length && !form.trigger.value && !dynamic ? [["sample","采样连续场"]] : []),
       ["near","按空间邻域汇总"],["relation","按关系汇总"],...(proposal.relation_fields?.length?[["edge","读取关系属性"]]:[]),["literal","常量"],["manual","自定义来源"]];
    this.value=select(rows,previous?.value.value);
    this.field=select(fields,previous?.field.value);
    this.other=select(entities,previous?.other.value);
    this.raw=input("",previous?.raw.value);
    this.box=item("div",null,"agent-item agent-port");
    this.fill=item("div",null,"agent-item");
    this.via=new UnitPath(form,"指定输入换算路径",previous?.via);
    this.box.append(label(name,this.value),this.fill,this.via.box);
    if (contract) this.box.prepend(item("small",[contract.kind,contract.semantic,contract.unit,
      (contract.min!=null||contract.max!=null)?(contract.min??"不限")+" 至 "+(contract.max??"不限"):"",
      contract.multiple?"整除 "+contract.multiple:""].filter(Boolean).join(" · ")));
    if (matched.length>1) this.box.prepend(item("small","多个来源匹配 · "+matched.map(field=>field.name).join("、")));
    const options=form.list.map((m,i)=>[i,(provides(m.model)?"匹配 · ":"")+m.model.id+" @"+m.model.version+" · "+m.project]);
    const before=previous?.selected;
    const match=before ? form.list.findIndex(m=>JSON.stringify(m.model)===JSON.stringify(before.model)) :
       form.list.findIndex(m=>provides(m.model));
    this.model=select([["","选择上游模型"],...options],match>=0?String(match):"");
    this.axis=select(fields,previous?.axis.value);
    this.layer=select((proposal.computation?.layers||[]).map(l=>[l.id,l.title]),previous?.layer.value);
    this.direction=select([["in","指向自身"],["out","从自身出发"]],previous?.direction.value);
    this.edgeAttribute=select((proposal.relation_fields||[]).map(field=>[field.name,field.name]),previous?.edgeAttribute?.value);
    this.edgeStage=select([["active","有效"],["scheduled","预约"]],previous?.edgeStage?.value);
    this.edgeMetric=select([...edgeMetrics],previous?.edgeMetric?.value);
    this.method=select([...relationMetrics,["count","持有属性的邻居数"],["sum","合计"],["min","最小值"],["max","最大值"],["mean","均值"],
      ["any","任一成立"],["all","全部成立"]],previous?.method.value);
    this.relation=input("关系名称",previous?.relation.value);
    const labels=[...new Set([...(proposal.links||[]),...(proposal.step_links||[]),
      ...(proposal.actions||[]).flatMap(a=>a.links||[]),...[proposal,...proposal.actions||[]]
        .flatMap(a=>(a.population||[]).map(r=>r.op==="match"?r:r.link).filter(Boolean))].map(l=>l.label))];
    const menu=item("datalist");
    menu.id="relations-"+requestID();
    menu.append(...labels.map(value=>new Option(value,value)));
    this.relation.setAttribute("list",menu.id);
    this.box.append(menu);
    this.value.onchange=this.model.onchange=()=>{
      this.show(bindings);
      form.syncParameter();
    };
    this.children=previous?.children || [];
    this.developer=previous?.developer;
    if (this.developer) this.developer.slots.onchange=()=>this.show(bindings);
    this.show(bindings);
  }
  get selected() {return this.model.value==="" ? undefined : this.form.list[Number(this.model.value)];}
  show(bindings) {
    this.fill.replaceChildren();
    const source=this.value.value;
    this.fill.hidden=false;
    if (source==="external") this.fill.append(group(label("来源对象",this.other),label("属性",this.field)));
    else if (source==="sample") this.fill.append(label("图层",this.layer),group(label("横坐标",this.field),label("纵坐标",this.axis)));
    else if (source==="near") {
      if (!this.nearBox) {
        this.nearBox=item("div",null,"agent-item");
        const {fields,proposal}=this.form;
        const areas=proposal.computation?.neighborhoods||[];
        this.space=neighborhoodSource(this.nearBox,fields,n=>proposal.fields[Number(n)-1]?.kind||"int",
          this.form.trigger.value || this.form.populationMode()?[]:areas);
        this.operation=select(operators,"sum");
      }
      this.fill.append(this.nearBox,group(label("统计方式",this.operation),label("读取属性",this.field)));
    }
    else if (source==="edge") {
      this.fill.append(group(label("方向",this.direction),label("关系",this.relation)),label("关系阶段",this.edgeStage),
        group(label("关系属性",this.edgeAttribute),label("读取方式",this.edgeMetric)));
      this.edgeAttribute.onchange=()=>{
        const attribute=this.form.proposal.relation_fields.find(field=>field.name===this.edgeAttribute.value);
        for (const option of this.edgeMetric.options) option.disabled=!usableMeasure(attribute?.kind,option.value);
        if (this.edgeMetric.selectedOptions[0]?.disabled) this.edgeMetric.value="latest";
      };
      this.edgeAttribute.onchange();
    }
    else if (source==="relation") {
      const attribute=label("属性",this.field);
      this.fill.append(group(label("方向",this.direction),label("关系",this.relation)),
        group(label("关系读数",this.method),attribute));
      this.method.onchange=()=>attribute.hidden=relationMetrics.has(this.method.value);
      this.method.onchange();
    }
    else if (source==="literal" || source==="manual") {
      this.raw.placeholder=source==="literal"?"JSON 标量":"来源字符串或来源对象 JSON";
      this.fill.append(this.raw);
    } else if (source==="derive" || source==="develop") {
      let names;
      if (source==="develop") {
        this.developer??=new Development(this.form.planner,this.name,()=>this.show(bindings));
        this.developer.ports();
        this.fill.append(item("small","先从目录复用指定版本。仅在缺少这一版本时构建下方定义。"),this.developer.box);
        names=this.developer.names();
      } else {
        this.fill.append(this.model);
        const {model}=this.selected || {};
        if (!model) return;
        this.fill.append(item("small",model.description));
        names=model.inputs;
      }
      const old=new Map(this.children.map(c=>[c.name,c]));
      this.children=names.map(name=>new PortSource(this.form,name,bindings,old.get(name),this.depth+1,source==="derive"?this.selected?.model.contract?.inputs?.[name]:null));
      this.fill.append(...this.children.map(c=>c.box));
    } else this.fill.hidden=true;
  }
  usesParameter() {
    return this.value.value==="argument" || (["derive","develop"].includes(this.value.value) && this.children.some(c=>c.usesParameter()));
  }
  read() {return this.via.wrap(this.sourceValue());}
  sourceValue() {
    const source=this.value.value;
    if (source==="external") return {entity:Number(this.other.value),field:Number(this.field.value)};
    if (source==="literal") return {literal:parse(this.raw.value)};
    if (source==="manual") return this.raw.value.trim().startsWith("{") ? object(this.raw.value) : this.raw.value.trim();
    if (source==="near") return {near:this.space(),aggregate:this.operation.value,field:Number(this.field.value)};
    if (source==="sample") return {sample:this.layer.value,x:Number(this.field.value),y:Number(this.axis.value)};
    if (source==="edge") {
      if (!this.relation.value.trim() || !this.edgeAttribute.value) throw Error("请选择需要读取的关系与属性。");
      return {attribute:this.edgeAttribute.value,stage:this.edgeStage.value,aggregate:this.edgeMetric.value,
        direction:this.direction.value,relation:this.relation.value.trim()};
    }
    if (source==="relation") {
      if (!this.relation.value.trim()) throw Error("请填写关系名称。");
      return {...(relationMetrics.has(this.method.value)?{}:{field:Number(this.field.value)}),relation:this.relation.value.trim(),direction:this.direction.value,aggregate:this.method.value};
    }
    if (source==="derive" || source==="develop") {
      if (source==="derive" && !this.selected) throw Error("请为 "+this.name+" 选择上游模型。");
      const inputs=Object.create(null);
      for (const child of this.children) {
        const next=child.read();
        if (next!==undefined) inputs[child.name]=next;
      }
      const origin=source==="develop"?this.developer.read():modelPointer(this.selected);
      return {derive:{...origin,inputs,resolve:this.form.resolve.value}};
    }
    if (!source && !this.exact && !this.via.choices.length && this.form.resolve.value!=="dependencies") throw Error("请为 "+this.name+" 选择输入来源。");
    return source || undefined;
  }
}

class InferenceGrid {
  constructor(form) {
    this.form=form;
    this.box=item("div",null,"agent-item");
    this.box.hidden=true;
    this.grid=item("div",null,"agent-observations");
    this.rows=[];
    this.names=[];
    this.operations=input("以空格分隔","+ - * / min max");
    this.constants=input("按 JSON 数组输入","[]");
    this.depth=input("",9);
    this.depth.type="number";
    this.depth.min=1;
    this.depth.max=19;
    this.bound=input("",60000);
    this.bound.type="number";
    this.bound.min=32;
    this.bound.max=200000;
    this.output=item("div",null,"agent-item");
    const options=item("details");
    options.append(item("summary","推导范围"),
      label("可用常量",this.constants),group(label("最多节点",this.depth),label("最多候选",this.bound)),
      item("small","可用算术、比较、逻辑、neg、choose 和数学函数。文本请用双引号，开关请填 true 或 false。"));
    this.family=select([["formula","推导精确公式"],...families]);
    this.outside=select(exterior);
    this.result=select(outputs);
    this.threshold=input("触发阈值");
    this.threshold.type="number";this.threshold.step="any";
    this.ridge=input("不惩罚系数",0);this.huber=input("不进行稳健迭代");
    for (const control of [this.ridge,this.huber]) {control.type="number";control.min=0;control.step="any";}
    const exact=item("div",null,"agent-item");
    this.discover=input();this.discover.type="checkbox";this.discover.checked=true;
    this.mappingBudget=input("模型连线上限",256);
    this.mappingBudget.type="number";this.mappingBudget.step=1;this.mappingBudget.min=1;this.mappingBudget.max=4096;
    const limits=label("模型连线上限",this.mappingBudget);
    this.discover.onchange=()=>limits.hidden=!this.discover.checked;
    const source=label("同时从模型库匹配和组合",this.discover);
    source.className="gp-toggle";
    exact.append(item("small","按节点数从少到多搜索，每个端口都要参与计算。"),source,limits,label("允许的运算",this.operations),options);
    const calibration=item("div",null,"agent-item");
    const regression=group(label("正则强度",this.ridge),label("稳健残差阈值",this.huber));
    const threshold=label("触发阈值",this.threshold);
    calibration.append(group(label("输入超出范围",this.outside),label("输出",this.result)),threshold,regression,
      item("small","每行按输入端口的顺序填写数值和期望输出。节点横坐标相同时按权重平均。"));
    this.result.onchange=()=>{threshold.hidden=this.result.value!=="flag";};
    this.family.onchange=()=>{
      exact.hidden=this.numeric();
      calibration.hidden=!this.numeric();
      regression.hidden=!this.regression();
      this.draw();
    };
    this.result.onchange();
    calibration.hidden=true;
    const bulk=item("details");
    this.paste=item("textarea");
    this.paste.rows=4;
    this.paste.placeholder="按端口顺序粘贴数据，最后是期望输出。数值模型还可在末尾添加权重。";
    bulk.append(item("summary","粘贴多行数据"),this.paste,button("用表格替换下方观测",()=>this.importTable()));
    this.box.append(label("建模方法",this.family),exact,calibration,this.samplePanel(),bulk,this.grid,
      group(button("＋ 添加观测",()=>this.add()),button("生成候选",()=>this.derive())),this.output);
    this.box.oninput=()=>this.output.replaceChildren();
    this.add();
    this.add();
  }

  samplePanel() {
    const panel=item("details"),form=item("div",null,"agent-item"),prompt=item("small");
    panel.append(item("summary","从作品取样"),form,prompt);
    panel.ontoggle=()=>{
      if (!panel.open) return;
      form.replaceChildren();
      this.ports();
      const owner=this.form.planner,doc=owner.surface.document,instance=doc?.sourceKind==="instance";
      const source=instance?owner.loaded?.proposal:doc?.result?.proposal;
      if (source?.kind!=="blueprint" || !source.fields?.length || !this.names.length) {
        prompt.textContent="请打开已定义属性的作品，并填写输入端口。";
        return;
      }
      prompt.textContent="";
      const initial=sourceKey(doc),columns=this.names.slice(),numeric=this.numeric();
      const fields=source.fields.flatMap((record,i)=>numeric && ["bool","text"].includes(record.kind)?[]:
        [[i+1,[record.label||record.name,record.unit].filter(Boolean).join(" · ")]]);
      if (!fields.length) {prompt.textContent="当前作品没有适用于所选方法的属性。";return;}
      const categories=[...new Set([...source.entities.map(e=>e.category||"entity"),...(source.population||[]).map(p=>p.kind)].filter(Boolean))];
      const list=source.entities.map((entity,index)=>[String(index+1),entity.name]);
      const sample=select([["all","全部对象"],...list.map(([id,name])=>[id,"对象 · "+name]),
        ...categories.map(name=>["group:"+name,"分类 · "+name])],String(owner.selection||"all"));
      const schedule=select([["one","按对象取一帧"],["time","按时间连续取样"]],sample.value==="all"?"one":"time");
      const make=(hint,value,min)=>{
        const box=input(hint,value);
        box.type="number";box.min=min;box.step=1;box.max=1000;
        return box;
      };
      const start=make("从第几步开始",0,0),end=make("推进到第几步",Number($("world-step-count").value)||8,1);
      const lag=make("读数间隔",1,0),stride=make("每几步取样",1,1);
      const period=group(label("结束步",end),label("步距",stride),label("输出滞后步数",lag));
      period.hidden=true;
      schedule.onchange=()=>{period.hidden=schedule.value==="one";};
      schedule.onchange();
      form.append(group(label("取样范围",sample),label("取样方式",schedule)),label("开始步",start),period);
      const inputs=columns.map((name,index)=>{
        const exact=fields.filter(([i])=>[source.fields[i-1].name,source.fields[i-1].semantic].includes(name));
        const field=select([...fields,["time","世界时间"],["step","试运行步号"]],
          exact.length===1?exact[0][0]:fields[index%fields.length][0]);
        const entity=select([["","当前取样对象"],...list]);
        const fixed=label("取自",entity);
        field.oninput=()=>{fixed.hidden=!Number(field.value);};
        form.append(group(label(name,field),fixed));
        return ()=>{
          if (!Number(field.value)) return field.value;
          return entity.value ? {field:Number(field.value),entity:Number(entity.value)} : Number(field.value);
        };
      });
      const expected=select(fields);
      const weights=select([["","各行相同"],...fields]);
      form.append(label("观测输出",expected));
      if (numeric) form.append(label("权重来源",weights));
      const preview=item("div",null,"agent-item"),status=item("output");
      const obtain=button("采集到独立读数表",async()=>{
        if (owner.job || owner.blocked) return;
        preview.replaceChildren();
        const unchanged=()=>owner.surface.document===doc && initial===sourceKey(doc) &&
          numeric===this.numeric() && JSON.stringify(this.form.names())===JSON.stringify(columns);
        if (!unchanged()) {status.textContent="作品或端口已变化，请重新展开取样设置。";return;}
        const timed=schedule.value==="time";
        const values=timed?[start,end,lag,stride]:[start];
        if (values.some(control=>!control.reportValidity() || !Number.isSafeInteger(control.valueAsNumber))) return;
        const query={inputs:inputs.map(read=>read()),output:Number(expected.value),numeric,distinct:!numeric,
          start:start.valueAsNumber,end:timed?end.valueAsNumber:start.valueAsNumber,
          stride:timed?stride.valueAsNumber:1,lag:timed?lag.valueAsNumber:0,limit:numeric?4096:32};
        if (sample.value.startsWith("group:")) query.category=sample.value.slice(6);
        else if (sample.value!=="all") query.entity=Number(sample.value);
        if (numeric && weights.value) query.weight=Number(weights.value);
        if (query.start+query.lag>query.end) {status.textContent="结束步应覆盖开始步和输出滞后。";return;}
        const job=owner.job={id:requestID(),controller:new AbortController()};
        owner.busy(true);
        status.textContent="正在采集…";
        try {
          const props=instance?{world_key:doc.key,base_id:owner.loaded.definition_id}:{proposal:doc.form.read()};
          const response=await run({op:"plan",...props,steps:Math.max(1,query.end),measure:query,request_id:job.id},
            {signal:job.controller.signal,progress:p=>{if (owner.job===job) owner.notice(p.message);}});
          if (owner.job!==job || !unchanged()) return;
          const {observations,sources,missing,retired,repeats,conflicts,limited}=response.measurements;
          status.textContent="得到 "+observations.length+" 行 · 缺失 "+missing+" · 退出 "+retired+
            " · 重复 "+repeats+" · 同输入异输出 "+conflicts+(limited?" · 达到本次采集上限":"");
          const table=item("table"),header=item("tr");
          for (const name of ["对象","时刻",...columns,"观测输出"]) header.append(item("th",name));
          table.append(header);
          observations.slice(0,50).forEach((record,i)=>{
            const point=sources[i],line=item("tr");
            for (const value of [point.name,point.time+" → "+point.observed_at,...record.args,record.expected])
              line.append(item("td",String(value)));
            table.append(line);
          });
          if (observations.length) {
            const sampleTable=item("div",null,"agent-observations");
            sampleTable.append(table);
            preview.append(sampleTable);
            if (observations.length>50) preview.append(item("small","显示前 50 行，采用时包含全部读数。"));
          }
          if (conflicts && !numeric)
            preview.append(item("small","精确公式要求输入能唯一确定输出。可以添加影响结果的属性，或更改建模方法。"));
          if (observations.length<2) {
            owner.notice("请扩大取样对象或时长，至少需要两行观测。");return;
          }
          preview.append(button("用这 "+observations.length+" 行替换观测",()=>{
            if (!unchanged()) {status.textContent="作品或端口已变化，请重新取样。";return;}
            this.rows=observations.map(({args,expected,weight},index)=>({
              fields:new Map(columns.map((name,i)=>[name,input(name,JSON.stringify(args[i]))])),
              expected:input("输出",JSON.stringify(expected)),weight:input("权重",weight??1),
              origin:sources[index]
            }));
            this.draw();
            panel.open=false;
            owner.notice("已载入 "+this.rows.length+" 行，可直接编辑目标值或调整权重。");
          },"btn btn-primary"));
          owner.notice("独立试运行读数已就绪。");
        } catch (error) {if (owner.job===job) status.textContent=error.message;}
        finally {
          if (owner.job===job) {owner.job=null;owner.sync();}
          else status.textContent="已停止取样。";
        }
      });
      form.oninput=()=>{preview.replaceChildren();status.textContent="";};
      form.append(obtain,status,preview);
    };
    return panel;
  }

  numeric() {return this.family.value!=="formula";}
  regression() {return ["linear","quadratic"].includes(this.family.value);}

  add() {
    const limit=this.numeric()?4096:32;
    if (this.rows.length>=limit) return this.form.planner.notice("最多提供 "+limit+" 组观测。",true);
    this.rows.push({fields:new Map(),expected:input("输出"),weight:input("权重",1)});
    this.draw();
  }

  importTable() {
    try {
      this.ports();
      if (!this.names.length) throw Error("请先声明输入端口。");
      const lines=this.paste.value.trim().split(/\r?\n/).filter(s=>s.trim());
      if (lines.length<2 || lines.length>(this.numeric()?4096:32)) throw Error("观测行数超出当前建模范围。");
      const values=lines.map((line,n)=>{
        const row=line.split(line.includes("\t")?"\t":",").map(value=>value.trim());
        if (row.length!==this.names.length+1 && (!this.numeric() || row.length!==this.names.length+2))
          throw Error("第 "+(n+1)+" 行的列数与端口、输出或权重不符。");
        const fields=new Map(this.names.map((name,i)=>[name,input(name,row[i])]));
        return {fields,expected:input("输出",row[this.names.length]),weight:input("权重",row[this.names.length+1]??1)};
      });
      this.rows=values;
      this.paste.value="";
      this.draw();
    } catch (e) {this.form.planner.notice(e.message,true);}
  }

  draw() {
    this.output.replaceChildren();
    this.form.planner.clearPlan();
    const table=item("table");
    const head=item("tr");
    const origin=this.rows.some(row=>row.origin);
    if (origin) head.append(item("th","来源 · 时刻"));
    for (const name of [...this.names,"期望",...(this.numeric()?["权重"]:[]),""]) head.append(item("th",name));
    table.append(head);
    this.rows.forEach((entry,index)=>{
      const row=item("tr");
      if (origin) row.append(item("td",entry.origin?entry.origin.name+" · "+entry.origin.time+" → "+entry.origin.observed_at:"手动"));
      const controls=this.names.map(name=>{
        if (!entry.fields.has(name)) entry.fields.set(name,input(name));
        return entry.fields.get(name);
      });
      controls.push(entry.expected);
      if (this.numeric()) controls.push(entry.weight);
      for (const field of controls) {
        const cell=item("td");
        field.setAttribute("aria-label","第 "+(index+1)+" 行 · "+field.placeholder);
        cell.append(field);
        row.append(cell);
      }
      const cell=item("td");
      const remove=button("移除",()=>{
        this.rows.splice(index,1);
        this.draw();
      },"wl-text-btn");
      remove.disabled=this.rows.length<3;
      cell.append(remove);
      row.append(cell);
      table.append(row);
    });
    this.grid.replaceChildren(table);
  }

  ports() {
    const names=this.form.names();
    if (JSON.stringify(names)===JSON.stringify(this.names)) return;
    this.names=names;
    this.draw();
  }

  read() {
    this.ports();
    if (!this.names.length || new Set(this.names).size!==this.names.length) throw Error("请先填写不重复的端口名。");
    if (this.numeric()) {
      const number=entry=>{
        const value=Number(entry.value);
        if (!entry.value.trim() || !Number.isFinite(value)) throw Error("请填写数值。");
        return value;
      };
      const goal={family:this.family.value,outside:this.outside.value,result:this.result.value,
        observations:this.rows.map((row,n)=>{
          try {
            const weight=number(row.weight);
            if (weight<=0) throw Error("权重需为正数。");
            return {args:this.names.map(name=>number(row.fields.get(name))),expected:number(row.expected),weight};
          } catch (e) {throw Error("第 "+(n+1)+" 行 · "+e.message);}
        })};
      if (goal.result==="flag") goal.threshold=number(this.threshold);
      if (this.regression()) {
        if (this.ridge.value!=="") goal.ridge=number(this.ridge);
        if (this.huber.value!=="") goal.huber=number(this.huber);
      } else if (this.names.length!==1) throw Error("插值曲线只接收一个输入。");
      return goal;
    }
    if (this.rows.length>32) throw Error("精确公式推导最多使用 32 行观测。");
    const constants=parse(this.constants.value||"[]");
    if (!Array.isArray(constants)) throw Error("常量需使用 JSON 数组。");
    const scalar=entry=>{
      const value=parse(entry.value);
      if (value===null || typeof value==="object") throw Error("请填写数值、开关或文本。");
      return value;
    };
    return {observations:this.rows.map((row,i)=>{
      try { return {args:this.names.map(name=>scalar(row.fields.get(name))),expected:scalar(row.expected)}; }
      catch (e) { throw Error("第 "+(i+1)+" 行需要有效标量。"+e.message); }
    }),operations:this.operations.value.trim().split(/[\s,，]+/),constants,
      ...(this.discover.checked?{discover:true,max_bindings:this.mappingBudget.valueAsNumber}:{}),
      max_nodes:this.depth.valueAsNumber,max_candidates:this.bound.valueAsNumber};
  }

  async derive(position=null) {
    const form=this.form,owner=form.planner;
    if (owner.job || owner.blocked) return;
    const job=owner.job={id:requestID(),controller:new AbortController()};
    owner.busy(true);
    this.output.replaceChildren();
    owner.notice(this.numeric()?"正在生成响应模型…":"正在搜索符合观测的表达式…");
    try {
      const model_spec={id:form.name.value.trim(),version:modelVersion(form.version.value),
        description:form.description.value.trim(),inputs:form.names(),synthesize:this.read()};
      if (position) model_spec.synthesize.select_match=position;
      if (!model_spec.id || !model_spec.description) throw Error("请填写模型标识和说明。");
      const {derivation,model}=await run({op:"synthesize",model_spec,request_id:job.id},{
        signal:job.controller.signal,progress:p=>{if (owner.job===job) owner.notice(p.message);}
      });
      if (owner.job!==job) return;
      if (derivation.family) {
        showResponse(this.output,model);
        this.output.append(item("small","舍入前均方根误差 "+derivation.rmse.toPrecision(5)+
          " · 平均绝对误差 "+derivation.mae.toPrecision(5)+" · 最大偏差 "+derivation.max_error.toPrecision(5)+
          "（第 "+derivation.largest_residual_at+" 行）"));
        owner.notice("已从 "+derivation.observations+" 组观测建立候选。加入任务后可在模型编辑器中调整。");
        return;
      }
      owner.notice("已找到符合当前 "+derivation.observations+" 组观测的计算方式。");
      this.output.append(item("small",derivation.nodes+" 个表达式节点 · "+derivation.candidates+" 个公式候选 · "+
        derivation.models_considered+" 个模型 · "+derivation.bindings_considered+" 种连线"));
      for (const {formula:code,position:index,dependencies} of derivation.alternatives) {
        const row=item("div",null,"agent-item");
        if (dependencies.length) {
          row.append(item("code",code));
          for (const binding of dependencies) row.append(item("small",binding.node+" ← "+binding.id+" @"+binding.version+
            " · "+binding.source),detail("端口映射和内容标识",binding));
          if (index===derivation.selected && model.profile==="composition")
            row.append(button("固定并使用此组合",()=>form.chooseModel(model),"btn btn-primary"));
          else row.append(button("查看此组合",()=>this.derive(index),"wl-text-btn"));
          this.output.append(row);
          continue;
        }
        row.append(item("code",code),button("选用并编辑",()=>{
          form.expression.value=code;
          form.method.value="formula";
          form.method.onchange();
          owner.clearPlan();
          form.expression.focus();
        },"wl-text-btn"));
        this.output.append(row);
      }
    } catch (error) {if (owner.job===job) owner.notice(error.message,true);}
    finally {if (owner.job===job) {owner.job=null;owner.sync();}}
  }
}

const choicesForPlan=["goals","edits","graphs","graphics","pairings","transitions","constraints","model_specs","semantic_specs"];

function compareVersions(parent,data,owner,apply) {
  if (!data.goals?.length) {
    parent.append(item("small","把一个计算目标加入任务后，可以在这里比较目录中的多种实现。"));
    return;
  }
  const active=data.compare_models;
  const box=item("details",null,"agent-item");
  box.open=!!active;
  box.append(item("summary",active?"已启用模型比较":"从模型目录自动选择方案"));
  const index=select(data.goals.map((goal,i)=>[String(i+1),(i+1)+" · "+(goal.model||goal.id||"自动选取")+
    " → "+(goal.action||"世界")+" · 属性 "+goal.field]),String(active?.goal||1));
  const mode=select([["semantic","输出语义"],["model","同名模型的不同版本"],["content","手动选择内容版本"]],
    active?.content_ids?"content":active?.model?"model":"semantic");
  const options=item("div",null,"tool-stack");
  const known=owner.catalog.behaviors||[];
  const selected=new Set(active?.content_ids||[]);
  let read;
  const update=()=>{
    const request=data.goals[Number(index.value)-1];
    options.replaceChildren();
    if (mode.value==="content") {
      const search=input("搜索模型或作者的作品名");
      const rows=item("div",null,"tool-stack");
      const count=item("small");
      const refresh=()=>{
        rows.replaceChildren();
        const q=search.value.trim().toLowerCase();
        const result=known.filter(choice=>choice.content_id && choice.level!=="L4_CORE_SEMANTICS" &&
          [choice.model.id,choice.model.description,choice.project,choice.content_id].join(" ").toLowerCase().includes(q));
        const note=()=>count.textContent="匹配 "+result.length+" 项 · 已选 "+selected.size+" / 16";
        note();
        for (const choice of result) {
          const mark=item("input");mark.type="checkbox";mark.checked=selected.has(choice.content_id);
          mark.onchange=()=>{
            if (mark.checked) selected.add(choice.content_id);else selected.delete(choice.content_id);
            note();
          };
          const row=item("label",null,"compose-line");
          row.append(mark,item("span",choice.model.id+" @"+choice.model.version+" · "+choice.project+" · "+choice.content_id.slice(-8)));
          rows.append(row);
        }
      };
      search.oninput=refresh;refresh();
      options.append(search,count,rows);
      read=()=>{
        if (!selected.size || selected.size>16) throw Error("请选择 1 至 16 种模型。");
        return {content_ids:[...selected]};
      };
    } else {
      const key=mode.value;
      const selector=input(key==="model"?"模型标识":"留空按目标属性的语义查找",active?.[key]||(key==="model"?request.model:""));
      options.append(selector);
      read=()=>{
        const value=selector.value.trim();
        if (!value && key==="model") throw Error("请输入希望比较的模型标识。");
        return value?{[key]:value}:{};
      };
    }
  };
  mode.onchange=index.onchange=update;update();
  box.append(label("被替换的计算目标",index),label("比较范围",mode),options,
    item("small","目标中已经固定的版本会在比较时替换。未指定的输入由 Agent 按端口要求查找。"),
    button("使用这组模型",()=>apply(current=>{
      current.compare_models={goal:Number(index.value),...read()};
      delete current.variant;
    })));
  if (active) box.append(button("结束模型比较",()=>apply(current=>{delete current.compare_models;delete current.variant;})));
  parent.append(box);
}

function designVariants(owner) {
  owner.variantEvents?.abort();
  owner.variantEvents=new AbortController();
  const box=item("details",null,"agent-item");
  const title=item("summary");
  const name=input("方案名称");
  name.maxLength=160;
  const list=item("div",null,"tool-stack");
  const warning=item("small");
  const control=$("agent-task");
  const task=()=>control.value.trim()?object(control.value):{};
  const publish=data=>{
    if (!data.variants?.length) {delete data.variants;if (!data.compare_models) delete data.variant;}
    if (data.tune) delete data.tune.selection;
    control.value=JSON.stringify(data,null,2);
    control.dispatchEvent(new Event("input",{bubbles:true}));
    owner.clearPlan();draw();
  };
  const apply=fn=>{
    try {const data=task();fn(data);publish(data);}
    catch (err) {owner.notice(err.message,true);}
  };
  const create=move=>apply(data=>{
    if (data.compare_models) throw Error("请先结束自动模型比较。");
    const options=data.variants??=[];
    if (options.length>=16) throw Error("最多比较 16 套方案。");
    let i=1;
    while (options.some(row=>row.id==="option_"+i)) i++;
    const choice={id:"option_"+i,title:name.value.trim()||(move?"方案 "+i:"共同开局")};
    if (move) {
      let moved=false;
      for (const key of choicesForPlan) if (data[key]?.length) {
        choice[key]=data[key];
        delete data[key];moved=true;
      }
      if (!moved) throw Error("请先将计算目标、法则编辑、图形或其他变更加入任务。");
    }
    name.value="";
    options.push(choice);
  });
  const draw=()=>{
    list.replaceChildren();
    title.textContent="比较法则与模型组合";
    try {
      const data=task();
      const variants=data.variants||[];
      if (variants.length) title.textContent+=" · "+variants.length;
      const pending=choicesForPlan.reduce((sum,key)=>sum+(data[key]?.length||0),0);
      warning.textContent=pending?"还有 "+pending+" 项编辑将共同用于所有方案。":"没有待分配的共同编辑。";
      if (!variants.length) {
        compareVersions(list,data,owner,apply);
        return;
      }
      const selected=select([["","按评估结果选择"],...variants.map(row=>[row.id,row.title||row.id])],data.variant||"");
      selected.onchange=()=>apply(current=>{
        if (selected.value) current.variant=selected.value;
        else delete current.variant;
      });
      list.append(label("选用方案",selected));
      for (const [i,entry] of variants.entries()) {
        const card=item("div",null,"agent-item");
        const edits=detail((i+1)+" · "+(entry.title||entry.id),entry);
        const actions=item("div",null,"compose-line");
        if (i) actions.append(button("提前",()=>apply(current=>{
          const rows=current.variants;
          [rows[i-1],rows[i]]=[rows[i],rows[i-1]];
        })));
        actions.append(button("改名",()=>apply(current=>{
          if (!name.value.trim()) throw Error("请填写新的方案名称。");
          current.variants[i].title=name.value.trim();name.value="";
        })),button("从比较中移除",()=>apply(current=>{
          if (entry.id===current.variant) delete current.variant;
          current.variants.splice(i,1);
        })));
        card.append(edits,actions);
        list.append(card);
      }
    } catch(err) {warning.textContent=err.message;}
  };
  box.append(title,item("small","先在创作面板把不同计算或法则加入任务，再将本组编辑划为一个方案。未划入方案的编辑会同时用于每组。各方案共用下方结果目标、可调参数和行动序列。"),
    label("方案名称",name),group(button("把当前编辑划为方案",()=>create(true)),
      button("加入不带额外改动的对照方案",()=>create(false))),warning,list);
  box.ontoggle=()=>{if (box.open) draw();};
  control.addEventListener("input",draw,{signal:owner.variantEvents.signal});
  draw();
  return box;
}

function showVariants(parent,details,selectVariant) {
  const rows=details.variants||[];
  if (!rows.length) return;
  if (details.basis) parent.append(item("small",details.basis==="instance"?
    "从试运行修订 "+details.revision+" 分别推演。":"各方案从共同作品开局分别推演。"));
  const table=item("table",null,"solve-errors");
  const head=item("tr");
  for (const name of ["方案","结果","未满足","加权偏差","推进步数"]) head.append(item("th",name));
  table.append(head);
  const cards=item("div",null,"tool-stack");
  for (const row of rows) {
    const tr=item("tr");
    const chosen=row.id===details.selection;
    const status=!row.eligible?"未入选":row.score?.satisfied?"全部满足":"满足必需条件";
    const name=(chosen?"✓ ":"")+(row.title||row.id);
    for (const cell of [name,status,row.score?.unmet??"—",row.score?.weighted_distance??"—",row.charged_steps])
      tr.append(item("td",String(cell)));
    table.append(tr);
    const body=item("details",null,"tool-record");
    body.append(item("summary",name));
    if (row.reason) body.append(item("p",row.reason,"input-error"));
    routeOutcomes(body,row.score);
    for (const reading of row.score?.measurements||[]) {
      body.append(item("p",routeLabel(reading)+"目标 "+reading.index+" · "+(reading.at===0?"开局":"第 "+reading.at+" 步")+
        " · "+JSON.stringify(reading.actual)+" "+reading.target.op+" "+JSON.stringify(reading.target.value)+
        (reading.satisfied?" · 满足":" · 偏差 "+reading.distance)));
    }
    if (row.score?.parameters?.length) body.append(detail("选用参数",row.score.parameters));
    if (row.model_versions?.length) body.append(detail("模型版本",row.model_versions));
    if (row.definition_id) body.append(item("code",row.definition_id));
    if (row.eligible && !chosen && selectVariant) body.append(button("选择并重新规划",()=>selectVariant(row.id)));
    cards.append(body);
  }
  parent.append(table,cards);
}

function objectiveAdvice(panel) {
  const owner=panel.form.planner;
  if (owner.doc?.sourceKind!=="instance") return null;
  const host=item("details",null,"agent-item");
  const region=item("div",null,"agent-item");
  const load=async()=>{
    const doc=owner.doc;
    region.replaceChildren(item("small","读取世界目标…"));
    panel.readMonitor=null;
    try {
      const api=await openWorkbench(owner.sourceSignal);
      const scope=api.scopes.find(row=>row.world_key===doc.key);
      if (!scope || !api.has("list_objectives",scope)) throw Error("当前身份没有读取世界目标的权限。");
      const entries=(await api.entries("list_objectives",scope)).filter(row=>row.view==="author");
      if (!region.isConnected || doc!==owner.doc) return;
      const pick=select([["","仅使用上面指定的结果目标"],...entries.map((row,index)=>[String(index),
        (row.active?"生效中 · ":"")+row.title+" · "+row.objective.version])]);
      const follow=select([["exact","固定所选版本"],["active","跟随已采用的目标版本"]]);
      const plan=select([["require","每条路线结束时必须达成"],["prefer","偏好达成"],["ignore","仅用作提议触发条件"]]);
      const active=item("div",null,"agent-item");
      const condition=select([["unmet","未达成时"],["met","达成时"]]);
      const count=input("",1),spacing=input("",1),gap=input("不限");
      for (const field of [count,spacing,gap]) {field.type="number";field.min=field===spacing?0:1;field.step=1;}
      count.max=1024;
      const extra=group(label("最小时间间隔",spacing),label("最大允许间隔",gap));
      count.oninput=()=>extra.hidden=count.valueAsNumber<=1;
      count.oninput();
      pick.onchange=()=>{
        active.hidden=!pick.value;
        const target=entries[Number(pick.value)];
        follow.disabled=!target?.active_objective;
        if (follow.disabled) follow.value="exact";
        owner.clearPlan();
      };
      panel.readMonitor=waiting=>{
        if (!pick.value) return;
        const selected=entries[Number(pick.value)];
        if (!waiting && plan.value==="ignore") throw Error("仅使用触发条件时请创建观察任务。");
        const config={...(follow.value==="active"?{active_id:selected.active_objective.resource.id}:{objective:selected.objective}),
          outcome:plan.value,when:waiting?condition.value:"always"};
        if (waiting) {
          if (!Number.isSafeInteger(count.valueAsNumber)||count.valueAsNumber<1||count.valueAsNumber>1024)
            throw Error("请设置 1 至 1024 次连续观测。");
          if (count.valueAsNumber>1) {
            if (!Number.isSafeInteger(spacing.valueAsNumber)||spacing.valueAsNumber<0||
                gap.value && (!Number.isSafeInteger(gap.valueAsNumber)||gap.valueAsNumber<Math.max(1,spacing.valueAsNumber)))
              throw Error("间隔应为整数，最大允许间隔不小于最小时间间隔。");
            config.samples=count.valueAsNumber;
            config.spacing=spacing.valueAsNumber;
            if (gap.value) config.max_gap=gap.valueAsNumber;
          }
        }
        return config;
      };
      pick.onchange();
      active.append(follow,label("用于预测",plan),group(label("提交建议的时机",condition),label("连续观测次数",count)),extra,
        item("small","先把候选法则、计算或其他编辑加入当前任务。观察任务启动后按世界变化等待条件，并在独立推演后提交一份提议。"),
        button("建立观察任务",()=>panel.resolve(false,true)));
      region.replaceChildren();
      if (entries.length) region.append(pick,active);
      else region.append(item("p","请先在运行管理中登记作者视角的世界目标。","wl-hint"));
    } catch(error) {if (!owner.sourceSignal?.aborted) region.replaceChildren(item("p",error.message,"input-error"));}
  };
  host.append(item("summary","使用已登记的世界目标"),region,button("更新目标",load,"wl-text-btn"));
  host.ontoggle=()=>{if (host.open && !region.childElementCount) load();};
  return host;
}

function presentMonitor(node,monitor) {
  if (!monitor) return;
  const {title,objective,revision,satisfied,conditions,outcome}=monitor;
  node.append(item("strong",title+" · "+objective.version));
  if (revision!=null) node.append(item("p","提议条件 · r"+revision+" · "+(satisfied?"已达成":"未达成")),
    detail("提交时使用的观测",conditions));
  node.append(item("small",({require:"预测必须达到该目标",prefer:"优先满足该目标",ignore:"只在规定条件下提出建议"})[outcome]));
}

function showOfferComparison(parent,review) {
  const section=item("div",null,"agent-item");
  section.append(item("strong",review.eligible?"原提议仍符合采用条件":"原提议需要调整"));
  if (review.reason) section.append(item("p",review.reason,"input-error"));
  const observation=review.observation;
  if (observation) {
    section.append(item("small","当前世界 · r"+observation.revision+" · t "+observation.evaluated_time+
      (observation.satisfied?" · 已达成":" · 未达成")),detail("当前采用版本与触发条件",observation));
  }
  if (review.original) {
    const table=item("table"),header=item("tr");
    for (const caption of ["读数","提交时","现在","当前偏差"]) header.append(item("th",caption));
    table.append(header);
    const fill=(label,from,to,gap)=>{
      const row=item("tr");
      for (const value of [label,from,to,gap]) row.append(item("td",String(value??"—")));
      table.append(row);
    };
    const format=raw=>raw==null?null:typeof raw==="boolean"?(raw?"是":"否"):String(raw);
    const current=review.current;
    fill("加权距离",review.original.weighted_distance,current?.weighted_distance);
    fill("偏离目标数",review.original.unmet,current?.unmet);
    for (const metric of review.original.measurements) {
      const entry=current?.measurements?.find(item=>item.route===metric.route && item.index===metric.index);
      const title=routeLabel(metric)+(metric.target.title||"目标 "+metric.index);
      fill(title,format(metric.actual),format(entry?.actual),entry?.distance);
      for (const [index,part] of (metric.conditions||[]).entries()) {
        const reading=entry?.conditions?.[index];
        fill(title+" · 条件 "+(index+1),format(part.actual),format(reading?.actual),reading?.distance);
      }
    }
    section.append(table,detail("路线和结果要求",review.criteria),detail("提交时的全部读数",review.original));
    if (current) {
      routeOutcomes(section,current);
      section.append(detail("当前独立推演的全部读数",current));
    }
  }
  parent.append(section);
}

function routeLabel(measure) {
  return measure.route ? (measure.route_title||measure.route)+" · " : "";
}

function routeOutcomes(host,report) {
  if (!report?.routes?.length) return;
  const pane=item("details",null,"tool-record");
  pane.append(item("summary",report.routes.length+" 条路线 · "+(report.balance==="worst"?"按最差路线选择":"按权重平均")));
  const list=item("table");
  const head=item("tr");
  for (const title of ["路线","行动数","偏离","必需项偏离","加权距离"]) head.append(item("th",title));
  list.append(head);
  for (const r of report.routes) {
    const tr=item("tr");
    for (const cell of [r.title,r.steps,r.unmet,r.required_misses,r.weighted_distance]) tr.append(item("td",String(cell)));
    list.append(tr);
  }
  pane.append(list);
  host.append(pane);
}

class DesignRoutes {
  constructor(panel,host) {
    this.parent=panel;
    this.sections=new Map();
    this.next=1;
    this.balance=select([["average","加权平均"],["worst","最差路线"]]);
    this.list=item("div",null,"agent-item");
    this.host=item("div",null,"agent-item");
    this.host.append(label("按各条路线的距离选择",this.balance),this.list);
    host.append(item("small","可以给共同行动添加多条后续路线。每条路线从同一开局出发，独立执行共同部分和自己的后续行动。目标位置从开局计数。"),
      this.host,button("＋ 添加后续路线",()=>this.add(),"wl-text-btn"));
    this.balance.onchange=()=>this.refresh();
    this.refresh();
  }
  refresh() {
    this.host.hidden=!this.sections.size;
    const rows=[["","所有路线"]];
    for (const [id,row] of this.sections) {
      row.weight.disabled=this.balance.value==="worst";
      rows.push([id,row.name.value.trim()||id]);
    }
    for (const scope of this.parent.goals.querySelectorAll(".route-scope")) {
      const chosen=scope.value;
      scope.replaceChildren(...rows.map(([id,name])=>new Option(name,id)));
      scope.value=chosen;
      scope.closest("label").hidden=!this.sections.size;
    }
  }
  editor(container,source) {
    const {proposal,entities,planner}=this.parent.form;
    const fold=item("details",null,"agent-item");
    const actions=actionNames(proposal);
    const subject=select(entities),target=select([["","无目标"],...entities]);
    const command=select([["step","推进世界"],["cancel","取消持续行动"],...actions.map((name,i)=>["a"+i,name])]);
    const args=new ActionInputs(),box=item("div",null,"agent-item");
    const error=item("small","","input-error");
    const current=()=>actions[Number(command.value.slice(1))];
    const count=input("",1);
    count.type="number";count.min="1";count.max="1000";
    command.onchange=()=>{
      error.textContent="";
      box.replaceChildren();
      if (command.value==="step" || command.value==="cancel") {
        box.append(label(command.value==="step"?"连续推进次数":"启动行动的步骤（从 1 开始）",count));
        return;
      }
      const title=current(),action=proposal.actions?.find(row=>row.name===title);
      const effects=proposal.laws.filter(l=>l.trigger==="action" && l.name===title);
      const needs=hasParameter({action,effects}),aim=hasTarget({action,effects});
      const old=actionFor(proposal,title)?.parameter;
      args.show(action?.arguments?.length?action.arguments:needs?[{id:"parameter",kind:"int",...old}]:[]);
      target.required=!!aim;
      box.append(label("行动者",subject),label(aim?"行动目标":"行动目标（可选）",target),args.root);
    };
    command.onchange();
    const change=edit=>{
      try {
        const rows=source.value.trim()?parse(source.value):[];
        if (!Array.isArray(rows)) throw Error("行动需要按顺序列成数组。");
        edit(rows);
        if (rows.length>1000) throw Error("路线最多容纳 1000 项行动。");
        source.value=JSON.stringify(rows,null,2);
        source.dispatchEvent(new Event("input",{bubbles:true}));
        source.scrollTop=source.scrollHeight;
        error.textContent="";
        planner.clearPlan();
      } catch(e) {error.textContent=e.message;}
    };
    const append=button("添加到末尾",()=>change(rows=>{
      if (command.value==="step" || command.value==="cancel") {
        if (!count.reportValidity()) throw Error("请填写 1 至 1000 范围内的整数。");
        if (command.value==="cancel") rows.push({op:"cancel",started_at:count.valueAsNumber});
        else for (let i=0;i<count.valueAsNumber;i++) rows.push({op:"step"});
        return;
      }
      if (!subject.value || !target.reportValidity()) throw Error("请选择行动者和必要的目标。");
      const title=current();
      const next={op:"act",action_name:title,actor:subject.value};
      if (target.value) next.target=target.value;
      if (!args.root.hidden) {
        const ports=args.read();
        next.parameters=proposal.actions?.find(row=>row.name===title)?.arguments?.length?ports:String(ports.parameter);
      }
      rows.push(next);
    }));
    fold.classList.add("trajectory-editor");
    fold.append(item("summary","编排行动"),command,box,group(append,button("删除最后一项",()=>change(rows=>rows.pop()))));
    if (planner.doc?.sourceKind==="instance") fold.append(button("追加画布行动序列",()=>change(rows=>{
      const editor=$("world-inputs");
      if (editor?.dataset.world!==planner.doc.key || !editor.value.trim()) throw Error("当前世界还没有编辑行动序列。");
      const commands=parse(editor.value);
      if (!Array.isArray(commands)) throw Error("画布序列需要按顺序列成数组。");
      const offset=rows.length+(source===this.parent.sequence?0:this.common().length);
      for (const action of commands) {
        if (action.op==="cancel" && action.started_at!=null) action.started_at=Number(action.started_at)+offset;
        rows.push(action);
      }
    })));
    fold.append(error);
    container.append(fold);
    return fold;
  }
  common() {
    const raw=this.parent.sequence.value.trim();
    const data=raw?parse(raw):[];
    if (!Array.isArray(data)) throw Error("共同部分应使用行动数组。");
    return data;
  }
  add() {
    const {planner}=this.parent.form;
    if (this.sections.size===16) return planner.notice("每次最多比较 16 条路线。",true);
    const n=this.next++,id="path"+n;
    const name=input("路线名","路线 "+n),source=item("textarea"),weight=input("",1);
    source.value="[]";
    source.rows=5;
    name.oninput=()=>this.refresh();
    const panel=item("div",null,"agent-item");
    panel.append(group(label("路线名",name),label("权重",weight)),label("接续行动",source));
    this.editor(panel,source);
    panel.append(button("删除路线",()=>{
      if ([...this.parent.goals.querySelectorAll(".route-scope")].some(sel=>sel.value===id))
        return planner.notice("这条路线仍有独立的结果目标，请先移除或重新指定这些目标。",true);
      this.sections.delete(id);
      panel.remove();this.refresh();planner.clearPlan();
    },"wl-text-btn"));
    this.list.append(panel);
    this.sections.set(id,{name,source,weight});
    this.refresh();
    planner.clearPlan();
  }
  read(data,goals) {
    const routes=new Map();
    const common=this.common();
    if (this.parent.sequence.value.trim()) data.timeline=common;
    for (const [id,path] of this.sections) {
      const title=path.name.value.trim(),timeline=parse(path.source.value);
      if (!title || !Array.isArray(timeline) || timeline.length+common.length>1000)
        throw Error("请输入路线名称和后续行动数组，含共同行动至多 1000 项。");
      const row={id,title,timeline,targets:[]};
      if (!path.weight.disabled) {
        row.weight=Number(path.weight.value);
        if (!Number.isFinite(row.weight) || row.weight<=0) throw Error("路线权重应为正数。");
      }
      routes.set(id,row);
    }
    for (const goal of goals) {
      const {route,...rest}=goal;
      if (route) routes.get(route).targets.push(rest);
      else data.targets.push(rest);
    }
    if (routes.size) {
      data.routes=Array.from(routes.values());
      data.balance=this.balance.value;
      if (!this.parent.monitored && !data.targets.length && data.routes.some(r=>!r.targets.length)) throw Error("每条路线至少需要一个结果目标。");
    }
    return data;
  }
}

class DesignPanel {
  constructor(form) {
    this.form=form;
    this.variables=[];
    this.targets=[];
    this.box=item("details",null,"agent-item");
    this.vars=item("div",null,"agent-item");
    this.goals=item("div",null,"agent-item");
    this.limit=input("",32);
    this.limit.type="number";
    this.limit.min=1;
    this.limit.max=256;
    this.mode=select([["match","满足全部目标"],["nearest","选择加权距离最小者"]]);
    const scenario=item("details");
    this.sequence=item("textarea");
    this.sequence.rows=5;
    this.sequence.spellcheck=false;
    this.sequence.placeholder="按执行顺序填写 JSON 数组";
    scenario.append(item("summary","指定行动序列"),item("small",
      "未添加后续路线时，留空按试运行步数推进，空数组只观察开局。act 用 action_name 或 rule_id 选行动，用 actor_name 或 actor 选主体，target_name 或 target 选目标。cancel 用 started_at 选择启动步骤或用 action_id 指定在途行动。"),this.sequence);
    this.routes=new DesignRoutes(this,scenario);
    this.sequence.after(this.routes.editor(scenario,this.sequence));
    this.probes={};
    const sampling=probeEditor(this.probes,{layers:form.proposal.computation?.layers||[],
      objects:form.entities.map(([id,name])=>[id,name]),fields:form.fields.filter(([id])=>["real","int"].includes(form.proposal.fields[id-1]?.kind||"int"))});
    this.box.append(item("summary","按世界结果比较方案与调整参数"),
      item("small","相同的推进输入和目标用于所有方案。可省略可调参数，直接比较模型或法则。"),
      designVariants(form.planner),
      this.vars,button("＋ 可调参数",()=>this.variable(),"wl-text-btn"),
      this.goals,button("＋ 结果目标",()=>this.target(),"wl-text-btn"),sampling,
      group(label("选择条件",this.mode),label("每个方案最多尝试",this.limit)),scenario,
      ...[objectiveAdvice(this)].filter(Boolean),
      group(button("加入任务",()=>this.resolve(true)),button("按目标评估",()=>this.resolve(false),"btn btn-primary")));
    this.slots=[];
    const source=form.proposal;
    source.entities.forEach((e,i)=>source.fields.forEach((f,j)=>{
      const v=e.values[j];
      if (v!=null) this.slots.push({name:e.name+" · "+(f.label||f.name),ref:{entity:i+1,field:j+1},value:v});
    }));
    source.laws.forEach((l,i)=>{
      for (const [key,text] of [["amount","数值"],["threshold","阈值"],["otherwise","否则"],["period","周期"]])
        if (l[key]!=null && !(key==="amount" && l.use_parameter))
          this.slots.push({name:"法则 "+(i+1)+" · "+l.name+" · "+text,ref:{law:i+1,parameter:key},value:l[key]});
    });
    for (const action of source.actions||[]) {
      for (const [key,text,value] of [["duration","时长",action.duration],["elapsed","耗时",action.elapsed],
          ["reserve","预约",action.reserve?.amount]])
        if (value!=null) this.slots.push({name:action.name+" · "+text,ref:{action:action.name,parameter:key},value});
    }
  }

  card(host,items,read) {
    const row=item("div",null,"agent-item");
    host.append(row);
    items.push(read);
    row.append(button("移除",()=>{
      items.splice(items.indexOf(read),1);
      row.remove();
      this.form.planner.clearPlan();
    },"wl-text-btn"));
    this.form.planner.clearPlan();
    return row;
  }

  variable() {
    if (this.variables.length>=12) return;
    const mode=select([...(this.slots.length?[["common","初值或法则参数"]]:[]),["path","从完整定义中选择"]]);
    const slot=select(this.slots.map((v,i)=>[i,v.name]));
    const trail=item("div",null,"agent-item");
    const method=select([["range","数值范围"],["list","候选列表"]]);
    const values=input("JSON 数组");
    const low=input("下限"),high=input("上限"),step=input("步长",1);
    const limits=group(label("下限",low),label("上限",high));
    const range=item("div");
    range.append(limits,label("步长",step));
    const current=item("small");
    let selection;
    const row=this.card(this.vars,this.variables,()=>{
      if (!selection) throw Error("请选择可调整的数值、文字或开关。");
      if (method.value==="list") return {...selection.ref,values:parse(values.value)};
      return {...selection.ref,min:parse(low.value),max:parse(high.value),step:parse(step.value)};
    });
    method.onchange=()=>{range.hidden=method.value!=="range";values.hidden=!range.hidden;};
    const choose=entry=>{
      selection=entry;
      current.textContent=entry?"当前值 "+JSON.stringify(entry.value):"请选择定义中的一项具体值。";
      range.hidden=values.hidden=method.hidden=!entry;
      if (!entry) return;
      const value=entry.value;
      values.value=JSON.stringify([value]);
      method.options[0].disabled=typeof value!=="number";
      method.value=method.options[0].disabled?"list":"range";
      low.value=high.value=method.value==="range"?String(value):"";
      method.onchange();
    };
    const branch=(node,path)=>{
      if (!node || typeof node!=="object" || path.length>=32) {
        choose(["boolean","number","string"].includes(typeof node)?{ref:{path},value:node}:null);
        return;
      }
      const entries=Object.entries(node).filter(([,value])=>value!=null);
      const options=entries.map(([name,child],i)=>{
        const title=Array.isArray(node)?"第 "+(Number(name)+1)+" 项":fieldLabels.get(name)||name;
        const hint=typeof child==="object"?(child.label||child.title||child.name||child.id||child.op||""):
          String(child).slice(0,40);
        return [i,title+(hint?" · "+hint:"")];
      });
      const picker=select([["","选择下一项"],...options]);
      const children=item("div");
      trail.append(picker,children);
      picker.onchange=()=>{
        while (children.nextSibling) children.nextSibling.remove();
        choose(null);
        if (!picker.value) return;
        const [key,value]=entries[Number(picker.value)];
        branch(value,[...path,Array.isArray(node)?Number(key)+1:key]);
      };
    };
    slot.onchange=()=>choose(this.slots[Number(slot.value)]);
    mode.onchange=()=>{
      trail.replaceChildren();
      slot.hidden=mode.value!=="common";
      trail.hidden=!slot.hidden;
      if (slot.hidden) {choose(null);branch(this.form.proposal,[]);}
      else slot.onchange();
    };
    row.prepend(label("调整范围",mode),slot,trail,current,method,range,values);
    mode.onchange();
  }

  target() {
    if (this.targets.length>=64) return;
    const {form}=this;
    const {proposal,fields,entities}=form;
    const categories=[...new Set([...proposal.entities.map(e=>e.category||"entity"),
      ...[proposal,...proposal.actions||[]].flatMap(a=>(a.population||[]).map(item=>item.kind))].filter(Boolean))];
    const axes=fields.filter(([id])=>["int","real"].includes(proposal.fields[Number(id)-1]?.kind||"int"));
    const type=select([...(fields.length && entities.length?[["one","指定对象"]]:[]),["group","在场群体"],["edge","关系数量"],
      ...(axes.length>=2 && entities.length?[["near","空间邻域"]]:[]),["query","指定查询"]]);
    const context=item("div",null,"agent-item");
    const op=select([["eq","等于"],["gte","至少"],["lte","至多"],["gt","大于"],["lt","小于"],["ne","不等于"]]);
    const value=input("数值、开关或带双引号的文本"),weight=input("",1),tolerance=input("",0),at=input("序列结束时");
    const interval=select([["point","仅在该时刻"],["all","从开局到该时刻始终成立"]]);
    const required=select([["prefer","按整体选择条件"],["require","即使按距离选择也必须达标"]]);
    let read;
    const route=select([["","所有路线"]]);
    route.className="route-scope";
    const row=this.card(this.goals,this.targets,()=>{
      const result={...read(),route:route.value,op:op.value,value:parse(value.value),weight:parse(weight.value),tolerance:parse(tolerance.value)};
      if (at.value.trim()) result.at=parse(at.value);
      if (interval.value==="all") result.throughout=true;
      if (required.value==="require") result.required=true;
      return result;
    });
    type.onchange=()=>{
      context.replaceChildren();
      const entity=select(entities),field=select(fields,form.field.value);
      if (type.value==="one") {
        context.append(group(label("对象",entity),label("属性",field)));
        read=()=>({field:Number(field.value),entity:Number(entity.value)});
      } else if (type.value==="query") {
        const query=item("textarea"),metric=input("汇总指标名");
        query.rows=5;
        query.placeholder="对象、关系、空间邻域或汇总查询";
        context.append(label("查询条件",query),label("汇总时读取的量",metric));
        read=()=>({query:object(query.value),...(metric.value.trim()?{metric:metric.value.trim()}:{})});
      } else if (type.value==="edge") {
        const name=input("留空表示全部关系");
        const anchor=select([["","所有对象"],...entities]);
        const direction=select([["both","全部"],["out","发出"],["in","收到"]]);
        const stage=select([["active","有效"],["scheduled","待生效"],["open","有效和待生效"],["expired","到期"],
          ["closed","已结束"],["cancelled","已撤销"],["all","全部阶段"]]);
        anchor.onchange=()=>direction.disabled=!anchor.value;
        anchor.onchange();
        context.append(group(label("关系名",name),label("状态",stage)),group(label("一端对象",anchor),label("方向",direction)));
        read=()=>({query:{op:"relations",stage:stage.value,...(name.value.trim()?{label:name.value.trim()}:{}),
          ...(anchor.value?{entity_id:Number(anchor.value),direction:direction.value}:{})}});
      } else {
        const region=type.value==="near";
        const filter=select([["","全部类别"],...categories.map(c=>[c,c])]);
        const born=select([["","全部来源"],["true","演化产生"],["false","开局对象"]]);
        const operation=select([["total","在场数量"],...(fields.length?[["count","持有属性的对象数"],
          ["sum","合计"],["mean","平均"],["min","最小值"],["max","最大值"]]:[])]);
        const subject=label("属性",field);
        operation.onchange=()=>subject.hidden=operation.value==="total";
        operation.onchange();
        context.append(group(label("类别",filter),label("来源",born)),group(label("统计",operation),subject));
        if (region) context.append(label("中心对象",entity));
        const area=region?neighborhoodForm(context,fields,id=>proposal.fields[Number(id)-1]?.kind||"int",{}, {anonymous:true}):null;
        read=()=>{
          const selection={...(filter.value?{category:filter.value}:{}),...(born.value?{generated:born.value==="true"}:{})};
          const method=operation.value,property=method==="total"?{}:{field:Number(field.value)};
          if (!area) return {...selection,...property,aggregate:method==="total"?"count":method};
          const query={op:"neighbors",entity_id:Number(entity.value),filter:selection,space:area.read()};
          if (method==="total") return {query};
          query.op="aggregate";
          query.measures=[{id:"result",op:method==="count"?"present":method,field_id:Number(field.value)}];
          return {query,metric:"result"};
        };
      }
    };
    row.prepend(label("适用路线",route),label("观测来源",type),context,group(label("目标",op),label("期望结果",value)),
      group(label("权重",weight),label("允许偏差",tolerance)),label("第几项行动后 · 0 表示开局",at),interval,required);
    this.routes.refresh();
    type.onchange();
  }

  read() {
    const probes=(this.probes.readings||[]).map(reading=>{
      const {op,value,tolerance,throughout,...probe}=reading;
      return {op,value,tolerance,throughout,probe};
    });
    if (!this.monitored && !this.targets.length && !probes.length) throw Error("请添加结果目标。");
    for (const field of this.box.querySelectorAll("input,select")) if (!field.disabled && !field.closest(".trajectory-editor") && !field.reportValidity())
      throw Error("请填写有效的参数值。");
    const data={mode:this.mode.value,max_trials:this.limit.valueAsNumber,
      variables:this.variables.map(read=>read()),targets:[]};
    return this.routes.read(data,[...this.targets.map(read=>read()),...probes]);
  }

  resolve(enqueue,waiting=false) {
    const control=$("agent-task");
    const owner=this.form.planner;
    try {
      const task=control.value.trim()?object(control.value):{};
      const monitor=this.readMonitor?.(waiting);
      if (waiting && !monitor) throw Error("请选择观察任务所用的世界目标。");
      this.monitored=monitor && monitor.outcome!=="ignore";
      if (monitor) task.monitor=monitor;
      else delete task.monitor;
      if (!waiting || this.monitored || this.targets.length || this.probes.readings?.length || this.variables.length || this.routes.sections.size)
        task.tune=this.read();
      if (!enqueue) return owner.plan(task,null,"",waiting);
      control.value=JSON.stringify(task,null,2);
      control.closest("details").open=true;
      owner.clearPlan();
      owner.notice("已加入结果目标，可与模型、约束或其他编辑一起规划。");
    } catch (error) {owner.notice(error.message,true);}
  }
}

class Combination {
  constructor(owner,writer) {
    this.id=writer.id;
    this.root=item("div",null,"agent-item");
    const modes=[["","请选择如何处理现有计算"],["replace","替换现有计算"]];
    if (!writer.evolution && !writer.adaptation) modes.push(["combine","合成新旧计算的候选值"]);
    this.mode=select(modes);
    this.panel=item("div",null,"agent-item");
    this.panel.hidden=true;
    this.mode.onchange=()=>this.panel.hidden=this.mode.value!=="combine";
    this.root.append(label("已有计算 · "+this.id,this.mode),this.panel);
    if (modes.length<3) {
      this.root.append(item("small","已有计算持有持续状态。如需合成，请在下游接入该结果。"));
      return;
    }
    const choices=owner.list.map((entry,i)=>[i,entry.model.id+" @"+entry.model.version+" · "+entry.project])
      .filter(([i])=>owner.list[i].model.inputs.length>=2);
    this.provider=select([["formula","编写合成公式"],...choices]);
    this.ports=item("div",null,"agent-item");
    this.development=item("div",null,"agent-item");
    this.name=input("独立模型标识");
    this.version=input("版本",1);
    this.description=input("合成规则的含义");
    this.expression=item("textarea");
    this.expression.rows=3;
    this.expression.spellcheck=false;
    this.development.append(group(label("合成模型",this.name),label("版本",this.version)),
      label("说明",this.description),item("small","previous 表示原候选，incoming 表示新候选，initial 表示期初属性。"),
      label("合成公式",this.expression));
    this.panel.append(this.provider,this.development,this.ports);
    this.provider.onchange=()=>{
      const custom=this.provider.value==="formula";
      this.ports.hidden=custom;
      this.development.hidden=!custom;
      this.selected=custom?null:owner.list[Number(this.provider.value)];
      this.ports.replaceChildren();
      if (custom) return;
      this.ports.append(item("small",this.selected.model.description));
      this.wires=new Map();
      this.selected.model.inputs.forEach((name,i)=>{
        const choice=select([["$previous","原候选"],["$incoming","新候选"],["$initial","期初值"],
          ...owner.fields.map(([id,title])=>["self:"+id,"本对象 · "+title])],["$previous","$incoming"][i] || "$initial");
        this.wires.set(name,choice);
        this.ports.append(label(name,choice));
      });
    };
    this.provider.onchange();
  }
  apply(goal) {
    if (this.mode.value==="replace") {goal.replace=this.id;return;}
    if (this.mode.value!=="combine") throw Error("请为已有计算选择替换或合成。");
    if (goal.adaptation || goal.evolution) throw Error("请先分开保存带状态的计算，再在下游合成。");
    const combine=goal.combine={with:this.id};
    if (this.selected) {
      const {model,content_id}=this.selected;
      combine.model=model.id;
      combine.version=model.version;
      if (content_id) combine.content_id=content_id;
      combine.inputs=Object.fromEntries([...this.wires].map(([key,select])=>[key,select.value]));
      const read=Object.values(combine.inputs);
      if (!read.includes("$previous") || !read.includes("$incoming")) throw Error("请为新旧两个候选各选择一个端口。");
      return;
    }
    combine.model=this.name.value.trim();
    combine.version=modelVersion(this.version.value);
    const description=this.description.value.trim(),expression=this.expression.value.trim();
    if (!combine.model || !description || !expression) throw Error("合成模型需要标识、版本、说明和公式。");
    combine.inputs={previous:"$previous",incoming:"$incoming",initial:"$initial"};
    combine.develop={profile:"typed",inputs:Object.keys(combine.inputs),description,expression};
  }
}

function graphTransfer(planner,proposal) {
  const panel=item("details",null,"agent-item graph-transfer");
  const search=input("按作品、行动或模型筛选"),source=select([]);
  const options=item("div",null,"agent-item");
  panel.append(item("summary","复用其他作品的计算图"),label("查找来源",search),label("计算图",source),options);
  const update=()=>{
    const previous=source.value;
    const key=search.value.trim().toLocaleLowerCase();
    const choices=(planner.catalog.graphs||[]).filter(entry=>
      [entry.project,entry.title,...entry.models.map(m=>m.model)].join(" ").toLocaleLowerCase().includes(key));
    source.replaceChildren(...choices.map(entry=>new Option(entry.project+" / "+entry.title,entry.content_id)));
    if (choices.some(entry=>entry.content_id===previous)) source.value=previous;
    loadAsset();
  };
  const loadAsset=()=>{
    options.replaceChildren();
    const asset=planner.catalog.graphs?.find(entry=>entry.content_id===source.value);
    if (!asset) {
      options.append(item("small","没有对应的计算图。保存带计算的作品后可在这里引用。"));
      return;
    }
    options.append(item("small",asset.graph.bindings.length+" 个绑定 · "+asset.models.length+" 个模型 · "+
      (asset.graph.layers?.length||0)+" 个图层 · r"+asset.draft.revision),
      detail("来源版本及接线",{models:asset.models,graph:asset.graph,content_id:asset.content_id}));
    const prefix=input("保留原标识");
    prefix.maxLength=48;
    const mode=select([["append","追加并保留已有计算"],["replace","替换此处整份计算图"]]);
    const destinations=[];
    const add=(title,action,part,index=null)=>destinations.push({title,action,part,index});
    if (asset.trigger==="step") add("每步计算","",proposal);
    else if (asset.trigger==="action")
      for (const owner of proposal.actions||[]) add(owner.name,owner.name,owner);
    else for (const owner of [proposal,...proposal.actions||[]]) {
      const name=owner===proposal?"":owner.name;
      for (const [i,rule] of (owner.population||[]).entries())
        if (["evolve","spawn","materialize"].includes(rule.op))
          add((name||rule.opening||"自动推进")+" · #"+(i+1)+" · "+(rule.kind||rule.category||rule.role||"演化"),name,rule,i+1);
    }
    if (!destinations.length) {
      options.append(item("small",asset.trigger==="action"?"请先建立可接入计算的行动。":"请先加入逐对象演化、创建或展开规则。"));
      return;
    }
    const destination=select(destinations.map((d,i)=>[i,d.title]),
      destinations.findIndex(d=>d.action===asset.action && d.index===(asset.population??null)));
    options.append(label("计算位置",destination),group(label("接入方式",mode),label("标识前缀",prefix)));
    const counts=item("small");
    const describe=()=>{
      const prior=destinations[Number(destination.value)].part.computation;
      counts.textContent=prior?"此处已有 "+prior.bindings.length+" 个绑定，"+
        (mode.value==="replace"?"接手后将替换此处的绑定、图层和邻域。":"同一属性有多处写入时需要调整映射。"):"此处还没有计算图。";
      mode.options[1].disabled=!prior;
      if (!prior) mode.value="append";
    };
    destination.onchange=mode.onchange=describe;
    describe();options.append(counts);
    const labels={fields:"属性",objects:"对象",relations:"关系名称",attributes:"关系属性",clocks:"时间域",
      categories:"类别",arguments:"行动输入"};
    const read=[];
    for (const [kind,refs] of Object.entries(asset.references)) {
      if (!refs.length) continue;
      const block=item("details");
      block.open=["objects","fields"].includes(kind);
      block.append(item("summary",labels[kind]+" · "+refs.length));
      for (const ref of refs) {
        const name=ref.name;
        const title=[name,ref.unit,ref.semantic].filter(Boolean).join(" · ");
        let control;
        if (kind==="fields" || kind==="objects" || kind==="attributes") {
          const fields=kind==="fields"?proposal.fields:proposal.relation_fields||[];
          const compatible=(field)=>(field.kind||"int")===(ref.kind||"int") && (field.unit||"")===(ref.unit||"");
          const choices=kind==="objects"?namedActors(proposal).map(([id,title])=>[id,title]):
            fields.flatMap((field,i)=>compatible(field)?[[kind==="fields"?i+1:field.name,field.label||field.name]]:[]);
          const best=kind==="objects"?choices.find(([,label])=>label===name)?.[0]:
            choices.find(([id])=>{
              const field=kind==="fields"?fields[id-1]:fields.find(f=>f.name===id);
              return ref.semantic?field?.semantic===ref.semantic:field?.name===name;
            })?.[0];
          control=select([["",best!=null?"自动匹配 · "+choices.find(([id])=>id===best)?.[1]:"自动匹配"],...choices]);
          if (!choices.length) block.append(item("small","缺少符合类型和单位的"+labels[kind]+" · "+name));
        } else if (kind==="clocks") {
          control=select([["","沿用原标识"],...(proposal.clock?.domains||[]).map(clock=>[clock.id,clock.title||clock.id])]);
        } else control=input("沿用 "+name);
        block.append(label(title,control));
        read.push(spec=>{
          if (control.value.trim()) (spec[kind]??=Object.create(null))[ref.id]=control.value.trim();
        });
      }
      options.append(block);
    }
    const plan=queue=>{
      try {
        const selected=destinations[Number(destination.value)];
        const spec={content_id:asset.content_id,mode:mode.value};
        if (prefix.value.trim()) spec.prefix=prefix.value.trim();
        if (selected.action || asset.action) spec.action=selected.action;
        if (selected.index) spec.population=selected.index;
        for (const record of read) record(spec);
        if (!queue) return planner.plan({graphs:[spec]});
        const control=$("agent-task"),task=control.value.trim()?object(control.value):{};
        (task.graphs??=[]).push(spec);
        control.value=JSON.stringify(task,null,2);
        control.dispatchEvent(new Event("input",{bubbles:true}));
        planner.notice("计算图及版本已加入当前任务。");
      } catch(error) {planner.notice(error.message,true);}
    };
    options.append(group(button("接线并试运行",()=>plan(false),"btn btn-primary"),button("加入任务",()=>plan(true))));
  };
  search.oninput=update;source.onchange=loadAsset;
  panel.ontoggle=()=>{if (panel.open && !source.options.length) update();};
  return panel;
}

class TransitionEditor {
  constructor(planner,source) {
    this.planner=planner;
    this.source=source;
    this.rows=[];
    this.columns=[];
    this.dirty=false;
    this.root=item("details",null,"agent-item transition-editor");
    this.root.append(item("summary","根据前后状态推导法则"),
      item("small","选择可能影响结果的属性，填写至少两行变化。可以同时推导多个结果。标成必用的属性必须参与每个结果的计算。"));
    const id=input("模型组标识"),version=input("版本","1");
    this.id=id;this.version=version;id.maxLength=72;
    const action=this.action=select([["","自动推进"],...actionNames(source).map(a=>[a,a])]);
    const owner=this.owner=select([]);
    const scope=()=>{
      const active=action.value;
      const group=active?source.actions?.find(a=>a.name===active):source;
      const categories=new Set([...source.entities.map(e=>e.category||"entity"),
        ...[source,...source.actions||[]].flatMap(o=>(o.population||[]).map(c=>c.kind).filter(Boolean))]);
      const options=[
        ...namedActors(source).map(([id,title])=>[String(id),title]),
        ...(active?[["actor","当前行动者"],["target","行动目标"]]:[]),
        ...[...categories].map(name=>["category:"+name,"所有在场对象 · "+name]),
        ...(group?.population||[]).flatMap((r,i)=>["evolve","spawn","materialize"].includes(r.op)
          ?[["slot:"+String(i+1),(r.opening?"开局 · "+r.opening:r.op==="evolve"?"演化":"初始计算")+" · "+(r.kind||r.category||i+1)]]
          :[])];
      const initial=owner.value||String(planner.selection);
      owner.replaceChildren(...options.map(([key,text])=>new Option(text,key)));
      if (options.some(([key])=>key===initial)) owner.value=initial;
    };
    action.onchange=scope;
    scope();
    this.root.append(group(label("模型组",id),label("版本",version)),group(label("触发方式",action),label("作用对象",owner)));
    const table=item("table"),head=item("tr");
    const fields=item("details");
    fields.open=true;
    fields.append(item("summary","输入与结果"));
    for (const title of ["属性","可用","必用","结果"]) head.append(item("th",title));
    table.append(head);
    const refresh=()=>this.draw();
    for (const [index,field] of source.fields.entries()) {
      const tr=item("tr");
      const name=field.label||field.name;
      const key=item("th",name+(field.unit?" · "+field.unit:""));
      key.title=field.name;
      tr.append(key);
      const toggle=title=>{
        const cell=item("td"),box=item("input");
        box.type="checkbox";box.setAttribute("aria-label",name+" · "+title);
        cell.append(box);tr.append(cell);return box;
      };
      const from=toggle("可用"),required=toggle("必用"),to=toggle("结果");
      const entity=source.entities[Number(owner.value)-1];
      from.checked=source.fields.length<=8 && (!entity || entity.values[index]!=null);
      required.onchange=()=>{if (required.checked) from.checked=true;refresh();};
      from.onchange=()=>{if (!from.checked) required.checked=false;refresh();};
      to.onchange=refresh;
      this.columns.push({name,index,field,from,required,to});
      table.append(tr);
    }
    fields.append(table);
    this.matrix=item("div",null,"transition-grid");
    const message=item("small");
    message.setAttribute("role","status");
    this.issue=message;
    const add=blank=>{
      if (this.rows.length>=32) return this.problem("每组最多可填写 32 行。");
      const record=new Map();
      const entity=source.entities[Number(owner.value)-1];
      if (!blank && !entity) return this.problem("请选择一个开局对象来读取它的初始值。");
      if (!blank) for (const {field,index} of this.columns) {
        const value=entity.values[index];
        if (value!=null) record.set("before."+field.name,String(value));
      }
      this.rows.push(record);
      this.changed();
    };
    this.rows.push(new Map(),new Map());
    const extra=item("details");
    extra.append(item("summary","常量、候选范围和已有模型"));
    const constants=this.constants=input("JSON 数组","[]");
    const operations=this.operations=input("按空格分隔，留空自动选择");
    const use=this.discover=item("input");
    use.type="checkbox";use.checked=true;
    const replacements=this.replace=input("按结果属性名填写已有绑定 ID","{}");
    extra.append(label("可用常量",constants),label("允许运算",operations),label("搜索已登记的模型",use),
      label("替换指定写入",replacements));
    this.root.append(fields);
    if (planner.doc.sourceKind==="instance") this.root.append(this.history());
    this.root.append(this.matrix,group(button("添加空行",()=>add(true)),button("从对象初值添加",()=>add(false))),
      extra,message,group(button("推导并试运行",()=>this.submit(false),"btn btn-primary"),button("加入任务",()=>this.submit(true))));
    this.root.addEventListener("input",()=>{this.dirty=true;});
    this.draw();
  }
  history() {
    const world=this.planner.doc,signal=this.planner.sourceSignal;
    const area=item("details");
    const pick=select([["live","原世界"],["trial","独立试运行"]],world.doc?.mode==="trial"?"trial":"live");
    const rule=input("留空读取所有法则");
    rule.inputMode="numeric";
    const id=input("对象编号",this.owner.value.match(/^\d+$/)?this.owner.value:"");
    id.inputMode="numeric";
    const idle=item("input");
    idle.type="checkbox";
    const status=item("small"),load=button("读取变化",()=>run());
    const selection=item("div",null,"agent-item");
    area.append(item("summary","取用已有世界的变化"),group(label("来源",pick),label("对象编号",id)),
      label("法则编号",rule),label("包含结果未变的记录",idle),load,status,selection);
    const run=async()=>{
      selection.replaceChildren();status.textContent="正在读取…";
      load.disabled=true;
      try {
        if (!/^[1-9]\d*$/.test(id.value) || rule.value && !/^[1-9]\d*$/.test(rule.value))
          throw Error("请输入有效的对象编号和法则编号。");
        const columns=this.selected(),list=side=>columns.filter(c=>c.side===side).map(c=>c.index+1);
        const spec={entity_id:id.value,before:list("before"),after:list("after"),changes_only:!idle.checked,
          ...(rule.value?{rule_id:rule.value}:{})};
        if (!spec.before.length || !spec.after.length) throw Error("请先勾选输入属性和结果属性。");
        let outcome;
        if (pick.value==="trial") {
          const head=await creatorTool("trial",{op:"open",world_key:world.key,detail:"summary"},{signal});
          if (head.mode!=="trial") throw Error("当前没有独立试运行。");
          outcome=await creatorTool("trial",{op:"observe",world_key:world.key,
            draft_id:head.draft_id,expected_revision:head.revision,query:{op:"transitions",...spec}},{signal});
        } else {
          const {worldReader}=await import("./mcp-console.js");
          const read=await worldReader(world.key,signal);
          outcome=await read("transitions",spec);
        }
        if (signal?.aborted) return;
        const {rows,origins,coverage}=outcome;
        status.textContent=rows.length+" 组 · 相同变化合并 "+coverage.duplicates+" 组 · 缺少读数 "+coverage.missing+
          " 组 · 输入有歧义 "+coverage.ambiguous+" 组 · "+
          ({unrecorded:"更早的连续记录不可用",opening:"已到开局",limit:"已取最近 32 组"}[coverage.boundary]);
        if (!rows.length) return;
        const choices=[];
        for (const [i,origin] of origins.entries()) {
          const choice=item("input");
          choice.type="checkbox";choice.checked=true;
          choices.push(choice);
          selection.append(label("r"+origin.revision+" · "+origin.title+" · t "+origin.world_time+
            (origin.ambiguous?" · 同一输入另有结果":""),choice),detail("状态变化",rows[i]));
        }
        selection.append(button("将所选行加入表格",()=>{
          try {
            if (JSON.stringify(columns.map(c=>c.key))!==JSON.stringify(this.selected().map(c=>c.key)))
              throw Error("属性选择已改变，请重新读取。");
            const current=this.rows.filter(record=>record.size);
            const entries=[];
            for (const [i,row] of rows.entries()) if (choices[i].checked) {
              const record=new Map();
              for (const {side,key,field} of columns) {
                const value=row[side][field.name];
                if (value==null || Number.isInteger(value) && !Number.isSafeInteger(value))
                  throw Error("世界和作品中的属性定义不一致，或读数超出了可精确编辑的整数范围。");
                record.set(key,String(value));
              }
              record.origin=origins[i];
              entries.push(record);
            }
            if (!entries.length || entries.length+current.length>32) throw Error("加入后总数应为 1 至 32 行。");
            this.rows=[...current,...entries];
            this.changed();area.open=false;
            this.matrix.scrollIntoView({block:"nearest"});
          } catch(error) {status.textContent=error.message;}
        }));
      } catch(error) {if (!signal?.aborted) status.textContent=error.message;}
      finally {load.disabled=false;}
    };
    return area;
  }
  problem(text) {
    this.issue.textContent=text;
    this.issue.className="gp-issue";
  }
  selected() {
    return ["before","after"].flatMap(side=>this.columns.filter(c=>c[side==="before"?"from":"to"].checked)
      .map(c=>({...c,side,key:side+"."+c.field.name})));
  }
  draw() {
    const columns=this.selected();
    const table=item("table"),head=item("tr");
    head.append(item("th","行"));
    for (const {name,side} of columns) {
      const cell=item("th",(side==="before"?"前 · ":"后 · ")+name);
      cell.dataset.side=side;
      head.append(cell);
    }
    head.append(item("th","操作"));
    table.append(head);
    const inputs=columns.filter(c=>c.side==="before").length;
    this.issue.className="wl-hint";
    this.issue.textContent=inputs+" 个可用属性 · "+(columns.length-inputs)+" 个结果 · "+this.rows.length+" 行";
    for (const [n,record] of this.rows.entries()) {
      const tr=item("tr");
      const heading=item("th",String(n+1));
      if (record.origin) {
        heading.append(item("small"," · r"+record.origin.revision));
        heading.title=record.origin.title+" · t "+record.origin.world_time;
      }
      tr.append(heading);
      for (const {side,key,name,field} of columns) {
        const td=item("td");
        const raw=record.get(key)??"";
        const value=field.kind==="bool"?select([["","请选择"],["true","是"],["false","否"]],raw):input("",raw);
        td.dataset.side=side;
        value.setAttribute("aria-label","第 "+(n+1)+" 行 · "+(side==="before"?"变化前":"变化后")+name);
        if (!field.kind || field.kind==="int" || field.kind==="real") value.inputMode="decimal";
        value.oninput=()=>{
          record.set(key,value.value);
          if (record.origin) {delete record.origin;heading.textContent=String(n+1);heading.removeAttribute("title");}
        };
        td.append(value);tr.append(td);
      }
      const ops=item("td");
      ops.append(button("复制",()=>{
        if (this.rows.length>=32) return this.problem("每组最多可填写 32 行。");
        this.rows.splice(n+1,0,new Map(record));this.changed();
      },"wl-text-btn"),button("删除",()=>{
        this.rows.splice(n,1);this.changed();
      },"wl-text-btn"));
      tr.append(ops);table.append(tr);
    }
    this.matrix.replaceChildren(table);
  }
  changed() {
    this.dirty=true;
    this.planner.clearPlan();
    this.draw();
  }
  read() {
    const id=this.id.value.trim(),tag=this.version.value.trim();
    if (!id || !tag || !this.owner.value) throw Error("请填写模型组、版本和作用范围。");
    if (this.rows.length<2) throw Error("请至少保留两组变化。");
    const columns=this.selected(),from=columns.filter(c=>c.side==="before").length;
    const to=columns.length-from;
    if (!from || !to || from>16 || to>16) throw Error("请选择 1 至 16 个输入和 1 至 16 个结果。");
    const rows=this.rows.map((record,i)=>{
      const result={before:Object.create(null),after:Object.create(null)};
      for (const {name,field,key,side} of columns) {
        const raw=record.get(key)??"";
        const value=field.kind==="text"?raw:field.kind==="bool"?raw==="true":Number(raw);
        if (field.kind!=="text" && (!raw.trim() || field.kind!=="bool" &&
            (!Number.isFinite(value) || field.kind!=="real" && !Number.isSafeInteger(value))))
          throw Error("第 "+(i+1)+" 行「"+name+"」需要"+(field.kind==="bool"?"选择是或否":field.kind==="real"?"数值":"整数")+"。");
        result[side][field.name]=value;
      }
      return result;
    });
    const spec={id,version:/^[1-9]\d*$/.test(tag)?Number(tag):tag,rows,discover:this.discover.checked,
      required:this.columns.filter(c=>c.required.checked).map(c=>c.field.name)};
    const owner=this.owner.value;
    if (owner.startsWith("category:")) spec.population={category:owner.slice(9)};
    else if (owner.startsWith("slot:")) spec.population=Number(owner.slice(5));
    else if (owner==="actor" || owner==="target") spec.role=owner;
    else spec.entity=Number(owner);
    if (this.action.value) spec.action=this.action.value;
    if (this.operations.value.trim()) spec.operations=this.operations.value.trim().split(/\s+/);
    spec.constants=parse(this.constants.value||"[]");
    if (!Array.isArray(spec.constants)) throw Error("可用常量需要 JSON 数组。");
    spec.replace=object(this.replace.value||"{}");
    return spec;
  }
  submit(enqueue) {
    try {
      const spec=this.read();
      if (!enqueue) return this.planner.plan({transitions:[spec]});
      const control=$("agent-task"),task=control.value.trim()?object(control.value):{};
      (task.transitions??=[]).push(spec);
      control.value=JSON.stringify(task,null,2);
      control.dispatchEvent(new Event("input",{bubbles:true}));
      this.planner.notice("状态表已加入任务。");
      this.dirty=false;
    } catch(error) {this.problem(error.message);}
  }
}

function transitionResult(planner,row,info,request,offer) {
  const {table,columns,alternatives,selected,output}=info;
  const picked=alternatives.find(a=>a.position===selected);
  const used=columns.filter(c=>picked?.inputs.includes(c.port));
  const names=used.map(c=>c.port+" = "+c.column);
  row.append(item("small",info.observations+" 组观测 · "+names.join(" · ")));
  if (used.length<columns.length)
    row.append(item("small","此候选未使用 "+columns.filter(c=>!used.includes(c)).map(c=>c.column).join("、")));
  if (picked?.dependencies?.length) row.append(detail("选中的能力与连线",picked.dependencies));
  if (alternatives.length>1) {
    const selectResult=item("details");
    selectResult.append(item("summary","其他匹配结果 · "+(alternatives.length-1)));
    const task=request.transitions?.find(spec=>spec.id===table);
    for (const choice of alternatives) {
      if (choice.position===selected) continue;
      const record=item("div",null,"agent-item");
      record.append(item("code",choice.formula),
        item("small",columns.filter(c=>choice.inputs.includes(c.port)).map(c=>c.port+" = "+c.column).join(" · ")));
      if (choice.dependencies.length) record.append(detail("使用的模型",choice.dependencies));
      if (task && !offer) record.append(button("使用此结果重新规划",()=>{
        const next=structuredClone(request);
        const update=next.transitions.find(spec=>spec.id===table);
        update.select_match={...update.select_match,[output]:choice.position};
        return planner.plan(next,null,planner.result.result.plan_id);
      }));
      selectResult.append(record);
    }
    row.append(selectResult);
  }
  row.append(detail("输入来源与输出位置",info.target));
}

class GoalForm {
  constructor(proposal,selection,library,planner) {
    this.proposal=proposal;
    this.planner=planner;
    const {entities,fields}=proposal;
    this.fields=fields.map((f,i)=>[i+1,(f.label||f.name)+(f.unit?" · "+f.unit:"")]);
    this.entities=namedActors(proposal);
    const births=[proposal,...proposal.actions||[]].flatMap(a=>(a.population||[]).map(r=>r.kind).filter(Boolean));
    const categories=Array.from(new Set(entities.map(e=>e.category).filter(Boolean)));
    this.targets=()=>{
      const section=this.trigger.value ? proposal.actions?.find(a=>a.name===this.action()) : proposal;
      return [...(this.trigger.value?[["actor","行动者"],["target","行动目标"]]:[]),...this.entities,
        ...categories.map(c=>["category:"+c,"初始对象 · "+c]),
        ...[...new Set([...categories,...births])].flatMap(c=>[["evolve:"+c,"持续演化 · "+c],["birth:"+c,"仅新生 · "+c]]),
        ...(section?.population||[]).flatMap((r,i)=>["evolve","spawn","materialize"].includes(r.op)?
           [["slot:"+i,(r.opening?"开局 · "+r.opening:r.op==="evolve"?"已有演化":"新对象初值")+" #"+(i+1)+" · "+
             (r.kind||r.category||r.role||entities[r.entity-1]?.name)]]:[])];
    };
    this.field=select(this.fields);
    this.triggers=actionNames(proposal);
    this.trigger=select([["","每步自动推进"],...this.triggers.map((a,i)=>[String(i),a]),["new","新行动"]]);
    this.actionTitle=input("行动名称");
    this.actionTitle.maxLength=48;
    this.actionTitle.hidden=true;
    this.target=select(this.targets(),selection);
    this.readMode=select([["initial","读取起始状态"],["current","连接本次上游结果"]]);
    this.resolve=select([["dependencies","推导上游模型与单位换算"],["properties","只按现有属性连接"]]);
    this.resolve.onchange=()=>this.connect();
    this.every=input("每隔几步",1);
    this.offset=input("首次偏移",0);
    this.every.type=this.offset.type="number";
    this.every.min=1;
    this.offset.min=0;
    this.guard=select([]);
    this.advanced=item("details");
    this.advanced.append(item("summary","执行条件与周期"),label("仅当条件成立",this.guard),
      group(label("周期",this.every),label("偏移",this.offset)));
    this.calendar=timeWindow(this.advanced,proposal.clock?.domains);
    this.learning=new AdaptationEditor(this.fields,n=>proposal.fields[n-1]?.kind||"int");
    this.parameterLabel=input("参数名称");
    this.minimum=input("最小整数");
    this.maximum=input("最大整数");
    this.range=item("div",null,"agent-item");
    this.range.append(label("行动参数",this.parameterLabel),group(this.minimum,this.maximum));
    this.range.hidden=true;
    this.trigger.onchange=()=>{
      const action=!!this.trigger.value;
      this.actionTitle.hidden=this.trigger.value!=="new";
      const choices=this.targets();
      const old=this.target.value;
      this.target.replaceChildren(...choices.map(([key,name])=>new Option(name,String(key))));
      if (choices.some(([key])=>String(key)===old)) this.target.value=old;
      const prior=actionFor(this.proposal,this.action())?.parameter;
      this.parameterLabel.value=prior?.label||"";
      this.minimum.value=prior?.min??"";
      this.maximum.value=prior?.max??"";
      this.connect();
    };
    this.actionTitle.onchange=()=>this.connect();
    this.list=this.candidates(library);
    this.filter=input("标识、说明或作品名称");
    this.provider=item("select");
    this.modelInfo=item("small");
    this.custom=item("div",null,"agent-item");
    this.ports=item("div",null,"agent-item");
    this.auto=item("small");
    this.developer=new Development(planner,"",()=>this.connect());
    this.custom.append(this.developer.box);
    this.filter.oninput=()=>this.options();
    this.provider.onchange=()=>this.connect();
    this.field.onchange=()=>this.options(true);
    this.target.onchange=()=>this.connect();
    this.replace=item("div");
    this.run=button("规划并试运行",()=>this.build(false),"btn btn-primary");
    this.add=button("加入任务",()=>this.build(true),"wl-text-btn");
    const commands=item("div",null,"compose-line");
    this.parallel=new SharedOutputs(this);
    this.peers=new ModelParticipants();
    this.search=new DesignPanel(this);
    commands.append(this.add,this.run);
    $("agent-builder").replaceChildren(group(label("触发",this.trigger),label("依赖",this.readMode)),this.actionTitle,
      group(label("对象",this.target),label("计算目标",this.field)),
      label("查找模型",this.filter),this.provider,this.modelInfo,this.custom,this.resolve,this.ports,this.range,this.advanced,this.learning.box,this.peers.box,this.auto,this.replace,this.parallel.panel,commands,this.search.box);
    this.options(true);
  }

  action() {
    return this.trigger.value==="new" ? this.actionTitle.value.trim() : this.trigger.value ? this.triggers[Number(this.trigger.value)] : "";
  }

  populationMode() {
    return ["slot:","evolve:","birth:"].some(key=>this.target.value.startsWith(key));
  }

  selector() {
    const value=this.target.value;
    if (value.startsWith("slot:")) return Number(value.slice(5))+1;
    if (value.startsWith("birth:")) return {category:value.slice(6),generated_only:true};
    if (value.startsWith("evolve:")) return {category:value.slice(7)};
    return undefined;
  }

  candidates(library) {
    const sources=[this.proposal,...this.proposal.actions||[]].flatMap(a=>[a.computation,
      ...(a.population||[]).map(c=>c.computation)]).filter(Boolean);
    const entries=[];
    for (const g of sources) for (const model of g.models) {
      if (model.id && !entries.some(e=>JSON.stringify(e.model)===JSON.stringify(model)))
        entries.push({model,project:"本作品"});
    }
    for (const choice of library||[]) {
      if (choice.level==="L4_CORE_SEMANTICS") continue;
      const same=entries.findIndex(e=>e.content_id && choice.content_id?e.content_id===choice.content_id:
        JSON.stringify(e.model)===JSON.stringify(choice.model));
      if (same<0) entries.push(choice);
      else if (!entries[same].content_id && choice.content_id) entries[same]=choice;
    }
    return entries;
  }

  refreshLibrary(library) {
    const previous=this.list[Number(this.provider.value)];
    this.list=this.candidates(library);
    if (previous) {
      let index=this.list.findIndex(c=>JSON.stringify(c.model)===JSON.stringify(previous.model));
      if (index<0) index=this.list.push(previous)-1;
      this.options(false,String(index));
    } else this.options();
  }

  options(preferMatch=false,old=this.provider.value) {
    const field=this.proposal.fields[this.field.value-1];
    const query=this.filter.value.trim().toLowerCase();
    const choices=this.list.map(({model,project,content_id},i)=>({
      i,model,project,content_id,matched:fitsOutput(model,field),
      viable:model.inputs.every(name=>inputFields(this.proposal,name,model.contract?.inputs?.[name]).length===1)
    })).filter(({model,project})=>[model.id,model.description,project].join(" ").toLowerCase().includes(query));
    choices.sort((a,b)=>Number(!!b.matched)-Number(!!a.matched) || Number(b.viable)-Number(a.viable) ||
      a.model.id.localeCompare(b.model.id) || String(b.model.version).localeCompare(String(a.model.version),"en",{numeric:true}));
    this.provider.replaceChildren(new Option("按属性语义自动选择","auto"),
      ...choices.map(({i,model,project,content_id,matched})=>new Option((matched?"匹配 · ":"")+
        model.id+" @"+model.version+" · "+project+(content_id?" · "+content_id.slice(-7):""),i)),
      new Option("先复用指定版本，缺少时开发","develop"),new Option("直接提供新模型","new"));
    if (!preferMatch && old && [...this.provider.options].some(o=>o.value===old)) this.provider.value=old;
    else if (choices.length && !choices[0].matched && choices.length===1 && query) this.provider.value=String(choices[0].i);
    else if (!choices.length || (!choices[0].matched && !query)) this.provider.value=field.semantic?"develop":"new";
    this.connect();
  }


  connect() {
    const key=this.provider.value;
    const field=this.proposal.fields[this.field.value-1];
    const custom=key==="new" || key==="develop";
    this.custom.hidden=!custom;
    if (custom && (!this.developer.name.value || this.developer.name.value===this.suggested)) {
      this.suggested=field.semantic||"";
      this.developer.name.value=this.suggested;
    }
    const choice=this.list[Number(key)];
    const matching=key==="auto" && field.semantic ? this.list.filter(c=>fitsOutput(c.model,field)) : [];
    const model=choice?.model || (matching.length===1 ? matching[0].model : null);
    this.modelInfo.textContent=key==="develop"?"目录和作品中存在同版模型时按输入端口复用。否则按下面的定义开发。":
      key==="new" ? "支持整数、小数、开关、文字和条件表达式。" :
      model?.description || (field.semantic ? "按 "+field.semantic+" 精确选择。存在多个版本时请指定模型。" : "需要为目标属性设置语义标识。");
    const names=custom ? this.developer.names() : model?.inputs || [];
    const values=new Map((this.sources||[]).map(source=>[source.name,source]));
    this.developer.ports();
    const trigger=this.action();
    const section=this.trigger.value ? this.proposal.actions?.find(a=>a.name===trigger) : this.proposal;
    const range=this.selector();
    const owner=typeof range==="number" ? section?.population?.[range-1] :
      range ? section?.population?.find(r=>r.op==="evolve" && !r.opening && r.category===range.category &&
          !!r.generated_only===!!range.generated_only && !r.when && (r.every??1)===1 && !r.offset) : section;
    const bindings=owner?.computation?.bindings||[];
    const isGroup=this.target.value.startsWith("category:");
    const category=this.target.value.slice(9);
    const writers=bindings.filter(row=>!row.candidate && Number(row.field)===Number(this.field.value) &&
      (range ? row.entity==="actor" : isGroup ? this.proposal.entities[row.entity-1]?.category===category : String(row.entity)===this.target.value));
    this.replace.replaceChildren();
    this.writer=writers.length===1 && !isGroup ? writers[0].id : null;
    if (this.writer) {
      if (this.combination?.writer!==writers[0]) {
        this.combination=new Combination(this,writers[0]);
        this.combination.writer=writers[0];
      }
      this.replace.append(this.combination.root);
    } else {
      this.combination=null;
      if (writers.length) this.replace.append(item("small","类别中已有计算绑定。请选择单个对象，或在任务中按标识指定合成或替换。"));
    }
    this.parallel?.refresh(custom?null:model,bindings);
    this.peers.refresh(this.list,names);
    this.learning.features(names);
    this.sources=names.map(name=>new PortSource(this,name,bindings,values.get(name),0,model?.contract?.inputs?.[name]));
    this.outputPath=new UnitPath(this,"指定输出换算路径",this.outputPath);
    this.ports.replaceChildren(...this.sources.map(source=>source.box),this.outputPath.box);
    this.ports.hidden=!names.length && this.outputPath.box.hidden;
    this.syncParameter();
    const previousGuard=this.guard.value;
    const guards=[["","无条件"],...clockPorts(this.proposal.clock?.domains,true,true),...this.fields.filter(([id])=>this.proposal.fields[id-1].kind==="bool")
      .map(([id,name])=>["self:"+id,name]),...bindings.filter(b=>this.proposal.fields[b.field-1]?.kind==="bool")
      .map(b=>["result:"+b.id,"同一步 · "+b.id])];
    this.guard.replaceChildren(...guards.map(([key,title])=>new Option(title,key)));
    if (guards.some(([key])=>key===previousGuard)) this.guard.value=previousGuard;
    const count=this.sources.filter(source=>source.exact).length;
    this.auto.textContent=names.length ? "按名称精确匹配 "+count+" / "+names.length+" 个输入。" : "";
  }

  syncParameter() {
    this.range.hidden=!this.trigger.value || !this.sources.some(source=>source.usesParameter());
  }

  build(enqueue) {
    try {
      const key=this.provider.value;
      const target=this.target.value;
      const goal={field:Number(this.field.value),inputs:Object.create(null),read_mode:this.readMode.value};
      goal.resolve=this.resolve.value;
      const spec=this.learning.read(goal.field,this.sources.map(s=>s.name));
      if (spec) {
        if (this.proposal.fields[goal.field-1]?.kind!=="real") throw Error("请选择小数属性作为校准输出。");
        goal.adaptation=spec;
      }
      if (this.guard.value) goal.guard=this.guard.value;
      const every=this.every.valueAsNumber,offset=this.offset.valueAsNumber;
      if (!Number.isInteger(every) || !Number.isInteger(offset) || every<1 || offset<0 || offset>=every)
        throw Error("周期应为正整数，偏移从零开始且要小于周期。");
      const clock=this.calendar.read();
      if (every!==1 || offset!==0 || clock.domain) goal.schedule={every,offset,...clock};
      if (this.trigger.value) {
        goal.action=this.action();
        if (!goal.action) throw Error("请填写行动名称。");
        if (!this.range.hidden) {
          const label=this.parameterLabel.value.trim(),min=Number(this.minimum.value),max=Number(this.maximum.value);
          if (!label || !this.minimum.value.trim() || !this.maximum.value.trim() || !Number.isSafeInteger(min) ||
              !Number.isSafeInteger(max) || min>max) throw Error("请填写参数名称和整数范围。");
          goal.parameter={label,min,max};
        }
      }
      if (this.populationMode()) goal.population=this.selector();
      else if (target.startsWith("category:")) goal.category=target.slice(9);
      else if (["actor","target"].includes(target)) goal.role=target;
      else goal.entity=Number(target);
      if (this.writer) this.combination.apply(goal);
      let specification=null;
      if (key==="new" || key==="develop") {
        if (this.developer.names().join()!==this.sources.map(i=>i.name).join()) this.connect();
        const {model,version,develop,commission}=this.developer.read();
        goal.model=model;
        goal.version=version;
        if (commission) goal.commission=commission;
        else if (key==="develop") goal.develop=develop;
        else specification={id:model,version,...develop};
      } else if (key!=="auto") {
        const {model,content_id}=this.list[Number(key)];
        goal.model=model.id;
        goal.version=model.version;
        if (content_id) goal.content_id=content_id;
      }
      for (const source of this.sources) {
        const value=source.read();
        if (value!==undefined) goal.inputs[source.name]=value;
      }
      const text=$("agent-task");
      const task=text.value.trim()?object(text.value):{};
      this.peers.apply(goal,true);
      this.outputPath?.apply(goal);
      this.parallel.apply(goal);
      (task.goals??=[]).push(goal);
      if (specification) (task.model_specs??=[]).push(specification);
      if (!enqueue) return this.planner.plan(task);
      text.value=JSON.stringify(task,null,2);
      text.closest("details").open=true;
      text.dispatchEvent(new Event("input",{bubbles:true}));
      this.planner.notice("目标已加入任务，可继续添加或编辑。");
    } catch (error) { this.planner.notice(error.message,true); }
  }
}

export class AuthoringPlanner {
  constructor(surface,catalog) {
    this.surface=surface;
    this.catalog=catalog;
    this.panel=$("creation-agent");
    this.dialogue=new BriefBoard(this,$("agent-conversations"));
    this.panel.ontoggle=()=>{
      if (this.panel.open) {
        this.refresh();
        this.sync();
      }
    };
    $("agent-refresh").onclick=()=>this.refresh();
    $("offer-receipt-read").onclick=()=>this.readReceipt();
    $("agent-stop").onclick=()=>this.stop();
    $("agent-read").onclick=()=>{
      try { this.plan(object($("agent-task").value)); }
      catch (error) { this.notice(error.message,true); }
    };
    $("agent-contract").onclick=async()=>{
      try {
        const value={tool:"worldloom_authoring_agent",op:"plan",contract:this.catalog.planning,
          schema:this.catalog.blueprintSchema};
        await navigator.clipboard.writeText(JSON.stringify(value,null,2));
        this.notice("已复制任务格式和世界定义。");
      } catch (error) { this.notice(error.message,true); }
    };
    this.panel.addEventListener("input",event=>{
      if (event.target.closest("#agent-builder,#agent-task")) this.clearPlan();
    });
  }

  get sourceSignal() {return this.sourceLife?.signal;}

  reset() {
    this.sourceLife?.abort();
    this.dialogue.reset();
    this.lookup=null;
    $("offer-receipt-value").value="";
    $("offer-receipt-result").replaceChildren();
    $("offer-receipt").open=false;
    this.stop();
    this.table?.close();
    this.table=null;
    this.transitions=null;
    this.doc=this.key=this.loaded=this.form=this.offersJob=this.loading=null;
    this.selection=null;
    this.clearPlan();
    $("agent-task").value="";
    for (const name of ["agent-target","agent-builder","agent-inbox","proposal-count","agent-message"])
      $(name).replaceChildren();
  }

  clearPlan() {
    this.result=null;
    $("agent-plan").replaceChildren();
  }

  notice(text,failed=false) {
    $("agent-message").textContent=text;
    $("agent-message").dataset.failed=String(failed);
  }

  stop() {
    const job=this.job;
    if (!job) return;
    this.job=null;
    job.controller.abort();
    if (job.id) run({op:"cancel",request_id:job.id}).catch(()=>{});
    this.notice("已停止规划。");
    this.busy(false);
  }

  busy(value) {
    $("agent-stop").hidden=!value;
    for (const id of ["agent-read","agent-refresh","agent-task"]) $(id).disabled=value;
    $("agent-builder").inert=value;
    $("agent-inbox").inert=value;
    $("agent-plan").inert=value;
  }

  select(item) {
    this.selection=item?.id;
    this.dialogue.selection();
    if (this.form && this.selection && this.panel.open && !this.job && document.activeElement?.closest("#agent-builder")==null) {
      const control=this.form.target;
      if ([...control.options].some(o=>o.value===String(this.selection)) && control.value!==String(this.selection)) {
        control.value=String(this.selection);
        this.form.connect();
      }
    }
  }

  sync() {
    const doc=this.surface.document;
    if (!doc || !this.panel.open) return;
    const key=sourceKey(doc);
    const instance=doc.sourceKind==="instance";
    if (this.doc!==doc || this.key!==key) {
      this.sourceLife?.abort();
      this.sourceLife=new AbortController();
      this.stop();
      this.doc=doc;
      this.key=key;
      this.dialogue.selection();
      this.table?.close();
      this.table=null;
      this.loaded=this.form=this.loading=this.transitions=null;
      this.clearPlan();
      $("agent-builder").replaceChildren();
      this.notice("");
    }
    const ready=!doc.busy && !doc.stale && !this.surface.computation.dirty && !doc.clockDirty && !doc.doc?.conflict;
    this.blocked=!ready;
    this.busy(Boolean(this.job));
    if (this.job) return;
    if (this.blocked) {
      $("agent-builder").inert=$("agent-plan").inert=$("agent-read").disabled=true;
      $("agent-target").textContent="先完成当前编辑，规划将使用更新后的设定。";
      return;
    }
    const label=instance ? doc.key : doc.result?.proposal.title;
    $("agent-target").textContent=label ? "当前作品 · "+label : "填写对象表，接手外部提议，或直接编写结构化任务。";
    if (instance && !this.loaded && !this.loading && doc.doc) {
      const loading=this.loading={};
      creatorTool("compose",{op:"resume",world_key:doc.key,steps:1}).then(value=>{
        if (this.loading!==loading) return;
        this.loaded=value;
        this.dialogue.selection();
        this.sync();
      }).catch(error=>{ if (this.loading===loading) this.notice(error.message,true); });
    }
    const proposal=instance ? this.loaded?.proposal : doc.result?.proposal;
    if (proposal?.kind==="blueprint" && proposal.fields?.length && !this.transitions) {
      this.transitions=new TransitionEditor(this,proposal);
    }
    if (proposal?.kind==="blueprint" && proposal.fields?.length && !this.form &&
        (proposal.entities?.length || proposal.population?.some(entry=>entry.kind)))
      this.form=new GoalForm(proposal,this.selection,this.catalog.behaviors,this);
    if (this.transitions && !this.transitions.root.isConnected)
      $("agent-builder").prepend(this.transitions.root);
    if (proposal?.kind==="blueprint" && !$("agent-builder").querySelector(".class-binding-task")) {
      classBindingTask($("agent-builder"),proposal,()=>this.catalog.classes||[],this,(spec,enqueue)=>{
        const control=$("agent-task"),task=control.value.trim()?object(control.value):{};
        (task.type_bindings??=[]).push(spec);
        if (!enqueue) return this.plan(task);
        control.value=JSON.stringify(task,null,2);
        control.closest("details").open=true;
        this.clearPlan();
        this.notice("已添加类型映射，可与其他对象或计算一起规划。");
      });
    }
    if (proposal?.kind==="blueprint" && !$("agent-builder").querySelector(".graph-transfer"))
      $("agent-builder").append(graphTransfer(this,proposal));
    if (proposal?.kind==="blueprint" && !$("agent-builder").querySelector(".pairing-options")) {
      const panel=item("details",null,"agent-item pairing-options");
      panel.append(item("summary","规划关系分配"));
      const trigger=select([["","自动推进"],["#opening","开局执行一次"],...actionNames(proposal).map(a=>[a,"行动 · "+a])]);
      const opening=input("批次名称");
      const launch=label("开局批次",opening);
      launch.hidden=true;
      const every=input("刻度间隔","1"),offset=input("执行偏移","0");
      every.type=offset.type="number";every.min=1;offset.min=0;
      every.step=offset.step=1;
      const period=group(label("刻度间隔",every),label("执行偏移",offset));
      trigger.onchange=()=>{period.hidden=trigger.value==="#opening";launch.hidden=!period.hidden;};
      panel.append(label("触发方式",trigger),period,launch);
      const read=pairingEditor(panel,proposal,this.catalog.behaviors||[]);
      const make=enqueue=>{
        try {
          const spec=read();
          if (trigger.value==="#opening") {
            spec.opening=opening.value.trim();
            if (!spec.opening) throw Error("请填写开局批次名称。");
          } else if (trigger.value) spec.action=trigger.value;
          if (!Number.isSafeInteger(every.valueAsNumber) || every.valueAsNumber<1 ||
              !Number.isSafeInteger(offset.valueAsNumber) || offset.valueAsNumber<0 || offset.valueAsNumber>=every.valueAsNumber)
            throw Error("请设置有效的刻度间隔和偏移。");
          if (!spec.opening && every.valueAsNumber!==1) spec.schedule={every:every.valueAsNumber,offset:offset.valueAsNumber};
          if (!enqueue) return this.plan({pairings:[spec]});
          const control=$("agent-task"),task=control.value.trim()?object(control.value):{};
          (task.pairings??=[]).push(spec);
          control.value=JSON.stringify(task,null,2);
          control.dispatchEvent(new Event("input",{bubbles:true}));
          this.notice("已加入关系分配，可继续设置同一任务的计算目标。");
        } catch (e) {this.notice(e.message,true);}
      };
      panel.append(group(button("规划分配",()=>make(false),"btn btn-primary"),button("加入任务",()=>make(true))));
      $("agent-builder").append(panel);
    }
    if (proposal?.kind==="package") {
      const current=instance?doc.doc:doc.result?.initial;
      const authoring=current?.spatial?.authoring || doc.profile?.authoring || this.loaded?.initial?.spatial?.authoring;
      packageEditor(authoring)?.plan?.($("agent-builder"),authoring,current,proposal,async edits=>{
        await this.plan({edits});
        return !!this.result;
      });
    }
    if (!instance && !doc.result && !this.table) this.table=new ObjectTable($("agent-builder"),this);
  }

  get unfinished() {
    return !!(this.result?.edited || this.dialogue?.dirty || this.transitions?.dirty || this.table?.dirty || $("agent-task").value.trim() || this.job);
  }

  composeSeed(seed,edit) {
    const control=$("agent-task");
    const task=control.value.trim()?object(control.value):{};
    if ((task.proposal || task.world_key || task.draft_id || task.seed) &&
        !window.confirm("将当前任务的世界来源改为表格中的对象？")) return;
    for (const key of ["proposal","world_key","draft_id","expected_revision","base_id","plan_id"]) delete task[key];
    task.seed=seed;
    if (!edit) return this.plan(task);
    control.value=JSON.stringify(task,null,2);
    control.closest("details").open=true;
    control.focus();
    this.clearPlan();
    this.notice("已加入对象表，可继续填写法则、参与方式或模型目标。");
  }

  async refresh() {
    const job=this.offersJob={};
    const notes=this.dialogue.load();
    try {
      const {offers}=await run({op:"list"});
      await notes;
      if (job!==this.offersJob) return;
      this.offers=offers;
      const count=offers.length+this.dialogue.records.filter(row=>row.owned?row.status==="awaiting_author":
        ["assigned","returned","withdrawn"].includes(row.status)).length;
      $("proposal-count").textContent=count?"待处理 "+count:"";
      $("agent-inbox").replaceChildren(...offers.map(offer=>{
        const row=item("div",null,"agent-item");
        row.append(item("strong",offer.title));
        if (offer.intent) row.append(item("p",offer.intent));
        if (offer.monitor) row.append(item("small",offer.monitor.title+(offer.monitor.revision?" · 提交时 r"+offer.monitor.revision:"")));
        if (offer.candidate_id) row.append(item("small","审核候选 · "+offer.candidate_id));
        if (offer.delivery) row.append(item("small",deliveryText(offer.delivery)));
        if (offer.source.world_key) row.append(item("small","原世界 · "+offer.source.world_key));
        else if (offer.source.draft_id) row.append(item("small","作品修订 · "+offer.source.expected_revision));
        const feedback=item("textarea");
        feedback.rows=2;
        feedback.placeholder="退回时给出修改意见";
        if (offer.brief_id) row.append(feedback);
        row.append(button("查询回执",()=>this.readReceipt("offer_id",offer.offer_id),"wl-text-btn"));
        row.append(group(button("查看提议",()=>this.inspect(offer)),
          button("退回",()=>this.handleOffer(offer,"declined",feedback.value.trim()),"wl-text-btn")));
        return row;
      }));
    } catch (error) { if (job===this.offersJob) this.notice(error.message,true); }
  }

  showReceipt(result) {
    const {receipt}=result;
    if (!receipt) return;
    const value=$("offer-receipt-value");
    value.value=receipt.offer_id;
    $("offer-receipt-key").value="offer_id";
    const body=$("offer-receipt-result");
    body.replaceChildren(item("strong",({pending:"待处理",accepted:"已接手",declined:"已退回",withdrawn:"已撤回"})[receipt.decision]));
    if (receipt.submitted_at) body.append(item("small","提交于 "+receipt.submitted_at));
    if (receipt.decided_by) body.append(item("small",receipt.decided_by.subject+" · "+receipt.decided_at));
    if (receipt.note) body.append(item("p",receipt.note));
    const world=receipt.source?.world_key;
    if (world) body.append(item("small",world+" · 试运行 r"+receipt.source.trial_revision));
    if (receipt.delivery) body.append(item("strong",deliveryText(receipt.delivery)));
    if (receipt.decision==="pending") {
      if (["staged","applied"].includes(receipt.delivery?.state))
        body.append(button("确认已接手",()=>this.handleOffer(receipt,"accepted")));
      body.append(button("打开提议",()=>this.inspect(receipt)));
    }
    body.append(detail("提议标识和作品来源",receipt));
    $("offer-receipt").open=true;
  }

  async readReceipt(key=$("offer-receipt-key").value,value=$("offer-receipt-value").value.trim()) {
    const token=this.lookup={};
    $("offer-receipt").open=true;
    const body=$("offer-receipt-result");
    if (!value) return body.replaceChildren(item("p","请输入编号。"));
    body.replaceChildren(item("small","正在读取处理结果…"));
    try {
      const response=await run({op:"offer_receipt",[key]:value});
      if (this.lookup===token) this.showReceipt(response);
    } catch(error) {
      if (this.lookup===token) body.replaceChildren(item("p",error.message,"input-error"));
    }
  }

  async inspect(offer) {
    const doc=this.doc;
    try {
      const {proposal,offer:stored,task,rehearsals,delivery}=await run({op:"inspect",offer_id:offer.offer_id});
      if (doc===this.doc && ["staged","applied","undone"].includes(delivery?.state)) {
        await this.readReceipt("offer_id",offer.offer_id);
        return;
      }
      if (stored.plan_id!==offer.plan_id) throw Error("提议已更新，请重新读取。");
      if (doc!==this.doc) return;
      const pending={...stored,task,definition:proposal};
      const request={steps:Number(stored.steps),...(rehearsals?.length?{rehearsals}:{})};
      if (stored.source?.world_key) {
        if (doc?.sourceKind!=="instance" || doc.key!==stored.source.world_key)
          throw Error("请先打开提议所属的世界 "+stored.source.world_key+"。");
        Object.assign(request,{world_key:doc.key,reconcile:true});
      } else if (stored.source?.draft_id) {
        if (doc.sourceKind==="instance" || doc.draft?.resource?.id!==stored.source.draft_id)
          throw Error("请先打开提议所属的作品 "+stored.source.draft_id+"。");
        if (doc.conflict || doc.pending || doc.stale) throw Error("请先处理当前作品的编辑。");
        Object.assign(request,doc.reference(),{reconcile:true});
        if (!doc.clean) request.proposal=doc.form.read();
      } else {
        if (doc.sourceKind==="instance") throw Error("请在作品画布接手这份独立提议。");
        request.proposal=proposal;
      }
      await this.plan(request,pending);
    } catch (error) { this.notice(error.message,true); }
  }

  async handleOffer(offer,decision,note="") {
    try {
      const reply=await run({op:"resolve",offer_id:offer.offer_id,plan_id:offer.plan_id,decision,...(note?{note}:{})});
      this.showReceipt(reply);
      this.clearPlan();
      this.notice(decision==="accepted"?"已接手提议。":"已退回提议。");
      await this.refresh();
    } catch (error) { this.notice(error.message,true); }
  }

  async plan(task,offer=null,previous="",waiting=false) {
    if (this.job || this.blocked || !this.doc) return;
    const doc=this.doc;
    const instance=doc.sourceKind==="instance";
    const request={...task};
    if (!offer) {
      try {this.dialogue.attach(request);}
      catch (error) {return this.notice(error.message,true);}
    }
    const delegated=commissioned(task);
    if (delegated && request.monitor) return this.notice("请先完成模型委托，然后为可用的模型设置世界目标。",true);
    if (waiting && (!instance || offer || !request.monitor)) return this.notice("请在原世界选择观察目标。",true);
    if (delegated && (request.proposal || request.seed)) return this.notice("开发委托需要已保存的作品或世界。",true);
    if (delegated && !instance && !request.draft_id && !request.world_key) {
      if (!doc.clean || doc.pending || doc.conflict) return this.notice("请先保存当前作品，委托将使用该修订。",true);
      request.draft_id=doc.draft.resource.id;
      request.expected_revision=String(doc.draft.revision);
    }
    if (delegated && (instance ? request.draft_id : request.world_key))
      return this.notice("请打开需要委托的作品或世界。",true);
    for (const label of ["op","request_id","plan_id","offer_id","decision"]) delete request[label];
    if (!request.seed && !request.proposal && !request.world_key && !request.draft_id) {
      if (instance) {
        request.world_key=doc.key;
        if (this.loaded?.definition_id) request.base_id=this.loaded.definition_id;
      } else if (doc.result) {
        try { request.proposal=doc.form.read(); }
        catch (error) { return this.notice(error.message,true); }
      }
      else if (this.table) {
        try {request.seed=this.table.read();} catch (error) {return this.notice(error.message,true);}
      } else return this.notice("请填写新作品的对象表或选择作品。",true);
    }
    if (instance && request.world_key && request.world_key!==doc.key)
      return this.notice("请打开任务指定的世界再规划。",true);
    request.steps??=Number($("world-step-count").value)||1;
    const job=this.job={id:requestID(),controller:new AbortController()};
    this.busy(true);
    if (!previous) this.clearPlan();
    this.notice(waiting?"正在建立观察任务…":delegated?"正在查找可复用的版本并编排委托…":"正在计算依赖并试运行…");
    try {
      const payload=offer
        ? {op:"preview_offer",offer_id:offer.offer_id,plan_id:offer.plan_id,request_id:job.id}
        : {...request,op:waiting?"watch":delegated?"commission":"plan",request_id:job.id};
      if (offer && request.reconcile) {
        for (const name of ["world_key","draft_id","expected_revision","proposal","reconcile","base_id","resolutions","budget_ref"])
          if (Object.hasOwn(request,name)) payload[name]=request[name];
      }
      const result=await run(payload,{
        signal:job.controller.signal,progress:p=>{if (this.job===job) this.notice(p.message);}
      });
      if (this.job!==job || doc!==this.surface.document) return;
      if (delegated || waiting) {
        this.notice((waiting?"观察任务 ":"协作任务 ")+result.task.task_ref.id+" 已创建。");
        return await showCommission(this,doc,result);
      }
      if (request.transitions && this.transitions) this.transitions.dirty=false;
      const personal=request.brief_id && this.dialogue.planning?.brief_id===request.brief_id && this.dialogue.planning.personal;
      this.result={result,request,offer,doc,key:sourceKey(doc),previous,personal};
      this.render();
    } catch (error) {
      if (this.job===job) {
        this.notice(error.message,true);
        if (error.code==="variants_unsatisfied" && error.details?.variants) {
          const view=$("agent-plan");
          view.hidden=false;
          view.replaceChildren(item("strong","方案比较"));
          showVariants(view,error.details,id=>{
            const next=structuredClone(request);
            next.variant=id;delete next.tune.selection;
            return this.plan(next);
          });
        }
        if (error.code==="search_unsatisfied" && error.details?.measurements) {
          const data=error.details;
          const result=$("agent-plan");
          result.hidden=false;
          result.replaceChildren(item("strong","未采用 · 必需条件未满足"));
          routeOutcomes(result,data);
          for (const row of data.measurements.filter(entry=>!entry.satisfied))
            result.append(item("p",routeLabel(row)+"目标 "+row.index+" · 实际 "+JSON.stringify(row.actual)+" · "+row.target.op+" "+JSON.stringify(row.target.value)));
          result.append(detail("参数与读数",data));
        }
      }
    } finally {
      if (this.job===job) {
        this.job=null;
        this.sync();
      }
    }
  }

  render() {
    const {result,offer,doc,request}=this.result;
    const view=$("agent-plan");
    if (offer && result.preview_ready===false) return mergeConflicts(this,this.result,view);
    const changes=item("ol");
    if (result.monitor || offer?.monitor) {
      const summary=item("li");
      presentMonitor(summary,result.monitor||offer.monitor);
      changes.append(summary);
    }
    if (offer?.comparison) {
      const summary=item("li",offer.comparison.summary);
      showVariants(summary,offer.comparison.details);
      changes.append(summary);
    }
    for (const entry of result.operations || []) {
      const row=item("li",entry.summary);
      if (entry.kind==="type") row.append(detail("类型版本与字段映射",entry.details));
      if (entry.kind==="transition") transitionResult(this,row,entry.details,request,offer);
      if (entry.kind==="convert") row.append(detail("换算链与版本",entry.details));
      if (entry.kind==="semantic_match") row.append(detail("选择依据与端口",entry.details));
      if (entry.kind==="graph") row.append(detail("来源、映射关系与计算版本",entry.details));
      if (entry.kind==="visual") row.append(detail("场景引用和属性映射",entry.details));
      if (entry.kind==="match") row.append(detail("分配条件与模型",entry.details));
      if (entry.kind==="variants") showVariants(row,entry.details,!offer && (request.variants||request.compare_models)?id=>{
        const next=structuredClone(request);
        next.variant=id;delete next.tune.selection;
        return this.plan(next,null,result.plan_id);
      }:null);
      if (entry.kind==="tune") {
        const d=entry.details;
        const panel=item("div",null,"agent-item");
        panel.append(item("small","候选 "+d.attempts+" · 未执行成功 "+d.rejected+
          " · 加权距离 "+d.weighted_distance+(d.exhaustive?" · 已遍历所有组合":"")));
        for (const variable of d.parameters)
          panel.append(item("div",variable.name+" · "+JSON.stringify(variable.before)+" → "+JSON.stringify(variable.value)));
        routeOutcomes(panel,d);
        for (const measured of d.measurements) {
          const target=measured.target;
          const subject=target.objective?target.title:target.probe?target.probe.layer+(target.probe.to?" · 空间距离":" · 场值"):
            target.query?({neighbors:"空间邻域",aggregate:"汇总",entities:"对象数",relations:"关系数"}[target.query.op]||"查询")+
              (target.query.label?" · "+target.query.label:target.metric?" · "+target.metric:""):
            (target.entity ?? target.category ?? "全部")+(target.field?" · 属性 "+target.field:" · 在场数量");
          panel.append(item("p",routeLabel(measured)+(measured.satisfied?"满足":"未满足")+" · "+(measured.at?"行动 "+measured.at+" 后":"开局")+" · "+subject+
            " · 实际 "+JSON.stringify(measured.actual)+" · "+target.op+" "+JSON.stringify(target.value)));
          if (measured.conditions) panel.append(detail("条件与实际读数",measured.conditions));
          if (measured.observed) panel.append(item("small","观测 "+measured.observed+" 次 · 未达到 "+measured.missed+" 次"+
            (measured.first_miss==null?"":" · 首次偏离在第 "+measured.first_miss+" 步")));
        }
        if (d.ineligible) panel.append(item("small","有 "+d.ineligible+" 组未达到必需条件。"));
        if (d.alternatives?.length) {
          const options=item("details",null,"tool-record");
          options.append(item("summary","其他可选方案 · "+d.alternatives.length),
            item("small","比较各目标偏差、未满足项数和修改数量。全过程目标按各次读数的平均偏差比较。"));
          for (const entry of d.alternatives) {
            const pane=item("details",null,"agent-item");
            pane.append(item("summary","改动 "+entry.changed+" 项 · 未满足 "+entry.unmet+" 项 · 加权距离 "+entry.weighted_distance),
              item("p",entry.parameters.map(term=>term.name+" = "+JSON.stringify(term.value)).join("，")),
              item("p",entry.distances.map((value,index)=>"目标 "+(index+1)+" · "+value).join("，")));
            if (!offer && request.tune) pane.append(button("按此方案重新规划",()=>{
              const change=structuredClone(request);
              change.tune.selection=entry.selection;
              const chosen=result.operations.find(op=>op.kind==="variants")?.details.selection;
              if (chosen) change.variant=chosen;
              return this.plan(change,null,result.plan_id);
            }));
            options.append(pane);
          }
          panel.append(options);
        }
        if (d.first_rejection) panel.append(detail("未采用的候选原因",d.first_rejection));
        row.append(panel);
      }
      if (entry.kind==="calibrate") {
        const d=entry.details;
        row.append(item("small",d.observations+" 组观测 · 舍入前均方根误差 "+d.rmse.toPrecision(5)));
        row.append(detail("响应参数",d.response));
      }
      if (entry.kind==="combine") {
        const {previous,incoming,result}=entry.details;
        row.append(item("small",previous.id+" + "+incoming.id+" → "+result.id),detail("合成模型和来源",entry.details));
      }
      if (entry.kind==="develop") row.append(detail("新模型 · "+entry.details.level,entry.details.model));
      if (entry.kind==="reuse") row.append(item("small","来源 · "+entry.details.source+" · "+entry.details.content_id));
      if (entry.kind==="synthesize") {
        const d=entry.details;
        row.append(item("small"," · "+d.observations+" 组观测 · "+d.nodes+" 个节点"));
        for (const choice of d.alternatives||[])
          if (choice.position===d.selected && choice.dependencies.length)
            row.append(detail("选中的能力与连线",choice.dependencies));
        if (d.matches.length>1) row.append(detail("所有符合观测的候选",d.alternatives));
      }
      if (entry.kind==="derive") {
        const order=item("ol");
        for (const name of entry.details.order) order.append(item("li",name));
        row.append(order);
      }
      changes.append(row);
    }
    this.notice(result.event_driven?"已生成可编辑开局。":"独立试运行已推进 "+result.steps+" 步。");
    view.replaceChildren(item("strong",result.proposal.title),changes);
    if (this.result.previous) view.append(item("small","由 "+this.result.previous.slice(7,17)+" 调整为 "+result.plan_id.slice(7,17)));
    if (offer) offerDelta(view,result);
    else reviewChanges(this,view,this.result);
    if(result.basis==="instance") view.append(item("small","实例修订 "+result.base_revision+" · "+result.explicit_edits+" 项显式编辑"));
    if(result.proposal.kind==="package") {
      packageEditor(result.initial?.spatial?.authoring||result.preview.spatial?.authoring)?.details?.(
        view,result.preview,result.proposal,detail);
    }
    for (const sequence of result.rehearsals||request.rehearsals||[]) {
      const fold=detail("角色行动 · "+sequence.title+" · "+sequence.trial_inputs.length+" 项",sequence);
      fold.append(button("从提案开局重放",()=>this.showSequence(result.proposal,sequence)));
      view.append(fold);
    }
    if (result.measurements) view.append(detail("试运行读数 · "+result.measurements.observations.length+" 行",result.measurements));
    if (offer?.intent) view.append(item("p",offer.intent));
    if (offer?.task?.plan_steps?.length) {
      const steps=item("ol");
      for (const step of offer.task.plan_steps) steps.append(item("li",step));
      view.append(item("strong","提交的创作计划 · r"+offer.task.plan_revision),steps);
    }
    if (result.reservation_id) view.append(item("small","已结算 "+result.charged_steps+" 步"));
    if (result.execution_order?.length || result.model_versions?.length) {
      const order=item("details");
      order.append(item("summary","计算依赖与版本"));
      const list=item("ol");
      for (const group of result.execution_order) {
        const entry=item("li",(group.action?"行动「"+group.action+"」 · ":"")+(group.group?group.group+" · ":"")+group.method+" · 每 "+group.every+
          (group.domain?" 个 "+group.domain+" 刻度"+(group.phase?" · "+group.phase:""):" 步"));
        for (const binding of group.bindings) {
          const from=binding.dependencies.map(d=>d.via+" "+d.id).join("、");
          entry.append(item("p",binding.id+(from?" ← "+from:"")+(binding.guarded?" · 条件执行":"")));
        }
        list.append(entry);
      }
      order.append(list,detail("版本锁定",result.model_versions));
      view.append(order);
    }
    const after=new Map((result.preview.entities||[]).map(entity=>[entity.id,entity]));
    const delta=item("ul");
    for (const start of result.initial.entities || []) {
      const end=after.get(start.id);
      if (!end?.fields) continue;
      for (const [key,value] of Object.entries(start.fields||{})) {
        if (value===end.fields[key]) continue;
        delta.append(item("li",start.name+" · "+key+"　"+String(value)+" → "+String(end.fields[key])));
      }
    }
    if (delta.childElementCount) {
      const observations=item("details");
      observations.append(item("summary","演化中的变化 · "+delta.childElementCount),delta);
      view.append(observations);
    }
    for (const entry of result.preview?.pools||[]) showPool(view,entry,result.proposal);
    for (const entry of result.preview?.pairings||[]) showPairing(view,entry,result.proposal);
    view.append(detail("完整世界定义",result.proposal));
    const instance=doc.sourceKind==="instance";
    if (result.assessment) {
      showOfferComparison(view,result.assessment);
      if (!result.assessment.eligible) {
        if (offer) view.append(button("重新读取当前世界",()=>this.inspect(offer)));
        return;
      }
    }
    if (instance && result.projection_only) {
      view.append(item("p","基于当前世界的独立推演，没有定义改动。调整目标或编辑世界后可以重新规划。"));
      return;
    }
    if (offer && result.merge_id && result.source?.draft_id && result.source.expected_revision!==String(doc.draft?.revision)) {
      view.append(button("按当前修订重新合并",()=>this.inspect(offer)));
      return;
    }
    if (offer && result.merge_id && !result.change_set?.length) {
      view.append(item("small","合并没有引入额外改动。"));
      return;
    }
    if (offer && result.requires_offer) return replacementOffer(this,view,this.result);
    if (request.brief_id && !offer && !this.result.personal) {
      const pending=this.result;
      pending.adoption=button("提交给作者",()=>this.dialogue.offer(pending),"btn btn-primary");
      view.append(pending.adoption);
      return;
    }
    const action=this.result.adoption=button(instance?"送入独立试运行":"接手到画布",()=>this.adopt(),"btn btn-primary");
    if (instance && !request.world_key && (!offer || offer.source.world_key!==doc.key)) {
      action.disabled=this.result.incompatible=true;
      view.append(item("small","请回到新建作品页面接手独立提案。"));
    }
    view.append(action);
  }

  async adopt() {
    const pending=this.result;
    if (!pending || this.job || this.blocked || pending.result?.assessment?.eligible===false ||
        pending.result?.preview_ready===false || pending.result?.requires_offer) return;
    const {result,offer,request,doc,key}=pending;
    if (this.surface.document!==doc || sourceKey(doc)!==key) return this.notice("当前作品已变化，请重新规划。",true);
    const instance=doc.sourceKind==="instance";
    if (offer && request.draft_id && (request.draft_id!==doc.draft?.resource?.id ||
        request.expected_revision!==String(doc.draft?.revision))) return this.notice("草稿修订已改变，请重新合并。",true);
    if (!instance && !doc.result && this.table?.dirty && !request.seed && !window.confirm("放弃当前对象表并接手这份提案？")) return;
    if (!instance && doc.result && (offer || !request.proposal || JSON.stringify(request.proposal)!==doc.proposalJSON) &&
        !window.confirm("用这份提案更新当前画布？可以通过撤销恢复上次编辑。")) return;
    if (pending.edited || pending.incompatible) return;
    const action=pending.adoption;
    action.disabled=true;
    try {
      if (offer) {
        const current=await run({op:"inspect",offer_id:offer.offer_id});
        if (current.offer.plan_id!==offer.plan_id)
          throw Error("提议内容已改变，请重新读取。");
        if (this.surface.document!==doc || sourceKey(doc)!==key) throw Error("作品已改变，请重新打开提议。");
        await run({op:"authorize",offer_id:offer.offer_id,plan_id:offer.plan_id});
        if (this.surface.document!==doc || sourceKey(doc)!==key) throw Error("接手期间作品已改变，请重新打开提议。");
      }
      if (instance) {
        if (offer) {
          const source=result.source||offer.source;
          if (source.world_key!==doc.key || String(source.trial_revision)!==String(doc.doc.revision))
            throw Error("提议所属的世界或试运行修订已改变。");
          const staged={op:"stage_offer",offer_id:offer.offer_id,plan_id:offer.plan_id,request_id:pending.stageID??=requestID()};
          if (result.merge_id) {
            Object.assign(staged,{reconcile:true,base_id:result.base_id,preview_id:result.preview_id,merge_id:result.merge_id});
            if (request.resolutions) staged.resolutions=request.resolutions;
          }
          try {await run(staged);}
          catch (error) {
            const prior=await run({op:"offer_receipt",offer_id:offer.offer_id}).catch(()=>null);
            const delivery=prior?.receipt?.delivery;
            if (!delivery || !["staged","applied"].includes(delivery.state) ||
                delivery.plan_id!==offer.plan_id || delivery.preview_id!==result.preview_id ||
                delivery.merge_id!==result.merge_id) throw error;
          }
          if (this.surface.document===doc) await doc.request("open");
        } else {
          await run({...request,op:"stage",plan_id:result.plan_id,request_id:requestID()});
          if (this.surface.document===doc) await doc.request("open");
        }
      } else {
        if (!await doc.preview("agent",false,result.proposal)) return;
        if (offer?.intent || request.intent) doc.intent=offer?.intent || request.intent;
      }
      $("agent-task").value="";
      if (pending.personal) this.dialogue.planning=null;
      this.clearPlan();
      if (offer) await this.handleOffer(offer,"accepted");
      else this.notice("已进入独立试运行，仍可在画布上编辑。");
    } catch (error) { this.notice(error.message,true); }
    finally { action.disabled=!!(pending.edited || pending.incompatible); }
  }
}
