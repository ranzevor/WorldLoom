const same = (a,b) => String(a) === String(b);

function mapDirectives(game,resolve) {
  for (const role of game.roles) for (const event of role.autonomy?.after_actions||[]) event.rule_id=resolve(event.rule_id);
  for (const role of game.roles) for (const channel of role.knowledge?.channels||[]) {
    channel.rule_id=resolve(channel.rule_id);
    if (channel.reply_rule_id) channel.reply_rule_id=resolve(channel.reply_rule_id);
  }
  for (const role of game.roles) for (const {goal} of role.directives||[]) {
    if (goal.rules) goal.rules=goal.rules.map(resolve);
    if (goal.allow_cancel) goal.allow_cancel=goal.allow_cancel.map(resolve);
    for (const term of goal.bindings||[]) term.rule_id=resolve(term.rule_id);
    for (const item of goal.pending||[]) item.rule_id=resolve(item.rule_id);
    for (const key of ["costs","parameters"]) if (goal[key]) goal[key]=Object.fromEntries(
      Object.entries(goal[key]).map(([id,value])=>[resolve(id),value]));
  }
}

export const operations = [["add","增加"],["set","设定"],["cycle","循环"],["when","条件增减"]];

export function integerFields(fields) {
  return fields.flatMap((f,i) => !f.kind || f.kind === "int" ? [[i+1,f.unit ? f.name+"（"+f.unit+"）" : f.name]] : []);
}

function defaults(entity,field) {
  return {trigger:"action",entity,field,op:"add",amount:1};
}

// Allocate only the unbound names. A declared identifier follows the
// action through edits, reordering, and independent role contributions.
export function ruleNumbers(source) {
  const used=new Set();
  const actions=new Map();
  const reserve=raw=>{
    if (raw==null) return;
    const id=Number(raw);
    if (!Number.isSafeInteger(id) || id<1 || used.has(id)) throw Error("时钟或行动标识不可用 "+raw);
    used.add(id);
    return id;
  };
  let next=1;
  const allocate=()=>{
    while (used.has(next)) next++;
    used.add(next);
    return next++;
  };
  let advance=reserve(source.clock?.rule_id);
  for (const row of source.actions||[]) if (row.rule_id!=null) actions.set(row.name,reserve(row.rule_id));
  advance??=allocate();
  for (const name of actionNames(source)) if (!actions.has(name)) actions.set(name,allocate());
  return {advance,actions,allocate};
}

function remapRules(target,game,resolve) {
  for (const board of target.views||[]) {
    for (const panel of board.panels) {
      if (panel.actions) panel.actions=panel.actions.map(resolve);
      for (const button of panel.interactions||[]) button.rule_id=resolve(button.rule_id);
    }
    for (const cue of board.feedback||[]) if (cue.rule_id) cue.rule_id=resolve(cue.rule_id);
  }
  if (!game) return;
  for (const role of game.roles) role.rule_ids=role.rule_ids.map(resolve);
  mapDirectives(game,resolve);
  for (const control of game.controls||[]) if (control.rule_ids) control.rule_ids=control.rule_ids.map(resolve);
  for (const action of game.actions||[]) action.rule_id=resolve(action.rule_id);
  if (game.restart_rule_id!=null) game.restart_rule_id=resolve(game.restart_rule_id);
}

export function bindClock(target,identifier) {
  const id=Number(identifier);
  const {advance,actions}=ruleNumbers(target);
  if (!Number.isSafeInteger(id) || id<1 || [...actions.values()].includes(id))
    throw Error("请输入未被其他行动占用的正整数标识。");
  if (advance!==id) {
    const entries=new Map((target.actions||[]).map(row=>[row.name,row]));
    if (actions.size) target.actions=[...actions].map(([name,rule_id])=>({...entries.get(name),name,rule_id}));
    remapRules(target,target.gameplay,value=>same(value,advance)?(typeof value==="string"?String(id):id):value);
  }
  target.clock={...target.clock,rule_id:id};
}

export function actionNames(source) {
  return [...new Set([...(source.laws||[]).filter(l=>l.trigger==="action").map(l=>l.name),...(source.actions||[]).map(a=>a.name)])];
}

