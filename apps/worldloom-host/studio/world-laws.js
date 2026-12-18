import {separateWindows} from "./chronology.js";
import {BlueprintActions,namedActors,actionNames,integerFields,updateAction,timeDriven} from "./blueprint-actions.js";

const kinds = [["add","每步增减"],["set","每步设值"],["cycle","周期循环"],["when","条件增减"]];
const automatic = law => law.trigger === "step";
const stepId = value => String(value) === "1";

function node(tag,text,cls) {
  const el = document.createElement(tag);
  if (text) el.textContent = text;
  if (cls) el.className = cls;
  return el;
}

function button(id,title,action) {
  const el = node("button",title,"wl-text-btn");
  el.id = id;
  el.type = "button";
  el.onclick = action;
  return el;
}

function details(parent,id,title,open = false) {
  const el = node("details",null,"compose-group");
  el.id = id;
  el.open = open;
  el.append(node("summary",title));
  parent.append(el);
  return el;
}

function focusIn(panel,key) {
  const control = panel.querySelector("#"+key);
  if (!control) return;
  for (let item = control; item; item = item.parentElement) {
    if (item.tagName === "DETAILS") item.open = true;
    if (item === panel) break;
  }
  control.focus({preventScroll:true});
  if (control.tagName === "INPUT") control.select();
  control.scrollIntoView({block:"nearest"});
}

function names(items) {
  return items.map(({name,unit},i) => [i+1,unit ? name+"（"+unit+"）" : name]);
}

function titleOf(input,max,label) {
  const value = input.value.trim();
  if (!value || [...value].length > max) throw Error(label+"需填写 1 到 "+max+" 个字。");
  return value;
}

function integer(input) {
  const text = input.value.trim(), value = Number(text);
  if (!/^[+-]?\d+$/.test(text) || !Number.isSafeInteger(value))
    throw Error("请为「"+input.parentElement.firstChild.textContent+"」填写有效整数。");
  return value;
}

// Draft controls cannot feed the live numeric readers until the entire
// structural change is valid. The parent rebuilds the panel on success.
function form(box,prefix,label,commit,save,remove) {
  const values = new Map();
  const issue = node("div",null,"gp-issue");
  issue.setAttribute("role","status");
  const actions = node("div",null,"gp-structure-actions");
  const confirm = button(prefix+"-confirm","解除引用并删除",() => apply(next => remove(next,approval)));
  const cancel = button(prefix+"-cancel","取消",reset);
  const drop = remove && button(prefix+"-remove","删除"+label,() => apply(remove));
  const submit = button(prefix+"-save",remove ? "更新"+label : "添加"+label,() => apply(save));
  let approval = null;
  confirm.hidden = true;
  actions.append(submit,cancel);
  if (drop) {
    drop.classList.add("gp-remove");
    actions.append(drop);
  }
  function dirty(on) {
    if (on === !!box.dataset.dirty) return;
    if (on) box.dataset.dirty = "true";
    else delete box.dataset.dirty;
    if (drop) drop.disabled = on;
    box.dispatchEvent(new CustomEvent("proposal-dirty",{bubbles:true}));
  }
  function clearIssue() {
    issue.textContent = "";
    approval = null;
    confirm.hidden = true;
  }
  function reset() {
    for (const [el,value] of values) el.value = value;
    clearIssue();
    update();
    dirty(false);
    box.open = false;
    if (!remove) box.hidden = true;
  }
  function apply(edit) {
    const pending = !!box.dataset.dirty;
    dirty(false);
    try { commit(edit); }
    catch (error) {
      dirty(pending);
      issue.textContent = error.message;
      approval = error.references;
      confirm.hidden = !approval;
      issue.scrollIntoView({block:"nearest"});
    }
  }
  function input(key,text,value,items) {
    const el = node(items ? "select" : "input");
    el.id = prefix+"-"+key;
    if (items) {
      const populate = () => {
        const previous = el.value;
        el.replaceChildren(...items.map(([id,name]) => new Option(name,String(id))));
        if (previous) el.value = previous;
        el.onfocus = el.onpointerdown = null;
      };
      // Do not multiply every field and entity by all collapsed editors.
      if (items.length > 32 && !prefix.startsWith("edge-edit-") && !prefix.startsWith("time-edit-")) {
        const current = items.find(([id]) => String(id) === String(value));
        if (current) el.add(new Option(current[1],String(value)));
        el.onfocus = el.onpointerdown = populate;
      } else populate();
    }
    else if (typeof value === "number") el.inputMode = "numeric";
    else el.autocomplete = "off";
    el.value = value;
    values.set(el,el.value);
    const row = node("label",text);
    row.append(el);
    box.append(row);
    return el;
  }
  let update;
  return {input,finish(refresh = () => {}) {
    update = refresh;
    update();
    box.append(actions,issue,confirm);
    box.oninput = event => {
      event.stopPropagation();
      clearIssue();
      update();
      dirty(!remove || [...values].some(([el,value]) => !el.parentElement.hidden && el.value !== value));
    };
    box.oncompositionend = event => event.stopPropagation();
    box.onkeydown = event => {
      if (event.isComposing) return;
      if (event.key === "Enter" && event.target.tagName === "INPUT") {
        event.preventDefault();
        apply(save);
      } else if (event.key === "Escape") {
        event.preventDefault();
        event.stopPropagation();
        reset();
      }
    };
    if (!remove) box.hidden = true;
    return () => {
      box.hidden = false;
      box.open = true;
      dirty(true);
      const first = values.keys().next().value;
      first.focus();
      first.select?.();
    };
  }};
}

