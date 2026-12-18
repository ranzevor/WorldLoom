import {convergenceReport} from "./joint.js";
import {creatorTool} from "./api.js";
import {modelVersion} from "./computation-graph.js";
import {families,showResponse} from "./response.js";
import {querySet} from "./world-browser.js";
import {deliveries,watchExecution,continueAfterResult} from "./commission.js";
import {openWorkbench} from "./mcp-console.js";
import {parseProposal} from "./authoring-tools.js";

const labels={planned:"待执行",running:"运行中",pausing:"正在暂停",paused:"已暂停",cancelling:"正在取消",
  blocked:"等待修正",cancelled:"已取消",completed:"已完成",review:"等待作者决定",waiting:"等待条件",unmet:"目标未达到"};
const active=state=>["running","pausing","cancelling"].includes(state);
const pretty=value=>JSON.stringify(value,null,2);

function el(p,tag,text,cls) {
  const node=document.createElement(tag);
  if (cls) node.className=cls;
  if (text!=null) node.textContent=text;
  p.append(node);
  return node;
}
const stack=p=>el(p,"div",null,"tool-stack");
const line=p=>el(p,"div",null,"compose-line");
const button=(p,text,fn,accent=false)=>{
  const b=el(p,"button",text,accent?"btn btn-primary":"btn");
  b.type="button";
  b.onclick=fn;
  return b;
};
function field(p,title,value="",as="input") {
  const e=el(el(p,"label",title),as);
  e.value=value;
  if (as==="textarea") {
    e.spellcheck=false;
    e.className="mono";
    e.rows=6;
  }
  return e;
}
function select(p,title,items,key) {
  const e=field(p,title,"","select");
  e.replaceChildren(...items.map(([id,label])=>new Option(label,id)));
  if (items.some(([id])=>id===key)) e.value=key;
  return e;
}
function fold(p,title) {
  const pane=el(p,"details",null,"tool-record");
  el(pane,"summary",title);
  return pane;
}
function object(s) {
  const v=parseProposal(s);
  if (!v || Array.isArray(v) || typeof v!=="object") throw Error("请填写 JSON 对象。");
  return v;
}

function toggle(p,title,value) {
  const label=el(p,"label",null,"gp-toggle");
  const item=el(label,"input");
  item.type="checkbox";item.checked=!!value;
  label.append(title);
  return item;
}

function criteria(parent,source,guard,mark,round=false) {
  const frame=fold(parent,round==="completion"?"整项任务的完成条件":round?"结束重复的条件":guard?"按前序结果决定是否执行":"本步完成判据");
  const group=stack(frame);
  const mode=select(group,"组合方式",[["all","同时满足"],["any","任一满足"]],source?.mode||"all");
  const note=round==="completion"?"计划结束后读取步骤保留的结果。所有指定交付物也必须存在。":round?"每轮结束时读取本轮保留的步骤结果。未填写时执行到轮次上限。":guard?"条件不成立时跳过本步。读取前序步骤选取的结果。":"读取本步工具的原始结果，先判断再选取字段。";
  el(group,"small",note);
  const items=new Set(),list=stack(group);
  const add=entry=>{
    const box=stack(list);
    const step=guard?field(box,"来源步骤标识",entry?.step||""):null;
    const path=field(box,"结果路径 · 数组序号从 1 开始",JSON.stringify(entry?.path||[]));
    const op=select(box,"比较",[["present","存在"],["absent","不存在"],["eq","等于"],["ne","不等于"],
      ["lt","小于"],["lte","不超过"],["gt","大于"],["gte","至少"],["contains","包含"],
      ["count","条数等于"],["at_least","条数至少"],["at_most","条数至多"]],entry?.op||"present");
    const value=field(box,"目标值 · JSON",entry&&"value" in entry?JSON.stringify(entry.value):"");
    const tolerance=field(box,"数值容差 · 可选",entry?.tolerance??"");
    tolerance.type="number";tolerance.min=0;tolerance.step="any";
    op.onchange=()=>{
      value.parentElement.hidden=["present","absent"].includes(op.value);
      tolerance.parentElement.hidden=!["eq","ne"].includes(op.value);
    };
    op.onchange();
    const take=()=>{
      const condition={path:parseProposal(path.value),op:op.value};
      if (!Array.isArray(condition.path)) throw Error("条件需要列表形式的结果路径。");
      if (step) condition.step=step.value.trim();
      if (!value.parentElement.hidden) condition.value=parseProposal(value.value);
      if (!tolerance.parentElement.hidden && tolerance.value) condition.tolerance=tolerance.valueAsNumber;
      return condition;
    };
    items.add(take);
    button(box,"移除判据",()=>{items.delete(take);box.remove();mark();});
  };
  for (const row of source?.conditions||[]) add(row);
  button(group,"＋ 增加判据",()=>{add();mark();});
  return ()=>items.size?{mode:mode.value,conditions:Array.from(items,take=>take())}:undefined;
}

function observationSettings(parent,tool,wait,previous,scoped) {
  const panel=fold(parent,"持续观察");
  const enabled=toggle(panel,"按世界时间连续取样",!!previous);
  const body=stack(panel);
  const count=(label,value,min,max)=>{
    const box=field(body,label,value);
    box.type="number"; box.min=min; box.max=max; box.step=1;
    return box;
  };
  const samples=count("观察次数",previous?.samples??5,2,1024);
  const spacing=count("取样间隔 · 0 表示每次新修订",previous?.spacing??1,0,Number.MAX_SAFE_INTEGER);
  const max=count("超过此间隔重新计数 · 可留空",previous?.max_gap??"",1,Number.MAX_SAFE_INTEGER);
  const mode=select(body,"完成判据的达标要求",[["all","每次都达标"],["any","至少一次达标"],
    ["at_least","累计达标"],["consecutive","连续达标"]],previous?.mode||"all");
  const hits=count("至少达标次数",previous?.required??2,1,1024);
  const collect=field(body,"提取样本 · 输入与预期结果的路径，可留空",previous?.collect?pretty(previous.collect):"","textarea");
  collect.rows=4;
  const fail=select(body,"未达到要求时",[["stop","停止并等待调整"],["continue","交给后续步骤处理"]],previous?.on_unmet||"stop");
  el(body,"small","每次按本步完成判据记录结果，取够指定次数后决定是否达标。后续步骤可从 window.satisfied 读取结论。开启自动续办即可跟随世界变化。");
  const sync=()=>{
    panel.hidden=!scoped||!["worldloom_evaluate_objective","worldloom_query_world","worldloom_query_entity"].includes(tool.value);
    body.hidden=!enabled.checked;
    hits.parentElement.hidden=!["at_least","consecutive"].includes(mode.value);
    if (!panel.hidden && enabled.checked) wait.checked=true;
  };
  enabled.onchange=mode.onchange=sync;
  wait.addEventListener("change",()=>{if (!wait.checked) enabled.checked=false;sync();});
  const read=()=>{
    if (panel.hidden || !enabled.checked) return;
    const row={mode:mode.value,samples:samples.valueAsNumber,spacing:spacing.valueAsNumber,on_unmet:fail.value};
    if (!hits.parentElement.hidden) row.required=hits.valueAsNumber;
    if (max.value) row.max_gap=max.valueAsNumber;
    if (collect.value.trim()) row.collect=object(collect.value);
    if (!samples.value || !samples.checkValidity() || !spacing.value || !spacing.checkValidity() ||
        !max.checkValidity() || (max.value && row.max_gap<row.spacing) ||
        (!hits.parentElement.hidden && (!hits.value || !hits.checkValidity() || row.required>row.samples)))
      throw Error("请检查取样次数、间隔和达标次数。");
    return row;
  };
  return {read,sync};
}

function observationHistory(pane,report) {
  el(pane,"p","已取样 "+report.observed+" / "+report.samples+" 次，达标 "+report.matched+" 次，最长连续达标 "+
    report.longest_streak+" 次，重新计数 "+report.restarts+" 次。");
  if (report.observations) el(pane,"p","已取得 "+report.observations.length+" 组观测，结果滞后 "+(report.lag||0)+" 次读数。");
  const list=fold(pane,"取样时刻与修订");
  if (report.standard_changes) el(list,"p","判据变化后重新计数 "+report.standard_changes+" 次。");
  for (const point of report.points) el(list,"p",(point.met?"✓ ":"× ")+"时刻 "+point.time+" · 修订 "+point.revision+
    (point.objective_version?" · 目标版本 "+point.objective_version:""));
  el(pane,"strong","最近一次读数");
}

function evaluation(parent,entry) {
  if (!entry) return;
  const pane=fold(parent,entry.window?("持续观察 · "+(entry.window.complete?entry.window.satisfied?"已达标":"未达标":
    entry.window.observed+" / "+entry.window.samples)):entry.status?"依赖状态 · "+entry.status:entry.met?"条件已满足":"条件未满足");
  if (entry.window) observationHistory(pane,entry.window);
  for (const row of entry.results||[]) {
    const source=row.condition.step?row.condition.step+" · ":"";
    const path=JSON.stringify(row.condition.path);
    const measurement=!row.present?"没有该项":row.count!=null?"条数 "+row.count:JSON.stringify(row.actual);
    const goal="value" in row.condition?" "+JSON.stringify(row.condition.value):"";
    el(pane,"p",(row.met?"✓ ":"× ")+source+path+" · "+measurement+" · "+row.condition.op+goal);
  }
}

