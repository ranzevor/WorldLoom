import {memoryChoices} from "./probe-editor.js";
import {roleMetrics,metricResults} from "./role-metrics.js";
import {candidateSets,argumentLabel} from "./action-inputs.js";
import {pathEditor,showPath} from "./relation-path.js";
import {ObservationBrowser,expandTargets} from "./observation.js";
import {MemoryPanel} from "./knowledge.js";
import {probeEditor,goalBindings,describeBindings,removeBoundSource} from "./probe-editor.js";
import { ActionPanel, RolePicker, roleTitle } from "./blueprint-actions.js";
import { PlayAgent } from "./play-agent.js";

const $ = id => document.getElementById(id);

function node(name,text,cls) {
  const el=document.createElement(name);
  if (text!=null) el.textContent=text;
  if (cls) el.className=cls;
  return el;
}
function labeled(text,control) {
  const el=node("label",text);
  el.append(control);
  return el;
}
function button(text,click) {
  const el=node("button",text);
  el.type="button";
  el.onclick=click;
  return el;
}
function options(control,choices) {
  const old=control.value;
  control.replaceChildren(...choices.map(([id,label])=>new Option(label,id)));
  if (choices.some(([id])=>String(id)===old)) control.value=old;
}
export function stepTitle(step,world) {
  const action=step.action,who=world.entities?.find(e=>e.id===action.target)?.name;
  const voting={quorum:"需要会签",turns:"轮流行动",priority:"按席位优先权"}[step.arbitration];
  return [step.title,who|| (step.projected_target?"新对象":""),argumentLabel(action.parameters),"成本 "+step.cost,"t "+step.time,voting]
    .filter(Boolean).concat(describeBindings(step)).filter(Boolean).join(" · ");
}

export function showCoordination(box,plan) {
  metricResults(box,plan?.metrics);
  for (const path of plan?.routes||[]) {
    const fold=node("details");
    fold.append(node("summary",path.throughout?"全程通路约束":"路径目标"));
    fold.append(node("strong","当前路径"));
    showPath(fold,path.initial);
    if (path.predicted) {fold.append(node("strong","行动后"));showPath(fold,path.predicted);}
    box.append(fold);
  }
  for (const reading of plan?.readings||[]) {
    const unit=reading.kind==="value"?"场值":"距离";
    const format=v=>Number(v.toPrecision(9)).toLocaleString("zh-CN",{maximumSignificantDigits:9});
    const result=reading.predicted!=null?" · 预计 "+format(reading.predicted):"";
    box.append(node("p",reading.layer+" · "+unit+" "+format(reading.initial)+result+
      (reading.throughout?" · 每步约束":"")+(reading.predicted_match===false?" · 未达成":""),"bp-hint"));
  }
  if (plan?.excluded_states) box.append(node("p","按每步约束排除了 "+plan.excluded_states+" 个状态。","bp-hint"));
  for (const reason of new Set((plan?.waiting_for||[]).map(row=>row.reason))) box.append(node("p",reason,"bp-hint"));
}

function integer(control) {
  const value=control.valueAsNumber;
  if (!control.reportValidity() || !Number.isSafeInteger(value)) throw Error("请填写范围内的整数。");
  return value;
}

class Objectives {
  constructor(agent) {
    this.agent=agent;
    this.conditions=[];
    this.relationships=[];
    this.population=[];
    this.type=$("agent-goal-type");
    this.type.onchange=()=>{
      this.clear();
    };
    $("agent-add-condition").onclick=()=>this.add();
    $("agent-add-population").onclick=()=>this.addPopulation();
    $("agent-add-relation").onclick=()=>this.addRelation();
    $("agent-objective").oninput=()=>this.clear();
    $("btn-agent-decide").onclick=()=>this.plan();
  }

  clear() {
    this.route=null;
    $("agent-route").replaceChildren();
  }