function validateLaw(proposal,law,index) {
  if (!law.entity || !law.field || (law.op === "when" && !law.source))
    throw Error("请选择法则作用的对象和属性。");
  if (law.op === "add" && !law.amount) throw Error("每步增减值不能为零。");
  if (law.op === "cycle" && (law.period < 2 || law.amount % law.period === 0))
    throw Error("周期至少为 2，增量不能是周期的整数倍。");
  if (law.op === "when" && !law.amount && !law.otherwise)
    throw Error("条件满足和不满足时，至少有一个分支需要改变数值。");
  if (proposal.actions?.some(a=>a.name===law.name)) throw Error("法则与行动重名，请换个名称。");
  const producer = proposal.computation?.bindings.find(b => !b.candidate && b.entity === law.entity && b.field === law.field);
  if (producer) throw Error("计算「"+producer.id+"」已在每步写入这个属性，请更换对象或属性。");
  proposal.laws.forEach((other,i) => {
    if (i === index) return;
    if (other.name === law.name) throw Error("已有同名的法则或行动，请换个名称。");
    if (!automatic(other) || other.entity !== law.entity || other.field !== law.field ||
        separateWindows(other.schedule,law.schedule)) return;
    if (["cycle","set"].includes(other.op) || ["cycle","set"].includes(law.op))
      throw Error("此属性不能被其他自动法则同时设值，请检查「"+other.name+"」。");
    if (["op","amount","source","threshold","otherwise"].every(key => (law[key] ?? 0) === (other[key] ?? 0)))
      throw Error("与「"+other.name+"」的效果相同，请调整对象、属性或数值。");
  });
}

// Automatic laws and computations share the same "advance" permission.
export function removeStep(proposal,approval,what = "最后一条自动法则") {
  if (timeDriven(proposal)) return;
  const game = proposal.gameplay;
  const roles = game?.roles.filter(role => role.rule_ids.some(stepId)) || [];
  const action = game?.actions?.find(item => stepId(item.rule_id));
  const restart = stepId(game?.restart_rule_id);
  const uses = [];
  if (roles.length) uses.push(roles.map(role => "「"+role.title+"」").join("、")+"的推进权限");
  if (action) uses.push("推进动作设置");
  if (restart) uses.push("重玩设置");
  if (!uses.length) return;
  const references = JSON.stringify([roles,action,restart,proposal.clock]);
  if (approval !== references) {
    const error = Error("删除"+what+"也会移除“推进一步”和"+uses.join("、")+"。");
    error.references = references;
    throw error;
  }
  for (const role of roles) role.rule_ids = role.rule_ids.filter(id => !stepId(id));
  if (action) game.actions = game.actions.filter(item => !stepId(item.rule_id));
  if (restart) delete game.restart_rule_id;
}

