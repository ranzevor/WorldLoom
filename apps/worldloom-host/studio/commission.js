import {openWorkbench} from "./mcp-console.js";
import {parseProposal} from "./authoring-tools.js";
import {schemaInput} from "./schema-input.js";

function tag(p,kind,text,cls) {
  const el=document.createElement(kind);
  if (text!==undefined) el.textContent=text;
  if (cls) el.className=cls;
  p.append(el);
  return el;
}
function button(p,title,run,primary=false) {
  const el=tag(p,"button",title,primary?"btn btn-primary":"btn");
  el.type="button";
  el.onclick=run;
  return el;
}
function detail(p,title,value) {
  const row=tag(p,"details");
  tag(row,"summary",title);
  tag(row,"pre",JSON.stringify(value,null,2));
  return row;
}
function select(p,title,rows) {
  const field=tag(tag(p,"label",title),"select");
  field.append(...rows.map(([key,title])=>new Option(title,String(key))));
  return field;
}
const stack=p=>tag(p,"div",undefined,"agent-item");
const stateTitle={
  planned:"待执行",running:"执行中",pausing:"正在暂停",paused:"已暂停",cancelling:"正在取消",cancelled:"已取消",
  waiting:"等待提供者",blocked:"需处理",submitted:"待采纳",claimed:"开发中",open:"待领取",completed:"已完成",
  rejected:"未采纳",unmet:"结果与需求不一致",review:"等待审阅"
};
async function access(doc,signal) {
  const api=await openWorkbench(signal);
  const key=doc.sourceKind==="instance"?doc.key:null;
  const scope=key?api.scopes.find(row=>row.world_key===key):api.project;
  if (!scope || !api.has("create_task") || !api.has("control_task")) throw Error("当前身份无法在此范围创建或调度任务。");
  return {api,scope};
}

export class CommissionEditor {
  constructor(form) {
    this.form=form;
    this.box=document.createElement("div");
    this.box.className="agent-item";
    this.box.hidden=true;
    this.status=tag(this.box,"small","");
    this.list=stack(this.box);
    button(this.box,"刷新提供者目录",()=>this.open(true));
  }

  async open(reload=false) {
    if (this.view && !reload) return;
    const id=this.id={};
    const owner=this.form.planner;
    const doc=owner.doc;
    this.status.textContent="正在读取契约…";
    try {
      const view=await access(doc,owner.sourceSignal);
      if (!view.api.has("list_provider_contracts",view.scope) || !view.api.has("request_model_task",view.scope))
        throw Error("当前身份没有提供者委托权限。");
      const items=(await view.api.entries("list_provider_contracts",view.scope)).filter(row=>row.enabled);
      if (this.id!==id || owner.doc!==doc) return;
      this.view=view;
      this.list.replaceChildren();
      this.pick=null;
      if (!items.length) {
        this.status.textContent="当前范围没有可用的提供者契约。可在扩展开发的计算任务中登记。";
        return;
      }
      this.status.textContent="先查找所需版本，缺少时才申请开发。领取者从 MCP 获取下方输入。";
      const purpose=select(this.list,"契约",items.map((row,i)=>[i,row.capability_id+" @"+row.version+" · "+row.task_category]));
      const panel=stack(this.list);
      purpose.onchange=()=>{
        const item=items[Number(purpose.value)];
        panel.replaceChildren();
        tag(panel,"p",item.description);
        const provider=select(panel,"领取者",[["","任一获准身份"],...(item.providers||[]).map(id=>[id,id])]);
        const input=schemaInput(panel,"任务输入",item.input_schema);
        const route=tag(tag(panel,"label","模型在结果中的位置 · 键名或序号列表"),"input");
        route.value="[]";
        route.spellcheck=false;
        tag(panel,"small","空列表表示结果本身。交付的模型需含标识、版本、端口列表和计算定义。");
        detail(panel,"结果格式",item.output_schema);
        this.pick=()=>{
          const path=parseProposal(route.value);
          if (!Array.isArray(path)) throw Error("结果位置需要填写为列表。");
          const request={ports:this.form.names(),input:input(),path,model:item.model_ref};
          if (provider.value) request.provider={authority:view.scope.scope.project.authority,subject:provider.value};
          return request;
        };
      };
      purpose.onchange();
    } catch (error) {
      if (this.id===id && doc===owner.doc) this.status.textContent=error.message;
    }
  }