  add() {
    if (!this.entities?.length || this.conditions.length>=32) return;
    const row=node("div",null,"agent-goal-condition");
    const entity=node("select"), field=node("select"), comparison=node("select");
    options(entity,this.entities.map(e=>[e.id,e.name]));
    const pair=node("div",null,"agent-goal-pair");
    let input;
    const fields=()=>this.fields.filter(f=>Object.hasOwn(this.entities.find(e=>e.id===entity.value).fields,f.name));
    const fill=()=>{
      const spec=fields().find(f=>String(f.field_id)===field.value);
      if (!spec) return;
      const current=this.entities.find(e=>e.id===entity.value).fields[spec.name];
      const list=[["eq","等于"],["ne","不等于"]];
      const numeric=spec.kind==="int" || spec.kind==="real";
      if (numeric) list.push(["gte","至少"],["lte","至多"],["gt","高于"],["lt","低于"]);
      options(comparison,list);
      input=node(spec.kind==="bool"?"select":"input");
      if (spec.kind==="bool") options(input,[["true","开启"],["false","关闭"]]);
      if (numeric) {
        input.type="number";
        input.step=spec.kind==="int"?"1":"any";
        if (spec.min_val!=null) input.min=String(spec.min_val);
        if (spec.max_val!=null) input.max=String(spec.max_val);
        input.required=true;
      }
      input.value=String(current);
      pair.replaceChildren(labeled("条件",comparison),labeled("目标值"+(spec.unit?" · "+spec.unit:""),input));
    };
    entity.onchange=()=>{
      options(field,fields().map(f=>[f.field_id,f.label||f.name]));
      fill();
    };
    field.onchange=fill;
    entity.onchange();
    const read=()=>{
      const spec=fields().find(f=>String(f.field_id)===field.value);
      if (!spec || !input.reportValidity()) throw Error("请填写有效的目标值。");
      const value=spec.kind==="bool"?input.value==="true":spec.kind==="int"?integer(input):
        spec.kind==="real"?input.valueAsNumber:input.value;
      return {entity_id:entity.value,field_id:field.value,op:comparison.value,value};
    };
    row.append(labeled("对象",entity),labeled("属性",field),pair,button("移除条件",()=>{
      this.conditions=this.conditions.filter(c=>c!==read);
      row.remove();
      this.clear();
    }));
    this.conditions.push(read);
    $("agent-goal-conditions").append(row);
    this.clear();
  }

  addPopulation() {
    if (this.population.length>=32) return;
    const row=node("div",null,"agent-goal-condition");
    const category=node("input"),lo=node("input"),hi=node("input"),born=node("input");
    category.maxLength=96;
    category.required=true;
    category.placeholder=Array.from(new Set(this.participants.map(e=>e.category))).slice(0,3).join("、");
    lo.type=hi.type="number";
    lo.min=hi.min=0;
    lo.value=1;
    born.type="checkbox";
    const read=()=>{
      const goal={category:category.value.trim(),generated_only:born.checked};
      if (!goal.category || !lo.value&&!hi.value) throw Error("请填写对象类别和数量范围。");
      if (lo.value) goal.min=integer(lo);
      if (hi.value) goal.max=integer(hi);
      if (goal.min>goal.max) throw Error("对象数量上下限相反。");
      return goal;
    };
    row.append(labeled("可见对象类别",category),labeled("最少",lo),labeled("最多",hi),
      labeled("仅演化产生",born),button("移除数量条件",()=>{
        this.population=this.population.filter(r=>r!==read);
        row.remove();this.clear();
      }));
    this.population.push(read);
    $("agent-goal-population").append(row);
    this.clear();
  }

