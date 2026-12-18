import {ActionInputs,argumentLabel} from "./action-inputs.js";
// Players and agents choose from their own projected actions. The current
// seat determines the actor for every submitted move.
function element(tag, text, className) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text) node.textContent = text;
  return node;
}

function control(prefix, suffix, title) {
  const button = element("button",title);
  button.id = "btn-" + prefix + "-" + suffix;
  button.type = "button";
  return button;
}

export function roleTitle(actor) {
  return actor?.role_title || actor?.name || "参与者";
}

export class RolePicker {
  constructor(root, prefix, onJoin, onLeave) {
    this.partner = prefix === "agent-blueprint";
    this.select = element("select");
    this.select.id = prefix + "-role";
    this.select.setAttribute("aria-label",this.partner ? "队友角色" : "我的角色");
    this.info = element("p",null,"bp-hint");
    this.join = control(prefix,"join");
    this.join.className = "primary";
    this.leave = control(prefix,"leave");
    this.leave.className = "bare";
    this.leave.textContent = this.partner ? "请队友离开" : "退出角色";
    this.leave.title = this.partner ? "释放队友的席位" : "释放本人和队友的席位";
    const row = element("div",null,"bp-role-buttons");
    row.append(this.join,this.leave);
    this.group = element("fieldset",null,"bp-roles");
    this.group.append(this.select,this.info,row);
    root.replaceChildren(this.group);
    this.select.onchange = () => this.describe();
    this.join.onclick = () => {
      if (!this.join.disabled && !this.group.disabled) onJoin(this.select.value);
    };
    this.leave.onclick = () => {
      if (this.actor && !this.group.disabled) onLeave(this.actor.role_id);
    };
  }

  describe() {
    const role = this.roles.find(item => String(item.id) === this.select.value);
    this.join.disabled = !role || !role.available || this.actor?.role_id === role.id;
    this.info.textContent = !role ? "暂时没有可选角色。" :
      role.control==="priority" ? "共享对象，部分行动按作者设置的角色与席位顺序优先执行。" :
      role.control==="turns" ? "共享对象，按角色轮流操作。" :
      role.control==="quorum" ? "共享对象，需要会签的行动由多人同意后执行。" :
      role.shared ? "可与其他人共用这个角色，行动会影响同一对象。" :
      role.agent_allowed ? "独立角色，同一时间只由一位参与者扮演。" : "仅限玩家本人操作。";
  }

  update(view, locked) {
    const actor = this.partner ? view.companion : view.player;
    this.group.disabled = locked;
    const signature = JSON.stringify([actor?.role_id,view.roles]);
    if (this.signature === signature) return;
    const newActor = this.actor?.role_id !== actor?.role_id;
    this.signature = signature;
    this.actor = actor;
    this.roles = (view.roles || []).filter(role => this.partner ? role.agent_allowed : role.player_allowed);
    const previous = newActor ? "" : this.select.value;
    const available = this.roles.filter(role => role.available && role.id !== actor?.role_id);
    const next = available.find(role => role.id === previous) || available[0];
    this.select.replaceChildren();
    for (const role of this.roles) {
      const current = role.id === actor?.role_id;
      const note = current ? " · 当前" : !role.available ? " · 已有人扮演" : role.shared ? " · 共享" : "";
      const option = new Option(role.title + note,role.id);
      option.disabled = current || !role.available;
      this.select.add(option);
    }
    if (next) this.select.value = next.id;
    this.select.hidden = this.join.hidden = !this.roles.length || Boolean(actor && !next);
    this.leave.hidden = !actor;
    this.join.textContent = actor ? "切换角色" : this.partner ? "邀请 AI 队友" : "扮演这个角色";
    this.describe();
    if (!next) {
      this.info.textContent = actor ? (this.partner ? "队友离开后，其他人可以选择这个角色。" : "退出会同时释放你和队友的席位。")
        : this.roles.length ? "可用角色已被占用，等待其他人退出。" : this.partner ? "这个世界没有可邀请的队友角色。" : "这个世界暂未开放玩家角色。";
    }
  }
}