function repetition(parent,task,world,mark) {
  const prior=task?.repeat;
  const existing=task?.rounds?.length||0;
  const enabled=toggle(parent,"重复执行计划",!!prior);
  enabled.disabled=!!prior;
  const body=stack(parent);
  enabled.onchange=()=>body.hidden=!enabled.checked;
  enabled.onchange();
  const start=field(body,"从步骤标识开始重复 · 留空从头执行",prior?.from);
  start.disabled=!!existing;
  const row=line(body);
  const count=field(row,"最多执行轮数",prior?.max_rounds||2);
  count.type="number";count.min=Math.max(2,existing+1);count.max=128;count.step=1;count.required=true;
  const trigger=select(row,"下一轮何时开始",[
    ["manual","手动继续"],["immediate","本次步数额度内继续"],
    ...(world?[["world_change","世界发生变化后"]]:[])],prior?.trigger||"manual");
  const hint=el(body,"small");
  trigger.onchange=()=>{
    hint.textContent=trigger.value==="world_change"?"开启自动续办后，每轮完成都会等待下一次世界变化。":
      trigger.value==="immediate"?"用完本次步数额度后暂停，继续时从当前进度开始。":"每轮完成后暂停，直到手动继续。";
  };
  trigger.onchange();
  const until=criteria(body,prior?.until,true,mark,true);
  const transfer=fold(body,"将本轮结果用于下一轮");
  const required=field(transfer,"收敛条件连续满足轮数",prior?.convergence?.consecutive??1);
  required.type="number";required.min=1;required.max=128;required.step=1;required.disabled=!!existing;
  el(transfer,"small","前后读数的差值上限为绝对误差加相对误差乘两次读数中最大的绝对值。");

  const values=stack(transfer);
  const bindings=new Set();
  const add=(name="",entry={})=>{
    const block=stack(values);
    const key=field(block,"传值名称",name);
    const step=field(block,"取值的步骤标识",entry.step);
    const path=field(block,"结果路径 · 数组序号从 1 开始",pretty(entry.path||[]));
    const initial=field(block,"第一轮的值 · JSON",entry.initial===undefined?"":JSON.stringify(entry.initial));
    const spec=prior?.convergence?.terms?.[name];
    const check=toggle(block,"这项读数需要收敛",!!spec);
    const inputs=line(block);
    const absolute=field(inputs,"绝对误差",spec?.absolute??0);
    const relative=field(inputs,"相对误差",spec?.relative??0);
    for (const item of [absolute,relative]) {item.type="number";item.step="any";item.min=0;item.required=true;}
    relative.max=.999999999999;
    check.onchange=()=>inputs.hidden=!check.checked;
    check.onchange();
    if (existing) for (const item of [check,absolute,relative]) item.disabled=true;
    const address=el(block,"code");
    key.oninput=()=>address.textContent=JSON.stringify({$step:"@round",path:["values",key.value.trim()]});
    key.oninput();
    const read=()=>{
      const route=parseProposal(path.value);
      if (!key.value.trim() || !step.value.trim() || !Array.isArray(route)) throw Error("轮次传值需要名称、步骤标识和路径。");
      if (check.checked && (!absolute.reportValidity() || !relative.reportValidity())) throw Error("请填写误差范围。");
      return [key.value.trim(),{step:step.value.trim(),path:route,initial:parseProposal(initial.value)},
        check.checked?{absolute:absolute.valueAsNumber,relative:relative.valueAsNumber}:null];
    };
    bindings.add(read);
    if (existing) for (const control of [key,step,path,initial]) control.disabled=true;
    else button(block,"移除传值",()=>{bindings.delete(read);block.remove();mark();});
  };
  for (const [key,entry] of Object.entries(prior?.carry||{})) add(key,entry);
  if (!existing) button(transfer,"＋ 添加传值",()=>{add();mark();});
  el(transfer,"small","把传值下方的引用填入步骤参数即可读取。取值步骤跳过时沿用原值。当前轮号的引用为");
  el(transfer,"code",JSON.stringify({$step:"@round",path:["number"]}));
  return ()=>{
    if (!enabled.checked) return undefined;
    if (!count.reportValidity()) throw Error("请填写有效的轮次上限。");
    const policy={max_rounds:count.valueAsNumber,trigger:trigger.value};
    if (start.value.trim()) policy.from=start.value.trim();
    const gate=until();
    if (gate) policy.until=gate;
    if (bindings.size) {
      const captured=Array.from(bindings,take=>take());
      policy.carry=Object.fromEntries(captured);
      const terms=Object.fromEntries(captured.filter(entry=>entry[2]).map(([key,,value])=>[key,value]));
      if (Object.keys(terms).length) {
        if (!required.reportValidity()) throw Error("请设置连续达标轮数。");
        policy.convergence={terms,consecutive:required.valueAsNumber};
      }
      if (Object.keys(policy.carry).length!==bindings.size) throw Error("传值名称不能重复。");
    }
    return policy;
  };
}

function showRounds(parent,task) {
  if (!task.repeat) return;
  const current=task.round_input?.number||1;
  const title="第 "+current+" / "+task.repeat.max_rounds+" 轮";
  const status=task.outcome?.stopped_by==="convergence"?"求解已收敛":task.outcome?.stopped_by==="objective"?"目标已满足":
    task.outcome?.stopped_by==="max_rounds"?task.outcome.met===false?"达到上限，未满足目标":"已完成指定轮数":
    task.awaiting?.next_round?"等待世界变化":"";
  el(parent,"strong",[title,status].filter(Boolean).join(" · "));
  evaluation(parent,task.outcome?.until);
  convergenceReport(parent,task.outcome?.convergence);
  if (Object.keys(task.round_input?.values||{}).length) el(fold(parent,"当前轮输入"),"pre",pretty(task.round_input.values));
  if (task.rounds?.length) {
    const history=fold(parent,"已结束的轮次 · "+task.rounds.length);
    for (const row of [...task.rounds].reverse()) {
      const card=fold(history,"第 "+row.number+" 轮 · 计划 r"+row.plan_revision+" · "+row.at);
      el(card,"p","执行人 "+row.executor.subject+(row.met===false?" · 未达到停止条件":""));
      convergenceReport(card,row.convergence);
      for (const step of row.steps) {
        el(card,"p",step.id+" · "+(step.state==="skipped"?"跳过":"已执行"));
        if (step.operation) el(card,"code",step.operation.id);
        if (step.run_key) el(card,"code",step.run_key);
      }
    }
  }
}

function completionSettings(editor,parent,task) {
  const previous=task?.completion;
  const owner=editor.owner;
  if (task && !task.initiator) {
    if (previous) el(parent,"p","发起人已确定交付目标和约束。接手后可在该范围内调整步骤。","wl-hint");
    return ()=>undefined;
  }
  const box=fold(parent,"任务目标与交付物");
  const panel=stack(box);
  const mark=()=>{owner.dirty=true;};
  const final=criteria(panel,previous?.criteria,true,mark,"completion");
  const names=stack(panel);
  const slots=new Set();
  const add=(id="",entry={})=>{
    const block=stack(names);
    const title=field(block,"交付物名称",id);
    const source=select(block,"取自步骤",[],"");
    const update=selected=>{
      const options=editor.slots.map(row=>[row.id.value.trim(),row.name.value.trim()||row.id.value.trim()])
        .filter(([key])=>key);
      const wanted=selected||source.value;
      if (wanted && !options.some(([key])=>key===wanted)) options.unshift([wanted,wanted+" · 需关联"]);
      source.replaceChildren(...options.map(([key,text])=>new Option(text===key?key:key+" · "+text,key)));
      if (wanted) source.value=wanted;
    };
    update(entry.step);
    source.onfocus=()=>update();
    const path=field(block,"步骤选取后的结果路径 · [] 取完整结果",JSON.stringify(entry.path||[]));
    const slot={update,read() {
      const name=title.value.trim(),route=parseProposal(path.value);
      if (!name || !source.value || !Array.isArray(route) ||
          !editor.slots.some(row=>row.id.value.trim()===source.value)) throw Error("请为交付物指定名称、步骤和路径。");
      return [name,{step:source.value,path:route}];
    }};
    slots.add(slot);
    button(block,"移除交付物",()=>{block.remove();slots.delete(slot);mark();});
    return slot;
  };
  for (const [name,item] of Object.entries(previous?.outputs||{})) add(name,item);
  button(panel,"＋ 要求一份交付物",()=>{add();mark();});
  const limit=field(panel,"总调用上限 · 包括重试与持续观察",previous?.max_calls??"");
  limit.type="number";
  limit.min=Math.max(Number(task?.dispatched)||0,1);
  limit.step=1;
  const tools=field(panel,"允许调用的工具 · 每行一个，留空沿用已有权限",(previous?.tools||[]).join("\n"),"textarea");
  tools.rows=3;
  button(panel,"限定为本计划用到的工具",()=>{
    tools.value=[...new Set(editor.slots.map(row=>row.tool.value))].join("\n");
    mark();
  });
  box.ontoggle=()=>{if (box.open) for (const row of slots) row.update();};
  return ()=>{
    const contract={},accepted=final();
    if (accepted) contract.criteria=accepted;
    if (slots.size) {
      const outputs=Object.fromEntries(Array.from(slots,row=>row.read()));
      if (Object.keys(outputs).length!==slots.size) throw Error("交付物名称不能重复。");
      contract.outputs=outputs;
    }
    if (limit.value) {
      if (!limit.reportValidity() || !Number.isSafeInteger(limit.valueAsNumber)) throw Error("请填写有效的工具调用上限。");
      contract.max_calls=limit.valueAsNumber;
    }
    const allowed=tools.value.split(/\s+/u).filter(Boolean);
    if (allowed.length) contract.tools=allowed;
    if (Object.keys(contract).length) return contract;
    if (previous) throw Error("请保留任务约定或填写新的完成条件。");
  };
}

function reportCompletion(owner,parent,task) {
  const contract=task.completion;
  if (task.changes?.length) {
    const history=fold(parent,"目标和计划修订");
    for (const row of task.changes) {
      el(history,"p","r"+row.from+" → r"+row.to+" · "+row.by.subject+" · 保留 "+row.retained_steps+" 步 · "+row.at);
      if (row.prior_intent!=null) el(history,"blockquote",row.prior_intent);
      if (row.completion_id) el(history,"code",row.completion_id);
    }
  }
  if (!contract) return;
  const display=fold(parent,"任务目标与交付物 · 已分派 "+task.dispatched+(contract.max_calls?" / "+contract.max_calls:"")+" 次");
  display.open=!!task.outcome;
  const section=stack(display);
  if (task.outcome?.criteria) evaluation(section,task.outcome.criteria);
  else if (contract.criteria) el(fold(section,"任务完成判据"),"pre",pretty(contract.criteria));
  if (contract.tools?.length) el(section,"small","允许 "+contract.tools.join(" · "));
  if (task.completion_id) el(section,"code",task.completion_id);
  for (const [name,binding] of Object.entries(contract.outputs||{})) {
    const result=task.outcome?.outputs?.[name];
    const group=stack(section);
    el(group,"strong",name+" · "+(!result?"待交付":!result.ready?"缺少结果":task.state==="completed"?"已交付":"已取得"));
    el(group,"small",binding.step+" · "+JSON.stringify(binding.path));
    if (!result?.ready || task.state!=="completed") continue;
    const reader=button(group,"读取交付物",()=>owner.run(async()=>{
      const response=await owner.call("get_task",{task:task.task_ref,expected_plan_revision:task.plan_revision,
        output:name,completion_id:task.completion_id});
      if (!group.isConnected) return;
      reader.remove();
      const text=pretty(response.value);
      el(group,"pre",text);
      button(group,"复制结果",()=>owner.run(async()=>{
        await navigator.clipboard.writeText(text);
        owner.message("已复制 "+name);
      }));
    }));
  }
}