  addRelation() {
    if (this.relationships.length>=32 || !this.participants?.length) return;
    const row=node("div",null,"agent-goal-condition");
    const direction=node("select"),other=node("select"),label=node("input"),state=node("select");
    const global=this.scope==="visible";
    if (global) {
      options(direction,this.participants.map(e=>[e.id,e.name]));
      direction.value=this.actor;
    } else options(direction,[["out","从当前角色出发"],["in","指向当前角色"]]);
    options(other,this.participants.map(e=>[e.id,e.name]));
    options(state,[["yes","存在"],["no","不存在"]]);
    const remain=node("input"),stage=node("select"),check=node("select");
    remain.type="number";remain.min=0;remain.step=1;remain.placeholder="不限";
    options(stage,[["active","有效"],["scheduled","待生效"],["open","有效或已预约"]]);
    options(check,[["end","达到目标时"],["throughout","起点与每次行动后"]]);
    label.required=true;
    label.maxLength=96;
    if (this.filter) {label.value=this.filter;label.readOnly=true;}
    const property=node("select"),comparison=node("select"),desired=node("input"),flag=node("select");
    options(property,[["","不限定"],...(this.relationFields||[]).map(f=>[f.name,f.unit?f.name+" · "+f.unit:f.name])]);
    options(flag,[["true","开启"],["false","关闭"]]);
    const compareLabel=labeled("比较",comparison),valueLabel=labeled("对应值",desired),flagLabel=labeled("对应值",flag);
    const propertyLabel=labeled("关系属性",property);
    propertyLabel.hidden=!this.relationFields?.length;
    let kind;
    property.onchange=()=>{
      kind=this.relationFields.find(f=>f.name===property.value)?.kind;
      compareLabel.hidden=!kind;
      flagLabel.hidden=kind!=="bool";valueLabel.hidden=!kind||kind==="bool";
      desired.type=kind==="int"||kind==="real"?"number":"text";
      desired.step=kind==="int"?"1":"any";
      desired.required=desired.type==="number";
      desired.value="";
      const tests=[["eq","等于"],["ne","不等于"],["lt","小于"],["lte","至多"],["gt","大于"],["gte","至少"]];
      options(comparison,["int","real"].includes(kind)?tests:tests.slice(0,2));
    };
    property.onchange();
    const read=()=>{
      if (!label.value.trim()) {label.focus();throw Error("请填写关系名称。");}
      const [from,to]=global?[direction.value,other.value]:direction.value==="out"?[this.actor,other.value]:[other.value,this.actor];
      if (!remain.reportValidity() || (remain.value && !Number.isSafeInteger(remain.valueAsNumber)))
        throw Error("最短剩余时长需要非负整数。");
      if (property.value && !desired.reportValidity()) throw Error("请填写关系属性的目标值。");
      const value=kind==="bool"?flag.value==="true":kind==="text"?desired.value:desired.valueAsNumber;
      if (kind==="int" && !Number.isSafeInteger(value)) throw Error("请输入范围内的整数。");
      return {from,to,label:label.value.trim(),present:state.value==="yes",
        ...(property.value?{where:{attribute:property.value,op:comparison.value,value}}:{}),
        ...(this.scheduled && stage.value!=="active"?{stage:stage.value}:{}),
        ...(remain.value?{min_remaining:remain.valueAsNumber}:{}),...(check.value==="throughout"?{throughout:true}:{})};
    };
    row.append(labeled(global?"起点":"方向",direction),labeled(global?"终点":"另一端",other),labeled("关系名称",label),labeled("目标状态",state),
      ...(this.scheduled?[labeled("关系阶段",stage)]:[]),labeled("最短剩余时长",remain),labeled("约束时点",check),
      propertyLabel,compareLabel,valueLabel,flagLabel,
      button("移除关系",()=>{
        this.relationships=this.relationships.filter(r=>r!==read);
        row.remove();
        this.clear();
      }));
    this.relationships.push(read);
    $("agent-goal-relations").append(row);
    this.clear();
  }