export function lawEditor(parent,source,commit,renderConstants) {
  const panel = node("section",null,"compose-group");
  panel.id = "compose-laws";
  const total = source.laws.filter(automatic).length;
  const entities = namedActors(source), fields = names(source.fields), numbers = integerFields(source.fields);
  const labels = new Map(fields);
  let visible = 0;
  const add = button("compose-add-law","＋ 添加法则",() => create());
  add.disabled = !fields.length || !entities.length;
  if (add.disabled) panel.append(node("p","属性法则需要至少一个对象和一个属性。","wl-hint"));
  panel.append(node("strong","自动法则 · "+total),add);
  if (source.computation) panel.append(node("p","另有 "+source.computation.bindings.length+" 项计算与自动法则一起推进。在「模型」中调整。","wl-hint"));
  if (source.gameplay) panel.append(node("p","在「角色与权限」里选择谁能推进一步。","wl-hint"));
  parent.append(panel);

  function entry(law,index) {
    const prefix = "compose-law-"+(law ? index+1 : "new");
    const row = details(panel,prefix,law ? "每步 · "+law.name : "新法则",Boolean(law && visible++ < 8));
    if (law) {
      row.append(node("span",(entities.find(([id])=>Number(id)===Number(law.entity))?.[1]||"#"+law.entity)+" · "+labels.get(law.field)+" · "+
        kinds.find(([key]) => key === law.op)[1],"muted"));
      renderConstants?.(row,law,index);
    }
    const box = law ? details(row,prefix+"-edit","调整作用对象与条件") : row;
    // Adding/removing action effects may shift the law's array slot before
    // this edit is applied. Automatic names remain unique in the working copy.
    function locate(next) {
      if (!law) {
        if (next.laws.length >= 512) throw Error("自动法则与行动效果合计最多 512 条。");
        return next.laws.length;
      }
      const i = next.laws.findIndex(other => automatic(other) && other.name === law.name);
      if (i < 0) throw Error("这条法则已移除，请重新选择。");
      return i;
    }
    function remove(next,approval) {
      const i = locate(next);
      if (!next.computation) {
        if (next.laws.filter(automatic).length === 1) removeStep(next,approval);
      }
      next.laws.splice(i,1);
      return "compose-add-law";
    }
    function save(next) {
      const i = locate(next), previous = next.laws[i];
      const op = kind.value;
      const type = selectedKind();
      const prior = previous?.amount;
      const raw = amount && !amount.parentElement.hidden ? amount.value : prior;
      let value = raw;
      if (type === "bool") value = toggle.parentElement.hidden ? prior : toggle.value === "true";
      else if (type === "text") value = String(raw ?? "");
      else if (type === "real") {
        value = Number(raw);
        if (String(raw).trim() === "" || !Number.isFinite(value)) throw Error("请填写有效的小数。");
      } else value = amount && !amount.parentElement.hidden ? integer(amount) : prior;
      const record = {...previous,trigger:"step",op,name:titleOf(name,48,"法则名称"),
        entity:Number(entity.value),field:Number(field.value),amount:value};
      if (op === "cycle") record.period = period ? integer(period) : previous.period;
      else delete record.period;
      if (op === "when") {
        record.source = Number(sourceField.value);
        record.threshold = threshold ? integer(threshold) : previous.threshold;
        record.otherwise = otherwise ? integer(otherwise) : previous.otherwise;
      } else for (const key of ["source","threshold","otherwise"]) delete record[key];
      const periodLength=integer(every),delay=integer(offset);
      if (periodLength<1 || periodLength>4294967295 || delay<0 || delay>=periodLength)
        throw Error("执行间隔应为正数，偏移需要从零开始并小于间隔。");
      delete record.schedule;
      if (periodLength!==1 || domain.value) {
        const schedule=record.schedule={every:periodLength,offset:delay};
        if (domain.value) {
          schedule.domain=domain.value;
          schedule.event=eventMode.value;
          if (phase.value) {
            if (!domains.find(d=>d.id===domain.value)?.phases?.some(item=>item.id===phase.value))
              throw Error("请为当前时间域选择一个时段。");
            schedule.phase=phase.value;
          }
        }
      }
      validateLaw(next,record,i);
      next.laws[i] = record;
      return "compose-law-"+(i+1)+"-name";
    }
    const {input,finish} = form(box,prefix,"法则",commit,save,law && remove);
    const name = input("name","法则名称",law?.name || "");
    name.maxLength = 48;
    const entity = input("entity","作用对象",law?.entity || entities[0]?.[0],entities);
    const field = input("field","变更属性",law?.field || fields[0]?.[0],fields);
    const kind = input("op","触发效果",law?.op || "add",kinds);
    const every=input("every","刻度间隔",law?.schedule?.every??1);
    const offset=input("offset","执行偏移",law?.schedule?.offset??0);
    const domains=source.clock?.domains||[];
    const domain=input("domain","基准时间",law?.schedule?.domain||"",[["","世界时间"],...domains.map(d=>[d.id,d.title])]);
    const eventMode=input("event","触发时机",law?.schedule?.event||"sample",
      [["sample","每次采样"],["tick","刻度改变"],["phase","进入时段"],["cycle","进入新周期"]]);
    const phase=input("phase","限定时段",law?.schedule?.phase||"",[["","任意时段"]]);
    domain.onchange=()=>{phase.value="";};
    domain.parentElement.hidden=!domains.length;
    const sourceField = input("source","判断属性",law?.source || numbers[0]?.[0],numbers);
    const existing = renderConstants && law;
    const threshold = existing?.op !== "when" && input("threshold","达到阈值",law?.threshold || 0);
    const amount = input(existing ? "quantity" : "amount","增加",law?.amount ?? 1);
    const toggle = input("toggle","设定值",String(law?.amount ?? false),[["true","开启"],["false","关闭"]]);
    const selectedKind = () => source.fields[Number(field.value)-1]?.kind || "int";
    const otherwise = existing?.op !== "when" && input("otherwise","否则增加",law?.otherwise || 0);
    const period = existing?.op !== "cycle" && input("period","循环周期",law?.period || 24);
    if (period) period.min = 2;
    const hint = node("p",null,"wl-hint");
    box.append(hint);
    return finish(() => {
      const type = selectedKind(), unchanged = existing && Number(field.value) === law.field;
      if (phase.dataset.domain!==domain.value) {
        const selected=domain.value===law?.schedule?.domain?law.schedule.phase||"":"";
        const values=domains.find(d=>d.id===domain.value)?.phases||[];
        phase.replaceChildren(new Option("任意时段",""),...values.map(item=>new Option(item.title,item.id)));
        phase.value=selected;
        phase.dataset.domain=domain.value;
      }
      phase.parentElement.hidden=phase.options.length<=1;
      eventMode.parentElement.hidden=!domain.value;
      for (const option of kind.options) option.disabled = type !== "int" && option.value !== "set";
      if (type !== "int") kind.value = "set";
      amount.parentElement.hidden = unchanged || type === "bool";
      toggle.parentElement.hidden = unchanged || type !== "bool";
      amount.inputMode = type === "int" ? "numeric" : type === "real" ? "decimal" : "text";
      const conditional = kind.value === "when";
      for (const el of [sourceField,threshold,otherwise]) if (el) el.parentElement.hidden = !conditional;
      if (period) period.parentElement.hidden = kind.value !== "cycle";
      amount.parentElement.firstChild.textContent = conditional ? "满足时增加" : kind.value === "set" ? "设定值" : "增加";
      hint.textContent = conditional ? "按每步开始时同一对象的属性值判断。达到阈值走满足分支。" :
        kind.value === "cycle" ? "触发时增加后按周期取余。" :
        kind.value === "set" ? "触发时写入指定值。按当前状态计算时，请使用计算模型。" :
        "每次触发时改变数值。填写负数表示减少。";
    });
  }

  const create = entry(null);
  source.laws.forEach((law,index) => { if (automatic(law)) entry(law,index); });
  return key => focusIn(panel,key);
}