class ProgramEditor {
  constructor(owner,p,task) {
    this.owner=owner;
    this.task=task;
    this.title=field(p,"任务名",task?.title);
    this.title.disabled=Boolean(task);
    this.intent=field(p,"任务说明",task?.intent||"","textarea");
    this.intent.rows=2;
    this.intent.disabled=Boolean(task && !task.initiator);
    this.repeat=repetition(p,task,!!owner.scope?.scope?.instance,()=>{owner.dirty=true;});
    this.slots=[];
    this.completion=completionSettings(this,p,task);
    this.done=task?.results?.length || 0;
    this.steps=stack(p);
    this.toolbar=line(p);
    button(this.toolbar,"添加步骤",()=>this.add());
    if (owner.services.programTools.some(item=>item.name==="worldloom_get_task"))
      button(this.toolbar,"引用已交付的结果",()=>owner.run(()=>this.useDelivery()));
    if (owner.services.programTools.some(item=>item.name==="worldloom_authoring_agent"))
      button(this.toolbar,"从创作面板加入",()=>owner.run(()=>this.fromCanvas()));
    const available=name=>owner.services.programTools.some(item=>item.name==="worldloom_authoring_"+name);
    if (available("agent")) button(this.toolbar,"等待作者反馈与采用",()=>owner.run(()=>this.waitForReply()));
    if (!owner.scope?.world_key && available("agent") && available("compose") && available("release"))
      button(this.toolbar,"编排作品发行",()=>owner.run(()=>this.publication()));
    if (owner.scope?.world_key && owner.services.programTools.some(item=>item.name==="worldloom_query_world")) {
      if (owner.scope.author && available("trial"))
        button(this.toolbar,"观察独立试运行",()=>owner.run(()=>this.trialReads()));
      const stored=querySet(owner.context,owner.scope);
      if (stored.length) button(this.toolbar,"加入组合查询",()=>this.fromQueries(stored));
      button(this.toolbar,"等待对象出现或变化",()=>owner.run(()=>this.watchObject()));
      if (owner.services.has("list_objectives",owner.scope) &&
          owner.services.programTools.some(t=>t.name==="worldloom_evaluate_objective"))
        button(this.toolbar,"按世界目标等待",()=>owner.run(()=>this.waitForObjective()));
      if (available("agent") && owner.services.programTools.some(t=>t.name==="worldloom_query_entity"))
        button(this.toolbar,"从读数推导模型",()=>owner.run(()=>this.learn()));
    }
    button(p,task?"保存修订":"创建任务",()=>owner.run(()=>this.save()),true);
    for (const step of task?.program||[]) this.add(step);
    if (!task) this.add();
    p.addEventListener("input",()=>{owner.dirty=true;});
  }

  insertQuery(query,title,accept) {
    const {scope,services}=this.owner;
    const last=this.slots.at(-1);
    if (last && !last.locked && last.args.value==="{}" && !last.name.value) this.remove(last);
    this.add({title,tool:"worldloom_query_world",arguments:{
      world:{resource:scope.scope.world,revision:"0"},view:{schema:services.schemas.identifier,value:scope.author?"author":"actor"},
      query:{schema:services.schemas.value,value:query}
    },...(accept?{accept,wait:true}:{})});
    this.owner.dirty=true;
  }

  fromQueries(items) {
    this.insertQuery({op:"group",items:structuredClone(items)},"按同一修订读取 "+items.length+" 项");
  }

  async useDelivery() {
    const choices=[];
    let cursor;
    const area=this.owner.scope;
    do {
      const page=await this.owner.call("list_tasks",{status:"completed",limit:128,...(cursor?{cursor}:{})});
      if (!this.toolbar.isConnected || area!==this.owner.scope) return;
      for (const job of page.tasks) for (const output of job.outputs||[]) choices.push({job,output});
      cursor=page.next_cursor;
    } while (cursor);
    if (!choices.length) throw Error("当前范围内没有已完成的命名交付物。");
    const box=stack(this.toolbar);
    const pick=select(box,"选择来源",choices.map(({job,output},index)=>[String(index),job.title+" · r"+job.plan_revision+" · "+output]));
    const detail=el(box,"small");
    pick.onchange=()=>{detail.textContent=choices[Number(pick.value)].job.completion_id;};
    pick.onchange();
    button(box,"作为步骤结果使用",()=>{
      const {job,output}=choices[Number(pick.value)];
      const last=this.slots.at(-1);
      if (last && !last.locked && last.args.value==="{}" && !last.name.value) this.remove(last);
      this.add({title:"取用 "+job.title+" · "+output,tool:"worldloom_get_task",arguments:{task:job.task_ref,
        output,completion_id:job.completion_id,expected_plan_revision:job.plan_revision},select:{value:["value"]}});
      this.owner.dirty=true;
      box.remove();
    });
    button(box,"取消",()=>box.remove());
  }

  async waitForReply() {
    const scope=this.owner.scope.world_key||"";
    const relevant=entry=>(entry.source?.world_key||"")===scope;
    const inbox=await creatorTool("agent",{op:"list"});
    const pending=(inbox.offers||[]).filter(relevant);
    const briefs=[];
    let cursor;
    do {
      const page=await creatorTool("agent",{op:"briefs",limit:128,...(scope?{world_key:scope}:{}),...(cursor?{cursor}:{})});
      briefs.push(...page.briefs.filter(relevant));
      if (cursor===page.next_cursor) break;
      cursor=page.next_cursor;
    } while (cursor);
    if (!this.toolbar.isConnected) return;
    const panel=stack(this.toolbar.parentElement);
    const choices=[["new","提交当前创作任务并等待"],["id","按提议编号读取"]];
    pending.forEach(entry=>choices.push(["o"+entry.offer_id,"提议 · "+entry.title]));
    briefs.forEach(entry=>choices.push(["b"+entry.brief_id,"需求 · "+entry.title+" · r"+entry.revision]));
    const source=select(panel,"协作来源",choices,pending.length?"o"+pending[0].offer_id:briefs.length?"b"+briefs[0].brief_id:"new");
    const ticket=field(panel,"提议编号");
    const event=select(panel,"等待至",[["closed","提议有处理决定"],...(scope?[
      ["staged","送入试运行或停止处理"],["applied","应用到原世界或停止处理"]]:[])]);
    const feedback=select(panel,"等待至",[["revision","需求修改或收到回复"],["review","提交了新提议"],["returned","已收到作者退回意见"]]);
    const note=el(panel,"p","","wl-hint");
    source.onchange=()=>{
      const brief=source.value.startsWith("b");
      ticket.parentElement.hidden=source.value!=="id";
      feedback.parentElement.hidden=!brief;
      event.parentElement.hidden=brief;
      note.textContent=brief?"将读取完整需求和对话。可把新的修订号和结构化目标用于下一步规划。":
        "下一步可按 receipt.decision 和 receipt.delivery.state 分支。退回、撤回及未采用的编辑会结束对应等待。";
    };
    source.onchange();
    button(panel,"加入任务计划",()=>this.owner.run(()=>{
      const last=this.slots.at(-1);
      const replace=last && !last.locked && last.args.value==="{}" && !last.name.value;
      const creating=source.value==="new";
      if (this.slots.length-(replace?1:0)+(creating?2:1)>32) throw Error("剩余步骤不足。");
      const rows=[];
      const used=new Set(this.slots.map(row=>row.id.value.trim()));
      const unique=prefix=>{
        let key=prefix,i=0;
        while (used.has(key)) key=prefix+"_"+(++i);
        used.add(key);
        return key;
      };
      const tool="worldloom_authoring_agent";
      if (source.value.startsWith("b")) {
        const id=source.value.slice(1);
        const record=briefs.find(entry=>entry.brief_id===id);
        if (!record) throw Error("请选择要等待的需求。");
        const conditions=[{path:["brief","revision"],op:"ne",value:record.revision}];
        if (feedback.value!=="revision") conditions.push({path:["brief","status"],op:"eq",value:feedback.value});
        rows.push({tool,id:unique("feedback"),title:"等待需求更新 · "+record.title,arguments:{op:"read_brief",brief_id:id},
          accept:{mode:"all",conditions},wait:true});
      } else {
        let id=source.value==="id"?ticket.value.trim():source.value.slice(1);
        if (creating) {
          const args=this.canvasInput();
          if ((args.world_key||"")!==scope) throw Error("提议需要使用当前任务的世界范围。");
          const submit=unique("submit");
          args.op="offer";
          delete args.request_id;
          rows.push({tool,id:submit,title:"提交创作提议",arguments:args,select:{offer_id:["offer","offer_id"],plan_id:["plan_id"]}});
          id={$step:submit,path:["offer_id"]};
        }
        if (!id) throw Error("请选择要等待的提议或粘贴提议编号。");
        const conditions=event.value==="closed"?[{path:["closed"],op:"eq",value:true}]:[
          ...["declined","withdrawn"].map(value=>({path:["decision"],op:"eq",value})),
          ...["applied","discarded","superseded","excluded",...(event.value==="staged"?["staged","undone"]:[])].map(
            value=>({path:["receipt","delivery","state"],op:"eq",value}))];
        rows.push({tool,id:unique("decision"),title:"等待"+event.selectedOptions[0].text,
          arguments:{op:"offer_receipt",offer_id:id},accept:{mode:"any",conditions},wait:true});
      }
      if (replace) this.remove(last);
      for (const row of rows) this.add(row);
      panel.remove();
      this.owner.dirty=true;
    }),true);
    button(panel,"取消",()=>panel.remove());
  }

