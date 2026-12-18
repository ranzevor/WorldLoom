import {rpcHeaders,rpcMessage,rpcReply} from "./mcp-transport.js";
const $ = id => document.getElementById(id);
const requestId = () => crypto.randomUUID?.() ?? Date.now().toString(36) + Math.random().toString(36).slice(2);

// Only the human confirmation button uses the control endpoint. Everything
// the agent can do itself uses the same player-scoped MCP tool as external clients.
async function invoke(session, op, args = {}, signal,progress) {
  const id = requestId();
  const body = {op,world_key:session.world,...args};
  const human = !args.mode && ["sample","recall","route"].includes(op);
  const confirm = ["takeover","grant_pass","current_pass","revoke_pass"].includes(op) || human;
  const stream=Boolean(progress && !confirm);
  const rpc=confirm?null:rpcMessage("tools/call",{name:"worldloom_play_agent",arguments:body},id);
  if (stream) rpc.params._meta.progressToken=id;
  let response,data;
  const send=(url,input,options={},streaming=false)=>fetch(url,{
    method:"POST",headers:{"Content-Type":"application/json",Authorization:"Bearer "+session.token,
      ...(url==="/mcp"?rpcHeaders(streaming):{})},body:JSON.stringify(input),credentials:"omit",redirect:"error",...options});
  const cancel=()=>send("/mcp",rpcMessage("notifications/cancelled",{requestId:id}),{keepalive:true}).catch(()=>{});
  const cancellable=!human && ["plan","act","sample","route"].includes(op);
  if (cancellable) signal?.addEventListener("abort",cancel,{once:true});
  try {
    response=await send(human?"/api/v1/play/blueprint":confirm?"/api/v1/play/control":"/mcp",confirm?body:rpc,
      {signal,keepalive:op==="release" || op==="cancel" || op==="pause"},stream);
    data=confirm?await response.json():await rpcReply(response,rpc,progress);
  } catch {
    if (op==="act") {
      const problem=new Error("行动回执未返回。");
      problem.readReceipt=true;
      throw problem;
    }
    throw new Error(signal?.aborted?"请求已中止。":"连接中断，请重试。");
  } finally {if (cancellable) signal?.removeEventListener("abort",cancel);}
  if (!confirm && data.id !== id) throw new Error("队友响应不匹配，请重新连接。");
  const result = confirm ? data : data.result?.structuredContent;
  if (!response.ok || data.result?.isError || !result?.ok)
    throw new Error(result?.error || data.error?.message || data.error || "游玩助手暂时不可用。");
  if (result.world_key && result.world_key !== session.world) throw new Error("当前世界已变化。");
  return result;
}

export class PlayAgent {
  constructor(game) {
    this.game = game;
    this.toast = game.toast;
    this.panel = $("play-agent");
    this.trigger = $("btn-play-agent");
    this.confirm = $("agent-consent");
    this.job = null;
    this.session = null;
    this.bind();
  }

  get open() { return !this.panel.hidden; }

  observe(op,args,signal) {
    if (!["recall","sample","route"].includes(op)) throw Error("请选择记忆或图层读数");
    const scope={world:this.game.key,token:this.game.player.token};
    if (args.mode==="takeover") args={...args,lease_id:this.session?.lease||""};
    return invoke(scope,op,args,signal);
  }
  get controlling() { return Boolean(this.session?.lease || this.session?.releasing || this.job?.op === "takeover"); }