function intervalFields(input,prior) {
  const delay=input("delay","多久后生效",prior?.delay??0);
  const duration=input("duration","有效时长 · 留空表示无期限",prior?.duration??"");
  return {
    set(hidden) {delay.parentElement.hidden=duration.parentElement.hidden=hidden;},
    read() {
      const start=integer(delay),span=duration.value.trim()?integer(duration):null;
      if (start<0 || (span!=null && span<1)) throw Error("生效延迟需非负，时长需为正整数。");
      return {...(start?{delay:start}:{}),...(span?{duration:span}:{})};
    }
  };
}

function relationCatalog(panel,source,commit) {
  const fields=source.relation_fields||[];
  const definitions=details(panel,"relation-fields","关系属性 · "+fields.length);
  const add=button("add-relation-field","＋ 声明关系属性",()=>create());
  definitions.append(add);
  const kinds=[["int","整数"],["real","实数"],["bool","开关"],["text","文字"]];
  function entry(field,index) {
    const prefix="relation-field-"+(field?index+1:"new");
    const box=details(definitions,prefix,field?field.name+" · "+new Map(kinds).get(field.kind):"添加关系属性");
    function edit(next,remove=false) {
      const result=next.relation_fields??=[];
      const chosen=remove?null:titleOf(name,64,"关系属性名");
      if (!remove && (chosen.includes(":") || result.some((r,n)=>r.name===chosen && n!==index)))
        throw Error("关系属性名不能重复或包含冒号。");
      const old=field?.name;
      if (old && old!==chosen) {
        const replacement=()=>{
          if (remove) throw Error("还有关系、模型或角色目标在使用「"+old+"」。");
          return chosen;
        };
        const walk=value=>{
          if (!value || typeof value!=="object") return;
          if (value.properties && Object.hasOwn(value.properties,old) && value.label && (value.from!=null||value.direction)) {
            const target=replacement();
            const data=Object.entries(value.properties).map(([key,v])=>[key===old?target:key,v]);
            value.properties=Object.fromEntries(data);
          }
          if (Array.isArray(value.transfer)) for (const row of value.transfer)
            if (row.name===old) row.name=replacement();
          if (value.where?.attribute===old) value.where.attribute=replacement();
          if (value.cost_property===old) value.cost_property=replacement();
          if (Array.isArray(value.bindings)||Array.isArray(value.constraints)) {
            const rename=source=>{
              if (typeof source!=="string") return source;
              const parts=source.split(":"),start=parts[0]==="before"?1:0;
              if (/^(in|out)\.(edge|scheduled)\./.test(parts[start]) && parts[start+1]===old) parts[start+1]=replacement();
              return parts.join(":");
            };
            for (const b of [...value.bindings||[],...value.constraints||[]]) {
              if (Array.isArray(b.inputs)) b.inputs=b.inputs.map(rename);
              if (b.guard) b.guard=rename(b.guard);
            }
          }
          for (const part of Object.values(value)) walk(part);
        };
        for (const key of ["links","actions","step_links","population","computation","semantics","gameplay"]) walk(next[key]);
      }
      if (remove) {
        result.splice(index,1);
        if (!result.length) delete next.relation_fields;
        return "add-relation-field";
      }
      if (!field && result.length>=63) throw Error("一类关系最多可声明 63 项附加属性。");
      const target=field?index:result.length;
      result[target]={name:chosen,kind:kind.value,...(unit.value.trim()?{unit:unit.value.trim()}:{})};
      return "relation-field-"+(target+1)+"-name";
    }
    const {input,finish}=form(box,prefix,"关系属性",commit,next=>edit(next),field&&(next=>edit(next,true)));
    const name=input("name","属性名称",field?.name||""),kind=input("kind","类型",field?.kind||"int",kinds);
    const unit=input("unit","单位 · 可留空",field?.unit||"");
    name.maxLength=64;unit.maxLength=24;
    return finish();
  }
  const create=entry(null);
  fields.forEach(entry);
}