  async waitForObjective() {
    const {scope,services}=this.owner;
    const entries=await services.entries("list_objectives",scope);
    if (!this.toolbar.isConnected || scope!==this.owner.scope) return;
    if (!entries.length) throw Error("请先在运行管理的世界目标中登记一份判据。");
    const box=stack(this.toolbar);
    const chosen=select(box,"目标版本",entries.map(entry=>[entry.objective.content_id,
      (entry.active?"生效中 · ":"")+entry.title+" · "+entry.objective.version+" · "+(entry.view==="author"?"作者":"参与者")]));
    const follow=toggle(box,"每次评价读取届时采用的目标版本",false);
    const wait=toggle(box,"未满足时等待下一次变化",true);
    button(box,"添加评价步骤",()=>{
      const target=entries.find(item=>item.objective.content_id===chosen.value);
      const active=target.active_objective;
      if (follow.checked && !active) return this.owner.run(()=>{throw Error("该目标还没有可供跟随的有效版本。");});
      const last=this.slots.at(-1);
      if (last && !last.locked && last.args.value==="{}" && !last.name.value) this.remove(last);
      this.add({title:"评价目标 · "+target.title,tool:"worldloom_evaluate_objective",
        arguments:follow.checked?{active_id:active.resource.id}:{objective:target.objective},accept:{conditions:[{path:["satisfied"],op:"eq",value:true}]},
        ...(wait.checked?{wait:true}:{})});
      this.owner.dirty=true;
      box.remove();
    });
    button(box,"返回",()=>box.remove());
  }

  async trialReads() {
    const {scope,context}=this.owner;
    const meta=await creatorTool("trial",{op:"open",detail:"summary",world_key:scope.world_key});
    if (!this.toolbar.isConnected || scope!==this.owner.scope) return;
    if (meta.mode!=="trial") throw Error("请先对所选世界进行一次独立试运行或添加编辑。");
    const stored=querySet(context,{...scope,trialId:meta.draft_id});
    const form=stack(this.toolbar);
    el(form,"strong","试运行 r"+meta.revision+" · t "+meta.world_time);
    const rows=stored.map(item=>({item,selected:toggle(form,item.id,true)}));
    if (!rows.length) el(form,"p","可在数据浏览器的独立试运行中保存组合查询。未选择组合时读取对象数量、属性、角色和未结行动。","wl-hint");
    const steps=field(form,"两次观察之间推进的步数 · 0 只读当前时刻",0);
    steps.type="number";steps.step=1;steps.min=0;steps.max=1000;steps.required=true;
    const edit=toggle(form,"推进前由作者确认",true);
    steps.oninput=()=>{edit.parentElement.hidden=!steps.valueAsNumber;};
    steps.oninput();
    button(form,"加入试运行观察",()=>this.owner.run(()=>{
      if (!steps.reportValidity()) throw Error("请填写 0 至 1000 的整数步数。");
      const items=rows.filter(row=>row.selected.checked).map(row=>structuredClone(row.item));
      const query=items.length?{op:"group",items}:{op:"status"};
      const last=this.slots.at(-1);
      const replace=last && !last.locked && last.args.value==="{}" && !last.name.value;
      const count=steps.valueAsNumber?3:1;
      if (this.slots.length-(replace?1:0)+count>32) throw Error("没有足够的步骤位置。");
      if (replace) this.remove(last);
      const names=new Set(this.slots.map(row=>row.id.value));
      const unique=base=>{
        let id=base;
        for(let i=1;names.has(id);i++) id=base+"_"+i;
        names.add(id);
        return id;
      };
      const trial={world_key:scope.world_key,draft_id:meta.draft_id};
      const tool="worldloom_authoring_trial";
      const before=unique("read_trial");
      this.add({id:before,title:"读取独立试运行",tool,arguments:{op:"observe",...trial,expected_revision:meta.revision,query}});
      if (steps.valueAsNumber) {
        const move=unique("step_trial");
        this.add({id:move,title:"在试运行中推进 "+steps.value+" 步",tool,...(edit.checked?{approval:"author"}:{}),
          arguments:{...trial,op:"step",detail:"summary",steps:steps.valueAsNumber,
            expected_revision:{$step:before,path:["draft_revision"]}}});
        this.add({id:unique("read_after"),title:"读取推进结果",tool,arguments:{
          op:"observe",...trial,expected_revision:{$step:move,path:["revision"]},query}});
      }
      this.owner.dirty=true;
      form.remove();
    }),true);
    button(form,"取消",()=>form.remove());
  }

  async learn() {
    const {scope,context,services}=this.owner;
    const data=await this.owner.call("query_world",{world:{resource:scope.scope.world,revision:"0"},
      view:{schema:services.schemas.identifier,value:scope.author?"author":"actor"},
      query:{schema:services.schemas.value,value:{op:"fields"}}});
    if (!this.toolbar.isConnected || scope!==this.owner.scope) return;
    const options=data.answer.value.fields.filter(f=>["int","real","uint"].includes(f.kind))
      .map(f=>[String(f.field_id),f.label||f.name||"#"+f.field_id,f.kind]);
    if (!options.length) throw Error("该视角没有可用于拟合的数值属性。");
    const card=stack(this.toolbar);
    el(card,"strong","从实例读数建立模型");
    const selection=scope.world_key===context.session.key?context.editor.canvas?.selected:null;
    const entity=field(card,"取样对象编号",selection?.id||"");
    const target=select(card,"拟合的属性",options);
    const features=stack(card);
    const entries=new Set();
    const add=()=>{
      const row=line(features);
      const attr=select(row,"输入属性",options,options.find(([key])=>key!==target.value &&
        !Array.from(entries).some(x=>x.attr.value===key))?.[0]);
      const port=field(row,"端口名","x"+(entries.size+1));
      const entry={attr,port};
      entries.add(entry);
      button(row,"移除",()=>{row.remove();entries.delete(entry);});
    };
    add();
    button(card,"＋ 输入属性",add);
    const model=field(card,"新模型标识");
    const version=field(card,"版本","1");
    const description=field(card,"用途");
    const method=select(card,"拟合方式",families);
    const group=line(card);
    const number=(name,n,min,max)=>{
      const input=field(group,name,n);
      input.type="number";input.min=min;input.max=max;input.step=1;input.required=true;
      return input;
    };
    const total=number("读数次数",24,2,1024);
    const lag=number("预测之后第几次读数 · 0 为本次",1,0,1022);
    const spacing=number("世界时间间隔",1,0,Number.MAX_SAFE_INTEGER);
    const ridge=field(card,"回归正则系数 · 可留空");
    ridge.type="number";ridge.min=0;ridge.step="any";
    method.onchange=()=>ridge.parentElement.hidden=!["quadratic","linear"].includes(method.value);
    method.onchange();
    const goal=select(card,"推导结果的用途",[["model","仅生成模型"],["offer","提交接入世界的提议"]]);
    const apply=stack(card);
    const output=select(apply,"模型结果写入",options,target.value);
    const previous=field(apply,"替换原有计算时填写绑定标识");
    const steps=field(apply,"提议推演步数",1);
    steps.type="number";steps.min=1;steps.max=1000;steps.step=1;steps.required=true;
    goal.onchange=()=>apply.hidden=goal.value!=="offer";
    goal.onchange();
    el(card,"small","使用同一对象的可见属性。取样间隔按实际到达的世界修订计算。拟合完成后可以查看系数与误差，提议由作者决定是否接入。");
    button(card,"加入任务",()=>this.owner.run(()=>{
      const attach=goal.value==="offer";
      const id=entity.value.trim();
      if (!/^[1-9]\d*$/.test(id) || !/^[a-zA-Z_][a-zA-Z_0-9.]{0,63}$/.test(model.value.trim()) ||
          !description.value.trim()) throw Error("请填写对象编号、模型标识和用途。");
      if (!total.reportValidity() || !lag.reportValidity() || !spacing.reportValidity() || lag.valueAsNumber+2>total.valueAsNumber ||
          (attach && !steps.reportValidity()) || !ridge.checkValidity()) throw Error("请检查取样参数并保留至少两组观测。");
      const source=Array.from(entries).map(x=>[x.attr.value,x.port.value.trim()]);
      const names=source.map(([,name])=>name);
      if (!source.length || source.length>16 || names.some(n=>!/^[a-zA-Z_][a-zA-Z_0-9]{0,47}$/.test(n)) ||
          new Set(names).size!==names.length) throw Error("请选择 1 至 16 项输入，端口名需有效且不重复。");
      if (ridge.parentElement.hidden && source.length!==1) throw Error("插值只使用一个输入。");
      if (!lag.valueAsNumber && source.some(([attr])=>attr===target.value))
        throw Error("同一时刻的预测目标不能又作为输入。可以设置滞后次数。");
      if (attach && BigInt(id)>512n) throw Error("只有开局对象可直接接入。生成对象请先选择「仅生成模型」，再通过类别演化使用。");
      const last=this.slots.at(-1);
      const replace=last && !last.locked && last.args.value==="{}" && !last.name.value;
      if (this.slots.length-(replace?1:0)+(attach?3:2)>32) throw Error("当前计划剩余步数不足。");
      const used=new Set(this.slots.map(row=>row.id.value));
      const key=prefix=>{
        let name=prefix,index=1;
        while (used.has(name)) name=prefix+"_"+(++index);
        used.add(name);
        return name;
      };
      const watch=key("readings"),fit=key("fit");
      const path=f=>["fields",f];
      const observed=[...new Set([...source.map(([f])=>f),target.value])];
      const row={id:watch,tool:"worldloom_query_entity",title:"采集 "+target.selectedOptions[0].text+" 的观测",
        arguments:{view:scope.author?"author":"actor",world:scope.scope.world,entity_id:id,fields:observed.map(Number)},
        accept:{mode:"all",conditions:observed.map(f=>({op:"present",path:path(f)}))},wait:true,
        window:{mode:"all",samples:total.valueAsNumber,spacing:spacing.valueAsNumber,
          collect:{args:source.map(([f])=>path(f)),expected:path(target.value),lag:lag.valueAsNumber}},
        select:{observations:["window","observations"]}};
      const dest=attach?output.value:target.value;
      const spec={id:model.value.trim(),version:modelVersion(version.value),inputs:names,description:description.value.trim(),
        profile:"response",synthesize:{family:method.value,observations:{$step:watch,path:["observations"]},
        result:options.find(([k])=>k===dest)[2]==="real"?"real":"nearest"}};
      if (!ridge.parentElement.hidden && ridge.value) spec.synthesize.ridge=ridge.valueAsNumber;
      if (replace) this.remove(last);
      this.add(row);
      this.add({id:fit,title:"拟合 "+spec.id,tool:"worldloom_authoring_agent",arguments:{op:"synthesize",model_spec:spec}});
      if (attach) {
        const binding={model:spec.id,version:spec.version,entity:Number(id),field:Number(output.value),
          inputs:Object.fromEntries(source.map(([f,n])=>[n,{field:Number(f)}]))};
        if (previous.value.trim()) binding.replace=previous.value.trim();
        this.add({id:key("proposal"),title:"将模型接入提议",tool:"worldloom_authoring_agent",arguments:{
          op:"offer",world_key:scope.world_key,intent:spec.description,steps:steps.valueAsNumber,
          model_specs:[{$step:fit,path:["model"]}],goals:[binding]}});
      }
      card.remove();
      this.owner.dirty=true;
      this.number();
    }),true);
    button(card,"放弃",()=>card.remove());
  }

