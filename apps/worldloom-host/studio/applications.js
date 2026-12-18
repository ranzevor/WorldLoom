import {PortSheet} from "./port-contract.js";
import {ActionInputs} from "/play/action-inputs.js";
import {openWorkbench} from "./mcp-console.js";

const modes={events:"事件",state:"状态",both:"事件与状态"};
function el(parent,tag,text,style) {
  const item=document.createElement(tag);
  if (text!=null) item.textContent=text;
  if (style) item.className=style;
  parent.append(item);
  return item;
}
const stack=p=>el(p,"div",null,"tool-stack");
const line=p=>el(p,"div",null,"compose-line");
const note=(p,t)=>el(p,"p",t,"wl-hint");
const text=(p,title,initial="")=>{
  const input=el(el(p,"label",title),"input");
  input.value=initial;
  return input;
};
function toggle(p,title,initial=false) {
  const label=el(p,"label");
  const input=el(label,"input");
  input.type="checkbox";input.checked=initial;
  label.append(title);
  return input;
}
function choose(p,title,options,initial) {
  const field=el(el(p,"label",title),"select");
  field.replaceChildren(...options.map(([value,label])=>new Option(label,value)));
  if (options.some(([id])=>id===initial)) field.value=initial;
  return field;
}
function panel(p,title,open=false) {
  const box=el(p,"details",null,"tool-record");
  box.open=open;
  el(box,"summary",title);
  return stack(box);
}
const show=(p,title,body)=>el(panel(p,title),"pre",JSON.stringify(body,null,2));
function whole(input) {
  const value=input.value.trim();
  if (!/^(0|[1-9]\d*)$/.test(value)) throw Error("请使用非负整数。");
  return value;
}

function applicationForm(p,desk) {
  const {button,call}=desk;
  const area=panel(p,"＋ 建立应用绑定");
  const id=text(area,"绑定标识");
  const app=text(area,"应用名称或编号");
  const version=text(area,"应用配置版本");
  const purpose=text(area,"使用目的");
  const advance=toggle(area,"允许应用触发世界推进");
  const act=toggle(area,"允许应用执行行动");
  const observe=panel(area,"推进结束时的观察权限");
  const view=choose(observe,"观察范围",[["actor","角色可见"],["author","可读取作者状态"]]);
  const bound=text(observe,"单次最多推进","1000");
  const budget=text(observe,"指定演化预算编号 · 可留空");
  const categories=[["entity","单个对象"],["entities","对象列表"],["neighbors","空间邻居"],["aggregate","分组统计"],["relations","关系"],
    ["route","关系寻路"],["status","状态"],["fields","属性"],["agents","自主角色"],["pending","持续行动"],
    ["cognition","认知"],["sample","连续场"]].map(([id,title])=>[id,toggle(observe,title)]);
  advance.onchange=()=>observe.parentElement.hidden=!advance.checked || !desk.scope.author;
  advance.onchange();
  const needs=stack(area);
  const rows=new Set();
  button(area,"声明依赖",()=>{
    const box=stack(needs);
    const kind=choose(box,"所需内容",[["field","公开或本人的属性"],["action","行动名称"],["role","角色标识"],
      ["view","作品视图"],["layer","连续场"],["model","计算模型标识或内容标识"],["package","世界包"],["clock","推进时钟"]]);
    const name=text(box,"标识");
    const attributes=stack(box);
    let inputs,signature;
    kind.onchange=()=>{
      attributes.replaceChildren();
      name.value=kind.value==="clock"?"step":"";
      name.disabled=kind.value==="clock";
      inputs={};signature=null;
      if (kind.value==="model") {
        inputs.version=text(attributes,"模型版本 · 可选");
        inputs.content_id=text(attributes,"精确内容标识 · 可选");
        const names=text(attributes,"模型端口名称 · 逗号分隔");
        signature=new PortSheet(attributes,()=>names.value.split(/[,，]/).map(id=>id.trim()).filter(Boolean),null,"所需的端口契约");
        names.onchange=()=>signature.refresh();
      }
      if (kind.value==="field") {
        inputs.type=choose(attributes,"属性类型",[["","不限"],["int","整数"],["real","小数"],["bool","开关"],["text","文字"]]);
        inputs.visibility=choose(attributes,"可见性",[["","不限"],["public","公开"],["affiliated","本人可见"]]);
        inputs.semantic=text(attributes,"属性语义 · 选填");
      }
      if (kind.value==="layer")
        inputs.projection=choose(attributes,"投影",[["","不限"],["plane","平面"],["sphere","球面"],["torus","环面"],["poincare","庞加莱圆盘"]]);
      if (["field","layer"].includes(kind.value)) inputs.unit=text(attributes,"单位 · 选填");
      if (kind.value==="package") inputs.content_id=text(attributes,"内容标识 · 选填");
    };
    kind.onchange();
    const collect=()=>{
      const requirement={kind:kind.value,id:name.value.trim()};
      if (!requirement.id) throw Error("请为每项应用依赖指定标识。");
      for (const [key,control] of Object.entries(inputs)) if (control.value) requirement[key]=control.value.trim();
      if (signature) Object.assign(requirement,signature.read());
      return requirement;
    };
    rows.add(collect);
    button(box,"移除依赖",()=>{rows.delete(collect);box.remove();});
  });
  button(area,"建立绑定",async()=>{
    const queries=categories.filter(([,check])=>check.checked).map(([id])=>id);
    let observation_policy;
    if (advance.checked && queries.length && desk.scope.author) {
      if (view.value!=="author" && queries.includes("agents")) throw Error("自主角色的决策信息需要作者视角。");
      const max_steps=Number(whole(bound));
      if (max_steps<1 || max_steps>100000) throw Error("推进上限应在 1 至 100000 之间。");
      observation_policy={queries,max_steps,view:view.value};
      if (budget.value.trim()) observation_policy.budget_ref={kind:"budget",authority:desk.scope.scope.project.authority,id:budget.value.trim()};
    }
    await call("create_application_binding",{binding_id:id.value.trim(),app_id:app.value.trim(),observation_policy,
      instance_id:desk.scope.world_key,app_config_version:version.value.trim(),purpose:purpose.value.trim(),
      can_trigger_advance:advance.checked,can_trigger_completion:act.checked,requirements:Array.from(rows,take=>take())});
    await desk.refresh();
    return "应用已绑定。";
  },true);
}