// Link editors initialize the property inputs on disclosure. In large worlds the
// cost of a collapsed link must not scale with the number of available fields.
function relationProperties(box,source,prior,input,op,trigger) {
  const schema=source.relation_fields||[];
  const controls=[];
  let loaded=false;
  const init=()=>{
    if (loaded || !schema.length) return;
    loaded=true;
    const subjects=[["actor","行动者"],["target","行动目标"],...namedActors(source)];
    for (const [i,field] of schema.entries()) {
      const name=field.name,key="property-"+i;
      const transfer=(prior?.transfer||[]).find(row=>row.name===name);
      const has=Object.hasOwn(prior?.properties||{},name);
      const existing=has?prior.properties[name]:null;
      const options=[["","未指定"],["literal","指定值"]];
      const matching=source.fields.flatMap((f,n)=>(f.kind||"int")===field.kind?[[n+1,f.label||f.name]]:[]);
      if (op) {
        if (matching.length) {
          options.push(["set","取对象属性"]);
          if (["int","real"].includes(field.kind)) options.push(["add","累加对象属性"]);
        }
        options.push(["remove","移除此值"]);
      }
      const mode=input(key+"-mode",name+(field.unit?" · "+field.unit:""),transfer?transfer.op||"set":
        has?(existing===null?"remove":"literal"):"",options);
      const literal=input(key+"-value",name+" · 值",existing??(field.kind==="bool"?"true":field.kind==="text"?"":"0"),
        field.kind==="bool"?[["true","开启"],["false","关闭"]]:undefined);
      if (field.kind==="text") literal.maxLength=2048;
      const object=op&&matching.length?input(key+"-entity","来源对象",transfer?.entity||1,subjects):null;
      const property=object?input(key+"-field","取开步属性",transfer?.field||matching[0][0],matching):null;
      controls.push({mode,literal,object,property,field,initial:has && transfer?existing:undefined});
    }
    for (const child of box.querySelectorAll(":scope > .gp-structure-actions,:scope > .gp-issue,:scope > button")) box.append(child);
  };
  function change() {
    const hidden=op?.value==="disconnect";
    if (box.open && !hidden) init();
    for (const {mode,literal,object,property} of controls) {
      mode.parentElement.hidden=hidden;
      literal.parentElement.hidden=hidden||mode.value!=="literal";
      if (object) {
        object.parentElement.hidden=property.parentElement.hidden=hidden||!["set","add"].includes(mode.value);
        const automatic=trigger.value==="step";
        for (const option of object.options) option.disabled=automatic && ["actor","target"].includes(option.value);
        if (automatic && ["actor","target"].includes(object.value)) object.value="1";
      }
    }
  }
  box.addEventListener("toggle",change);
  function read() {
    if (op?.value==="disconnect") return {};
    init();
    const properties=Object.create(null),transfer=[];
    for (const {mode,literal,object,property,field,initial} of controls) {
      if (!mode.value) continue;
      const key=field.name;
      if (mode.value==="remove") {properties[key]=null;continue;}
      if (mode.value==="literal") {
        const value=literal.value;
        if (field.kind==="int") properties[key]=integer(literal);
        else if (field.kind==="real") {
          if (!value.trim() || !Number.isFinite(Number(value))) throw Error("请为「"+key+"」填写有效实数。");
          properties[key]=Number(value);
        } else properties[key]=field.kind==="bool"?value==="true":value;
      } else {
        if (!object?.value || !property?.value) throw Error("请为「"+key+"」选择属性来源。");
        if (initial!==undefined && mode.value==="add") properties[key]=initial;
        transfer.push({name:key,op:mode.value,entity:["actor","target"].includes(object.value)?object.value:Number(object.value),
          field:Number(property.value)});
      }
    }
    return {...(Object.keys(properties).length?{properties}:{}),...(transfer.length?{transfer}:{})};
  }
  return {change,read};
}