  async watchObject() {
    const {scope,context,services}=this.owner;
    const prediction=await this.owner.call("query_world",{world:{resource:scope.scope.world,revision:"0"},
      view:{schema:services.schemas.identifier,value:scope.author?"author":"actor"},
      query:{schema:services.schemas.value,value:{op:"fields"}}});
    const fields=prediction.answer.value.fields;
    if (!this.toolbar.isConnected || scope!==this.owner.scope) return;
    const actor=scope.world_key===context.session.key?context.editor.canvas?.selected:null;
    const box=stack(this.toolbar);
    const name=field(box,"对象名称或编号 · 可选",actor?.id||"");
    const category=field(box,"对象类别 · 可选","");
    const attr=select(box,"属性条件",[["","无"],...fields.map(f=>[String(f.field_id),f.label||f.name])]);
    const criteriaBox=stack(box);
    let condition;
    attr.onchange=()=>{
      criteriaBox.replaceChildren();
      condition=null;
      const meta=fields.find(f=>String(f.field_id)===attr.value);
      if (!meta) return;
      const numeric=["real","int","uint"].includes(meta.kind);
      const op=select(criteriaBox,"比较方式",[["eq","等于"],["ne","不等于"],...(numeric?
        [["gte","至少"],["lte","至多"],["gt","大于"],["lt","小于"]]:[])]);
      const target=meta.kind==="bool"?select(criteriaBox,"值",[["true","是"],["false","否"]]):field(criteriaBox,"值","");
      if (numeric) {target.required=true;target.type="number";target.step=meta.kind==="real"?"any":1;}
      condition=()=>{
        if (!target.reportValidity()) throw Error("请填写有效的属性条件。");
        return {field_id:attr.value,op:op.value,value:numeric?target.valueAsNumber:meta.kind==="bool"?target.value==="true":target.value};
      };
    };
    const count=field(box,"至少匹配几个对象","1");
    count.type="number";count.min=1;count.step=1;
    button(box,"加入等待条件",()=>this.owner.run(()=>{
      if (!condition && !category.value.trim() && !name.value.trim()) throw Error("请选择对象或属性条件。");
      if (!Number.isSafeInteger(count.valueAsNumber) || count.valueAsNumber<1) throw Error("匹配数量需要为正整数。");
      const filter={};
      if (condition) filter.where=[condition()];
      if (/^[1-9]\d*$/.test(name.value.trim())) filter.objects=[name.value.trim()];
      else if (name.value.trim()) filter.name=name.value.trim();
      if (category.value.trim()) filter.category=category.value.trim();
      this.insertQuery({op:"entities",limit:32,filter,retired:false},"等待 "+(name.value.trim()||filter.category||attr.selectedOptions[0].text),{mode:"all",
        conditions:[{path:["answer","value","matched"],op:"gte",value:count.valueAsNumber}]});
      box.remove();
    }));
    button(box,"放弃",()=>box.remove());
  }

  canvasInput() {
    const text=document.getElementById("agent-task").value.trim();
    const args=text?object(text):{};
    if (!args.seed && !args.proposal && !args.draft_id && !args.world_key) {
      const key=this.owner.scope.world_key;
      const current=this.owner.context.composer?.result;
      if (key) args.world_key=key;
      else if (current?.proposal) args.proposal=structuredClone(current.proposal);
      else throw Error("请先打开作品，或在创作面板准备对象表与结构化任务。");
    }
    delete args.request_id;
    args.op="plan";
    return args;
  }

  publication() {
    const args=this.canvasInput();
    if (args.world_key) throw Error("实例修改请在原世界试运行中处理。发行需要创作草稿或新作品。");
    const draft=this.owner.context.composer?.draft;
    const target=args.draft_id ? {resource:{id:args.draft_id},revision:args.expected_revision} :
      args.proposal && draft && this.owner.context.composer.result?.proposal &&
        JSON.stringify(args.proposal)===JSON.stringify(this.owner.context.composer.result.proposal)?draft:null;
    const panel=stack(this.toolbar);
    const output=select(panel,"保存方式",[["new","作为新作品保存"],...(target?[["edit","更新作品 "+target.resource.id+" · r"+target.revision]]:[])]);
    const create=toggle(panel,"发布后创建独立运行的世界",false);
    const id=field(panel,"世界编号 · 留空自动分配","");
    create.onchange=()=>id.parentElement.hidden=!create.checked;
    create.onchange();
    el(panel,"p","试运行、保存、发布与创建分别保留回执。发布和创建前会显示实际参数，等待作者确认。","wl-hint");
    button(panel,"加入任务计划",()=>this.owner.run(()=>{
      const last=this.slots.at(-1);
      const replace=last && !last.locked && last.args.value==="{}" && !last.name.value;
      if (this.slots.length-(replace?1:0)+(create.checked?4:3)>32) throw Error("计划剩余位置不足。");
      if (replace) this.remove(last);
      const ids=new Set(this.slots.map(row=>row.id.value.trim()));
      const unique=key=>{
        let result=key,i=0;
        while(ids.has(result)) result=key+"_"+(++i);
        ids.add(result);
        return result;
      };
      const plan=unique("design"),save=unique("save"),publish=unique("publish");
      const ref=($step,...path)=>({$step,path});
      this.add({id:plan,title:"规划并独立推演",tool:"worldloom_authoring_agent",arguments:args,
        select:{proposal:["proposal"],preview:["preview_id"],steps:["steps"]}});
      const saving={op:"save",proposal:ref(plan,"proposal"),preview_id:ref(plan,"preview"),steps:ref(plan,"steps")};
      if (output.value==="edit") Object.assign(saving,{draft_id:target.resource.id,expected_revision:String(target.revision)});
      if (args.intent) saving.intent=args.intent;
      this.add({id:save,title:"保存明确编辑",tool:"worldloom_authoring_compose",arguments:saving,
        select:{draft:["draft","draft"]}});
      this.add({id:publish,title:"发布指定修订",tool:"worldloom_authoring_release",approval:"author",
        arguments:{op:"publish",confirm:true,draft_id:ref(save,"draft","resource","id"),
          expected_revision:ref(save,"draft","revision")}});
      if (create.checked) this.add({id:unique("create"),title:"创建运行实例",tool:"worldloom_authoring_release",approval:"author",
        arguments:{op:"create",confirm:true,release_ref:ref(publish,"release","reference"),world_id:id.value.trim()}});
      this.owner.dirty=true;
      panel.remove();
    }),true);
    button(panel,"取消",()=>panel.remove());
  }

  fromCanvas() {
    const args=this.canvasInput();
    const last=this.slots.at(-1);
    if (last && !last.locked && last.args.value==="{}" && !last.name.value) this.remove(last);
    this.add({title:"规划世界",tool:"worldloom_authoring_agent",arguments:args});
    this.owner.dirty=true;
  }

  remove(row) {
    if (row.locked) return;
    this.slots.splice(this.slots.indexOf(row),1);
    row.host.remove();
    this.owner.dirty=true;
    this.number();
  }

  number() {
    this.slots.forEach((row,i)=>{
      row.host.querySelector("summary").textContent=(i+1)+" · "+(row.name.value||row.tool.value.slice(10))+
        (i<this.done?" · 已完成":"");
      row.up.disabled=row.locked || i===0 || this.slots[i-1].locked;
    });
  }