export function hasTarget(rule) {
  const targets=value=>value==="target" || value==="target_id" || value?.startsWith?.("target:");
  return rule.action?.communication?.audience==="target" || rule.effects?.some(e=>e.selector==="target") || rule.action?.arguments?.some(port=>targets(port.write?.to)) ||
    rule.action?.population?.some(change=>change.role==="target" || change.computation?.bindings?.some(b=>targets(b.guard)||b.inputs.some(targets))) ||
    rule.action?.computation?.bindings.some(b=>targets(b.entity) || targets(b.guard) || b.inputs.some(targets)) ||
    rule.action?.links?.some(l=>targets(l.from) || targets(l.to) || targets(l.when?.entity) || l.transfer?.some(entry=>targets(entry.entity)));
}

export function hasParameter(rule) {
  return rule.effects?.some(e=>e.use_parameter) ||
    rule.action?.population?.some(change=>change.assign?.some(item=>item.context==="argument") ||
      change.computation?.bindings?.some(b=>b.inputs.includes("argument"))) ||
    rule.action?.computation?.bindings.some(b=>b.inputs.includes("argument"));
}

export function actionFor(source,title) {
  const id=ruleNumbers(source).actions.get(title);
  return id==null ? null : source.gameplay?.actions?.find(a=>same(a.rule_id,id));
}

export function updateAction(source,title,changes,parameter) {
  if (!title?.trim() || [...title].length>48 || source.laws.some(l=>l.trigger==="step" && l.name===title))
    throw Error("行动名称需要 1 到 48 个字，且不能与自动法则重名。");
  const beforeIds=ruleNumbers(source);
  const previous=actionNames(source);
  const actions=source.actions ||= [];
  let action=actions.find(a=>a.name===title);
  if (!action) {action={name:title};actions.push(action);}
  for (const [key,value] of Object.entries(changes)) {
    if (value==null || value===0 || Array.isArray(value) && !value.length) delete action[key];
    else action[key]=value;
  }
  if (Object.keys(action).length===1) actions.splice(actions.indexOf(action),1);
  if (!actions.length) delete source.actions;
  const after=actionNames(source);
  const afterIds=ruleNumbers(source);
  const game=source.gameplay;
  if (!after.includes(title) && previous.includes(title)) {
    for (const board of source.views||[]) {
      const resolve=id=>{
        const index=previous.findIndex(name=>same(beforeIds.actions.get(name),id));
        if (index<0) return id;
        const next=after.indexOf(previous[index]);
        if (next<0) throw Error("作品视图「"+board.title+"」仍在使用该行动。");
        return typeof id==="string"?String(afterIds.actions.get(after[next])):afterIds.actions.get(after[next]);
      };
      for (const panel of board.panels) {
        if (panel.actions) panel.actions=panel.actions.map(resolve);
        for (const button of panel.interactions||[]) button.rule_id=resolve(button.rule_id);
      }
      for (const cue of board.feedback||[]) if (cue.rule_id) cue.rule_id=resolve(cue.rule_id);
    }
  }
  const rule={action,effects:source.laws.filter(l=>l.trigger==="action" && l.name===title)};
  if (!game) {
    if (hasParameter(rule)) throw Error("请在「参与」里启用玩法，设置角色和行动参数范围。");
    return;
  }
  if (!after.includes(title) && previous.includes(title)) {
    const old=beforeIds.actions.get(title);
    if (game.roles.some(r=>r.rule_ids.some(id=>same(id,old)) || r.autonomy?.after_actions?.some(event=>same(event.rule_id,old))) || same(old,game.restart_rule_id) ||
        game.actions?.some(a=>same(a.rule_id,old)))
      throw Error("这个行动仍有角色、条件或重玩设置。请从「参与」中明确移除整个行动。");
    const remap=id=>{
      const before=previous.findIndex(name=>same(beforeIds.actions.get(name),id));
      if (before<0) return id;
      const position=after.indexOf(previous[before]);
      if (position<0) throw Error("角色职责、共享控制或记忆通道仍在引用行动「"+previous[before]+"」。");
      const next=afterIds.actions.get(after[position]);
      return typeof id==="string"?String(next):next;
    };
    for (const role of game.roles) role.rule_ids=role.rule_ids.map(remap);
    mapDirectives(game,remap);
    for (const control of game.controls||[]) if (control.rule_ids) control.rule_ids=control.rule_ids.map(remap);
    for (const entry of game.actions||[]) entry.rule_id=remap(entry.rule_id);
    if (game.restart_rule_id!=null) game.restart_rule_id=remap(game.restart_rule_id);
    return;
  }
  let details=actionFor(source,title);
  if (hasParameter(rule) && !details?.parameter && !parameter) throw Error("请设置行动参数的名称和整数范围。");
  if (parameter && hasParameter(rule)) {
    if (!details) {
      details={rule_id:afterIds.actions.get(title)};
      (game.actions ||= []).push(details);
    }
    details.parameter=parameter;
  }
  if (details && !hasParameter(rule)) delete details.parameter;
  if (details && !hasTarget(rule)) delete details.targets;
}