  read() {
    if (!this.pick) throw Error("请先选择开发契约。");
    return this.pick();
  }
}

export function commissioned(task) {
  const walk=goal=>!!goal && (!!goal.commission || goal.also?.some(walk) || Object.values(goal.inputs||{}).some(source=>walk(source?.derive)));
  return [...task.goals||[],...task.constraints||[]].some(walk);
}

function compareOutput(step,candidate) {
  const messages=[];
  for (const check of step?.accept?.conditions||[]) {
    if (check.op!=="eq" || check.path[0]!=="result" || check.path[1]!=="value") continue;
    let value=candidate.value;
    for (const key of check.path.slice(2)) value=value?.[typeof key==="number"?key-1:key];
    if (JSON.stringify(value)!==JSON.stringify(check.value))
      messages.push(check.path.slice(2).join(" / ")+" 需要 "+JSON.stringify(check.value));
  }
  return messages;
}

export async function deliveries(parent,api,scope,task,refresh,run) {
  const jobs=(task.results||[]).filter(row=>row.value?.task?.kind==="model_task");
  if (!jobs.length || !api.has("get_model_task")) return;
  for (const row of jobs) {
    const ref=row.value.task;
    const box=stack(parent);
    try {
      const body=await api.call("get_model_task",{model_task:ref},scope);
      if (!parent.isConnected || !body.requester_is_caller) continue;
      const step=task.program.find(s=>s.tool==="worldloom_get_model_task" && s.arguments.model_task?.$step===row.id);
      tag(box,"strong",(step?.title||body.capability_id)+" · "+(stateTitle[body.status]||body.status));
      tag(box,"small",ref.id+(body.provider?" · "+body.provider.subject:""));
      if (body.review_note) tag(box,"p",body.review_note);
      if (body.result) detail(box,"已采纳的结果",body.result.value);
      if (!body.candidate) continue;
      const issues=compareOutput(step,body.candidate);
      for (const problem of issues) tag(box,"p",problem,"input-error");
      detail(box,"候选内容",body.candidate.value).open=true;
      if (!api.has("review_model_result")) continue;
      const advice=tag(tag(box,"label","处理意见"),"textarea");
      advice.rows=2;
      advice.value=issues.join("\n");
      const buttons=tag(box,"div",undefined,"compose-line");
      for (const [decision,title] of [["accept","采纳模型"],["revise","退回修改"],["reject","拒绝"]]) {
        if (decision==="accept" && issues.length) continue;
        button(buttons,title,()=>run(async()=>{
          const note=advice.value.trim();
          if (decision==="revise" && !note) throw Error("请给提供者说明需要修改的内容。");
          await api.call("review_model_result",{model_task:ref,candidate_id:body.candidate_id,decision,note},scope);
          await refresh();
        }),decision==="accept");
      }
    } catch (error) {
      if (box.isConnected) tag(box,"p",error.message,"input-error");
    }
  }
}

export function continueAfterResult(parent,task,checked=false) {
  const triggers=["worldloom_query_entity","worldloom_query_world","worldloom_get_world_runtime","worldloom_get_action_result","worldloom_evaluate_objective"];
  if (!task.program?.slice(task.results?.length||0).some(step=>step.tool==="worldloom_get_model_task" ||
      step.wait && step.tool==="worldloom_authoring_agent" && ["read_brief","offer_receipt"].includes(step.arguments?.op) ||
      task.scope?.instance && step.wait && triggers.includes(step.tool)) ||
      !["paused","waiting","blocked","planned"].includes(task.state)) return ()=>false;
  if (task.awaiting) {
    tag(parent,"p","自动续办已开启 · 满足条件后至多再执行 "+task.awaiting.remaining+" 步。","wl-hint");
    return ()=>true;
  }
  const label=tag(parent,"label",undefined,"compose-line");
  const box=tag(label,"input");
  box.type="checkbox";
  box.checked=checked;
  tag(label,"span","收到协作回复、计算结果或实例变化且满足条件时自动继续");
  return ()=>box.checked;
}