function subscriptionForm(p,desk,apps) {
  const {button,call}=desk;
  const area=panel(p,"＋ 新建订阅");
  const id=text(area,"订阅标识");
  const version=text(area,"投影视图版本");
  const app=choose(area,"使用应用绑定",[["","当前身份"],...apps.filter(entry=>entry.open)
    .map(entry=>[entry.binding_id,entry.app_id+" · "+entry.binding_id])]);
  const mode=choose(area,"接收内容",Object.entries(modes));
  const start=text(area,"开始位置","1");
  const out=toggle(area,"允许乱序确认");
  const hidden=desk.scope.author&&toggle(area,"读取作者视角与事件原因");
  button(area,"建立订阅",async()=>{
    await call("create_subscription",{subscription_id:id.value.trim(),view_version:version.value.trim(),
      app_binding_id:app.value||undefined,mode:mode.value,from_position:whole(start),allow_out_of_order_ack:out.checked,
      can_read_hidden_author_reason:Boolean(hidden?.checked)});
    await desk.refresh(id.value.trim());
    return "订阅已建立。";
  },true);
}

function subscription(p,desk,spec,focus) {
  const {call,button,has}=desk;
  const id=spec.subscription_id;
  const box=panel(p,id+" · "+modes[spec.mode],id===focus);
  note(box,[spec.view_version,spec.app_binding_id,spec.author?"作者视角":"参与者视角"].filter(Boolean).join(" · "));
  const meter=stack(box),commands=line(box),data=stack(box);
  let cursor=spec;
  const stats=next=>{
    cursor=next;
    meter.replaceChildren();
    note(meter,"连续处理到 "+next.continuous_ack_pos+" · 收到 "+next.transport_acked_pos+
      " · 已播放 "+next.playback_acked_pos+" · 已投递 "+next.delivered_through);
    if (next.holes?.length) note(meter,"等待处理的位置 "+next.holes.slice(0,20).join("、"));
    for (const channel of next.playback||[])
      note(meter,"媒体通道 "+channel.media_channel+" · 位置 "+channel.position+" · 片段 "+channel.segment+
        (channel.complete?" · 已结束":" · 可继续"));
  };
  stats(spec);
  const ack=async(position,stage,options={})=>{
    const next=await call("ack_subscription",{subscription_id:id,view_version:spec.view_version,
      ack_position:String(position),ack_stage:stage,state_revision:String(cursor.delivered_revision),
      network_seq:String(BigInt(cursor.last_network_seq)+1n),...options});
    stats(next);
    return "已更新消费进度。";
  };
  const receive=async({rebase=false,from_position,state_cursor}={})=>{
    const reply=await call("read_subscription",{subscription_id:id,limit:64,view_version:spec.view_version,
      from_position,state_cursor,rebase});
    stats(reply.cursor);
    data.replaceChildren();
    if (reply.has_event_gap) note(data,"缺失位置 "+reply.missing_from+" 至 "+reply.missing_to+"，可从当前状态重新对齐。");
    if (reply.state) {
      show(data,"世界时间 "+reply.state.world_time+" · 状态修订 "+reply.state.revision,reply.state);
      if (reply.state_cursor) button(data,"继续读取状态",()=>receive({state_cursor:reply.state_cursor,rebase}));
      else if ((spec.mode==="state"||rebase) && reply.aligned_position>0 && has("ack_subscription"))
        button(data,"确认已处理对齐状态",()=>ack(reply.aligned_position,"applied",{cumulative:true}));
    }
    if (!reply.state && !reply.has_event_gap && !reply.events.length) note(data,"没有新事件。");
    if (reply.events.length && has("ack_subscription")) {
      const last=reply.events.at(-1).position;
      const group=line(data);
      button(group,"确认收到本页",()=>ack(last,"transport"));
      button(group,"累计确认到 "+last,()=>ack(last,"applied",{cumulative:true}));
    }
    for (const item of reply.events) {
      const entry=panel(data,item.position+" · "+(item.visible_summary||"未知事件"));
      note(entry,"修订 "+item.revision+(item.prior_position?" · 原事件 "+item.prior_position:""));
      if (item.hidden_author_reason) note(entry,item.hidden_author_reason);
      if (item.event) show(entry,"事件详情",item.event);
      if (has("ack_subscription")) {
        button(entry,"确认已处理",()=>ack(item.position,"applied"));
        const media=panel(entry,"媒体进度");
        const channel=text(media,"通道 · 0 至 255","0"),segment=text(media,"已播放片段","0");
        const reset=toggle(media,"从头重新播放"),complete=toggle(media,"本条播放完毕");
        button(media,"记录播放位置",()=>ack(item.position,"playback",{media_channel:whole(channel),
          segment:whole(segment),complete:complete.checked,restart:reset.checked}));
      }
      if (item.knowledge==="UNKNOWN" && has("reveal_subscription")) {
        const reveal=panel(entry,"公开说明");
        const value=text(reveal,"参与者可见的说明");
        button(reveal,"公开这条说明",async()=>{
          if (!window.confirm("公开事件 "+item.position+" 的说明？")) return;
          const answer=await call("reveal_subscription",{position:String(item.position),visible_summary:value.value.trim(),confirm:true});
          return "说明已发布到位置 "+answer.position;
        });
      }
    }
    if (reply.events.length && reply.next_position<=reply.latest_position)
      button(data,"下一页事件",()=>receive({from_position:String(reply.next_position)}));
  };
  button(commands,"从断点读取",()=>receive(),true);
  if (spec.mode!=="state") button(commands,"读取当前状态",()=>receive({rebase:true}));
  if (has("close_subscription")) button(commands,"关闭订阅",async()=>{
    if (!window.confirm("关闭「"+id+"」并释放其游标？")) return;
    await call("close_subscription",{subscription_id:id});
    await desk.refresh();
    return "订阅已关闭。";
  });
}