  sync(actor,state,controlled,choices,busy) {
    const box=$("agent-goal");
    box.hidden=!actor || Boolean(state?.ending);
    $("agent-objective").disabled=busy;
    if (box.hidden) { this.key=null; return; }
    const fields=state.fields.filter(f=>controlled || f.visibility==="public");
    const entities=state.entities.filter(e=>fields.some(f=>Object.hasOwn(e.fields,f.name)));
    this.scheduled=!!state.scheduled_visible;
    this.scope=state.relation_scope;
    this.filter=state.relation_filter;
    this.relationFields=state.relation_fields||[];
    const key=JSON.stringify([this.scope,this.scheduled,this.filter,this.relationFields,controlled,actor.role_id,actor.actor_id,state.outcomes,state.layers,fields,state.entities.map(e=>[e.id,e.name]),
      entities.map(e=>[e.id,e.name,Object.keys(e.fields)]),choices.map(c=>[c.rule_id,c.title,c.parameter,c.arguments,c.duration])]);
    this.entities=entities;
    this.actor=actor.actor_id || actor.id;
    this.participants=state.entities;
    this.fields=fields;
    if (this.route && this.route.revision!==state.revision) this.clear();
    if (this.key===key) return;
    this.key=key;
    this.clear();
    const outcomes={win:"达成胜利结局",end:"达成结束结局",lose:"达成失败结局"};
    const goals=(state.outcomes||[]).map(id=>[id,outcomes[id]]);
    goals.push(["","自定义目标"]);
    if (!goals.length) {box.hidden=true;this.key=null;return;}
    options(this.type,goals);
    $("agent-add-condition").hidden=!entities.length;
    $("agent-add-relation").hidden=this.scope==="none" || !this.actor || !this.participants?.length;
    this.conditions=[];
    this.relationships=[];
    this.population=[];
    const chartChoices=fields.filter(f=>f.visibility==="public" && ["real","int"].includes(f.kind));
    this.probes={};
    this.probePanel?.remove();
    this.probePanel=probeEditor(this.probes,{
      layers:state.layers||[],actor:this.actor,fields:chartChoices.map(f=>[String(f.field_id),f.label||f.name]),
      objects:state.entities.map(e=>[String(e.id),e.name,chartChoices.filter(f=>Object.hasOwn(e.fields,f.name)).map(f=>String(f.field_id))])
        .filter(row=>row[2].length)
    });
    this.pathPanel?.remove();
    this.pathPanel=pathEditor(this.probes,{objects:state.entities.map(e=>[String(e.id),e.name]),
      actor:this.actor,filter:this.filter,enabled:this.scope!=="none"});
    this.metricPanel?.remove();
    this.metricPanel=roleMetrics(this.probes,{objects:state.entities.map(e=>[String(e.id),e.name]),
      fields:fields.filter(f=>f.visibility==="public").map(f=>[String(f.field_id),f.label||f.name,f.kind]),
      links:this.scope!=="none",relation:this.filter});
    this.bindingPanel?.remove();
    this.bindingPanel=goalBindings(this.probes,choices,memoryChoices(state.cognition));
    for (const panel of [this.metricPanel,this.probePanel])
      panel.addEventListener("input",this.bindingPanel.refresh);
    $("agent-add-population").after(this.metricPanel,this.probePanel,this.pathPanel,this.bindingPanel);
    $("agent-goal-population").replaceChildren();
    $("agent-goal-relations").replaceChildren();
    $("agent-goal-match").value="all";
    $("agent-goal-start").value=$("agent-goal-end").value="";
    $("agent-goal-conditions").replaceChildren();
    this.ruleOptions=[];
    const rules=$("agent-rule-range");
    rules.replaceChildren();
    for (const move of choices) {
      const allowed=node("input");
      allowed.type="checkbox";
      allowed.checked=true;
      const cost=node("input");
      cost.type="number";
      cost.min="1";
      cost.max="1000000";
      cost.value="1";
      cost.required=true;
      const row=node("div",null,"agent-goal-pair");
      row.append(labeled(move.title,allowed),labeled("行动成本",cost));
      rules.append(row);
      const values=node("input");
      if (move.parameter) {
        values.placeholder=move.parameter.min+" 至 "+move.parameter.max+"，可用逗号分隔";
        rules.append(labeled(move.parameter.label+"候选值",values));
      }
      const named=move.arguments?.length?candidateSets(rules,move.arguments):null;
      allowed.onchange=()=>{
        cost.disabled=values.disabled=interrupt.disabled=!allowed.checked;
        if (named) {
          named.host.hidden=!allowed.checked;
          for (const input of named.host.querySelectorAll("input,select")) input.disabled=!allowed.checked;
        }
      };
      const minimum=node("input"),maximum=node("input"),interrupt=node("input");
      interrupt.type="checkbox";
      if (move.duration && move.cancellable)
        rules.append(labeled("允许队友主动取消这类行动",interrupt));
      if (move.duration) {
        for (const input of [minimum,maximum]) {
          input.type="number";
          input.min="0";
          input.placeholder="不限";
        }
        const limits=node("div",null,"agent-goal-pair");
        limits.append(labeled("目标进行数下限",minimum),labeled("上限",maximum));
        rules.append(limits);
      }
      this.ruleOptions.push({id:move.rule_id,allowed,values,cost,minimum,maximum,named,interrupt});
    }
  }