  add(step) {
    if (this.slots.length===32) return this.owner.message("最多 32 步。",true);
    const index=this.slots.length;
    const host=fold(this.steps,"");
    const locked=index<this.done || (this.task?.active_step===step?.id && !!step && !["blocked","waiting"].includes(this.task.state));
    const body=stack(host);
    const tools=this.owner.services.programTools;
    const id=field(body,"步骤标识",step?.id||"step_"+(index+1));
    const name=field(body,"名称",step?.title||"");
    const entries=tools.map(t=>[t.name,t.name.slice(10)]);
    if (step?.tool && !entries.some(([k])=>k===step.tool)) entries.push([step.tool,step.tool+" · 不可用"]);
    const tool=select(body,"工具",entries,step?.tool||"worldloom_authoring_agent");
    const schema=fold(body,"查看输入格式");
    const hint=el(schema,"p",null,"wl-hint"),fields=el(schema,"pre");
    const args=field(body,"输入",pretty(step?.arguments||{}),"textarea");
    const selectText=field(body,"保留的结果字段 · 留空保留完整结果",step?.select?pretty(step.select):"","textarea");
    selectText.rows=2;
    if (index>0) {
      const help=fold(body,"引用前一步结果");
      const prior=this.slots.at(-1);
      const source=field(help,"来源步骤",prior.id.value);
      const path=field(help,"结果路径 · 数组序号从 1 开始","[]");
      button(help,"插入到光标处",()=>this.owner.run(()=>{
        const keys=parseProposal(path.value);
        if (!Array.isArray(keys) || !source.value) throw Error("请指定来源和字段路径。");
        const value=JSON.stringify({$step:source.value,...(keys.length?{path:keys}:{})});
        args.setRangeText(value,args.selectionStart,args.selectionEnd,"end");
        args.focus();
        this.owner.dirty=true;
      }));
    }
    const actions=line(body);
    const mark=()=>{this.owner.dirty=true;};
    const when=criteria(body,step?.when,true,mark);
    const accept=criteria(body,step?.accept,false,mark);
    const wait=toggle(body,"只读步骤未满足条件时等待再次读取",step?.wait);
    const sampling=observationSettings(body,tool,wait,step?.window,!!this.owner.scope?.world_key);
    const approval=toggle(body,"执行前由作者确认实际输入",step?.approval==="author");
    const review=toggle(body,"交给作者审阅结果再继续",step?.review==="author");
    let optional=approval.checked;
    approval.onchange=()=>{optional=approval.checked;mark();};
    body.append(actions);
    const row={host,locked,id,name,tool,args,selectText,when,accept,wait,approval,review,sampling,original:step};
    row.up=button(actions,"上移",()=>{
      const i=this.slots.indexOf(row);
      if (i<1 || this.slots[i-1].locked) return;
      this.steps.insertBefore(row.host,this.slots[i-1].host);
      this.slots.splice(i,1);
      this.slots.splice(i-1,0,row);
      this.owner.dirty=true;
      this.number();
    });
    button(actions,"移除",()=>this.remove(row));
    this.slots.push(row);
    name.oninput=()=>this.number();
    tool.onchange=()=>{
      sampling.sync();
      const entry=tools.find(item=>item.name===tool.value);
      const sync=()=>{
        let applying=false;
        if (tool.value==="worldloom_merge_world_draft") {
          try { applying=object(args.value).op==="apply"; } catch {}
        }
        const required=entry?.approval || applying;
        approval.checked=!!required || optional;
        approval.disabled=!!required || locked;
      };
      args.oninput=()=>{sync();mark();};
      sync();
      hint.textContent=entry?.description||"当前范围没有此工具";
      fields.textContent=pretty(entry?.serviceProfile ? entry.inputSchema?.properties?.input : entry?.inputSchema);
      this.number();
    };
    tool.onchange();
    if (locked) for (const child of body.querySelectorAll("input,select,textarea,button")) child.disabled=true;
    host.open=!step || !step.id;
  }

  async save() {
    const intent=this.intent.value.trim(),title=this.title.value.trim();
    if (!title || !this.slots.length) throw Error("请输入任务名并添加步骤。");
    const program=this.slots.map(row=>{
      if (row.locked) return row.original;
      const item={id:row.id.value.trim(),tool:row.tool.value,arguments:object(row.args.value)};
      if (row.name.value.trim()) item.title=row.name.value.trim();
      if (row.selectText.value.trim()) item.select=object(row.selectText.value);
      const when=row.when(),accept=row.accept();
      if (when) item.when=when;
      if (accept) item.accept=accept;
      if (row.wait.checked) {
        if (!accept) throw Error("等待条件需要给当前步骤设置完成判据。");
        item.wait=true;
      }
      const sampling=row.sampling.read();
      if (sampling) item.window=sampling;
      if (row.approval.checked) item.approval="author";
      if (row.review.checked) item.review="author";
      return item;
    });
    const repeat=this.repeat();
    const rounds=repeat?{repeat}:{};
    const contract=this.completion();
    if (contract) rounds.completion=contract;
    const result=this.task ? await this.owner.call("revise_task_plan",{task:this.task.task_ref,
      expected_plan_revision:this.task.plan_revision,program,...(this.task.initiator?{intent}:{}),...rounds}) :
      await this.owner.call("create_task",{title,intent,program,...rounds});
    this.owner.dirty=false;
    await this.owner.refresh(result.task_ref.id);
  }
}

function modelResult(section,task,step,value,services,develop) {
  const model=value?.model;
  if (!model?.inputs || !Array.isArray(model.inputs)) return false;
  el(section,"strong",model.id+" · v"+model.version);
  el(section,"p",model.description);
  const stats=value.derivation;
  if (model.response) showResponse(section,model);
  else if (typeof model.expression==="string") el(section,"code",model.expression);
  if (stats?.observations && Number.isFinite(stats.rmse)) {
    const fmt=n=>Number.isFinite(n)?Number(n.toPrecision(6)):n;
    el(section,"p","拟合 "+stats.observations+" 组读数，连续响应的均方根误差 "+fmt(stats.rmse)+
      "，平均绝对误差 "+fmt(stats.mae)+"，最大偏差 "+fmt(stats.max_error)+"（第 "+stats.largest_residual_at+" 组）。");
    const origin=step.arguments?.model_spec?.synthesize?.observations;
    const source=task.results.find(entry=>entry.id===origin?.$step);
    const frame=source?.accept?.window;
    const readings=Array.isArray(origin)?origin:frame?.observations;
    if (Array.isArray(readings) && stats.predictions?.length===readings.length) {
      const metadata=task.program.find(item=>item.id===origin?.$step);
      if (metadata) {
        el(section,"small","来源 · "+(metadata.title||metadata.id)+(metadata.arguments.entity_id?
          " · 对象 #"+metadata.arguments.entity_id:"")+" · "+(frame.lag||0)+" 次滞后");
        const refs=metadata.window?.collect;
        if (refs?.args?.length===model.inputs.length) {
          el(section,"small",model.inputs.map((name,i)=>name+" ← "+JSON.stringify(refs.args[i])).join("，")+
            "，结果 ← "+JSON.stringify(refs.expected));
        }
      }
      const graph=el(section,"div",null,"tool-stack");
      const chart=select(graph,"按什么展开读数",[["-1","观测顺序"],...model.inputs.map((port,i)=>[String(i),port])]);
      const draw=el(graph,"div");
      const canvas=el(draw,"canvas");
      canvas.width=640;canvas.height=260;canvas.style.width="100%";
      canvas.setAttribute("aria-label","观测结果与模型输出");canvas.setAttribute("role","img");
      const ctx=canvas.getContext("2d");
      const observed=readings.map(item=>Number(item.expected)),estimated=stats.predictions.map(Number);
      chart.onchange=()=>{
        const axis=Number(chart.value);
        const x=readings.map((item,i)=>axis<0?i+1:Number(item.args[axis]));
        const min=Math.min(...observed,...estimated),max=Math.max(...observed,...estimated);
        const x0=Math.min(...x),x1=Math.max(...x);
        const X=n=>32+576*(x[n]-x0)/(x1-x0||1),Y=v=>208-(v-min)/(max-min||1)*157;
        ctx.fillStyle="#111d26";ctx.fillRect(0,0,640,260);
        ctx.strokeStyle="#32495a";ctx.lineWidth=1;
        for (let i=0;i<5;i++) {
          ctx.beginPath();ctx.moveTo(32,51+157*i/4);ctx.lineTo(608,51+157*i/4);ctx.stroke();
        }
        ctx.fillStyle="#adc0c9";ctx.font="19px monospace";ctx.textAlign="left";
        ctx.fillText(fmt(x0),30,241);ctx.textAlign="right";ctx.fillText(fmt(x1),610,241);
        ctx.fillText(fmt(min)+" … "+fmt(max),610,29,325);
        ctx.textAlign="left";
        for (const [values,label,color,offset] of [[observed,"● 读数","#70d9be",30],[estimated,"● 输出","#ffbe81",158]]) {
          ctx.fillStyle=ctx.strokeStyle=color;ctx.fillText(label,offset,29);ctx.lineWidth=2;
          if (axis<0) {
            ctx.beginPath();
            values.forEach((v,i)=>i?ctx.lineTo(X(i),Y(v)):ctx.moveTo(X(i),Y(v)));
            ctx.stroke();
          }
          values.forEach((v,i)=>{
            ctx.beginPath();
            ctx.arc(X(i),Y(v),values.length>128?2:values===observed?6:3,0,2*Math.PI);
            ctx.fill();
          });
        }
      };
      chart.onchange();
      const data=fold(section,"逐次读数与模型输出");
      const table=el(data,"pre");
      table.textContent=readings.map((row,i)=>{
        const point=frame?.points?.[i],answer=frame?.points?.[i+(frame?.lag||0)];
        const time=point?"时刻 "+point.time+" → "+answer.time+" · ":"";
        return (i+1)+"  "+time+row.args.join("，")+"  读数 "+row.expected+"  输出 "+stats.predictions[i];
      }).join("\n");
    }
  }
  if (develop && services.has("create_extension") && ["typed","response","distribution","composition","wasm_c_subset"].includes(model.profile))
    button(section,"送到扩展开发",()=>develop({title:task.title+" · "+step.id,model:structuredClone(model)}));
  return true;
}