function taskArguments(box,desk,revision,form) {
  const area=stack(box);
  const fields=stack(area);
  const ports=stack(area);
  const links=new Map();
  let source;
  function clear() {
    for (const row of form.controls) row.input.disabled=false;
    links.clear();
    source=null;
    ports.replaceChildren();
  }
  function bind(entry,choices) {
    clear();
    if (!entry) return;
    source=entry;
    const options=[["","手动填写"],...Object.entries(entry.readings).map(([id,value])=>[id,id+" · "+value])];
    for (const row of choices) {
      const port=choose(ports,row.label||row.id,options);
      const input=form.controls.find(c=>c.id===row.id)?.input;
      if (input) {
        links.set(row.id,port);
        port.onchange=()=>{input.disabled=!!port.value;};
      }
    }
  }
  return {
    show(choices) {
      fields.replaceChildren();
      clear();
      const numeric=choices?.filter(port=>["int","real"].includes(port.kind));
      if (!numeric?.length) return;
      desk.button(fields,"从同一世界修订的联合求值中取数",async()=>{
        const jobs=[];
        let cursor;
        do {
          const page=await desk.call("list_tasks",{status:"completed",limit:128,...(cursor?{cursor}:{})});
          for (const entry of page.tasks) if (entry.readings && entry.evaluation_boundary?.revision===String(revision))
            jobs.push(entry);
          cursor=page.next_cursor;
        } while (cursor);
        if (!jobs.length) return "当前世界修订没有可用的联合求值任务。";
        fields.replaceChildren();
        const selected=choose(fields,"已收敛的任务",[["","不使用"],...jobs.map((entry,i)=>[String(i),entry.title+" · "+entry.task_ref.id])]);
        selected.onchange=()=>bind(selected.value?jobs[Number(selected.value)]:null,numeric);
        note(fields,"将读数分配给参数，其余参数仍由你填写。");
      });
    },
    read() {
      const mapped=Object.fromEntries(Array.from(links,([key,port])=>[key,port.value]).filter(([,value])=>value));
      if (!source || !Object.keys(mapped).length) return null;
      return {task:source.task_ref,expected_plan_revision:source.plan_revision,
        completion_id:source.completion_id,ports:mapped};
    }
  };
}