export class ActionPanel {
  constructor(root, submit, focusTarget, onChoice) {
    this.onChoice = onChoice;
    const prefix = root.id.replace(/-actions$/,"");
    this.form = element("form",null,"bp-form");
    this.group = element("fieldset");
    this.list = element("div",null,"bp-action-list");
    this.detail = element("div",null,"bp-action-detail");
    this.target = element("select");
    this.target.id = prefix + "-target";
    this.targetRow = element("label","行动目标");
    this.targetRow.append(this.target);
    this.parameter = element("input");
    this.parameter.id = prefix + "-parameter";
    this.parameter.inputMode = "numeric";
    this.parameter.autocomplete = "off";
    this.parameterTitle = element("span");
    this.parameterRow = element("label");
    this.parameterRow.append(this.parameterTitle,this.parameter);
    this.send = control(prefix,"act");
    this.send.type = "submit";
    this.send.className = "primary";
    this.find=element("button","查找其他可用目标","bare");
    this.find.type="button";
    this.find.hidden=true;
    this.find.onclick=()=>this.choice && this.findTargets?.(this.choice);
    this.named=new ActionInputs();
    this.detail.append(this.targetRow,this.find,this.parameterRow,this.named.root,this.send);
    this.running=element("div",null,"bp-running");
    this.running.setAttribute("aria-label","进行中的行动");
    this.submit=submit;
    this.ballot=element("div",null,"bp-running");
    this.ballot.setAttribute("aria-live","polite");
    this.group.append(this.ballot,this.running,this.list,this.detail);
    this.form.append(this.group);
    root.replaceChildren(this.form);
    this.target.onchange = () => {
      if (this.target.value) focusTarget(this.target.value);
    };
    this.parameter.oninput = () => this.parameter.setCustomValidity("");
    this.form.onsubmit = event => {
      event.preventDefault();
      const rule = this.choice;
      if (this.group.disabled || !rule?.available) return;
      const action = {rule_id:rule.rule_id};
      if (rule.requires_target) {
        if (!rule.targets.some(item => item.id === this.target.value)) return;
        action.target = this.target.value;
      }
      if (rule.arguments?.length) {
        try { action.parameters=this.named.read(); }
        catch { return; }
      } else if (rule.parameter) {
        const {min,max} = rule.parameter;
        const value = this.parameter.value.trim();
        if (!/^-?\d+$/.test(value) || BigInt(value) < min || BigInt(value) > max) {
          this.parameter.setCustomValidity("请输入 " + min + " 到 " + max + " 之间的整数。");
          this.parameter.reportValidity();
          return;
        }
        action.parameters = BigInt(value).toString();
      }
      submit(action);
    };
  }

  pickTarget(id) {
    this.focusId = id;
    if (this.choice?.requires_target)
      this.target.value = this.choice.targets.some(item => item.id === id) ? id : "";
  }

  choose(rule, preserve = false,action=null) {
    this.choice = rule;
    const initial=action?.parameters;
    this.named.show(rule?.arguments,preserve,initial && typeof initial==="object"?initial:{});
    this.onChoice?.();
    this.detail.hidden = !rule;
    this.find.hidden=!rule?.more_targets || !this.findTargets;
    this.find.textContent=rule?.targets?.length?"查看全部可选目标":"本页没有目标，定位可用对象";
    if (!rule) {
      this.target.replaceChildren();
      this.target.required = this.parameter.required = false;
      this.parameter.setCustomValidity("");
      this.parameter.value = this.parameter.placeholder = "";
      this.parameterTitle.textContent = this.send.textContent = "";
      return;
    }
    for (const button of this.list.querySelectorAll("button"))
      button.setAttribute("aria-pressed",String(button.dataset.ruleId === rule.rule_id));
    this.targetRow.hidden = !rule.requires_target;
    this.target.required = Boolean(rule.requires_target);
    const previous = preserve && this.target.value;
    this.target.replaceChildren();
    if (rule.requires_target) {
      this.target.add(new Option("选择目标…",""));
      for (const item of rule.targets) this.target.add(new Option(item.name,item.id));
      const target = rule.targets.find(item => item.id === previous) ||
        rule.targets.find(item => item.id === this.focusId) || (rule.targets.length === 1 && rule.targets[0]);
      if (target) this.target.value = target.id;
    }
    this.parameterRow.hidden = !rule.parameter;
    this.parameter.required = Boolean(rule.parameter);
    this.parameter.setCustomValidity("");
    if (!preserve) this.parameter.value = rule.parameter && initial!=null?String(initial):"";
    if (rule.parameter) {
      const {label,min,max} = rule.parameter;
      this.parameterTitle.textContent = label || "数量";
      this.parameter.placeholder = min + " 至 " + max;
    }
    this.send.textContent = (rule.arbitration==="quorum"?"提议「":rule.duration?"开始「":"执行「") + rule.title + "」";
  }