  plan() {
    const session=this.agent.session;
    if (!session) return;
    try {
      this.clear();
      const goal={max_depth:integer($("agent-goal-depth")),max_evaluations:integer($("agent-goal-budget"))};
      if (this.type.value) goal.outcome=this.type.value;
      if (this.conditions.length) goal.conditions=this.conditions.map(read=>read());
      if (this.relationships.length) goal.relations=this.relationships.map(read=>read());
      if (this.probes.bindings?.length) {
        const invalid=this.bindingPanel.querySelector(":invalid");
        if (invalid) {this.bindingPanel.open=true;invalid.reportValidity();return;}
        goal.bindings=structuredClone(this.probes.bindings);
      }
      if (this.probes.metrics?.length) {
        const invalid=this.metricPanel.querySelector(":invalid");
        if (invalid) {this.metricPanel.open=true;invalid.reportValidity();return;}
        goal.metrics=structuredClone(this.probes.metrics);
      }
      if (this.probes.routes) {
        const invalid=this.pathPanel.querySelector(":invalid");
        if (invalid) {invalid.reportValidity();return;}
        goal.routes=structuredClone(this.probes.routes);
      }
      if (this.probes.readings) {
        const invalid=this.probePanel.querySelector(":invalid");
        if (invalid) {invalid.reportValidity();return;}
        goal.readings=structuredClone(this.probes.readings);
      }
      if (this.population.length) goal.population=this.population.map(read=>read());
      goal.mode=$("agent-goal-match").value;
      for (const [name,key] of [["earliest","agent-goal-start"],["latest","agent-goal-end"]]) {
        const value=$(key).value.trim();
        if (!value) continue;
        if (!/^-?(0|[1-9]\d*)$/.test(value)) throw Error("时间范围需要整数。");
        goal[name]=value;
      }
      for (const {id,minimum,maximum} of this.ruleOptions) {
        if (!minimum.value && !maximum.value) continue;
        const range={rule_id:id};
        if (minimum.value) range.min=integer(minimum);
        if (maximum.value) range.max=integer(maximum);
        if (range.min>range.max) throw Error("进行中的行动数量上下限相反。");
        (goal.pending??=[]).push(range);
      }
      if (!goal.outcome && !goal.metrics?.some(m=>!m.throughout) && !goal.routes?.some(p=>!p.throughout) && !goal.readings?.some(p=>!p.throughout) && !goal.conditions && !goal.population && !goal.pending && !goal.relations?.some(r=>!r.throughout) && !goal.earliest && !goal.latest)
        throw Error("请指定属性、量测、关系、进行中的行动数量、时间范围或结局。");
      goal.rules=[];
      if ($("agent-cost-limit").value!=="") goal.max_cost=integer($("agent-cost-limit"));
      this.replans=integer($("agent-replans"));
      for (const {id,allowed,values,cost,named,interrupt} of this.ruleOptions) {
        if (!allowed.checked) continue;
        goal.rules.push(id);
        if (interrupt?.checked) (goal.allow_cancel??=[]).push(id);
        const units=integer(cost);
        if (units!==1) (goal.costs??={})[id]=units;
        if (named) {
          const inputs=named.read();
          if (inputs.length) (goal.parameters??={})[id]=inputs;
          continue;
        }
        if (!values.value.trim()) continue;
        const args=values.value.split(/[,，]/).map(s=>s.trim());
        if (args.some(s=>!/^[-]?(0|[1-9][0-9]*)$/.test(s))) throw Error("候选参数应为逗号分隔的整数。");
        (goal.parameters??={})[id]=args;
      }
      if (!goal.rules.length) throw Error("请至少选择一项可用行动。");
      this.request=goal;
      const actor=session.lease ? {mode:"takeover",lease_id:session.lease} : {mode:"companion"};
      this.agent.execute("plan",{goal,...actor});
    } catch (error) { this.agent.notice(error.message,true); }
  }