  bind() {
    const on = (id,event,fn) => $(id).addEventListener(event,fn,{signal:this.game.signal});
    $("agent-pass-address").value=new URL("/mcp",location.href).href;
    on("agent-pass","toggle",()=>{
      if ($("agent-pass").open) this.managePass("current_pass");
      else this.clearKey();
    });
    on("agent-pass-new","submit",event=>{event.preventDefault();this.managePass("grant_pass");});
    on("agent-pass-revoke","click",()=>this.managePass("revoke_pass"));
    on("agent-pass-refresh","click",()=>this.managePass("current_pass"));
    on("agent-pass-dismiss","click",()=>this.clearKey());
    on("agent-pass-copy","click",async()=>{
      const field=$("agent-pass-key");
      const key=field.value;
      if (!key) return;
      try {
        await navigator.clipboard.writeText(key);
        if (field.value===key) $("agent-pass-copy").textContent="已复制";
      } catch {
        if (field.value!==key) return;
        field.type="text";field.focus();field.select();
        field.onblur=()=>{field.type="password";};
      }
    });
    this.game.signal.addEventListener("abort",()=>{
      clearTimeout(this.grantTimer);
      this.passRequest=this.grant=null;
      this.clearKey();
    },{once:true});
    on("btn-play-agent","click",() => this.toggle());
    on("btn-agent-close","click",() => this.close());
    on("btn-agent-retry","click",() => this.refresh());
    on("btn-agent-refresh","click",() => this.refresh());
    on("btn-agent-cancel","click",() => this.cancel());
    on("agent-delegate","click",()=>this.delegate());
    on("agent-pause","click",()=>this.assignment("pause"));
    on("agent-resume","click",()=>this.assignment("resume"));
    on("agent-end","click",()=>this.assignment("cancel"));
    on("agent-remaining","click",()=>this.assignment("assignment"));
    on("agent-history","toggle",()=>{if ($("agent-history").open) this.history();});
    on("btn-agent-reclaim","click",() => this.reclaim());
    on("btn-agent-takeover","click",() => {
      if (this.controlling) return this.reclaim();
      if (this.session?.data?.connection_id && !this.job) this.confirm.showModal();
    });
    on("btn-agent-confirm","click",e => {
      e.preventDefault();
      this.confirm.close();
      const connection_id = this.session?.data?.connection_id;
      if (this.open && connection_id && !this.controlling)
        this.execute("takeover",{mode:"takeover",confirm:true,connection_id});
    });
  }

  connect(actor) {
    this.disconnect();
    this.session = {world:this.game.key,token:this.game.player.token,actor,lease:"",data:null};
    this.trigger.hidden = false;
    this.render();
  }

  disconnect() {
    this.suspend();
    clearTimeout(this.timer);
    this.passIdentity=this.passRequest=null;
    $("agent-pass-fields").disabled=false;
    $("agent-pass").open=false;
    $("agent-pass-new").reset();
    $("agent-pass-notice").textContent="";
    this.showPass(null);
    this.session=null;
    this.adjusting=this.readingHistory=null;
    this.receiptOwner="";
    $("agent-receipts").replaceChildren();
    $("agent-history").open=false;
    $("agent-pending-goals").replaceChildren();
    this.trigger.hidden = true;
    this.trigger.classList.remove("active");
    this.panel.classList.remove("takeover");
    $("btn-agent-reclaim").hidden = true;
    $("btn-agent-retry").hidden = true;
    $("agent-name").textContent = $("agent-position").textContent = "";
    this.notice("");
  }

  // Hand back control on focus loss, navigation or leaving the game canvas.
  // A closed socket also ends the lease at the host, even on abrupt exit.
  suspend() {
    this.close();
    if (this.controlling) this.reclaim();
    else if (this.session?.data?.delegation?.active) this.assignment("pause",true);
    else this.cancel(true);
  }

  toggle() {
    if (!this.session) return;
    if (this.open) return this.close();
    this.panel.hidden = false;
    this.panel.querySelector(".agent-body").scrollTop = 0;
    this.trigger.setAttribute("aria-expanded","true");
    this.game.agentViewChanged?.();
    this.render();
    this.refresh();
    $("btn-agent-close").focus({preventScroll:true});
  }