export async function taskDesk(parent,context,signal,develop) {
  const services=await openWorkbench(signal);
  if (signal.aborted) return;
  if (!services.has("list_tasks")) return el(parent,"p","当前身份没有读取任务的权限。","wl-hint");
  const root=el(parent,"section",null,"tool-block mcp-console extension-workshop");
  const scopes=services.scopes.map(s=>[s.world_key||"",s.title+(s.world_key?" · "+s.world_key:"")]);
  const area=select(root,"任务范围",scopes,context.session.key||"");
  const header=line(root);
  const notice=el(root,"p","","wl-hint");
  notice.setAttribute("role","status");
  const list=stack(root),body=stack(root);
  const owner={
    context,services,scope:services.scopes.find(s=>(s.world_key||"")===area.value),
    message(text,bad=false){notice.textContent=text;notice.className=bad?"input-error":"wl-hint";},
    async run(fn) {
      try {this.message("");await fn();}
      catch (err) {if (!signal.aborted) this.message(err.message,true);}
    },
    call(name,input) {return services.call(name,input,this.scope,undefined,name==="control_task"?
      {progress:event=>this.message(event.message)}:{});},
    leave(){return !this.dirty || window.confirm("放弃未保存的任务编辑？");},
    async refresh(id) {
      const ticket=this.ticket={};
      const rows=[];
      let cursor;
      do {
        const page=await this.call("list_tasks",{limit:128,...(cursor?{cursor}:{})});
        if (this.ticket!==ticket) return;
        rows.push(...page.tasks);
        cursor=page.next_cursor;
      } while (cursor);
      list.replaceChildren();
      body.replaceChildren();
      this.dirty=false;
      const selected=rows.find(r=>r.task_ref.id===id)||rows[0];
      if (!selected) return el(body,"p","当前范围还没有任务。","wl-hint");
      const pick=select(list,"选择任务",rows.map(r=>[r.task_ref.id,r.title+(r.round?" · 第 "+r.round+" 轮":"")+" · "+(labels[r.state]||r.state)]),
        selected.task_ref.id);
      pick.onchange=()=>this.run(()=>{
        if (!this.leave()) {pick.value=this.current||"";return;}
        return this.load(pick.value);
      });
      await this.load(selected.task_ref.id);
    },
    async load(id) {
      const ticket=this.ticket={};
      const task=await this.call("get_task",{task_id:id});
      if (this.ticket!==ticket || signal.aborted) return;
      this.current=id;
      this.dirty=false;
      body.replaceChildren();
      this.show(task);
    },
    show(task) {
      const count=task.results?.length||0;
      el(body,"strong",task.title+" · "+(labels[task.state]||task.state));
      if (task.intent) el(body,"p",task.intent);
      el(body,"small","计划 r"+task.plan_revision+" · "+task.updated_at);
      if (task.problem) el(body,"p",task.problem,"input-error");
      if (task.active_step) el(body,"p","当前步骤 "+task.active_step,"wl-hint");
      if (!task.program) {
        const notes=el(body,"ol");
        for (const text of task.plan_steps) el(notes,"li",text);
        if (task.offer) {
          const receipt=task.offer;
          el(body,"strong",({pending:"待处理",accepted:"作者已接手",declined:"已退回",withdrawn:"已撤回"})[receipt.decision]);
          el(body,"small","提议 "+receipt.offer_id);
          if (receipt.decided_by) el(body,"small",receipt.decided_by.subject+" · "+receipt.decided_at);
          if (receipt.note) el(body,"p",receipt.note);
        }
        return;
      }
      const progress=el(body,"progress");
      progress.max=task.program.length;
      progress.value=count;
      progress.setAttribute("aria-label","已完成 "+count+" / "+progress.max);
      el(body,"small","已执行 "+count+" / "+progress.max);
      showRounds(body,task);
      reportCompletion(this,body,task);
      evaluation(body,task.evaluation);
      watchExecution(body,services,this.scope,task,signal,()=>this.refresh(task.task_ref.id),err=>this.message(err.message,true));
      for (const entry of task.reviews||[]) {
        const decision=entry.phase==="input" ? entry.decision==="approve"?"已授权本步输入":"已退回本步输入" :
          entry.decision==="approve"?"已接收结果":"已退回结果";
        el(body,"small",(entry.round?"第 "+entry.round+" 轮 · ":"")+entry.id+" · "+decision+" · "+entry.at+(entry.note?" · "+entry.note:""));
      }
      el(body,"small","发起人 "+task.creator.subject+" · 当前执行人 "+(task.executor||task.assigned_to||task.creator).subject);
      if (task.handoffs?.length) {
        const history=fold(body,"交接记录");
        const actions={nominate:"邀请",accept_handoff:"接手",decline_handoff:"拒绝",withdraw_handoff:"撤回",recall_task:"收回"};
        for (const row of task.handoffs) {
          const line=el(history,"p",row.actor.subject+" · "+actions[row.command]+" · "+row.from.subject+" → "+row.to.subject);
          el(line,"small"," · r"+row.plan_revision+" · "+row.finished+" 步已完成 · "+row.at);
          if (row.note) el(history,"blockquote",row.note);
        }
      }
      const unsettled=entry=>["proposed","waiting","running","prepared"].includes(entry.stage);
      const liveActions=task.action_requests?.some(unsettled);
      if (task.action_requests?.length) {
        const group=fold(body,"任务所发起的持续行动 · "+task.action_requests.length);
        if (task.interrupt_pending) {
          group.open=true;
          el(group,"p","仍有行动未取得终止结果。","input-error");
        }
        const stages={proposed:"提出",running:"进行中",prepared:"已准备",waiting:"等待中",cancelled:"已取消",interrupted:"已中断",
          failed:"已失败",expired:"已过期",completed:"已完成",rejected:"未采用"};
        for (const request of task.action_requests.slice().reverse()) {
          const entry=stack(group);
          el(entry,"strong","第 "+request.round+" 轮 · "+request.step+" · 行动 #"+request.action_id);
          el(entry,"small","行动者 #"+request.actor_entity+" · 法则 #"+request.rule_id+" · 启动于 r"+request.first_revision);
          const status=el(entry,"output",(request.interruption?"中止处理":"启动回执")+" · "+(stages[request.stage]||request.stage));
          if (request.reason) el(entry,"small",request.reason);
          if (request.interrupt_operation) el(entry,"code",request.interrupt_operation.id);
          if (services.has("get_action_result",this.scope)) button(entry,"读取当前行动结果",()=>this.run(async()=>{
            const actual=await this.call("get_action_result",{lookup:{operation:request.operation},
              view:this.scope.author?"author":"player"});
            status.textContent="当前 · "+(stages[actual.stage]||actual.stage)+" · r"+actual.revision+
              (actual.completion_time!=null?" · 结束时刻 "+actual.completion_time:"");
          }));
        }
      }
      const automatic=task.owned?continueAfterResult(body,task):()=>false;
      const actions=line(body);
      const control=async(command,max_steps,fields={})=>{
        if (!this.leave()) return;
        const running=command==="start" || command==="resume";
        if (running) {
          actions.replaceChildren();
          add("暂停","pause");
          add("仅停止任务和未完成的计算申请","cancel");
          interruption();
          this.message("执行中，已完成的结果将保留在任务里。");
        }
        const scope=this.scope;
        try {
          await this.call("control_task",{task:task.task_ref,expected_plan_revision:task.plan_revision,
            command,...fields,...(running?{background:true,continue_on_result:automatic()}:{}),...(max_steps?{max_steps}:{})});
        } finally {
          if (scope===this.scope && idOf(task)===this.current && !signal.aborted) await this.refresh(idOf(task));
        }
      };
      const idOf=row=>row.task_ref.id;
      const add=(title,command,batch)=>button(actions,title,()=>this.run(()=>control(command,batch)),!!batch);
      const interruption=()=>{
        if (!this.scope.scope.instance || !services.has("advance_action",this.scope) ||
            (!liveActions && !task.program.some(step=>step.tool==="worldloom_submit_action"))) return;
        const label=task.state==="cancelled"?"处理未结行动":"停止任务并请求取消在途行动";
        button(actions,label,()=>this.run(async()=>{
          if (!window.confirm("向世界请求取消本任务发起、尚未结算的持续行动？已消耗的资源按原行动条款处理。")) return;
          await control("cancel",undefined,{interrupt_actions:true});
        }));
      };
      const canEdit=task.owned && !task.nominee && !active(task.state) && !["cancelled","completed","review"].includes(task.state);
      if (task.state==="review" && task.pending_result) {
        const panel=stack(body);
        const before=task.pending_result.phase==="input";
        el(panel,"strong",before?"执行前确认 · "+task.pending_result.value.tool:"本步结果等待作者决定");
        if (before) el(panel,"p","确认后由当前执行人继续执行。参数或计划变化后需要重新确认。","wl-hint");
        el(panel,"pre",pretty(task.pending_result.value));
        if (task.can_review && services.has("control_task")) {
          const note=field(panel,"意见 · 退回时必填","","textarea");
          const decide=command=>this.run(()=>control(command,null,{candidate_id:task.candidate_id,note:note.value.trim()}));
          button(panel,before?"确认本步输入":"接收本步结果",()=>decide("approve"),true);
          button(panel,"退回并说明原因",()=>decide("reject"));
        }
      }
      if (services.has("control_task")) {
        if (task.nominee || (task.transferable && (task.assignees?.length || task.initiator && !task.owned))) {
          const container=stack(body);
          const note=field(container,"交接说明");
          note.maxLength=1024;
          const send=(command,params={})=>this.run(()=>control(command,null,{...params,note:note.value.trim()}));
          if (task.nominee) {
            el(container,"p","等待 "+task.nominee.subject+" 决定是否接手。","wl-hint");
            if (task.invited) {
              button(container,"接手任务",()=>send("accept_handoff"),true);
              button(container,"拒绝接手",()=>send("decline_handoff"));
            } else if (task.owned || task.initiator)
              button(container,"撤回邀请",()=>send("withdraw_handoff"));
          } else if (task.assignees?.length) {
            const choose=select(container,"交给",task.assignees.map((actor,n)=>[String(n),actor.subject]));
            button(container,"邀请接手",()=>send("nominate",{assignee:task.assignees[Number(choose.value)]}));
          }
          if (task.initiator && !task.owned && task.transferable)
            button(container,"收回执行权",()=>send("recall_task"));
        }
        if ((task.owned||task.initiator) && task.awaiting) add("暂停自动续办","pause");
        else if (canEdit && task.state!=="unmet") {
          const next=task.state==="planned"?"start":"resume";
          add("执行一步",next,1);
          if (!task.repeat) add("执行剩余步骤",next,32);
          else {
            const remaining=Math.max(1,task.program.length-(task.results?.length||0));
            add("执行到本轮结束",next,remaining);
            if (task.repeat.trigger==="immediate") {
              const left=task.repeat.max_rounds-(task.round_input?.number||1);
              if (left>0) add("继续到停止条件或轮次上限",next,remaining+left*task.program.length);
            }
          }
        }
        if ((task.owned||task.initiator) && task.state==="running") add("暂停","pause");
        if (task.owned && (canEdit || ["running","pausing","review"].includes(task.state))) {
          add("仅停止任务和未完成的计算申请","cancel");interruption();
        } else if (task.owned && liveActions && task.state==="cancelled") interruption();
      }
      if (task.owned && !active(task.state) && task.results?.some(row=>row.value?.task?.kind==="model_task")) {
        const group=stack(body);
        const source=this.scope;
        deliveries(group,services,source,task,()=>this.load(idOf(task)),fn=>this.run(fn)).catch(error=>{
          if (group.isConnected) this.message(error.message,true);
        });
      }
      task.program.forEach((step,index)=>{
        const outcome=task.results[index];
        const stage=({executed:"已执行",skipped:"已跳过",declined:"已退回",unmet:"未达标"})[outcome?.state];
        const section=fold(body,(index<count?(stage||"已完成")+" · ":"")+(step.title||step.id));
        el(section,"small",step.tool);
        if (index<count) {
          const value=outcome.value;
          if (outcome.executor) el(section,"small","执行人 "+outcome.executor.subject);
          evaluation(section,outcome.when);
          evaluation(section,outcome.accept);
          if (outcome.state!=="skipped") {
            const model=step.tool==="worldloom_authoring_agent" && step.arguments?.op==="synthesize" &&
              modelResult(section,task,step,value,services,develop);
            const container=model || outcome.accept?.window ? fold(section,"完整结果") : section;
            el(container,"pre",pretty(value));
          }
          if (value?.proposal) button(section,"送到创作面板",()=>{
            const field=document.getElementById("agent-task");
            if (field.value.trim() && !window.confirm("覆盖创作面板中的结构化任务？")) return;
            field.value=pretty({proposal:value.proposal,steps:value.steps||1});
            field.dispatchEvent(new Event("input",{bubbles:true}));
            field.closest("details").open=true;
            document.getElementById("creation-agent").open=true;
            field.focus();
            this.message("已送入创作面板，尚未保存为作品。");
          });
        } else el(section,"pre",pretty(step.arguments));
      });
      if (canEdit && services.has("revise_task_plan"))
        new ProgramEditor(this,stack(fold(body,"调整未完成的步骤")),task);
    }
  };
  operationFinder(root,owner,signal);
  area.onchange=()=>owner.run(async()=>{
    if (!owner.leave()) {area.value=owner.scope.world_key||"";return;}
    owner.scope=services.scopes.find(s=>(s.world_key||"")===area.value);
    owner.current=null;
    owner.resetOperations?.();
    await owner.refresh();
  });
  button(header,"刷新列表",()=>owner.run(()=>owner.leave() && owner.refresh(owner.current)));
  if (services.has("create_task") && services.programTools.length) button(header,"新建任务",()=>{
    if (!owner.leave()) return;
    owner.ticket=null;
    owner.dirty=false;
    owner.current=null;
    list.replaceChildren();
    body.replaceChildren();
    new ProgramEditor(owner,body);
  },true);
  await owner.run(()=>owner.refresh());
}