export function namedActors(source) {
  return [...source.entities.map((entity,i)=>[i+1,entity.name]),
    ...(source.population||[]).flatMap(batch=>(batch.roster||[]).map(entry=>
        [entry.id,entry.name+" · "+batch.opening]))];
}

export function timeDriven(source) {
  const timed=link=>link?.delay || link?.duration;
  return !!(source.step_links?.length || source.population?.length || source.clock ||
    source.links?.some(timed) || source.actions?.some(a=>a.duration || a.links?.some(timed) ||
      a.population?.some(rule=>timed(rule.link)||rule.op==="match" && timed(rule))));
}

export class BlueprintActions {
  constructor(source) {
    const {advance,actions:declared,allocate}=ruleNumbers(source);
    this.advance=advance;
    this.allocate=allocate;
    this.nextIndex = source.laws.length;
    this.actors=namedActors(source).map(([id])=>Number(id));
    this.entities=this.actors.length;
    this.fields = source.fields.map((_,i) => i+1);
    this.kinds = source.fields.map(f => f.kind || "int");
    this.computed = Boolean(source.computation || timeDriven(source));
    this.steps = new Set();
    const actions = new Map();
    source.laws.forEach((law,index) => {
      if (law.trigger === "step") {
        this.steps.add(law.name);
        return;
      }
      const title = law.name;
      if (!actions.has(title)) actions.set(title,{id:declared.get(title),title,effects:[]});
      actions.get(title).effects.push({...law,index});
    });
    for (const effect of source.actions || []) {
      const title=effect.name;
      if (!actions.has(title)) actions.set(title,{id:declared.get(title),title,effects:[]});
      actions.get(title).action=structuredClone(effect);
    }
    this.rules = [...actions.values()];
    if (this.steps.size || this.computed) this.rules.unshift({id:advance,title:source.clock?.title||"推进一步"});
  }

  get size() {
    return this.rules.reduce((count,r) => count+(r.effects?.length || 0),this.steps.size);
  }

  add() {
    let title = "新行动", n = 1;
    while (this.steps.has(title) || this.rules.some(r => r.title === title)) title = "新行动 "+(++n);
    const rule = {id:this.allocate(),title,effects:[]};
    this.rules.push(rule);
    this.addEffect(rule);
    return rule;
  }

  addDialogue() {
    let title="对白",n=1;
    while (this.steps.has(title) || this.rules.some(r=>r.title===title)) title="对白 "+(++n);
    const record={id:this.allocate(),title,effects:[],action:{name:title,
      arguments:[{id:"message",label:"说话内容",kind:"text"}],communication:{audience:"target",message:"message"}}};
    this.rules.push(record);
    return record;
  }

  remove(rule,game) {
    if (game.roles.some(role=>role.autonomy?.after_actions?.some(event=>same(event.rule_id,rule.id))))
      throw Error("请先移除这个行动触发的角色反应。");
    if (game.roles.some(role=>role.knowledge?.channels?.some(channel=>same(channel.rule_id,rule.id)||same(channel.reply_rule_id,rule.id))))
      throw Error("请先解除这个行动与消息通道的关联。");
    for (const role of game.roles) for (const {goal} of role.directives||[]) {
      if (goal.allow_cancel?.some(id=>same(id,rule.id)) || goal.bindings?.some(item=>same(item.rule_id,rule.id)) ||
          goal.pending?.some(p=>same(p.rule_id,rule.id)) || goal.rules?.some(id=>same(id,rule.id)) ||
          goal.parameters?.[rule.id] || goal.costs?.[rule.id]) throw Error("请先解除这个行动与角色职责的关联。");
    }
    this.rules.splice(this.rules.indexOf(rule),1);
    for (const role of game.roles) role.rule_ids = role.rule_ids.filter(id => !same(id,rule.id));
    if (game.controls) game.controls=game.controls.filter(control=>{
      if (!control.rule_ids) return true;
      control.rule_ids=control.rule_ids.filter(id=>!same(id,rule.id));
      return control.rule_ids.length;
    });
    if (game.actions) game.actions = game.actions.filter(a => !same(a.rule_id,rule.id));
    if (same(game.restart_rule_id,rule.id)) delete game.restart_rule_id;
  }