export function relationEditor(parent,source,commit) {
  const panel = details(parent,"compose-relations","对象关系 · "+source.links.length);
  relationCatalog(panel,source,commit);
  const entities = namedActors(source);
  const byId=new Map(entities.map(([id,name])=>[String(id),name]));
  if (!entities.length) {
    panel.append(node("p","添加对象后，可在这里连接它们。","wl-hint"));
    return key=>focusIn(panel,key);
  }
  panel.append(node("p","关系有方向。模型可按名称汇总指向本对象或从本对象出发的邻居属性。","wl-hint"),
    button("compose-add-link","＋ 添加关系",() => create()));

  function entry(link,index) {
    const prefix = "compose-link-"+(link ? index+1 : "new");
    const box = details(panel,prefix,link ?
      (byId.get(String(link.from))||"#"+link.from)+" → "+(byId.get(String(link.to))||"#"+link.to)+" · "+link.label : "新关系");
    function save(next) {
      const i = link ? index : next.links.length;
      if (i >= 2048) throw Error("对象关系最多 2048 条。");
      const record = {label:titleOf(label,96,"关系名称"),from:Number(from.value),to:Number(to.value),...term.read(),...properties.read()};
      if (next.links.some((item,j) => i !== j && item.from === record.from && item.to === record.to && item.label === record.label))
        throw Error("两个对象间已有同方向、同名的关系。");
      if (link && link.label !== record.label) checkLabel(next);
      next.links[i] = record;
      if ((link?.delay||link?.duration) && !next.computation && !next.laws.some(automatic)) {
        try { removeStep(next,null,"最后一项关系期限"); }
        catch { throw Error("请先移除角色的推进设置，或保留独立时钟。"); }
      }
      return "compose-link-"+(i+1)+"-label";
    }
    function remove(next,approval) {
      checkLabel(next);
      next.links.splice(index,1);
      if ((link.delay || link.duration) && !next.computation && !next.laws.some(automatic))
        removeStep(next,approval,"最后一项关系期限");
      return "compose-add-link";
    }
    function checkLabel(next) {
      if (next.links.some((item,j) => j !== index && item.label === link.label)) return;
      if ([...(next.step_links||[]),...(next.actions||[]).flatMap(a=>a.links||[])].some(l=>l.label===link.label)) return;
      const graphs=[next.computation,...(next.actions||[]).map(a=>a.computation)].filter(Boolean);
      const user = graphs.flatMap(g=>g.bindings).find(b=>[...b.inputs,b.guard].some(input =>
        /^(in|out)(\.[a-z]+)?:[0-9]+:/.test(input) && input.split(":").slice(2).join(":")===link.label));
      if (user) throw Error("计算「"+user.id+"」引用了关系「"+link.label+"」，请先调整模型输入。");
    }
    const {input,finish} = form(box,prefix,"关系",commit,save,link && remove);
    const label = input("label","关系名称",link?.label || "");
    label.maxLength = 96;
    const from = input("from","起点",link?.from || entities[0][0],entities);
    const to = input("to","终点",link?.to || (entities[1]||entities[0])[0],entities);
    const term=intervalFields(input,link);
    const properties=relationProperties(box,source,link,input);
    box.append(node("p","开局从世界起点计时。对运行世界新增或更改期限时，从修改被应用的时刻计时。","wl-hint"));
    return finish(properties.change);
  }

  const create = entry(null);
  source.links.forEach(entry);
  return key => focusIn(panel,key);
}