const stages={queued:"已排队",running:"执行中",waiting:"等待条件",candidate_ready:"候选已就绪",completed:"执行完成",
  rejected:"未采用",failed:"执行失败",cancelled:"已取消",result_unknown:"结果未确定"};
const adoption={not_applicable:"无需采用",not_decided:"尚未决定",decided:"已决定",applied:"已采用",result_unknown:"采用结果未确定"};
const persistence={memory:"内存",recoverable:"可恢复",durable:"持久存储",confirmed:"已写入",unconfirmed:"待确认",failed:"保存失败"};
const followup={read_recovery:"查看关联的恢复操作",recover_persistence:"实例已创建，存储尚未完成",
  reconcile_result:"结果未确定，先按原操作编号读取当前状态",inspect_persistence:"查看保存结果",
  resolve_wait:"需要处理等待条件",review_candidate:"有候选等待决定",wait_for_stop:"等待正在执行的步骤停止",
  observe:"可以继续读取操作进度",read_result:"可查看已返回的内容",stopped:"已停止",
  inspect_adoption:"已有采用决定，查看采用与存储记录",inspect_error:"根据未完成的条件调整输入"};
const nameOf=ref=>typeof ref==="object" && ref?ref.id||ref.resource?.id:"";
const displayName=name=>name?.replace(/^worldloom_/,"").replaceAll("_"," ");

function operationFinder(parent,owner,signal) {
  const {services}=owner;
  if (!services.has("list_operations") || !services.has("explain_operation")) return;
  const details=fold(parent,"操作与回执");
  const form=stack(details);
  const status=select(form,"执行状态",[["","全部状态"],...Object.entries(stages)]);
  const tool=field(form,"工具名称 · 可选");
  const identity=field(form,"业务键或操作编号 · 可选");
  const view=select(form,"读取范围",[["actor","本人的操作"],["author","作者的采用详情"]]);
  const rows=stack(form),reply=stack(form);
  let ticket,loadedScope;
  const run=fn=>owner.run(async()=>{
    const mark=ticket={};
    const valid=()=>!signal.aborted && ticket===mark && loadedScope===owner.scope && details.isConnected;
    loadedScope=owner.scope;
    await fn(valid);
  });
  const explain=lookup=>run(async valid=>{
    const op=await owner.call("explain_operation",{lookup,view:view.value,depth:5,limit:96});
    if (!valid()) return;
    reply.replaceChildren();
    el(reply,"strong",op.operation.id+" · "+displayName(op.tool));
    el(reply,"p",[stages[op.status]||op.status,adoption[op.adoption_stage]||op.adoption_stage,"r"+op.revision].join(" · "));
    if (op.error) el(reply,"p",op.error.reason,"input-error");
    if (op.wait?.reason) el(reply,"p",op.wait.reason.reason);
    for (const row of op.persistence||[]) {
      el(reply,"small",nameOf(row.subject)+" · "+(persistence[row.level]||row.level)+" · "+(persistence[row.status]||row.status));
    }
    for (const edge of op.boundaries||[]) el(reply,"small",edge.resource.kind+" · "+nameOf(edge)+" · r"+edge.revision);
    for (const ref of op.artifacts||[]) el(reply,"small",nameOf(ref)+" · "+ref.version+" · "+ref.content_id);
    if (op.next && (op.next!=="read_result" || op.can_read_result)) el(reply,"p",followup[op.next]||op.next,"wl-hint");
    const actions=line(reply);
    button(actions,"重新读取",()=>explain({operation:op.operation}));
    if (op.recovery_operation) button(actions,"查看恢复操作",()=>explain({operation:op.recovery_operation}));
    if (op.can_recover && services.has("recover_operation")) button(actions,"继续保存实例",()=>run(async current=>{
      await owner.call("recover_operation",{operation:op.operation,expected_revision:op.revision});
      if (current()) await explain({operation:op.operation});
    }),true);
    if (op.can_read_result && services.has("get_operation")) {
      const target=stack(reply);
      button(actions,"读取结果",()=>run(async current=>{
        const value=await owner.call("get_operation",{lookup:{operation:op.operation}});
        if (!current()) return;
        target.replaceChildren();
        const text=JSON.stringify(value,(key,v)=>["active_lease_token","lease_token"].includes(key)?undefined:v,2);
        el(target,"pre",text);
      }));
    }
    const linked=stack(reply),catalog=new Map();
    catalog.set(op.operation.id,linked);
    const openRef=(p,ref,title)=>button(p,title,()=>explain({operation:ref}));
    const known=new Set();
    for (const child of op.related||[]) {
      const pane=catalog.get(child.parent_operation.id)||linked;
      const section=fold(pane,child.operation.id+" · "+displayName(child.tool)+" · "+(stages[child.status]||child.status));
      catalog.set(child.operation.id,section);
      known.add(child.operation.id);
      el(section,"small",adoption[child.adoption_stage]||child.adoption_stage);
      if (child.error) el(section,"p",child.error.reason,"input-error");
      openRef(section,child.operation,"展开此操作");
    }
    if (op.truncated) {
      el(linked,"small","这里只展开了部分操作。可选择子操作继续查看。");
      for (const node of [op,...op.related]) for (const ref of node.children||[]) {
        if (!known.has(ref.id)) openRef(catalog.get(node.operation.id)||linked,ref,ref.id);
      }
    }
    el(fold(reply,"操作引用与详细阶段"),"pre",pretty(op));
    reply.scrollIntoView({block:"nearest"});
  });
  const more=button(form,"继续读取",()=>{});
  more.hidden=true;
  const load=cursor=>run(async valid=>{
    const name=tool.value.trim();
    const filter=name && !name.startsWith("worldloom_")?"worldloom_"+name:name;
    const key=identity.value.trim();
    if (!cursor) {
      rows.replaceChildren();reply.replaceChildren();more.hidden=true;
      if (key) {
        const lookup=filter?{tool:filter,business_key:key}:{operation:{
          authority:owner.scope.scope.project.authority,kind:"operation",id:key}};
        return explain(lookup);
      }
    }
    const page=await owner.call("list_operations",{limit:24,...(filter?{tool:filter}:{}),
      ...(status.value?{status:status.value}:{}),...(cursor?{cursor}:{})});
    if (!valid()) return;
    if (!page.items.length) el(rows,"p","当前身份和范围内没有匹配的操作。","wl-hint");
    for (const row of page.items) {
      const text=row.operation.id+" · "+displayName(row.tool)+" · "+(stages[row.status]||row.status);
      const b=button(rows,text,()=>explain({operation:row.operation}));
      b.title=row.problem||adoption[row.adoption_stage]||row.adoption_stage;
    }
    more.hidden=!page.next_cursor;
    more.onclick=()=>load(page.next_cursor);
  });
    const hint=el(form,"small","按业务键查询时需要工具名称。只填操作编号可直接读取。");
    const find=button(form,"查找操作",()=>load(),true);
    rows.before(hint,find);
    reply.before(more);
  details.ontoggle=()=>{if (details.open && loadedScope!==owner.scope) load();};
  owner.resetOperations=()=>{
    ticket=null;loadedScope=null;
    rows.replaceChildren();reply.replaceChildren();more.hidden=true;
    identity.value="";
    if (details.open) load();
  };
}