export function watchExecution(parent,api,scope,task,signal,complete,failed) {
  if (task.state==="waiting" && task.awaiting) {
    const status=tag(parent,"p",null,"wl-hint");
    const origin=task.awaiting.collaboration;
    status.textContent=origin?(origin.kind==="brief"?"等待需求变化 · ":"等待提议决定或编辑批次变化 · ")+origin.id:task.awaiting.instance?"等待实例变化 · "+task.awaiting.instance.id:"等待 "+task.awaiting.model_task.id+" · "+(stateTitle[task.dependency_status]||"待执行");
    const check=async()=>{
      if (!status.isConnected || signal?.aborted) return;
      try {
        const current=await api.call("get_task",{task:task.task_ref},scope);
        if (!status.isConnected || signal?.aborted) return;
        if (current.state!==task.state || current.dependency_status!==task.dependency_status ||
            current.dependency_candidate!==task.dependency_candidate ||
            current.execution_operation?.id!==task.execution_operation?.id || !current.awaiting) {
          if (parent.querySelector("textarea:focus,input:focus") || parent.closest("[inert]")) {
            status.textContent="任务有新进展，可刷新查看。";
          } else return await complete();
        }
        setTimeout(check,document.hidden?7200:2350);
      } catch (error) {if (status.isConnected && !signal?.aborted) failed(error);}
    };
    setTimeout(check,1800);
    return;
  }
  if (!["running","pausing","cancelling"].includes(task.state)) return;
  const area=stack(parent);
  const progress=tag(area,"progress");
  progress.setAttribute("aria-label","宿主执行进度");
  const phase=tag(area,"small","");
  const details=task.execution_operation?.id;
  if (details) tag(area,"small","操作 "+details);
  const view=record=>{
    const sample=record.progress;
    const count=Number(sample?.processed),n=Number(sample?.limit);
    if (n>0 && Number.isFinite(count)) {
      progress.max=n;
      progress.value=count;
    } else progress.removeAttribute("value");
    phase.textContent=[record.active_step,sample?.phase,n>0?count+" / "+n:null,
      "已完成 "+(record.results?.length||0)+" / "+record.program.length].filter(Boolean).join(" · ");
  };
  view(task);
  const alive=()=>!signal?.aborted && area.isConnected;
  const read=async()=>{
    if (!alive()) return;
    try {
      const record=await api.call("get_task",{task:task.task_ref},scope);
      if (!alive()) return;
      if (record.execution_operation?.id!==details || !["running","pausing","cancelling"].includes(record.state))
        return await complete();
      view(record);
      setTimeout(read,1200);
    } catch (error) {
      if (alive()) failed(error);
    }
  };
  setTimeout(read,450);
}