function controlDesk(parent,desk,bindings) {
  const {has,button,call}=desk;
  const titles={exclusive:"独占",collaborative:"提议与确认",priority:"优先裁定"};
  const split=s=>s.value.split(/[，,\n]/).map(v=>v.trim()).filter(Boolean);
  const root=panel(parent,"对象控制与行动交接 · "+bindings.length);
  note(root,"角色席位由作品的参与规则管理。这里管理通过世界接口行动的对象。");
  const list=stack(root),body=stack(root);
  const render=async actor_id=>{
    const scope={actor_id};
    const data=await call("get_control_binding",scope);
    const current=data.binding;
    body.replaceChildren();
    el(body,"h4","对象 #"+actor_id+" · 世界修订 "+data.world_revision);
    if (current) {
      note(body,titles[current.mode]+" · 控制修订 "+current.binding_revision+(data.expired?" · 已到期":""));
      show(body,"绑定和行动范围",current);
    } else note(body,"当前没有控制绑定。");
    const state={actor_id,world_revision:data.world_revision,binding_id:data.binding_id,
      binding_revision:current?.binding_revision};
    if (current && has("list_control_intents") && current.mode!=="exclusive") {
      const queue=await call("list_control_intents",scope);
      const rows=panel(body,"待裁定 · "+queue.intents.length,true);
      for (const intent of queue.intents) {
        const line=stack(rows);
        note(line,(intent.own?"由我提交":intent.source||"提议")+(intent.first?" · 优先处理":"")+
          (intent.authorized?"":" · 已无行动权限"));
        el(line,"pre",JSON.stringify(intent.action,null,2));
        if (!has("decide_control_intent")) continue;
        const decide=async decision=>{
          const answer=await call("decide_control_intent",{...state,intent_id:intent.intent_id,decision});
          await render(actor_id);
          return decision==="execute"?"已采用行动 #"+answer.action_id+" · 修订 "+answer.result_revision:
            decision==="withdraw"?"已撤回。":"已拒绝。";
        };
        if (intent.own) button(line,"撤回",()=>decide("withdraw"));
        if (data.can_decide) {
          if (intent.first && intent.authorized && !data.expired)
            button(line,"执行此行动",()=>decide("execute"),true);
          button(line,"拒绝",()=>decide("reject"));
        }
      }
    }
    const direct=current?.mode==="exclusive" && data.can_decide && has("submit_action");
    const proposal=data.can_propose && has("propose_control_intent");
    if (!data.expired && current && (proposal||direct)) {
      const send=async action=>{
        if (direct) {
          const world={resource:desk.scope.scope.world,revision:data.world_revision};
          const input={world,actor_entity:actor_id,rule_id:action.rule_id};
          if (action.target) input.target_entity=action.target;
          if (action.parameters!=null) input.parameters=action.parameters;
          if (action.from_task) input.from_task=action.from_task;
          if (action.cancel_action) Object.assign(input,{action_id:action.cancel_action,command:"cancel"});
          const ref={resource:{authority:world.resource.authority,kind:"control_binding",id:data.binding_id},
            revision:current.binding_revision};
          const answer=await desk.authorized(action.cancel_action?"advance_action":"submit_action",input,ref);
          await render(actor_id);
          show(body,"行动结果",answer);
          return "已提交行动。";
        }
        await call("propose_control_intent",{...state,action});
        await render(actor_id);
        return "行动意图已提交。";
      };
      const box=panel(body,direct?"提交行动":"提出行动意图",true);
      const rules=data.actions||[];
      const rule=rules.length?choose(box,"行动",rules.map(item=>[item.rule_id,item.title+" · #"+item.rule_id])):
        current.rule_ids.length?choose(box,"行动编号",current.rule_ids.map(id=>[id,"#"+id])):text(box,"行动编号");
      const target=text(box,"目标对象编号 · 按行动填写");
      const argument=text(box,"整数参数 · 按行动填写");
      const named=new ActionInputs();
      box.append(named.root);
      const delivery=direct && has("list_tasks",desk.scope) && has("request_model_task",desk.scope)?
        taskArguments(box,desk,data.world_revision,named):null;
      const spec=()=>rules.find(item=>String(item.rule_id)===rule.value);
      rule.onchange=()=>{
        const current=spec();
        argument.value="";
        argument.parentElement.hidden=!!current && !current.integer;
        target.parentElement.hidden=!!current && !current.target;
        if (target.parentElement.hidden) target.value="";
        named.show(current?.arguments);
        delivery?.show(current?.arguments);
      };
      rule.onchange();
      button(box,direct?"执行":"提交提议",async()=>{
        const action={rule_id:whole(rule)};
        if (target.value.trim()) action.target=whole(target);
        if (spec()?.arguments?.length) {
          const job=delivery?.read();
          if (job) action.from_task=job;
          action.parameters=named.read(job?.ports);
        }
        else if (argument.value.trim()) {
          if (!/^-?(0|[1-9]\d*)$/.test(argument.value.trim())) throw Error("请填写整数参数。");
          action.parameters=argument.value.trim();
        }
        return send(action);
      });
      for (const pending of data.pending||[]) if (pending.cancellable && (proposal || has("advance_action")))
        button(box,(direct?"取消":"提议取消")+"「"+pending.title+"」 #"+pending.action_id,()=>send(direct?
          {rule_id:pending.rule_id,cancel_action:pending.action_id}:{cancel_action:pending.action_id}));
    }
    if (!has("plan_control_change")) return;
    const editor=panel(body,current?"交接控制":"建立控制绑定",!current);
    const mode=choose(editor,"控制方式",Object.entries(titles),current?.mode);
    const controller=text(editor,"执行或裁定人身份",current?.controller_id);
    const author=text(editor,"提议人身份",current?.proposer_id);
    const order=text(editor,"提议人优先顺序 · 逗号分隔",current?.priority_order?.join(", "));
    const rules=text(editor,"允许的行动编号 · 留空允许全部",current?.rule_ids.join(", "));
    const until=text(editor,"截至世界时刻 · 可留空",current?.until);
    const pending=choose(editor,"进行中的行动",[["wait","等待原行动结束"],["transfer","按原条款继续并移交控制"]]);
    mode.onchange=()=>{
      author.parentElement.hidden=mode.value!=="collaborative";
      order.parentElement.hidden=mode.value!=="priority";
    };
    mode.onchange();
    const approval=stack(editor);
    editor.addEventListener("input",()=>approval.replaceChildren());
    const plan=async release=>{
      approval.replaceChildren();
      const values={actor_id,release,in_flight:pending.value};
      if (!release) {
        Object.assign(values,{mode:mode.value,new_controller_id:controller.value.trim()});
        if (mode.value==="collaborative") values.proposer_id=author.value.trim();
        if (mode.value==="priority") values.priority_order=split(order);
        if (rules.value.trim()) values.rule_ids=split(rules);
        if (until.value.trim()) values.until=whole(until);
      }
      const change=await call("plan_control_change",values);
      note(approval,"控制修订 "+change.revision+" · 世界修订 "+change.world_revision);
      if (change.next) show(approval,"新绑定",change.next);
      if (change.pending.length) show(approval,"在途行动与已预约资源",change.pending);
      if (change.discarded_intents.length) show(approval,"将失效的意图",change.discarded_intents);
      if (!change.applicable) return "原行动仍在执行。";
      if (has("apply_control_change")) button(approval,release?"确认释放控制":"确认采用绑定",async()=>{
        await call("apply_control_change",{...values,plan_id:change.plan_id,expected_binding_id:change.binding_id});
        await desk.refresh();
        return release?"已释放控制。":"已采用新的控制绑定。";
      },true);
    };
    button(editor,"查看交接影响",()=>plan(false));
    if (current) button(editor,"规划释放控制",()=>plan(true));
  };
  for (const item of bindings)
    button(list,"#"+item.actor_id+" · "+titles[item.mode]+" · r"+item.binding_revision+(item.expired?" · 已到期":""),()=>render(item.actor_id));
  if (has("plan_control_change")) {
    const actor=text(list,"对象编号");
    button(list,"查看对象",()=>render(whole(actor)));
  }
}