  close() {
    if (this.confirm.open) this.confirm.close();
    $("agent-pass").open=false;
    this.clearKey();
    if (!this.open) return;
    if (this.panel.contains(document.activeElement)) document.activeElement.blur();
    this.panel.hidden = true;
    this.trigger.setAttribute("aria-expanded","false");
    this.game.agentViewChanged?.();
    this.schedule();
  }

  escape() {
    if (this.confirm.open) {
      this.confirm.close();
      return true;
    }
    if (this.controlling) {
      this.reclaim();
      this.close();
      return true;
    }
    if (!this.open) return false;
    this.close();
    return true;
  }

  schedule() {
    clearTimeout(this.timer);
    const session = this.session;
    if (!session || this.job || session.refresh || session.releasing) return;
    if (this.open || session.lease || session.data?.delegation?.active)
      this.timer=setTimeout(()=>this.refresh(),session.data?.delegation?.active ? 1200 : 3000);
  }

  notice(message="",failed=false) {
    const region=$("play-agent-notice");
    region.textContent=message||"";
    region.classList.toggle("error-text",Boolean(failed));
  }

  setLease(session,lease) {
    if (this.session!==session || session.lease===lease) return;
    session.lease=lease;
    session.queue=[];
    session.queueActor=null;
    this.game.controlChanged?.();
    this.game.agentViewChanged?.();
  }

  receive(session,result) {
    if (this.session!==session || !result || session.releasing) return;
    const identity=this.actorId(result);
    if (identity!=null && String(identity)!==String(session.actor)) {
      this.disconnect();
      this.game.schedule?.(0);
      return;
    }
    if (session.lease && (result.takeover===false || (result.lease_id && result.lease_id!==session.lease))) {
      this.setLease(session,"");
      this.notice("原接管授权已结束。");
    }
    const previous=session.data?.delegation;
    session.data=result;
    session.updatedAt=performance.now();
    session.unavailable=false;
    $("btn-agent-retry").hidden=true;
    if (previous?.active && result.delegation && previous.request_id===result.delegation.request_id &&
        !result.delegation.active && !this.job) {
      const task=result.delegation;
      const summary=task.summary||"委托状态已更新。";
      this.notice(summary,task.state==="blocked");
      if (!this.open && task.state!=="paused") this.toast(summary,task.state==="blocked");
    }
    this.render();
  }

  async refresh() {
    const session=this.session;
    if (!session || this.job || this.adjusting || session.releasing || this.game.signal.aborted) return;
    const request=session.refresh={};
    clearTimeout(this.timer);
    const first=!session.data;
    const recovering=session.unavailable;
    if (first) this.notice("正在读取玩家和队友状态…");
    const mode=session.lease?{mode:"takeover",lease_id:session.lease}:{mode:"companion"};
    if (this.range?.query) mode.query=this.range.query;
    $("btn-agent-refresh").disabled=true;
    const current=()=>this.session===session && session.refresh===request && !session.releasing && !this.game.signal.aborted;
    try {
      const status=await invoke(session,"status",mode,AbortSignal.any([this.game.signal,AbortSignal.timeout(12000)]));
      if (!current()) return;
      if (first || recovering) this.notice("");
      this.receive(session,status);
      if (current() && status.running && !status.delegation?.active)
        this.notice("正在执行 · 已完成 "+(status.running.steps||0)+" 步");
    } catch(error) {
      if (!current()) return;
      session.unavailable=true;
      this.notice(error.message,true);
      $("btn-agent-retry").hidden=false;
      if (session.lease) this.reclaim();
    } finally {
      if (this.session===session && session.refresh===request) {
        session.refresh=null;
        this.render();
        this.schedule();
      }
    }
  }

