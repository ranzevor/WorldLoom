import {openWorkbench} from "./mcp-console.js";

const labels={policy_change:"策略修订",creator_proposal:"创作提议",model_result:"提供者结果",objective_title:"目标名称",objective_standard:"目标判据"};
const choices=Object.entries(labels);
const states={pending:"待处理",adopted:"已决定",withdrawn:"已撤回"};
function add(root,tag,text,cls) {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (cls) el.className=cls;
  root.append(el);
  return el;
}
const stack=p=>add(p,"div",null,"tool-stack");
const row=p=>add(p,"div",null,"compose-line");
const note=(p,t)=>add(p,"p",t,"wl-hint");
function input(p,text,value,items) {
  const label=add(p,"label",text);
  const el=add(label,items?"select":"input");
  if (items) el.replaceChildren(...items.map(([key,name])=>new Option(name,key)));
  el.value=value??"";
  return el;
}
function flag(p,text,value) {
  const el=add(add(p,"label",text),"input");
  el.type="checkbox";
  el.checked=value;
  return el;
}
function fold(p,title,value) {
  const box=add(p,"details",null,"tool-record");
  add(box,"summary",title);
  if (value!==undefined) add(box,"pre",JSON.stringify(value,null,2));
  return box;
}

export async function policyDesk(parent,context,signal) {
  const tools=await openWorkbench(signal);
  if (signal.aborted) return;
  if (!tools.has("list_change_candidates")) return note(parent,"当前身份没有策略读取权限。");
  const root=add(parent,"section",null,"tool-block mcp-console extension-workshop");
  const scopes=[["studio","工作台",tools.project]];
  const worlds=new Set();
  for (const instance of tools.scopes) {
    if (!instance.world_key) continue;
    const {project,world}=instance.scope;
    if (world && !worlds.has(world.id)) {
      worlds.add(world.id);
      scopes.push(["world:"+world.id,"世界 · "+world.id,{scope:{project,world}}]);
    }
    scopes.push(["instance:"+instance.world_key,"实例 · "+instance.world_key,instance]);
  }
  const current="instance:"+context.session.key;
  const area=input(root,"生效范围",scopes.some(([key])=>key===current)?current:"studio",scopes);
  const category=input(root,"变更类别","policy_change",choices);
  const phase=input(root,"候选状态","pending",[...Object.entries(states),["","全部"]]);
  const commands=row(root);
  const info=note(root,"");
  info.setAttribute("role","status");
  const rules=stack(root),queue=stack(root),detail=stack(root);
  let busy=false;
  const call=(name,args)=>tools.call(name,args,scopes.find(([id])=>id===area.value)[2]);
  const run=async fn=>{
    if (busy || signal.aborted) return;
    busy=root.inert=true;
    info.textContent="正在读取…";
    try {
      const message=await fn();
      info.textContent=message||"";
      info.className="wl-hint";
    } catch (error) {
      info.className="input-error";
      info.textContent=error.message;
    } finally {busy=root.inert=false;}
  };
  const button=(p,label,fn,primary=false)=>{
    const el=add(p,"button",label,primary?"btn btn-primary":"btn");
    el.type="button";
    el.onclick=()=>run(fn);
    return el;
  };
  async function show(candidate,revision) {
    const data=await call("get_change_candidate",{candidate,expected_candidate_revision:revision});
    detail.replaceChildren();
    const ids={candidate,expected_candidate_revision:data.revision};
    add(detail,"strong",candidate.id+" · 修订 "+data.revision);
    const parts=[];
    for (const part of data.parts) {
      const pane=stack(detail);
      const title=(labels[part.category]||part.category)+" · "+part.part_id;
      if (data.pending && tools.has("review_change")) parts.push([part.part_id,flag(pane,title,true)]);
      else add(pane,"strong",title);
      if (["objective_title","objective_standard"].includes(part.category)) {
        const field=part.category==="objective_title"?"title":"criteria";
        const before=part.source_baseline_value;
        if (before) fold(pane,"当前 · "+before.objective.version,before[field]).open=true;
        else note(pane,"首次设为有效目标");
        const after=part.proposed_value;
        fold(pane,"提议 · "+after.objective.version,after[field]).open=true;
        note(pane,"判据与名称作为一个版本共同生效。");
      } else {
        fold(pane,"原始内容",part.source_baseline_value);
        fold(pane,"候选内容",part.proposed_value).open=true;
      }
      note(pane,"计算用量 "+part.required_compute_budget+" · "+part.diff_digest);
    }
    if (data.adoption) fold(detail,"采用决定",data.adoption);
    for (const record of data.reviews||[]) {
      const card=fold(detail,(record.approved?"批准":"退回")+(record.revoked?" · 已撤回":"")+
        " · "+record.reviewer.subject+" · "+record.covered_part_ids.join("、"),record);
      if (tools.has("revoke_change_review") && !record.revoked)
        button(card,"撤回我的决定",async()=>{
          const reply=await call("revoke_change_review",{decision:record.decision_ref});
          await refresh();
          return reply.effective_scope==="pre_decision_revoked"?"已撤回。":"已记录撤回，原采用决定仍然有效。";
        });
    }
    if (!data.pending) return;
    if (parts.length) {
      const expiry=input(detail,"有效期至 · 留空无期限");
      expiry.type="datetime-local";
      expiry.step=1;
      const actions=row(detail);
      for (const approved of [false,true]) button(actions,approved?"批准所选项":"退回所选项",async()=>{
        const part_ids=parts.filter(([,pick])=>pick.checked).map(([id])=>id);
        if (!part_ids.length) throw Error("请选择审阅范围。");
        const expires_at=expiry.value?new Date(expiry.value).toISOString().replace(".000Z","Z"):undefined;
        await call("review_change",{...ids,part_ids,approved,expires_at});
        await show(candidate,revision);
        return approved?"已批准所选项。":"已退回所选项。";
      },approved);
    }
    const first=data.parts[0];
    const policy=first.proposed_policy_definition;
    const current=await call("resolve_adoption_policy",{category:first.category});
    if (!current.initialized && policy?.categories?.some(rule=>rule.category==="policy_change") &&
        tools.has("confirm_adoption_policy") && tools.has("initialize_adoption_policy")) {
      const content_id=policy.policy_ref.content_id;
      const explicit=flag(detail,"我已审阅并确认首项策略内容",false);
      button(detail,"确认并初始化",async()=>{
        if (!explicit.checked) throw Error("请先确认所选修订。");
        const receipt=await call("confirm_adoption_policy",{...ids,content_id,confirm:true});
        await call("initialize_adoption_policy",{...ids,confirmation:receipt.confirmation_ref});
        await refresh();
        return "首项策略已生效。";
      },true);
    } else if (tools.has("adopt_change")) {
      button(detail,policy?"采用此策略":first.category.startsWith("objective_")?"采用完整目标版本":"确认候选可接手",async()=>{
        const reply=await call("adopt_change",{...ids,expected_policy_revision:data.policy_revision,confirm:true});
        await refresh();
        return reply.activated?"目标已切换至 "+reply.objective.version:reply.awaiting?"已通过策略决定，等待原任务的接手决定。":"策略已生效。";
      },true);
    }
  }

  function edit(data) {
    const current=data.rule||{};
    const editor=stack(fold(rules,data.local?"修订当前规则":"编写采用规则"));
    const mode=input(editor,"采用方式",data.effective_mode||"manual_confirm",
      [["manual_confirm","独立审阅"],["auto_adopt","按策略自动决定"]]);
    const count=input(editor,"所需不同审阅人数",current.required_approvals||1);
    count.type="number";count.min=1;count.max=1024;
    const allow=flag(editor,"允许模型提出候选",current.allow_model_proposal!==false);
    const active=flag(editor,"采用时审阅人仍须拥有权限",true);
    const revoke=flag(editor,"决定前允许撤回审核",current.allow_review_revocation_before_decision!==false);
    const ceiling=input(editor,"单次上限 · 留空不限",current.single_budget_limit);
    const auto=input(editor,"自动决定上限 · 留空不限",current.auto_adopt_max_budget);
    const total=input(editor,"允许提议的预算上限 · 留空不限",current.max_allowed_budget);
    const inherited=data.local?.inherits_from||(!data.local?data.sources.at(-1):null);
    if (inherited) fold(editor,"继承来源",inherited);
    button(editor,"提交策略候选",async()=>{
      if (!count.checkValidity()) throw Error("请填写 1 到 1024 之间的审批人数。");
      const args={category:category.value,mode:mode.value,required_approvals:count.value,
        allow_model_proposal:allow.checked,require_current_role:active.checked,allow_revocation:revoke.checked,
        expected_policy_revision:data.policy_revision};
      for (const [key,field] of [["single_budget_limit",ceiling],["auto_adopt_max_budget",auto],["max_allowed_budget",total]]) {
        if (!field.value.trim()) continue;
        if (!/^[1-9]\d*$/.test(field.value.trim())) throw Error("预算上限应为正整数。");
        args[key]=field.value.trim();
      }
      if (inherited) args.inherits_from=inherited;
      const submitted=await call("propose_adoption_policy",args);
      phase.value="pending";
      await refresh();
      await show(submitted.candidate_ref,submitted.revision);
      return "策略候选已提交。";
    },true);
  }
  async function refresh(cursor) {
    const [data,page]=await Promise.all([
      call("resolve_adoption_policy",{category:category.value}),
      call("list_change_candidates",{limit:32,cursor,status:phase.value||undefined})
    ]);
    rules.replaceChildren();queue.replaceChildren();detail.replaceChildren();
    add(rules,"strong",labels[category.value]+" · 策略修订 "+data.policy_revision);
    if (data.status==="resolved") {
      note(rules,data.effective_mode==="manual_confirm"?"需要 "+data.rule.required_approvals+" 人审阅":"按策略自动决定");
      fold(rules,"生效条件和来源",data);
    } else if (!data.initialized) note(rules,"作者可在工作台范围配置首项策略修订规则。");
    else if (data.conflicts?.length) fold(rules,"范围冲突",data.conflicts).open=true;
    else note(rules,"当前范围未配置该类别策略。");
    if (tools.has("propose_adoption_policy") && (data.initialized||area.value==="studio"&&category.value==="policy_change"))
      edit(data);
    add(queue,"strong","本范围的候选");
    for (const item of page.candidates)
      button(queue,(labels[item.category]||item.category)+" · "+states[item.state]+" · "+item.candidate.id.slice(-12),
        ()=>show(item.candidate,item.revision));
    if (!page.candidates.length) note(queue,"此范围没有符合条件的候选。");
    if (page.next_cursor) button(queue,"下一页",()=>refresh(page.next_cursor));
    if (cursor) button(queue,"返回第一页",()=>refresh());
  }
  area.onchange=category.onchange=phase.onchange=()=>run(()=>refresh());
  button(commands,"刷新",()=>refresh());
  await run(()=>refresh());
}