  show(data) {
    this.clear();
    const display=$("agent-route");
    const plan=data.plan;
    if (!plan || !this.request) return;
    this.route=plan;
    const actions=plan.actions;
    const list=node("ol");
    for (const step of actions) list.append(node("li",stepTitle(step,data)));
    showCoordination(display,plan);
    display.append(node("p","已考虑 "+plan.evaluated+" 个候选行动，涉及 "+plan.states+" 种状态。"),list);
    if (plan.needs_input?.length) display.append(node("p","需要候选参数的行动 "+plan.needs_input.join("、")+"。"));
    if (plan.sampled_parameters) display.append(node("p","候选值未覆盖全部组合，可在规划范围里指定要考虑的参数。"));
    const target=structuredClone(this.request);
    const label=this.type.selectedOptions[0]?.textContent || "自定义目标";
    display.append(button("加入持续委托",()=>this.agent.queueGoal(target,label+" · "+JSON.stringify({
      conditions:target.conditions,readings:target.readings,routes:target.routes,relations:target.relations,pending:target.pending,population:target.population,earliest:target.earliest,latest:target.latest
    }))));
    if (!actions.length) return;
    display.append(node("p","路线总成本 "+plan.cost+(this.replans?" · 允许重新规划 "+this.replans+" 次":"")));
    const execute=count=>{
      if (this.agent.session?.data.revision!==plan.revision) return this.clear();
      this.agent.act({strategy:"goal",goal:this.request,max_actions:count,max_replans:this.replans});
    };
    display.append(button("执行下一步",()=>execute(1)));
    if (actions.length>1) display.append(button("委托全部 "+actions.length+" 步",()=>execute(actions.length)));
  }
}

class Duties {
  constructor(agent) {
    this.agent=agent;
    this.box=node("details",null,"bp-duties");
    this.box.hidden=true;
    const form=this.form=node("fieldset");
    const selection=this.select=node("select");
    const title=node("summary","角色职责");
    this.box.append(title,form);
    $("agent-goal").before(this.box);
    const interval=this.interval=node("input"),rounds=this.rounds=node("input");
    Object.assign(interval,{type:"number",min:0.1,max:3600,step:0.1,value:1,required:true});
    Object.assign(rounds,{type:"number",min:1,max:1024,step:1,value:64,required:true});
    this.tasks=node("ol");
    this.route=node("div","", "bp-duty-route");
    const plan=button("查看下一步",()=>this.run("plan"));
    const once=button("执行一步",()=>this.run("act"));
    const buttons=node("div",null,"bp-role-buttons");
    buttons.append(plan,once);
    const limits=node("div",null,"bp-role-buttons");
    limits.append(labeled("每轮间隔（秒）",interval),labeled("总轮数",rounds));
    this.wake=node("select");
    options(this.wake,[["change","等世界或席位变化"],["interval","按间隔重新观察"]]);
    const start=button("开始持续履行",()=>this.run("delegate"));
    start.className="primary";
    selection.onchange=()=>this.route.replaceChildren();
    form.append(node("p","每轮重新判断角色可见的触发条件，执行一步后再选择目标。","bp-hint"),
      this.tasks,labeled("选择职责",selection),buttons,this.route,limits,labeled("当前没有可执行的职责时",this.wake),start);
  }