  addEffect(rule) {
    const used = new Set(rule.effects.map(e =>
      (e.selector && e.selector !== "fixed" ? e.selector : e.entity)+":"+e.field));
    const effect = defaults(1,this.fields[0]);
    const count = this.fields.length;
    for (let i=0; i<(this.entities+2)*count; ++i) {
      const row = Math.floor(i/count), field = this.fields[i%count];
      const target = row < this.entities ? this.actors[row] : row === this.entities ? "actor" : "target";
      if (used.has(target+":"+field)) continue;
      if (typeof target === "number") effect.entity = target;
      else effect.selector = target;
      effect.field = field;
      break;
    }
    this.setField(effect,effect.field);
    effect.index = this.nextIndex++;
    rule.effects.push(effect);
  }

  removeEffect(rule,index) {
    const [removed] = rule.effects.splice(index,1);
    // Interleaved source laws can refer to another action before this one's
    // second effect. Keep the first slot when dropping the first effect.
    if (!index && rule.effects.length) rule.effects[0].index = removed.index;
  }

  setField(effect,id) {
    const previous = this.kinds[effect.field-1], kind = this.kinds[id-1];
    effect.field = id;
    if (kind === "int") {
      if (previous !== "int") effect.amount = 0;
      return;
    }
    this.setOperation(effect,"set");
    delete effect.use_parameter;
    effect.amount = kind === "text" ? "" : kind === "bool" ? false : 0;
  }

  setOperation(effect,op) {
    effect.op = op;
    for (const key of ["period","source","threshold","otherwise"]) delete effect[key];
    if (op === "cycle") effect.period = 3;
    if (op === "when") Object.assign(effect,{source:effect.field,threshold:0,otherwise:0});
    if (op === "cycle" || op === "when") delete effect.use_parameter;
    if ((op !== "set" && !effect.amount) || (op === "cycle" && effect.amount % effect.period === 0))
      effect.amount = 1;
  }

  validate(enabled) {
    const names = new Set(this.steps);
    for (const rule of this.rules) {
      if (!rule.effects) continue;
      if (!rule.title.trim()) return "请填写行动名称。";
      if (names.has(rule.title)) return "行动名称不能和已有行动或自动法则重名。";
      names.add(rule.title);
      if (!rule.effects.length && !rule.action) return "请为行动「"+rule.title+"」设置实际效果。";
      if (rule.action?.arguments) {
        if (hasParameter(rule)) return "请统一使用具名参数或单个整数输入。";
        const ports=rule.action.arguments;
        if (ports.some(item=>!item.id?.trim()) || new Set(ports.map(port=>port.id)).size!==ports.length)
          return "行动参数标识需要填写且不能重复。";
      }
      if (!enabled && hasParameter(rule)) return "行动计算参数需要启用参与方式并指定范围。";
      for (const e of rule.effects) {
        if (!enabled && e.use_parameter) return "玩家输入参数需要明确的角色和输入范围。";
        if (e.op === "add" && !e.amount && !e.use_parameter)
          return "「"+rule.title+"」的固定增量不能为零。";
        if (e.op === "cycle" && e.amount % e.period === 0)
          return "「"+rule.title+"」的循环增量不能是周期的整数倍。";
        if (e.op === "when" && !e.amount && !e.otherwise)
          return "「"+rule.title+"」的条件至少有一个分支需要改变数值。";
      }
    }
    return "";
  }

  write(target,game) {
    const laws = target.laws.map((law,index) => ({law,index})).filter(item => item.law.trigger === "step");
    const definitions=[];
    for (const rule of this.rules) {
      if (!rule.effects) continue;
      definitions.push({...rule.action,name:rule.title,rule_id:rule.id});
      for (const {index,...law} of rule.effects) {
        if (law.selector==="actor" || law.selector==="target") delete law.entity;
        law.name = rule.title;
        laws.push({index,law});
      }
    }
    target.laws = laws.sort((a,b) => a.index-b.index).map(item => item.law);
    if (definitions.length) target.actions=definitions;
    else delete target.actions;
    if (this.rules.some(r=>!r.effects)) {
      target.clock={...target.clock,rule_id:this.advance};
    }
    const ids=new Map(this.rules.map(r=>[String(r.id),r.id]));
    const resolve = id => {
      const value = ids.get(String(id));
      if (!value) throw new Error("请检查角色、条件或重玩设置引用的行动。");
      return typeof id === "string" ? String(value) : value;
    };
    remapRules(target,game,resolve);
  }
}