export async function applicationDesk(parent,context,signal) {
  const tools=await openWorkbench(signal);
  if (signal.aborted) return;
  const scopes=tools.scopes.filter(s=>s.world_key);
  if (!scopes.length) return note(parent,"没有可访问的运行实例。");
  const root=el(parent,"section",null,"tool-block mcp-console extension-workshop");
  const selection=choose(root,"实例",scopes.map(s=>[s.world_key,s.title+" · "+s.world_key]),context.session.key);
  const status=note(root,"");
  status.setAttribute("role","status");
  const area=stack(root);
  const run=async fn=>{
    if (root.inert || signal.aborted) return;
    root.inert=true;
    status.textContent="正在处理…";
    try {
      const value=await fn();
      status.className="wl-hint";
      status.textContent=typeof value==="string"?value:"";
    } catch (error) {status.className="input-error";status.textContent=error.message;}
    finally {root.inert=false;}
  };
  const desk={
    has:tools.has,
    call:(name,input)=>tools.call(name,input,desk.scope),
    authorized:(name,input,ref)=>tools.call(name,input,desk.scope,undefined,{expected:[ref]}),
    button(p,title,fn,primary=false) {
      const btn=el(p,"button",title,primary?"btn btn-primary":"btn");
      btn.type="button";btn.onclick=()=>run(fn);
    },
    async refresh(focus) {
      desk.scope=scopes.find(s=>s.world_key===selection.value);
      const [apps,subs,bindings]=await Promise.all(["list_application_bindings","list_subscriptions","list_control_bindings"].map(name=>
        tools.has(name)?tools.entries(name,desk.scope):[]));
      area.replaceChildren();
      desk.button(area,"刷新",()=>desk.refresh());
      if (tools.has("get_control_binding")) controlDesk(area,desk,bindings);
      if (tools.has("create_application_binding")) applicationForm(area,desk);
      for (const item of apps) {
        const box=panel(area,item.app_id+" · "+item.binding_id+(item.open?"":" · 已关闭"));
        note(box,item.app_config_version+" · "+item.purpose);
        if (item.requirements?.length) show(box,"应用依赖",item.requirements);
        if (item.observation_policy) show(box,"推进后的观察权限",item.observation_policy);
        if (item.open&&tools.has("close_application_binding")) desk.button(box,"关闭绑定",async()=>{
          if (!window.confirm("关闭此绑定及其关联订阅？")) return;
          await desk.call("close_application_binding",{binding_id:item.binding_id});
          await desk.refresh();
          return "已关闭绑定和相关订阅。";
        });
      }
      if (tools.has("create_subscription")) subscriptionForm(area,desk,apps);
      if (!subs.length) note(area,"当前身份在此实例没有订阅。");
      for (const item of subs) subscription(area,desk,item,focus);
    }
  };
  selection.onchange=()=>run(()=>desk.refresh());
  await run(()=>desk.refresh());
}