  sync(actor,state,busy) {
    this.box.hidden=!actor || state.observer_role!==actor.role_id || !state.has_directives;
    this.form.disabled=busy;
    if (this.box.hidden) {
      this.key="";
      this.route.replaceChildren();
      return;
    }
    const key=JSON.stringify([actor.role_id,state.directives,state.revision,state.control,state.lease_id,state.delegation?.selected,state.delegation?.directive_costs,
      (state.lease_id?state.choices:state.companion_choices)?.map(choice=>choice.waiting_turn)]);
    if (key===this.key) return;
    this.key=key;
    this.route.replaceChildren();
    const tasks=state.directives||[];
    options(this.select,[["*","按作者的优先顺序"],...tasks.map(t=>[t.id,t.title])]);
    const costs=new Map((state.delegation?.directive_costs||[]).map(row=>[row.directive,row.cost]));
    this.tasks.replaceChildren(...tasks.map(t=>{
      const row=node("li",t.title);
      if (state.delegation?.selected===t.id) row.className="bp-duty-next";
      if (t.skip_blocked) row.append(node("small"," · 受阻时尝试下一项"));
      if (costs.has(t.id)) row.append(node("small"," · 已用成本 "+costs.get(t.id)));
      return row;
    }));
    if (!tasks.length) this.tasks.append(node("li","目前没有触发的职责。"));
  }

  run(op) {
    const {agent}=this,lease=agent.session?.lease;
    const args=lease?{mode:"takeover",lease_id:lease}:{mode:"companion"};
    args.directive=this.select.value;
    if (op==="delegate") {
      if (!this.interval.reportValidity() || !this.rounds.reportValidity()) return;
      args.interval_ms=Math.round(this.interval.valueAsNumber*1000);
      args.turn_limit=this.rounds.valueAsNumber;
      args.wake_on=this.wake.value;
    }
    this.route.replaceChildren();
    this.planning=op==="plan";
    agent.execute(op,args);
  }

  show(result) {
    this.planning=false;
    this.route.replaceChildren(node("p",result.summary||"已读取角色职责"));
    if (result.plan?.considered?.length) {
      const checks=node("details"),list=node("ol");
      const captions={already_met:"已达到",waiting_for_condition:"等待触发",waiting_turn:"等待其他席位",
        cost_limit:"成本不足",budget_limit:"候选上限",depth_limit:"步数上限",parameter_limit:"缺少输入",outside_limits:"超出约束"};
      for (const entry of result.plan.considered) {
        const info=entry.length?entry.length+" 步可达":captions[entry.reason]||"当前无可行路径";
        list.append(node("li",entry.title+" · "+info+" · 考察 "+entry.evaluated+" 项"));
      }
      checks.append(node("summary","本轮考虑的职责 · "+list.childElementCount),list);
      this.route.append(checks);
    }
    showCoordination(this.route,result.plan);
    if (!result.plan?.actions?.length) return;
    const list=node("ol");
    for (const [i,item] of result.plan.actions.entries()) {
      list.append(node("li",stepTitle(item,result)));
      if (i===0) list.lastChild.className="bp-duty-next";
    }
    this.route.append(list,node("small","优先级和可见状态改变后，下一轮会重新计算。"));
  }
}