  render() {
    const session=this.session;
    if (!session) return;
    const state=session.data;
    const controlled=!!session.lease;
    const granting=this.job?.op==="takeover" || Boolean(session.releasing);
    const delegated=!!state?.delegation?.active;
    const remote=!!state?.running && !this.job;
    const busy=!!(this.job || this.adjusting || granting || this.game.pending || delegated || remote || session.unavailable);
    const actor=controlled?state?.player:state?.companion;
    const active=controlled || granting;
    const title=session.releasing?"收回控制中":granting?"正在接管":controlled?"AI 控制中":this.companionTitle;
    this.trigger.querySelector("span").textContent=title;
    this.trigger.title=title+" [P]";
    this.trigger.classList.toggle("active",active||delegated);
    this.panel.classList.toggle("takeover",active);
    $("play-agent-heading").textContent=title;
    $("agent-actor").hidden=!actor;
    const control=$("btn-agent-takeover");
    control.hidden=!active && (!state?.player || !this.canTakeover(state));
    control.disabled=granting || (!controlled && (busy || !state?.connection_id || !!state?.takeover));
    control.querySelector("span").textContent=active?"收回我的角色":"让 AI 接管我的角色";
    $("btn-agent-reclaim").hidden=!active;
    $("btn-agent-reclaim").disabled=!!session.releasing;
    const stop=$("btn-agent-cancel");
    stop.hidden=!(delegated || remote || ["plan","act","delegate"].includes(this.job?.op));
    stop.disabled=!!this.adjusting || !!session.releasing;
    stop.textContent=delegated?"停止委托":"取消任务";
    $("btn-agent-refresh").disabled=!!(this.job || this.adjusting || session.refresh || session.releasing);
    this.renderPass(state?.companion);
    this.renderDelegation(session,actor,busy);
    this.renderActor({session,state,actor,controlled,granting,busy});
  }

  clearKey() {
    $("agent-pass-key").type="password";
    $("agent-pass-key").value="";
    $("agent-pass-value").hidden=true;
    $("agent-pass-copy").textContent="复制密钥";
  }

  showPass(pass,key) {
    this.clearKey();
    this.grant=pass;
    clearTimeout(this.grantTimer);
    $("agent-pass-new").hidden=!!pass;
    $("agent-pass-revoke").hidden=!pass;
    const status=$("agent-pass-info");
    if (!pass) {
      $("agent-pass-summary").textContent="连接外部队友";
      status.textContent=this.session?.data?.companion?"此授权仅用于当前队友。":"请先邀请队友。";
      return;
    }
    $("agent-pass-summary").textContent="外部队友 · "+pass.label;
    if (key) {
      $("agent-pass-key").value=key;
      $("agent-pass-value").hidden=false;
    }
    const expires=Date.now()+Number(pass.seconds)*1000;
    const tick=()=>{
      const left=Math.ceil((expires-Date.now())/1000);
      if (this.grant!==pass || !this.session) return;
      if (left<=0) {
        this.showPass(null);
        status.textContent="授权已到期。";
        return;
      }
      status.textContent=(pass.role_id||"对象 #"+pass.actor_id)+" · "+(pass.access==="act"?"可规划和行动":"观察和规划")+
        " · 剩余 "+Math.floor(left/60)+" 分 "+left%60+" 秒";
      this.grantTimer=setTimeout(tick,1000);
    };
    tick();
  }

  renderPass(companion) {
    const identity=companion?String(companion.actor_id||companion.id)+"/"+(companion.role_id||""):"";
    if (this.passIdentity!==identity) {
      this.passIdentity=identity;
      this.showPass(null);
      if ($("agent-pass").open && this.session) this.managePass("current_pass");
    }
    $("agent-pass-grant").disabled=!identity || !!this.passRequest;
  }