  ballots(actor,control,choices,mode) {
    const watching=actor && control && control.role_id===actor.role_id && control.companion===(mode==="companion");
    const digest=JSON.stringify([watching,control]);
    if (digest===this.digest) return;
    this.digest=digest;
    this.ballot.replaceChildren();
    this.ballot.hidden=!watching;
    if (!watching) return;
    if (control.mode!=="quorum") {
      this.ballot.append(element("p",control.mode==="priority"?"按角色优先级行动":"按角色轮流行动","bp-hint"));
      return;
    }
    this.ballot.append(element("p","会签需 "+control.votes+" 票 · "+(control.separate_seats?
      "玩家和队友可分别计票":"每位玩家及其队友合计一票")+" · 世界改变时重新决定","bp-hint"));
    for (const intent of control.intents||[]) {
      const {action}=intent;
      const rule=choices.find(r=>r.rule_id===action.rule_id);
      const name=rule?.targets?.find(t=>t.id===action.target)?.name;
      const text=[action.cancel_action?"行动 #"+action.cancel_action:"",action.target?name||"#"+action.target:"",
        action.parameters!=null?(rule?.parameter?.label||"参数")+" "+argumentLabel(action.parameters,rule?.arguments):"",
        intent.count+" / "+control.votes].filter(Boolean).join(" · ");
      const card=element("div",null,"bp-process");
      const info=element("div");
      info.append(element("strong",intent.title),element("small",text));
      const button=element("button",intent.signed?"撤回":"同意",intent.signed?"bare":"primary");
      button.type="button";
      button.onclick=()=>{
        if (!this.group.disabled) this.submit(intent.signed?{withdraw_intent:intent.id}:{sign_intent:intent.id});
      };
      card.append(info,button);
      this.ballot.append(card);
    }
  }

  update(actor, choices, locked, mode = "player", pending = [],control = null) {
    this.ballots(actor,control,choices,mode);
    this.group.disabled = locked;
    const items=actor ? pending.filter(item=>item.actor_id===String(actor.actor_id||actor.id)) : [];
    const runningKey=JSON.stringify([mode,actor?.role_id,items]);
    if (runningKey!==this.runningKey) {
      this.runningKey=runningKey;
      const active=document.activeElement?.dataset?.cancel;
      this.running.hidden=!items.length;
      this.running.replaceChildren();
      for (const item of items) {
        const card=element("div",null,"bp-process");
        const text=element("div");
        text.append(element("strong",item.title),element("small",
          (item.remaining>0?"还需 "+item.remaining+" · 到期 "+item.due_at:"已到期 · 等待结算")));
        const progress=element("progress");
        progress.max=Math.max(1,item.due_at-item.started_at);
        progress.value=Math.max(0,progress.max-item.remaining);
        progress.setAttribute("aria-label",item.title+"进度");
        if (item.reserve) text.append(element("small",item.reserve.label+" · 启动已消耗 "+item.reserve.spent+
          (item.cancellable?" · 取消返还 "+item.reserve.refundable:"")));
        text.append(progress);
        card.append(text);
        if (item.cancellable) {
          const cancel=element("button",item.arbitration==="quorum"?"提议取消":"取消","bare");
          cancel.type="button";
          cancel.dataset.cancel=item.action_id;
          cancel.setAttribute("aria-label","取消「"+item.title+"」");
          cancel.onclick=()=>{if (!this.group.disabled) this.submit({cancel_action:item.action_id});};
          card.append(cancel);
        }
        this.running.append(card);
        if (active && active===item.action_id) card.querySelector("button")?.focus({preventScroll:true});
      }
    }
    const key = actor && mode + "/" + actor.role_id;
    const signature=JSON.stringify([key,choices.map(({targets,...info})=>info),
      [...new Map(choices.filter(c=>c.target_set).map(c=>[c.target_set,c.targets]))]]);
    if (this.signature === signature) return;
    const previous = this.key === key ? this.choice?.rule_id : null;
    if (this.key !== key) this.focusId = null;
    this.key = key;
    this.signature = signature;
    this.list.replaceChildren();
    for (const rule of choices) {
      const button = element("button");
      button.type = "button";
      button.dataset.ruleId = rule.rule_id;
      button.disabled = !rule.available;
      button.append(element("strong",rule.title));
      if (rule.arbitration==="quorum") button.append(element("span","需会签"));
      const note = rule.available ? rule.description : rule.reason || "当前不可用";
      if (note) button.append(element("span",note));
      if (rule.duration) button.append(element("span","持续 "+rule.duration+
        (rule.reserve?" · 扣除 "+rule.reserve.label+" × "+rule.reserve.amount+" · 其中启动消耗 "+(rule.reserve.spent||0):"")+
        (rule.cancellable?"":" · 不能中止")));
      button.onclick = () => this.choose(rule,this.choice?.rule_id === rule.rule_id);
      this.list.append(button);
    }
    if (!choices.length) this.list.append(element("p","这个角色当前没有可用行动。","bp-hint"));
    const keep = choices.find(rule => rule.available && rule.rule_id === previous);
    this.choose(keep || choices.find(rule => rule.available),Boolean(keep));
  }
}