export function processEditor(parent,source,commit) {
  const entities=namedActors(source);
  const subjects=[["actor","行动者"],["target","行动目标"],...entities];
  const flags=source.fields.flatMap((f,i)=>f.kind==="bool"?[[i+1,f.label||f.name]]:[]);
  const actions=actionNames(source);
  const records=[...(source.step_links||[]).map((link,index)=>({link,index,title:""})),
    ...(source.actions||[]).flatMap(a=>(a.links||[]).map((link,index)=>({link,index,title:a.name})))];
  const panel=details(parent,"compose-processes","关系变化与耗时 · "+records.length);
  if (!entities.length) {
    panel.append(node("p","添加对象后可定义关系变化和耗时行动。","wl-hint"));
    return key=>focusIn(panel,key);
  }
  const subjectsById=new Map(subjects);
  const triggers=[["step","每步自动推进"],...actions.map((a,i)=>[String(i),a]),["new","新行动"]];
  const idOf=value=>["actor","target"].includes(value)?value:Number(value);
  const linkPanel=details(panel,"transition-edges","关系变化 · "+records.length,true);
  linkPanel.append(node("p","用本次行动或自动推进写入后的开关值决定是否改变关系。下一次计算会读取新的关系。","wl-hint"));
  const add=button("add-edge","＋ 添加关系变化",()=>create());
  linkPanel.append(add);

  function entry(record,index) {
    const link=record?.link,title=record?.title;
    const prefix="edge-edit-"+(link?index:"new");
    const summary=link?(title||"每步")+" · "+(link.op==="connect"?"建立":link.op==="renew"?"续订":"结束")+"「"+link.label+"」 · "+
      subjectsById.get(link.from)+" → "+subjectsById.get(link.to):"新关系变化";
    const box=details(linkPanel,prefix,summary);
    function modify(next,change,approval) {
      const key=title??(trigger.value==="step"?"":trigger.value==="new"?titleOf(name,48,"行动名称"):actions[Number(trigger.value)]);
      const rows=key ? [...(next.actions?.find(a=>a.name===key)?.links||[])] : [...(next.step_links||[])];
      if (link) {
        if (JSON.stringify(rows[record.index])!==JSON.stringify(link))
          throw Error("这项关系变化已经改变，请先完成其他编辑。");
        rows.splice(record.index,1,...(change?[change]:[]));
      } else rows.push(change);
      if (rows.length>512) throw Error("同一法则最多支持 512 项关系变化。");
      if (key) {
        updateAction(next,key,{links:rows});
        if ((link?.delay || link?.duration) && !next.computation && !next.laws.some(automatic)) {
          if (change) {
            try {removeStep(next,null,"最后一项关系期限");}
            catch {throw Error("请先移除角色的推进设置，或保留独立时钟。");}
          } else removeStep(next,approval,"最后一项关系期限");
        }
      }
      else if (rows.length) next.step_links=rows;
      else {
        delete next.step_links;
        if (!next.computation && !next.laws.some(automatic)) removeStep(next,approval,"最后一项自动关系变化");
      }
      return "add-edge";
    }
    function save(next) {
      const change={label:titleOf(label,96,"关系名称"),op:op.value,from:idOf(from.value),to:idOf(to.value)};
      if (op.value!=="disconnect") Object.assign(change,term.read(),properties.read());
      const period=integer(every),residue=integer(offset);
      if (period<1 || residue<0 || residue>=period) throw Error("刻度间隔必须为正，偏移从 0 开始且小于间隔。");
      if (period!==1 || domain.value) {
        change.schedule={every:period,offset:residue};
        if (domain.value) Object.assign(change.schedule,{domain:domain.value,event:timing.value,...(phase.value?{phase:phase.value}:{})});
      }
      if (strict.value==="true") change.require_change=true;
      if (check.value) change.when={entity:idOf(owner.value),field:Number(check.value),value:expect.value==="true"};
      return modify(next,change);
    }
    const {input,finish}=form(box,prefix,"关系变化",commit,save,link && ((next,approval)=>modify(next,null,approval)));
    const label=input("label","关系名称",link?.label || "");
    label.maxLength=96;
    const trigger=input("trigger","触发方式",title ? String(actions.indexOf(title)) : "step",triggers);
    trigger.disabled=Boolean(record);
    const name=input("name","新行动名称","");
    const op=input("op","变化",link?.op||"connect",[["connect","建立关系"],["renew","续订关系"],["disconnect","结束或撤销关系"]]);
    const from=input("from","起点",link?.from??1,subjects);
    const to=input("to","终点",link?.to??Math.min(2,entities.length),subjects);
    const term=intervalFields(input,link);
    const properties=relationProperties(box,source,link,input,op,trigger);
    const strict=input("require","重复建立或缺少原关系时",String(!!link?.require_change),[["false","允许"],["true","拒绝这次操作"]]);
    const schedule=link?.schedule;
    const every=input("every","刻度间隔",schedule?.every??1);
    const offset=input("offset","执行偏移",schedule?.offset??0);
    const domains=source.clock?.domains||[];
    const domain=input("domain","基准时间",schedule?.domain||"",[["","世界时间"],...domains.map(d=>[d.id,d.title])]);
    domain.parentElement.hidden=!domains.length;
    const timing=input("timing","触发时机",schedule?.event||"sample",[["sample","每次采样"],["tick","刻度改变"],["phase","进入时段"],["cycle","进入新周期"]]);
    const phases=key=>(domains.find(d=>d.id===key)?.phases||[]).map(p=>[p.id,p.title]);
    const phase=input("phase","限定时段",schedule?.phase||"",[["","任意时段"],...phases(domain.value)]);
    phase.dataset.domain=domain.value;
    const hint=node("p","","wl-hint");
    box.append(hint);
    const check=input("when","生效条件",link?.when?.field??"",[["","不限制"],...flags]);
    const owner=input("owner","条件所属对象",link?.when?.entity??1,subjects);
    const expect=input("expected","条件值",String(link?.when?.value??true),[["true","开启"],["false","关闭"]]);
    return finish(()=>{
      const automatic=trigger.value==="step";
      term.set(op.value==="disconnect");
      properties.change();
      if (phase.dataset.domain!==domain.value) {
        phase.dataset.domain=domain.value;
        phase.replaceChildren(new Option("任意时段",""),...phases(domain.value).map(([id,title])=>new Option(title,id)));
        if (domain.value===schedule?.domain) phase.value=schedule.phase||"";
      }
      phase.parentElement.hidden=phase.options.length<2;
      timing.parentElement.hidden=!domain.value;
      hint.textContent=op.value==="renew"?"续订在结算时结束原约，按新的延迟和时长生效。缺少原约时可建立新约。":
        op.value==="connect"?"遇到仍有效或待生效的同名关系时，保留原期限或拒绝操作。":"结束生效中的关系，尚未生效的预约会被撤销。";
      name.parentElement.hidden=trigger.value!=="new";
      owner.parentElement.hidden=expect.parentElement.hidden=!check.value;
      for (const field of [from,to,owner]) {
        for (const option of field.options) option.disabled=automatic && ["actor","target"].includes(option.value);
        if (automatic && ["actor","target"].includes(field.value)) field.value="1";
      }
    });
  }
  const create=entry();
  records.forEach(entry);

  const duration=details(panel,"transition-time","耗时与资源预约",true);
  const resources=integerFields(source.fields);
  duration.append(node("p","即时行动直接推进世界时间。持续行动在开始时预约资源，时间到达时结算效果，中途取消会退还预约。","wl-hint"));
  const start=button("add-elapsed","＋ 设置耗时",()=>openDuration());
  duration.append(start);
  function time(action,index) {
    const prefix="time-edit-"+(action?index:"new");
    const box=details(duration,prefix,action?action.name+" · "+(action.duration?"持续 "+action.duration:"即时 +"+action.elapsed):"行动耗时");
    const edit=(next,remove=false,approval)=>{
      const key=action?.name || (choice.value==="new" ? titleOf(name,48,"行动名称") : actions[Number(choice.value)]);
      const span=remove?0:integer(value);
      if (!remove && span<1) throw Error("行动耗时需要正整数。");
      const deferred=!remove && mode.value==="timed";
      const reserve=deferred && resource.value ? {field:Number(resource.value),amount:integer(amount)} : null;
      if (reserve && reserve.amount<1) throw Error("扣款数量需要正整数。");
      if (reserve) {
        const fee=integer(spent);
        if (fee<0 || fee>reserve.amount) throw Error("启动消耗不能小于零或超过总扣款。");
        if (fee) reserve.spent=fee;
      }
      const before=next.actions?.find(a=>a.name===key);
      const prior=!!before?.duration;
      if (deferred && next.gameplay?.restart_rule_id!=null &&
          String(next.gameplay.restart_rule_id)===String(new BlueprintActions(next).rules.find(r=>r.title===key)?.id))
        throw Error("请先从重玩设置中解除这个行动。");
      updateAction(next,key,{elapsed:deferred?0:span,duration:deferred?span:0,
        cancellable:deferred?cancellable.value==="yes":null,reserve});
      if (prior && !deferred && !next.computation && !next.laws.some(automatic)) {
        if (remove) removeStep(next,approval,"最后一项持续行动");
        else if (!timeDriven(next) &&
          (next.gameplay?.roles.some(role=>role.rule_ids.some(stepId)) || next.gameplay?.actions?.some(a=>stepId(a.rule_id))))
          throw Error("请先移除角色的推进设置，或保留独立时钟。");
      }
      return "add-elapsed";
    };
    const {input,finish}=form(box,prefix,"耗时",commit,next=>edit(next),action&&((next,approval)=>edit(next,true,approval)));
    const choice=input("title","行动",action?String(actions.indexOf(action.name)):actions.length?"0":"new",triggers.slice(1));
    choice.disabled=Boolean(action);
    const name=input("name","新行动名称","");
    const mode=input("mode","执行方式",action?.duration?"timed":"instant",[["instant","立即完成并推进时间"],["timed","等待世界时间到期"]]);
    const value=input("elapsed","世界时间单位",action?.duration||action?.elapsed||1);
    const cancellable=input("cancellable","中途取消",action?.cancellable===false?"no":"yes",[["yes","允许"],["no","禁止"]]);
    const resource=input("resource","启动时扣除的资源",action?.reserve?.field??"",[["","无需预约"],...resources]);
    const amount=input("amount","总扣款",action?.reserve?.amount??1);
    const spent=input("spent","其中立即消耗 · 取消时只返还其余部分",action?.reserve?.spent??0);
    return finish(()=>{
      name.parentElement.hidden=choice.value!=="new";
      resource.parentElement.hidden=cancellable.parentElement.hidden=mode.value!=="timed";
      spent.parentElement.hidden=amount.parentElement.hidden=mode.value!=="timed" || !resource.value;
    });
  }
  const openDuration=time();
  (source.actions||[]).filter(a=>a.elapsed || a.duration).forEach(time);
  return key=>focusIn(panel,key);
}