  async managePass(op) {
    const session=this.session;
    if (!session || this.passRequest) return;
    const acting=session.data?.companion;
    const identity=this.passIdentity;
    const token=this.passRequest={};
    const form=$("agent-pass-fields"),notice=$("agent-pass-notice");
    form.disabled=true;
    notice.textContent="";
    const args={};
    try {
      if (op==="grant_pass") {
        if (!acting || !$("agent-pass-new").reportValidity()) return;
        const bytes=crypto.getRandomValues(new Uint8Array(32));
        args.pass_key="wlca1-"+Array.from(bytes,b=>b.toString(16).padStart(2,"0")).join("");
        args.label=$("agent-pass-name").value.trim();
        args.access=$("agent-pass-access").value;
        args.seconds=Number($("agent-pass-minutes").value)*60;
        args.role_id=acting.role_id||"";
        args.actor_id=String(acting.actor_id||acting.id);
      } else if (op==="revoke_pass") {
        if (!this.grant) return;
        args.pass_id=this.grant.id;
      }
      const answer=await invoke(session,op,args,this.game.signal);
      if (this.session!==session || this.passRequest!==token) return;
      if (this.passIdentity!==identity) {this.showPass(null);return;}
      this.showPass(answer.pass,$("agent-pass").open && this.open ? args.pass_key : null);
      if (answer.revoked) {
        notice.textContent="已撤销外部队友权限。";
        this.refresh();
      }
    } catch (error) {
      if (this.session===session && this.passRequest===token) notice.textContent=error.message;
    } finally {
      if (this.passRequest===token) {
        this.passRequest=null;
        form.disabled=false;
        $("agent-pass-grant").disabled=!this.passIdentity;
      }
    }
  }

  queueGoal(goal,title) {
    const session=this.session;
    if (!session || session.data?.delegation?.active) return;
    const queue=session.queue??=[];
    if (queue.length>=16) return this.notice("一个委托最多 16 项目标。",true);
    queue.push({goal:structuredClone(goal),title});
    this.render();
    $("agent-delegation").scrollIntoView({block:"nearest"});
  }

  renderDelegation(session,actor,busy) {
    const screen=$("agent-delegation"),summary=$("agent-assignment"),rows=$("agent-queue");
    const identity=actor?[session?.lease||"companion",actor.role_id,actor.actor_id||actor.id].join("/"):"";
    if (session && session.queueActor!==identity) {
      session.queueActor=identity;
      session.queue=[];
    }
    const queue=session?.queue||[],task=session?.data?.delegation;
    $("agent-history").hidden=!actor;
    if (identity!==this.receiptOwner) {
      this.receiptOwner=identity;
      $("agent-receipts").replaceChildren();
      $("agent-history").open=false;
    }
    const pendingKey=[identity,task?.request_id,task?.turns,task?.goals_reached].join("|");
    if (this.pendingKey!==pendingKey) {
      this.pendingKey=pendingKey;
      $("agent-pending-goals").replaceChildren();
    }
    screen.hidden=!task && (!actor || !queue.length);
    if (screen.hidden) return;
    const states={scheduled:"等待下一轮",running:"行动中",waiting:"正在等待条件",completed:"已达到全部目标",
      exhausted:"已达轮数上限",blocked:"委托中止",cancelled:"委托已停止",paused:"已暂停",interrupted:"结果待确认"};
    const matching=task && actor && task.mode===(session.lease?"takeover":"companion");
    $("agent-pause").hidden=!matching || !task?.active;
    $("agent-resume").hidden=!matching || !task?.resumable;
    $("agent-remaining").hidden=!matching || !(task.active||task.resumable);
    $("agent-end").hidden=!task?.resumable;
    for (const id of ["agent-pause","agent-resume","agent-end","agent-remaining"])
      $(id).disabled=!!this.adjusting || !!this.job;
    summary.textContent=task?[states[task.state]||task.state,task.following?"跟随玩家":task.directive?
        (task.selected?"职责 "+(task.selected_title||task.selected):"持续履行职责"):"目标 "+task.goals_reached+"/"+task.goal_count,
      "行动 "+task.steps+" 次","总成本 "+task.cost,"轮数 "+task.turns+"/"+task.turn_limit,task.intent_id?"等待会签":task.waiting_for_change?"等待世界或席位变化":"",task.approval?.action_id?"会签行动 "+task.approval.action_id+" · 成本 "+task.approval.cost:"",task.summary,task.resumable&&!matching?(task.mode==="takeover"?"确认接管后可继续。":"回到队友模式后可继续。"):""].filter(Boolean).join(" · "):"";
    $("agent-limits").disabled=busy || !!task?.resumable;
    $("agent-limits").hidden=rows.hidden=!queue.length || !!task?.active;
    rows.replaceChildren();
    queue.forEach((entry,index)=>{
      const row=document.createElement("li");
      const remove=document.createElement("button");
      remove.type="button";
      remove.className="bare";
      remove.textContent="移除";
      remove.disabled=busy;
      remove.onclick=()=>{queue.splice(index,1);this.render();};
      row.append(document.createTextNode(entry.title),remove);
      rows.append(row);
    });
  }