export class BlueprintAgent extends PlayAgent {
  constructor(game) {
    super(game);
    $("play-agent-intro").textContent = "为队友选择角色。你和队友各自行动。";
    $("consent-description").textContent = "AI 将以你的角色执行世界中允许的行动。按 Esc 或点击「收回控制」可随时停止接管。";
    this.range=new ObservationBrowser($("bp-agent-range"),()=>this.refresh());
    this.objectives=new Objectives(this);
    this.duties=new Duties(this);
    this.memory=new MemoryPanel($("agent-cognition"),(args,signal)=>this.observe("recall",args,signal),game.signal);
  }

  actorId(result) { return result.player?.role_id; }
  get companionTitle() { return "AI 队友"; }
  canTakeover(state) {
    return state?.roles.some(role => role.id === state.player?.role_id && role.agent_allowed);
  }

  sync(view) {
    const role = view.player?.role_id;
    if (!role || !view.roles.some(role => role.agent_allowed)) {
      if (this.session) this.disconnect();
      this.range.reset();
      return;
    }
    if (this.session?.actor !== role) {
      super.connect(role);
      this.session.roles = new RolePicker($("agent-blueprint-roles"),"agent-blueprint",
        role_id => this.execute("join",{mode:"companion",role_id}),
        role_id => this.execute("leave",{mode:"companion",role_id}));
      this.session.moves = new ActionPanel($("agent-blueprint-actions"),
        action => this.act(action.withdraw_intent||action.sign_intent?action:{actions:[action]}),id => this.game.scene.select(id,true));
      this.session.moves.findTargets=rule=>this.range.target(rule);
    } else if ((this.open || this.session.lease) && this.session.data) {
      const current = this.session.data;
      if (!this.session.refresh && (current.control || view.control || current.revision !== view.revision ||
          current.companion?.role_id !== view.companion?.role_id || current.takeover !== view.takeover))
        this.refresh();
      return;
    }
    this.receive(this.session,view);
  }

  pickBlueprintTarget(id) {
    this.session?.moves?.pickTarget(id);
  }

  receive(session,result) {
    super.receive(session,expandTargets(result));
    if (this.game.view?.revision !== result.revision) this.game.schedule(0);
  }

  afterResult(result,op) {
    if (op==="plan" && this.duties.planning) this.duties.show(result);
    else if (op==="plan") this.objectives.show(result);
    else this.game.afterAgent(result,op);
    if (this.open) $("play-agent-notice").scrollIntoView({block:"nearest"});
  }

  execute(op,args = {}) {
    const session = this.session;
    if (!session || this.game.pending) return;
    if (op === "takeover" && !this.canTakeover(session.data)) return;
    if (op==="plan") this.duties.planning=!!args.directive;
    if (op === "act" || op === "plan" || op === "delegate") {
      const actor = args.mode === "takeover" ? session.data.player : session.data.companion;
      if (!actor) return;
      args = {...args,role_id:actor.role_id,expected_revision:session.data.revision};
      if(op!=="delegate") args.query=this.range.query;
    }
    return super.execute(op,args);
  }

  renderActor({session,state,actor,controlled,granting,busy}) {
    this.game.controls();
    $("agent-blueprint-roles").hidden = !state || controlled || granting;
    $("agent-blueprint-moves").hidden = !actor;
    this.memory?.update(state,actor?.role_id,controlled?"takeover":"companion");
    if (!state) return;
    session.roles.update(state,busy);
    const choices = controlled ? state.choices : state.companion_choices;
    session.moves.update(actor,actor ? choices : [],busy,controlled ? "takeover" : "companion",state.pending,state.control);
    this.duties.sync(actor,state,busy || granting);
    if (actor && actor.role_id===state.observer_role) this.range.update(state,actor,choices,busy||granting);
    else this.range.root.hidden=true;
    this.objectives.sync(actor,state,controlled,choices,busy || granting);
    $("agent-name").textContent = actor ? roleTitle(actor) : "";
    $("agent-position").textContent = controlled ? "我的角色" : "队友角色";
  }
}