export async function showCommission(owner,doc,result) {
  const {api,scope}=await access(doc,owner.sourceSignal);
  const parent=document.getElementById("agent-plan");
  if (owner.doc!==doc) return;
  parent.hidden=false;
  const frame=stack(parent);
  const head=stack(frame);
  const body=stack(frame);
  const task=result.task.task_ref;
  const current=()=>frame.isConnected && owner.doc===doc;
  const run=async fn=>{
    if (!current() || frame.inert) return;
    frame.inert=true;
    try {await fn();}
    catch (error) {if (current()) owner.notice(error.message,true);}
    finally {frame.inert=false;}
  };
  for (const row of result.decisions||[])
    tag(head,"p",row.model+" · "+(row.action==="reuse"?"复用已有版本":row.action==="implement"?
      "扩展开发 · "+row.toolchain:row.action==="synthesize"?"从观测推导":"申请开发 · "+row.contract.resource.id));
  const refresh=async()=>{
    const record=await api.call("get_task",{task},scope);
    if (!current()) return;
    body.replaceChildren();
    tag(body,"strong",record.title+" · "+(stateTitle[record.state]||record.state));
    tag(body,"small",task.id+" · 在工具箱的「创作任务」中也可以继续。");
    if (record.problem) tag(body,"p",record.problem,"wl-hint");
    const list=tag(body,"ol");
    for (const [index,step] of record.program.entries())
      tag(list,"li",(record.results?.[index]?"已执行 · ":record.active_step===step.id?"当前 · ":"")+(step.title||step.id));
    if (result.monitor) {
      tag(body,"p",result.monitor.title+(result.monitor.when==="met"?" · 达成时提议":" · 未达成时提议"));
      const sample=record.results?.find(row=>row.id==="observe")?.value;
      if (sample) detail(body,"触发时的世界读数",sample);
    }
    const automatic=continueAfterResult(body,record,!!result.monitor);
    if (record.state==="review" && record.pending_result) {
      const pending=record.pending_result;
      const card=stack(body);
      const active=record.program.find(step=>step.id===pending.id);
      tag(card,"strong","等待审阅 · "+(active?.title||pending.id));
      if (active?.tool==="worldloom_register_model") {
        const ref=record.results?.find(item=>item.id===active.arguments.extension_task?.$step)?.value?.task;
        if (ref && api.has("get_extension",scope)) {
          const extension=await api.call("get_extension",{extension_task:ref},scope);
          if (!current()) return;
          detail(card,"接口和依赖",{inputs:extension.inputs,ports:extension.ports,dependencies:extension.dependencies,
            implementation_id:extension.implementation_id}).open=true;
          detail(card,"源码",extension.source_code);
          detail(card,"制品与契约结果",{artifact:extension.built_artifact_ref,stage:extension.stage,
            contracts:extension.test_inputs,diagnostics:extension.diagnostics});
        }
      }
      detail(card,pending.phase==="input"?"本次操作与输入":"待接收结果",pending).open=true;
      if (record.can_review) {
        const reason=tag(tag(card,"label","审阅意见"),"textarea");
        reason.rows=2;
        const decide=command=>run(async()=>{
          const note=reason.value.trim();
          if (command==="reject" && !note) throw Error("请写明需要修改的内容。");
          await api.call("control_task",{task,command,candidate_id:record.candidate_id,
            expected_plan_revision:record.plan_revision,...(note?{note}:{})},scope);
          await refresh();
        });
        button(card,pending.phase==="input"?"批准本次操作":"接收结果",()=>decide("approve"),true);
        button(card,"退回修改",()=>decide("reject"));
      }
    }
    const controls=tag(body,"div",undefined,"compose-line");
    const control=command=>run(async()=>{
      if (command==="cancel" && !window.confirm(result.monitor?"停止本次观察和建议任务？":"停止创作任务并撤回尚未完成的开发申请？")) return;
      owner.notice("正在处理委托…");
      await api.call("control_task",{task,expected_plan_revision:record.plan_revision,command,
        ...(["start","resume"].includes(command)?{background:true,continue_on_result:automatic(),...(result.monitor?{max_steps:2}:{})}:{})},scope,undefined,
        {progress:event=>{if (current()) owner.notice(event.message);}});
      await refresh();
    });
    if (record.state==="planned") button(controls,"开始任务",()=>control("start"),true);
    if (record.awaiting) button(controls,"暂停自动续办",()=>control("pause"));
    else if (["waiting","blocked","paused"].includes(record.state)) button(controls,"继续执行",()=>control("resume"),true);
    if (record.state==="running") button(controls,"暂停",()=>control("pause"));
    button(controls,"更新状态",()=>run(refresh));
    if (!["cancelled","completed","cancelling"].includes(record.state))
      button(controls,"取消任务",()=>control("cancel"));
    const offer=record.results?.find(row=>row.id==="offer"||row.id==="suggest")?.value?.offer;
    if (offer) {
      owner.notice("新提议已提交，可以查看并接手。");
      button(controls,"查看提议",()=>owner.inspect(offer),true);
      await owner.refresh();
    } else owner.notice("委托 "+task.id+" · "+(stateTitle[record.state]||record.state));
    watchExecution(body,api,scope,record,owner.sourceSignal,refresh,error=>owner.notice(error.message,true));
    if (current() && !["running","pausing","cancelling"].includes(record.state))
      await deliveries(body,api,scope,record,refresh,run);
  };
  await refresh();
}