  async assignment(op,silent=false) {
    const session=this.session,task=session?.data?.delegation;
    if (!task || this.adjusting || session.releasing) return;
    const update={request_id:task.request_id,mode:task.mode};
    if (task.mode==="takeover" && op!=="cancel") {
      if (!session.lease) {
        if (!silent) this.notice("请先单独确认接管，再继续原委托。",true);
        return;
      }
      update.lease_id=session.lease;
    }
    if (op==="resume") {
      update.expected_turn=Number(task.turns);
      update.expected_revision=String(session.data.revision);
    }
    const turn=this.adjusting={};
    session.refresh=null;
    clearTimeout(this.timer);
    if (!silent) this.render();
    try {
      const result=await invoke(session,op,update,AbortSignal.timeout(12000));
      if (silent || session!==this.session) return;
      if (op!=="cancel") this.receive(session,result);
      if (op==="assignment") {
        const body=$("agent-pending-goals");
        body.replaceChildren();
        if (task.directive) body.textContent=task.directive==="*"?"依次履行角色职责":"履行职责 "+task.directive;
        if (result.turn_history?.length) {
          const log=document.createElement("details"),head=document.createElement("summary");
          head.textContent="近期决策 · "+result.turn_history.length+" 轮";
          const rows=document.createElement("ol");
          rows.className="agent-turns";
          for (const entry of result.turn_history) {
            const line=document.createElement("li"),title=document.createElement("strong"),details=document.createElement("small");
            title.textContent="第 "+entry.turn+" 轮 · "+(entry.directive_title||(entry.goal_index?"目标 "+entry.goal_index:"等待职责"));
            details.textContent=["r"+entry.revision,entry.summary,entry.steps+" 步",entry.cost!=null?"成本 "+entry.cost:"",
              entry.evaluated!=null?"考察 "+entry.evaluated+" 项":"",entry.approval?.action_id?"会签行动 "+entry.approval.action_id:""].filter(Boolean).join(" · ");
            line.append(title,document.createElement("br"),details);
            rows.append(line);
          }
          log.append(head,rows);
          body.append(log);
        }
        for (const [n,goal] of (result.remaining_goals||[]).entries()) {
          const group=document.createElement("details"),title=document.createElement("summary"),data=document.createElement("pre");
          const ordinal=Number(task.goals_reached)+n+1;
          title.textContent="目标 "+ordinal+(result.changed_goals?.includes(ordinal)?" · 行动已变化，需要重新委托":"");
          data.textContent=JSON.stringify(goal,null,2);
          group.append(title,data);body.append(group);
        }
      } else this.notice(op==="cancel"?"已结束委托。":result.summary||"已更新委托。");
    } catch (error) {
      if (!silent && session===this.session) this.notice(error.message,true);
    } finally {
      if (this.adjusting===turn) this.adjusting=null;
      if (session===this.session && !silent) {
        this.render();
        if (op==="assignment") this.schedule();
        else this.refresh();
      }
    }
  }

  async history() {
    const session=this.session;
    if (!session || this.readingHistory) return;
    const role=session.lease?{mode:"takeover",lease_id:session.lease}:{mode:"companion"};
    const owner=this.receiptOwner;
    const body=$("agent-receipts");
    const request=this.readingHistory={};
    const current=()=>session===this.session && this.receiptOwner===owner;
    body.textContent="正在读取行动记录…";
    try {
      const value=await invoke(session,"receipts",role,AbortSignal.timeout(12000));
      if (!current()) return;
      body.textContent=value.receipts.length?"":"当前角色没有行动回执。";
      for (const row of value.receipts) {
        const pane=document.createElement("details"),summary=document.createElement("summary");
        summary.textContent=(row.turn?"第 "+row.turn+" 轮 · ":"")+"r"+row.revision+" · "+(row.summary||row.request_id);
        pane.append(summary);
        const data=document.createElement("pre");
        pane.append(data);
        pane.ontoggle=async()=>{
          if (!pane.open || !current() || pane.dataset.loaded || !pane.isConnected) return;
          pane.dataset.loaded="true";
          data.textContent="读取中…";
          try {
            const receipt=await invoke(session,"receipt",{...role,request_id:row.request_id},AbortSignal.timeout(10000));
            if (!current()) return;
            const details=Object.fromEntries(["request_id","assignment_id","turn","goal_index","action_revision","steps","actions","evaluated","cost","complete","reason","intent_id","approval"]
              .filter(key=>key in receipt).map(key=>[key,receipt[key]]));
            data.textContent=JSON.stringify(details,null,2);
          } catch (error) {
            delete pane.dataset.loaded;
            data.textContent=error.message;
          }
        };
        body.append(pane);
      }
    } catch (error) {
      if (current()) body.textContent=error.message;
    } finally {if (this.readingHistory===request) this.readingHistory=null;}
  }

  delegate() {
    const session=this.session;
    if (!session?.queue?.length || !session.data || session.data.delegation?.active) return;
    const interval=$("agent-interval"),limit=$("agent-turns");
    if (!interval.reportValidity() || !limit.reportValidity()) return;
    const actor=session.lease?{mode:"takeover",lease_id:session.lease}:{mode:"companion"};
    this.execute("delegate",{goals:session.queue.map(item=>item.goal),turn_limit:limit.valueAsNumber,
      interval_ms:Math.round(interval.valueAsNumber*1000),wake_on:$("agent-wake").value,...actor});
  }

  act(command) {
    const session = this.session;
    if (!session || (!session.lease && !session.data?.companion)) return;
    const actor = session.lease ? {mode:"takeover",lease_id:session.lease} : {mode:"companion"};
    this.execute("act",{...command,...actor});
  }

  async execute(op,args = {}) {
    const session = this.session;
    if (!session || this.job || session.releasing || this.game.pending) return;
    clearTimeout(this.timer);
    session.refresh = null;
    const job = this.job = {op,id:requestId(),controller:new AbortController()};
    if (op === "takeover") this.game.controlChanged?.();
    this.render();
    this.notice({status:"正在观察周围…",join:"正在邀请队友…",leave:"队友正在离开…",takeover:"正在交接角色…",plan:"正在按目标规划行动…",act:"正在执行任务…",delegate:"正在提交持续目标…"}[op]);
    try {
      const active=op==="plan" || op==="act";
      const signal=active?job.controller.signal:AbortSignal.any([job.controller.signal,AbortSignal.timeout(12000)]);
      let result;
      try {
        result=await invoke(session,op,{...args,request_id:job.id},signal,active?event=>{
          if (this.job===job && this.session===session) this.notice(event.message);
        }:null);
      } catch (error) {
        if (!error.readReceipt || this.job!==job || this.session!==session || job.controller.signal.aborted) throw error;
        this.notice("正在读取本次行动回执…");
        const readSignal=AbortSignal.any([job.controller.signal,AbortSignal.timeout(6000)]);
        await invoke(session,"cancel",{request_id:job.id},readSignal).catch(()=>{});
        const role=args.mode==="takeover"?{mode:"takeover",lease_id:args.lease_id}:{mode:"companion"};
        try {
          result=await invoke(session,"receipt",{request_id:job.id,...role},readSignal);
        } catch {
          throw Error("没有取到行动回执，请先刷新世界状态。");
        }
      }
      if (this.job !== job || this.session !== session) {
        if (op === "takeover" && result.lease_id) this.release(session,result.lease_id);
        return;
      }
      if (op === "takeover") {
        if (!result.takeover || !result.lease_id) throw new Error("未确认接管，角色仍由你操控。");
        this.setLease(session,result.lease_id);
      }
      if (result.stopped) {
        this.notice(result.summary,true);
        this.game.schedule?.(0);
        if (session.lease) this.reclaim();
        return;
      }
      if (op==="delegate") session.queue=[];
      this.receive(session,result);
      this.afterResult?.(result,op);
      const message = result.summary || (op === "join" ? "队友已加入。" : op === "takeover" ? "AI 已接管你的角色。" : "任务已完成。");
      const note=(result.replayed?"已取回行动回执。":"")+message+(result.replans?" · 已重新规划 "+result.replans+" 次":"");
      const waiting=["waiting_turn","waiting_for_condition","awaiting_votes","withdrawn"].includes(result.reason);
      const failed=!waiting && result.complete===false && !result.plan?.reachable;
      this.notice(note,failed);
      if (!this.open) this.toast(note,failed);
    } catch (error) {
      if (this.job !== job || this.session !== session) return;
      if (op==="act" || op==="plan" || op==="delegate") invoke(session,"cancel",{request_id:job.id}).catch(()=>{});
      if (op === "takeover" || session.lease) this.reclaim();
      this.game.schedule?.(100);
      this.notice(error.message,true);
      if (!this.open) this.toast(error.message,true);
    } finally {
      if (this.job === job) {
        this.job = null;
        this.render();
        this.schedule();
      }
    }
  }

  cancel(silent = false) {
    const job=this.job,session=this.session;
    const delegation=session?.data?.delegation;
    if (!silent && !job && !delegation?.active && session?.data?.running?.request_id) {
      invoke(session,"cancel",{request_id:session.data.running.request_id}).then(()=>{
        if (session===this.session && !silent) this.refresh();
      }).catch(error=>{if (session===this.session && !silent) this.notice(error.message,true);});
    }
    if (delegation?.active) {
      invoke(session,"cancel",{request_id:delegation.request_id}).then(()=>{
        if (this.session===session) this.refresh();
      }).catch(error=>{if (!silent && this.session===session) this.notice(error.message,true);});
      if (!silent) this.notice("正在停止委托。");
    }
    if (!job) return;
    this.job=null;
    if (job.op==="act" || job.op==="plan" || job.op==="delegate") {
      invoke(this.session,"cancel",{request_id:job.id}).catch(() => {});
      job.controller.abort();
    }
    if (!silent) this.notice("已请求取消任务。");
    this.render();
    this.schedule();
  }

  reclaim() {
    const session = this.session;
    if (!session || session.releasing) return;
    const lease = session.lease;
    this.cancel(true);
    this.setLease(session,"");
    session.refresh = null;
    session.releasing = true;
    this.game.controlChanged?.();
    this.render();
    if (lease) {
      this.notice("正在收回控制…");
      this.release(session,lease);
    } else {
      // Confirmation may be in flight. Closing the bound connection invalidates
      // any outstanding control grant before reconnecting as a human.
      this.game.stream.socket?.close();
    }
  }

  async release(session,lease_id) {
    try {
      await invoke(session,"release",{mode:"takeover",lease_id},AbortSignal.timeout(5000));
      if (session !== this.session) return;
      session.releasing = false;
      this.game.controlChanged?.();
      this.game.schedule?.(0);
      this.notice("控制已收回。");
      this.render();
      this.schedule();
    } catch {
      if (session === this.session) this.game.stream.socket?.close();
    }
  }
}
