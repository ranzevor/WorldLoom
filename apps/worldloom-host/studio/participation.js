import {roleMetrics} from "/play/role-metrics.js";
import {candidateSets} from "/play/action-inputs.js";
import {pathEditor} from "/play/relation-path.js";
import {probeEditor,goalBindings,memoryBinding} from "/play/probe-editor.js";
import {triggerWindow} from "./chronology.js";
import {ViewDesigner} from "./view-designer.js";
import {BlueprintActions,namedActors,integerFields,operations,hasTarget,hasParameter} from "./blueprint-actions.js";

const same = (a,b) => String(a) === String(b);
const includes = (list,id) => list.some(value => same(value,id));
const comparisons = [["eq","等于"],["ne","不等于"],["lt","小于"],["lte","不超过"],["gt","大于"],["gte","至少"]];
const outcomes = [["win","胜利"],["lose","失败"],["end","结束"]];

function node(tag,text,cls) {
  const el = document.createElement(tag);
  if (text != null) el.textContent = text;
  if (cls) el.className = cls;
  return el;
}

function row(...items) {
  const el = node("div",null,"gp-row");
  el.append(...items);
  return el;
}

function button(text,click,cls = "wl-text-btn") {
  const el = node("button",text,cls);
  el.type = "button";
  el.onclick = click;
  return el;
}

function label(text,input) {
  const el = node("label",text);
  el.append(input);
  return el;
}

function select(title,entries,value,change) {
  const el = node("select");
  el.setAttribute("aria-label",title);
  el.replaceChildren(...entries.map(([key,text]) => new Option(text,String(key))));
  if (value != null) el.value = String(value);
  if (change) el.oninput = () => change(entries[el.selectedIndex][0]);
  return el;
}

function number(title,value,change,min = Number.MIN_SAFE_INTEGER,max = Number.MAX_SAFE_INTEGER) {
  const el = node("input");
  el.type = "number";
  el.value = value;
  el.min = min;
  el.max = max;
  el.step = 1;
  el.required = true;
  el.setAttribute("aria-label",title);
  if (change) el.oninput = () => change(el.valueAsNumber);
  return el;
}

function scalar(title,kind,value,change) {
  if (kind === "bool") return select(title,[[true,"开启"],[false,"关闭"]],value,change);
  if (kind === "text") {
    const el = node("textarea");
    el.setAttribute("aria-label",title);
    el.value = value;
    el.oninput = () => change(el.value);
    return el;
  }
  const el = number(title,value,change);
  if (kind === "real") {
    el.step = "any";
    el.removeAttribute("min");
    el.removeAttribute("max");
  }
  return el;
}

function toggle(text,checked,change) {
  const el = node("input");
  el.type = "checkbox";
  el.checked = checked;
  el.oninput = () => change(el.checked);
  const box = node("label",null,"gp-toggle");
  box.append(el,text);
  return box;
}

function pickMany(title,entries,selected,markRules = false) {
  const list = node("div",null,"gp-pick");
  list.append(node("span",title));
  for (const [key,text] of entries) {
    const item = toggle(text,includes(selected,key),on => {
      if (on) selected.push(key);
      else selected.splice(selected.findIndex(id => same(id,key)),1);
    });
    if (markRules) item.dataset.rule = key;
    list.append(item);
  }
  return list;
}

function section(key,title,open) {
  const details = node("details");
  details.dataset.key = key;
  details.open = open.has(key);
  details.append(node("summary",title));
  return details;
}

export class ParticipationEditor {
  constructor(parent,prefix,source,graphics=[]) {
    this.graphics=graphics;
    this.prefix = prefix+"-participation-";
    this.box = node("div",null,"gp-editor");
    this.box.id = this.prefix+"editor";
    this.box.oninput = () => {
      this.edited = true;
      this.validate();
    };
    parent.append(this.box);
    this.initial = source.gameplay || null;
    this.domains=source.clock?.domains||[];
    this.layerDefs=source.computation?.layers||[];
    this.relationFields=source.relation_fields||[];
    this.enabled = Boolean(this.initial);
    this.data = structuredClone(this.initial);
    this.blueprint = new BlueprintActions(source);
    this.catalog = {
      rules:this.blueprint.rules,
      actors:namedActors(source),
      fields:source.fields.map((f,i) => [i+1,f.label || f.name]),
      measures:source.fields.flatMap((f,i)=>!f.visibility || f.visibility==="public"?[[i+1,f.label||f.name,f.kind||"int"]]:[]),
      predicates:source.fields.flatMap((f,i) => !f.visibility || f.visibility === "public" ? [[i+1,f.label || f.name]] : []),
      integers:integerFields(source.fields),
      axes:source.fields.flatMap((f,i) => (!f.visibility || f.visibility==="public") && ["int","real"].includes(f.kind||"int") ?
        [[i+1,f.label||f.name]] : []),
      layers:(source.computation?.layers||[]).map(layer=>[layer.id,layer.title||layer.id]),
    };
    this.data ??= {objective:"",roles:this.catalog.actors.length?[this.makeRole()]:[]};
    this.views=new ViewDesigner(this,source,{node,section,select,label,pickMany,toggle,row,number,scalar});
    this.render();
  }

  get rules() {
    return this.catalog.rules.map(r => [r.id,r.title]);
  }

  valid() {
    const invalid = this.box.querySelector(":invalid");
    if (invalid) {
      for (let el = invalid; el !== this.box; el = el.parentElement) if (el.tagName === "DETAILS") el.open = true;
      invalid.reportValidity();
      return false;
    }
    return true;
  }

  apply(target) {
    if (!this.edited) return;
    if (!this.valid()) throw new Error(this.issue.textContent || "请检查玩法设定中的数值和名称。");
    const game = this.enabled ? structuredClone(this.data) : null;
    if (game?.actions) {
      game.actions = game.actions.filter(a => Object.keys(a).length > 1 ||
        this.initial?.actions?.some(old => same(old.rule_id,a.rule_id) && Object.keys(old).length === 1));
      if (!game.actions.length && !this.initial?.actions) delete game.actions;
    }
    this.views.write(target,this.enabled);
    this.blueprint.write(target,game);
    if (JSON.stringify(game) === JSON.stringify(this.initial)) return;
    if (game) target.gameplay = game;
    else delete target.gameplay;
  }

  makeRole() {
    const roles = this.data?.roles || [];
    const {actors} = this.catalog;
    const actor = actors.find(([id]) => roles.every(r => !same(r.actor_id,id))) ||
      actors.find(([id]) => roles.every(r => r.shared || !same(r.actor_id,id))) || actors[0];
    let n = roles.length+1;
    while (roles.some(r => r.id === "role_"+n)) n++;
    return {id:"role_"+n,title:roles.length ? "角色 "+n : "操作者",actor_id:actor[0],shared:false,
      player_allowed:true,agent_allowed:true,rule_ids:[]};
  }

  // Structural edits use the same input path as typing a value. Reopening
  // the affected section keeps the author next to the fields they added.
  command(text,edit,focus) {
    return button(text,() => {
      const item = edit();
      this.render(typeof item === "string" ? item : focus);
      this.box.dispatchEvent(new Event("input",{bubbles:true}));
    });
  }

  text(title,record,key,optional = false,multi = false) {
    const input = node(multi ? "textarea" : "input");
    if (multi) input.rows = 2;
    input.required = !optional;
    input.maxLength = key === "text" ? 2048 : key === "objective" ? 1024 : key === "description" ? 512 : record.outcome ? 256 : 96;
    input.value = record[key] ?? "";
    input.oninput = () => {
      if (optional && key !== "objective" && !input.value) delete record[key];
      else record[key] = input.value;
    };
    return label(title,input);
  }

  render(focus) {
    const open = new Set([...this.box.querySelectorAll("details[open]")].map(el => el.dataset.key));
    if (focus) open.add(focus);
    const switcher = toggle("分配角色",this.enabled,on => {
      this.enabled = on;
      this.render(on ? "roles" : "");
      this.switch.focus({preventScroll:true});
    });
    this.switch = switcher.firstChild;
    this.switch.disabled = !this.catalog.actors.length && !this.enabled;
    this.switch.id = this.prefix+"enabled";
    this.issue = node("div",null,"gp-issue");
    this.issue.setAttribute("role","status");
    this.box.replaceChildren(row(node("strong","角色与行动"),switcher),this.issue);
    if (!this.enabled) {
      this.box.append(node("p",this.switch.disabled ? "添加对象后，即可分配角色并授权行动。" : "未分配角色时只开放观察。分配角色后，逐一授权可执行的行动。","wl-hint"));
      if (this.blueprint.rules.some(hasParameter))
        this.box.append(node("p","带有玩家输入的行动需要角色和参数范围。","wl-hint"));
      this.box.append(this.actions(open));
    } else {
      const objective = this.text("游玩目标",this.data,"objective",true,true);
      objective.lastChild.id = this.prefix+"objective";
      objective.lastChild.placeholder = "玩家要做什么，怎样达成目标？";
      this.box.append(objective,this.roles(open),this.initiative(open),this.controls(open),this.actions(open),this.conditionalText(open,false),this.conditionalText(open,true));
    }
    this.box.append(this.views.render(open));
    this.validate();
    if (focus) {
      const item = [...this.box.querySelectorAll("[data-key]")].find(el => el.dataset.key === focus);
      const input = item?.querySelector("input,select,textarea");
      input?.focus({preventScroll:true});
      if (input?.classList.contains("gp-action-title")) input.select();
      (item?.querySelector("summary") || item)?.scrollIntoView({block:"nearest"});
    }
  }

  validate() {
    let error = this.blueprint.validate(this.enabled)||this.views.issue();
    if (this.enabled && !error) {
      const {roles,actions = [],endings = [],restart_rule_id:restart} = this.data;
      const duplicate = roles.find(role => !role.shared && roles.some(r => r !== role && same(r.actor_id,role.actor_id)));
      if (duplicate) error = "多个角色共用同一实体时，都要开启共享。";
      else if (this.data.controls?.some(c=>!roles.some(r=>same(c.actor_id,r.actor_id) && r.shared)))
        error="请移除不再共享的对象的裁定设置。";
      else if (this.data.controls?.some(c=>c.mode==="turns" && roles.filter(r=>same(c.actor_id,r.actor_id)).length<2))
        error="轮流行动需要至少两个共享同一对象的角色。";
      else if (roles.some(r=>!r.agent_allowed && r.directives?.length))
        error="含有职责的角色需要允许 Agent。";
      else if (roles.some(r=>r.directives?.some(({goal:g})=>!g.reply && !g.outcome && !g.metrics?.some(m=>!m.throughout) && !g.conditions?.length && !g.relations?.length &&
          !g.routes?.some(p=>!p.throughout) && !g.readings?.some(p=>!p.throughout) && !g.population?.length && !g.pending?.length && g.earliest==null && g.latest==null)))
        error="请为每一项职责选择目标。";
      else if (roles.some(r => !r.player_allowed && !r.agent_allowed)) error = "每个角色至少开放给玩家或 Agent。";
      else if (roles.some(r=>r.autonomy && includes(r.rule_ids,this.blueprint.advance))) error="自主角色不能自行推进世界时钟，请取消这项行动。";
      else if (roles.some(r=>r.autonomy && (r.shared || r.player_allowed || !r.agent_allowed || !r.rule_ids.length || !r.directives?.length)))
        error="自主行动需要独立的 Agent 席位、可用行动和职责。";
      else if (roles.some(r=>r.vision?.scope==="objects" && !r.vision.objects?.length)) error="请为指定对象视野选择至少一个对象。";
      else if (roles.some(r=>r.vision?.fields && r.observed_fields?.some(id=>!includes(r.vision.fields,id))))
        error="角色只能记住其可见范围内的公开属性。";
      else if (roles.some(r=>r.knowledge?.valid_for!=null && r.knowledge?.retain_for!=null &&
        r.knowledge.valid_for>r.knowledge.retain_for)) error="记忆保留时长不能短于观察有效时长。";
      else if (roles.some(r=>r.directives?.some(d=>d.knowledge?.some(rule=>!includes(r.observed_fields||[],rule.field_id)))))
        error="职责条件引用的属性不在角色记忆范围内。";
      else if (roles.some(r=>r.knowledge?.channels?.some(c=>{
        const speaker=roles.find(other=>other.id===c.from_role);
        const action=this.catalog.rules.find(a=>same(a.id,c.rule_id));
        if (!speaker || !action || !includes(speaker.rule_ids,c.rule_id) || same(speaker.actor_id,r.actor_id)) return true;
        const speech=action.action?.communication;
        if (speech) {
          if (c.reply_rule_id && !includes(r.rule_ids,c.reply_rule_id)) return true;
          if (speech.message && !r.remember_actions || speech.audience!==c.audience) return true;
          if (!speech.claim) return !!c.field_id;
          return !includes(r.observed_fields||[],c.field_id) || this.blueprint.kinds[c.field_id-1]!==
            action.action.arguments?.find(port=>port.id===speech.claim)?.kind;
        }
        return !includes(speaker.observed_fields||[],c.field_id) || !includes(r.observed_fields||[],c.field_id);
      }))) error="请检查消息通道的发送者、接收角色和对应行动，确保角色可记住传递的内容。";
      else if (roles.some(r=>r.vision?.scope==="range" && this.invalidRange(r.vision)))
        error="请指定不同的可见数值坐标并填写正数距离。";
      else if (roles.some(r => r.rule_ids.length > 512)) error = "每个角色至多开放 512 个动作。";
      else if (restart != null && !roles.some(r => includes(r.rule_ids,restart))) error = "请至少给一个角色开放重玩动作。";
      else if (actions.filter(a => Object.keys(a).length > 1).length > 512) error = "至多设置 512 个动作。";
      else if (actions.some(a => a.parameter?.max < a.parameter?.min)) error = "参数上限不能小于下限。";
      else if (endings.some(e => !e.conditions.length)) error = "请为每个结局设置判定条件。";
    }
    const hint = this.box.querySelector(".gp-unassigned");
    if (hint) {
      const unassigned = this.catalog.rules.filter(rule =>
        rule.effects && !this.data.roles.some(role => includes(role.rule_ids,rule.id)));
      hint.textContent = unassigned.length ? "未开放的行动 · "+unassigned.map(rule => rule.title).join("、")+
        "。在「角色与权限」中选择谁可以执行。" : "";
      hint.hidden = !unassigned.length;
    }
    this.issue.textContent = error;
    this.switch.setCustomValidity(error);
  }

  roles(open) {
    const roles = this.data.roles;
    const group = section("roles","角色与权限 · "+roles.length,open);
    group.append(node("p","共享角色可由多人操作。未勾选行动时只能观察。要允许玩家授权接管，请同时勾选 Agent。","wl-hint"));
    for (const role of roles) {
      const name = () => (role.title || "未命名角色")+(role.autonomy?" · 自主":role.shared ? " · 共享" : " · 独立")+
        (role.rule_ids.length ? " · "+role.rule_ids.length+" 项行动" : " · 仅观察");
      const box = section("role:"+role.id,name(),open);
      const title = this.text("角色名",role,"title");
      box.oninput = () => {
        box.firstChild.textContent = name();
        const group=this.box.querySelector('[data-key="controls"]');
        const expanded=new Set(Array.from(this.box.querySelectorAll("details[open]"),el=>el.dataset.key));
        if (group) group.replaceWith(this.controls(expanded));
      };
      box.append(row(title,label("代表实体",select("代表实体",this.catalog.actors,role.actor_id,id => role.actor_id = id))),
        row(toggle("玩家",role.player_allowed,on => role.player_allowed = on),
          toggle("Agent",role.agent_allowed,on => role.agent_allowed = on),
          toggle("共享",role.shared,on => role.shared = on)),
        pickMany("允许的行动",this.rules,role.rule_ids,true));
      box.append(this.vision(role,open));
      box.append(toggle("记住亲历的行动",!!role.remember_actions,on=>{
        if (on) role.remember_actions=true;
        else delete role.remember_actions;
      }));
      if (this.catalog.predicates.length) {
        const observed=role.observed_fields || [];
        const memory=pickMany("记住公开属性的变化",this.catalog.predicates,observed);
        memory.onchange=()=>this.render();
        memory.oninput=()=>{
          if (observed.length) role.observed_fields=observed;
          else delete role.observed_fields;
        };
        box.append(memory);
      }
      box.append(this.knowledge(role,open),this.directives(role,open),this.autonomy(role,open));
      if (role.autonomy) {
        const at=roles.indexOf(role);
        const reorder=offset=>roles.splice(at+offset,0,...roles.splice(at,1));
        const tools=row();
        if (at>0) tools.append(this.command("提前行动",()=>reorder(-1),"role:"+role.id));
        if (at<roles.length-1) tools.append(this.command("推后行动",()=>reorder(1),"role:"+role.id));
        box.append(tools);
      }
      if (roles.length > 1)
        box.append(this.command("移除角色",() => roles.splice(roles.indexOf(role),1)));
      group.append(box);
    }
    const next = this.makeRole();
    const add = this.command("＋ 添加角色",() => roles.push(this.makeRole()),"role:"+next.id);
    add.id = this.prefix+"add-role";
    add.disabled = roles.length >= 32;
    group.append(add);
    return group;
  }

  knowledge(role,open) {
    const key="knowledge:"+role.id;
    const box=section(key,"观察、遗忘与消息通道",open);
    const options=role.knowledge;
    const update=()=>this.render(key);
    box.append(toggle("自定义认知规则",!!options,on=>{
      if(on) role.knowledge={observe:"changes"};
      else if (!options?.channels?.length || confirm("同时移除这个角色的消息通道？")) delete role.knowledge;
      update();
    }));
    if (!options) return box;
    const optional=(title,property,min,max)=>{
      const control=number(title,options[property]??"",n=>{
        if (!control.value) delete options[property];
        else options[property]=n;
      },min,max);
      control.required=false;
      control.placeholder=property==="max_events"?"256":"不限";
      return label(title,control);
    };
    const weight=(title,item,property)=>{
      const control=number(title,item[property]??1,v=>item[property]=v,0,1);
      control.step="any";
      return label(title,control);
    };
    box.append(label("直接观察",select("直接观察",[["changes","只记下视野内的属性变化"],["sight","开局及每次变化后观察当前视野"]],
      options.observe||"changes",v=>options.observe=v)),
      row(weight("观察置信度",options,"confidence"),optional("置信半衰期","half_life",1)),
      row(optional("观察有效时长","valid_for",0),optional("记忆保留时长","retain_for",0)),
      row(optional("属性记忆上限","max_facts",1,65536),optional("经历上限","max_events",1,65536)),
      node("p","时长按世界时间计。过期的读数可以追溯来源，超出保留时长后会被遗忘。","wl-hint"));
    const channels=options.channels||[];
    const voices=this.data.roles.filter(r=>!same(r.actor_id,role.actor_id));
    const fields=(sender,rule)=>{
      const speech=rule?.action?.communication;
      const kind=speech?.claim?rule.action.arguments?.find(port=>port.id===speech.claim)?.kind:null;
      return this.catalog.predicates.filter(([id])=>includes(role.observed_fields||[],id) &&
        (speech?this.blueprint.kinds[id-1]===kind:includes(sender?.observed_fields||[],id)));
    };
    const actions=sender=>this.catalog.rules.filter(rule=>includes(sender?.rule_ids||[],rule.id) &&
      !voices.some(r=>r.id!==sender?.id && same(r.actor_id,sender?.actor_id) && includes(r.rule_ids,rule.id)) &&
      (rule.action?.communication && !rule.action.communication.claim || fields(sender,rule).length));
    const eligible=voices.filter(r=>actions(r).length);
    const connect=(item,sender,rule)=>{
      const speech=rule.action?.communication;
      item.from_role=sender.id;
      item.rule_id=rule.id;
      item.audience=speech?.audience || (hasTarget(rule)?"target":"named");
      if (speech) {
        delete item.relay;
        if (!speech.message) delete item.reply_rule_id;
        if (speech.message) role.remember_actions=true;
      }
      if (!speech) delete item.reply_rule_id;
      if (speech && !speech.claim) {
        delete item.field_id;
        delete item.subject_id;
        delete item.trust;
      } else {
        item.subject_id??=role.actor_id;
        item.field_id=fields(sender,rule)[0][0];
      }
    };
    for (const item of channels) {
      const sender=voices.find(r=>r.id===item.from_role);
      const group=section(key+"/"+item.id,item.title+" · "+item.id,open);
      const choices=actions(sender);
      const active=choices.find(r=>same(r.id,item.rule_id));
      const speech=active?.action?.communication;
      group.append(this.text("通道名称",item,"title"),
        label("传递人",select("传递人",eligible.map(r=>[r.id,r.title]),item.from_role,id=>{
          const other=voices.find(r=>r.id===id);
          connect(item,other,actions(other)[0]);update();
        })),
        label("行动完成后发送",select("行动",choices.map(r=>[r.id,r.title]),item.rule_id,id=>{
          connect(item,sender,choices.find(r=>same(r.id,id)));update();
        })));
      if (!active) group.append(node("p","当前行动与角色不再匹配。请另选行动或移除此通道。","input-error"));
      else if (speech) {
        group.append(node("p",(speech.audience==="target"?"行动目标是本角色时接收":"行动完成时接收")+
          (speech.message?" · 对白来自 "+speech.message:"")+(speech.claim?" · 声称来自 "+speech.claim:""),"wl-hint"));
        if (speech.message) {
          const allowed=this.catalog.rules.filter(candidate=>candidate.effects && hasTarget(candidate) &&
            !hasParameter(candidate) && !candidate.action?.duration && includes(role.rule_ids,candidate.id) &&
            !channels.some(other=>other!==item && same(other.reply_rule_id,candidate.id)) &&
            !this.data.roles.some(other=>other!==role && same(other.actor_id,role.actor_id) && includes(other.rule_ids,candidate.id)));
          const linked=role.directives?.some(d=>d.goal.reply?.channel===item.id);
          const respond=select("回应行动",[["","未指定"],...allowed.map(rule=>[rule.id,rule.title])],item.reply_rule_id??"",rule=>{
            if (rule==="") delete item.reply_rule_id;
            else item.reply_rule_id=rule;
            update();
          });
          respond.disabled=!!linked;
          group.append(label("回应发送者的行动",respond),node("small",linked?"修改回应行动前请先移除关联的回应职责。":
            allowed.length?"可在 Agent 职责里添加这个通道的回应。":"可为本角色分配一项有目标的即时行动来回应。"));
        }
        if (speech.message && !role.remember_actions) group.append(this.command("允许角色记住对白",()=>{role.remember_actions=true;},key));
      } else group.append(label("接收对象",select("接收对象",[["named","传给本角色"],
        ...(hasTarget(active)?[["target","行动目标是本角色时才传递"]]:[])],item.audience,v=>item.audience=v)));
      if (active && (!speech || speech.claim)) {
        group.append(label("所说的对象",select("所说的对象",this.catalog.actors,item.subject_id,v=>item.subject_id=v)),
          label("传递的属性",select("传递的属性",fields(sender,active),item.field_id,v=>item.field_id=v)),
          weight("信任权重",item,"trust"));
        if (!speech) group.append(toggle("允许发送者转述其他来源",!!item.relay,v=>item.relay=v),
          node("p","只传递发送方记住的有效读数及来源。接收方可以记住视野外的消息。","wl-hint"));
        else group.append(node("p","角色收到的是对方的声称。不会改写对象的实际属性。","wl-hint"));
      }
      group.append(this.command("移除通道",()=>{
        if (role.directives?.some(d=>d.goal.reply?.channel===item.id)) throw Error("请先移除该通道的回应职责。");
        channels.splice(channels.indexOf(item),1);
        if (!channels.length) delete options.channels;
      },key));
      box.append(group);
    }
    const add=this.command("＋ 接收行动消息",()=>{
      let i=channels.length+1;
      while (channels.some(c=>c.id==="channel_"+i)) ++i;
      const channel={id:"channel_"+i,title:"消息 "+i};
      connect(channel,eligible[0],actions(eligible[0])[0]);
      (options.channels??=[]).push(channel);
      return key+"/"+channel.id;
    });
    add.disabled=!eligible.length || channels.length>=64;
    box.append(add);
    if (!eligible.length) box.append(node("small","先为其他角色分配一项专属对白行动，或让双方记住同一属性并为发送者分配行动。"));
    return box;
  }

  remembered(role,entry,parent,key) {
    const fields=this.catalog.predicates.filter(([n])=>includes(role.observed_fields||[],n));
    const list=entry.knowledge||[];
    const states=[["known","有一致的读数"],["observed","直接观察"],["reported","收到转述"],["asserted","收到主动声称"],["disputed","有分歧"],["unknown","未知"],["expired","已过期"]];
    for (const condition of list) {
      const group=node("div",null,"gp-item");
      const kind=this.blueprint.kinds[Number(condition.field_id)-1];
      const checkable=!["expired","unknown"].includes(condition.state);
      const rerender=()=>this.render(key);
      const start=()=>{
        condition.op="eq";
        condition.value=kind==="text"?"":kind==="bool"?false:0;
      };
      group.append(row(label("记忆对象",select("对象",this.catalog.actors,condition.entity_id,id=>condition.entity_id=id)),
        label("属性",select("属性",fields,condition.field_id,id=>{
          condition.field_id=id;delete condition.op;delete condition.value;rerender();
        }))),
        label("已知状态",select("已知状态",states,condition.state,state=>{
          condition.state=state;
          if (["unknown","expired"].includes(state)) {
            delete condition.op;delete condition.value;delete condition.min_confidence;
          }
          rerender();
        })));
      if (checkable) {
        const score=number("最低置信度",condition.min_confidence??0,n=>condition.min_confidence=n,0,1);
        score.step="any";
        group.append(label("最低置信度",score),toggle("比较记忆中的数值",!!condition.op,v=>{
          if(v) start();else {delete condition.op;delete condition.value;}
          rerender();
        }));
        if (condition.op) group.append(row(label("比较",select("判断",["text","bool"].includes(kind)?comparisons.slice(0,2):comparisons,
          condition.op,op=>condition.op=op)),label("值",scalar("值",kind,condition.value,v=>condition.value=v))));
      }
      group.append(this.command("删除记忆条件",()=>{
        list.splice(list.indexOf(condition),1);
        if(!list.length) delete entry.knowledge;
      },key));
      parent.append(group);
    }
    const add=this.command("＋ 记忆条件",()=>{
      (entry.knowledge??=[]).push({entity_id:role.actor_id,field_id:fields[0][0],state:"known"});
    },key);
    add.disabled=!fields.length || list.length>=32;
    if (!fields.length) add.title="先为角色选择要记住的公开属性";
    parent.append(add);
  }

  initiative(open) {
    const area=section("initiative","自主角色的决策与结算",open);
    const policy=this.data.initiative||{planning:"sequential",order:"declared"};
    const axes=this.catalog.axes;
    const update=()=>{
      if (policy.order==="declared" && policy.planning==="sequential") delete this.data.initiative;
      else this.data.initiative=policy;
      this.render("initiative");
    };
    const ordering=[["declared","按角色顺序"],["rotate","逐轮轮换"],...(axes.length?[["field","按属性排序"]]:[])];
    area.append(label("决策时刻",select("决策时刻",[["sequential","行动前各自观察"],["common","基于同一时刻决定"]],policy.planning,
      v=>{policy.planning=v;update();})),label("结算顺序",select("结算顺序",ordering,policy.order,v=>{
      policy.order=v;
      if (v==="field") {policy.field=axes[0][0];policy.descending=true;}
      else {delete policy.field;delete policy.descending;}
      update();
    })));
    if (policy.order==="field") area.append(label("优先级",select("优先级",axes,policy.field,value=>policy.field=value)),
      toggle("高值优先",policy.descending??true,on=>policy.descending=on),
      node("p","优先级取自本轮开始时的公开属性。没有该属性的角色排在最后，同值按角色顺序。","wl-hint"));
    if (policy.order==="rotate") area.append(node("p","每轮在本次应当行动的角色中顺移首位。","wl-hint"));
    area.append(node("p",policy.planning==="common"?
      "各角色先按本轮开始时能看到的信息选行动。结算时条件若已改变，本轮不再另选行动。":
      "每位角色都能在自己的视野内看到前面角色行动后的状态。","wl-hint"));
    return area;
  }

  autonomy(role,open) {
    const key="autonomy:"+role.id;
    const area=section(key,"自主行动"+(role.autonomy?" · 已开启":""),open);
    area.append(node("p","自主角色使用独立席位。世界按时钟或外部行动安排决策，每轮最多响应一次。自主角色本轮的行动不会再触发新一轮。","wl-hint"));
    const config=role.autonomy;
    if (!config) {
      area.append(this.command("设为自主角色",()=>{
        const autonomy={max_evaluations:2048};
        if (!this.rules.some(([id])=>same(id,this.blueprint.advance)) && this.rules.length) autonomy.after_actions=[{rule_id:this.rules[0][0]}];
        Object.assign(role,{agent_allowed:true,player_allowed:false,shared:false,autonomy});
      },key));
      return area;
    }
    const tick=this.rules.some(([n])=>same(n,this.blueprint.advance));
    const offered=this.rules.filter(([n])=>!same(n,this.blueprint.advance));
    const mode=config.after_actions?.length?config.on_clock?"both":"event":"clock";
    const modes=[["clock","由世界推进触发"],["event","只响应行动"],["both","推进或行动均可触发"]];
    const triggers=select("触发方式",modes,mode,next=>{
      if (next==="clock") {delete config.after_actions;delete config.on_clock;}
      else {
        config.on_clock=next==="both";
        if (!tick) delete config.schedule;
        if (!config.after_actions?.length && offered.length) config.after_actions=[{rule_id:offered[0][0]}];
      }
      this.render(key);
    });
    for (const option of triggers.options) option.disabled=option.value==="clock"?!tick:
      !offered.length || option.value==="both"&&!tick;
    area.append(label("触发方式",triggers));
    if (!tick && mode==="clock") area.append(node("p","当前世界没有自动时钟，请选择只响应行动。","wl-hint"));
    if (mode!=="clock") {
      for (const event of config.after_actions) {
        const rule=this.catalog.rules.find(item=>same(item.id,event.rule_id));
        const phases=[["completed","完成"]];
        if (rule?.action?.duration) phases.push(["started","开始"],["cancelled","取消"]);
        const scope=[["visible","角色能看到行动双方"],["self","角色自身执行"]];
        if (rule && hasTarget(rule)) scope.push(["target","角色自身是目标"]);
        area.append(label("响应行动",select("响应行动",offered,event.rule_id,value=>{
          event.rule_id=value;delete event.participant;delete event.phase;this.render(key);
        })),row(label("行动阶段",select("行动阶段",phases,event.phase||"completed",v=>event.phase=v)),
          label("参与者",select("参与者",scope,event.participant||"visible",v=>event.participant=v))));
        if (config.after_actions.length>1) area.append(this.command("移除这个触发条件",()=>{
          config.after_actions=config.after_actions.filter(item=>item!==event);
        },key));
      }
      if (offered.length && config.after_actions.length<128) area.append(this.command("＋ 另一行动",()=>{
        const option=offered.find(([n])=>!config.after_actions.some(event=>same(event.rule_id,n)))||offered[0];
        config.after_actions.push({rule_id:option[0]});
      },key));
    }
    if (tick) triggerWindow(area,this.domains,config);
    area.append(label("每轮候选行动上限",number("每轮候选行动上限",config.max_evaluations??2048,n=>config.max_evaluations=n,1,32768)),
      toggle("等待自己的持续行动完成",config.wait_for_completion!==false,v=>config.wait_for_completion=v),
      toggle("当前职责受阻时尝试下一项",!!config.skip_blocked,v=>config.skip_blocked=v),
      this.command("关闭自主行动，开放队友入座",()=>{delete role.autonomy;},"role:"+role.id));
    return area;
  }

  directives(role,open) {
    const key="directives:"+role.id;
    const list=role.directives||[];
    const memory={objects:this.catalog.actors,fields:this.catalog.predicates.filter(([id])=>includes(role.observed_fields||[],id))};
    const area=section(key,"Agent 职责 · "+list.length,open);
    area.append(node("p","每次按顺序选择已触发且尚未达成的首项目标。对象或关系不在角色视野内时，暂不提供对应职责。","wl-hint"));
    if (!role.agent_allowed) area.append(node("p","需要开启这个角色的 Agent 权限。","gp-issue"));
    const add=this.command("＋ 添加职责",()=>{
      let index=1;
      while (list.some(d=>d.id==="goal_"+index)) ++index;
      const id="goal_"+index;
      list.push({id,title:"职责 "+index,goal:{}});
      role.directives=list;
      return key+":"+id;
    });
    add.disabled=list.length>=16;
    area.append(add);
    const replyChannels=role.knowledge?.channels?.filter(channel=>channel.reply_rule_id)||[];
    if (replyChannels.length) {
      const channel=select("待回应消息",replyChannels.map(c=>[c.id,c.title]),replyChannels[0].id);
      const respond=this.command("＋ 回应职责",()=>{
        let index=1;
        while (list.some(d=>d.id==="reply_"+index)) ++index;
        const id="reply_"+index;
        const selected=replyChannels.find(c=>c.id===channel.value);
        list.push({id,title:"回应 · "+selected.title,goal:{reply:{channel:selected.id}}});
        role.directives=list;
        return key+":"+id;
      });
      respond.disabled=list.length>=16;
      area.append(row(label("待回应通道",channel),respond));
    }
    for (const [at,entry] of list.entries()) {
      const id=key+":"+entry.id;
      const box=section(id,(at+1)+" · "+entry.title,open);
      const goal=entry.goal;
      const edit=(caption,target,property,items)=>{
        const selected=select(caption,[["","不限"],...items],target[property]||"",value=>{
          if (value) target[property]=value;
          else delete target[property];
        });
        return label(caption,selected);
      };
      const optional=(parent,caption,target,property,min,max)=>{
        const control=number(caption,target[property]??"",n=>{
          if (control.value==="") delete target[property];
          else target[property]=n;
        },min,max);
        control.required=false;
        parent.append(label(caption,control));
      };
      const remove=(record,field,item)=>{
        record[field].splice(record[field].indexOf(item),1);
        if (!record[field].length) delete record[field];
      };
      const title=this.text("职责名称",entry,"title");
      title.lastChild.maxLength=128;
      title.oninput=()=>box.firstChild.textContent=(at+1)+" · "+entry.title;
      box.append(title,node("small","职责标识 "+entry.id));
      box.append(label("职责受阻时",select("职责受阻时",[
        ["default","按角色设置"],["wait","等待本项可以执行"],["next","继续尝试后续职责"]
      ],entry.skip_blocked==null?"default":entry.skip_blocked?"next":"wait",value=>{
        if (value==="default") delete entry.skip_blocked;
        else entry.skip_blocked=value==="next";
      })));
      const triggers=section(id+"-if","触发条件 · 留空表示持续关注",open);
      triggerWindow(triggers,this.domains,entry);
      this.conditions(entry,triggers,id+"-if",false);
      this.remembered(role,entry,triggers,id+"-if");
      box.append(triggers);
      if (goal.reply) {
        const reply=goal.reply;
        const current=replyChannels.find(c=>c.id===reply.channel);
        const statement=this.catalog.rules.find(r=>same(r.id,current?.reply_rule_id));
        const form=section(id+"-reply","回应消息",open);
        form.append(label("消息通道",select("消息通道",replyChannels.map(c=>[c.id,c.title]),reply.channel,channel=>{
          goal.reply={channel};this.render(id);
        })));
        if (!current || !statement) form.append(node("p","请在消息通道里设置可用的回应行动。","gp-issue"));
        else {
          form.append(node("p","按顺序读取待答对白，向发送者执行「"+statement.title+"」。","wl-hint"));
          const inputs=statement.action?.arguments||[];
          if (inputs.length) {
            const values=reply.parameters??={};
            for (const port of inputs) {
              const name=port.label||port.id;
              if (!Object.hasOwn(values,port.id)) values[port.id]=port.default??port.options?.[0]??
                (port.kind==="text"?"":port.kind==="bool"?false:port.min??0);
              const widget=port.options?.length?select(name,port.options.map((value,index)=>[String(index),String(value)]),
                String(port.options.indexOf(values[port.id])),key=>values[port.id]=port.options[Number(key)]):
                scalar(name,port.kind,values[port.id],value=>values[port.id]=value);
              form.append(label(name,widget));
            }
          }
        }
        const controls=row();
        if (at) controls.append(this.command("提高优先级",()=>{[list[at-1],list[at]]=[list[at],list[at-1]];},id));
        controls.append(this.command("移除职责",()=>remove(role,"directives",entry),key));
        box.append(form,controls);area.append(box);
        continue;
      }
      const target=section(id+"-goal","目标与达成方式",open);
      target.append(label("组合方式",select("组合方式",[["all","同时达到"],["any","任意一项"]],goal.mode||"all",value=>goal.mode=value)),
        edit("结局",goal,"outcome",outcomes));
      this.conditions(goal,target,id+"-goal",false);
      const allowed=role.vision;
      const known=([n])=>same(n,role.actor_id) || allowed?.scope!=="self" &&
        (allowed?.scope!=="objects" || includes(allowed.objects||[],n));
      target.append(roleMetrics(goal,{objects:this.catalog.actors.filter(known),
        fields:this.catalog.measures.filter(([n])=>!allowed?.fields || includes(allowed.fields,n)),
        links:allowed?.links!=="none",relation:allowed?.label}));
      target.append(pathEditor(goal,{actor:role.actor_id,objects:this.catalog.actors.filter(known),
        enabled:allowed?.links!=="none",filter:allowed?.label}));
      target.append(probeEditor(goal,{
        actor:role.actor_id,objects:this.catalog.actors.filter(known),
        fields:this.catalog.axes.filter(([n])=>!allowed?.fields || includes(allowed.fields,n)),
        layers:this.layerDefs.filter(l=>!allowed?.layers || includes(allowed.layers,l.id))
      }));
      const time=row();
      optional(time,"最早时刻",goal,"earliest");
      optional(time,"最晚时刻",goal,"latest");
      target.append(time);
      for (const item of goal.population||[]) {
        const counts=row();
        optional(counts,"至少",item,"min",0);
        optional(counts,"至多",item,"max",0);
        target.append(this.text("对象类别",item,"category"),counts,
          toggle("只统计演化中新生的对象",!!item.generated_only,value=>item.generated_only=value),
          this.command("移除数量目标",()=>remove(goal,"population",item),id+"-goal"));
      }
      target.append(this.command("＋ 对象数量",()=>{(goal.population??=[]).push({category:"",min:1});},id+"-goal"));
      for (const item of goal.relations||[]) {
        const choose=key=>select(key==="from"?"起点":"终点",this.catalog.actors,item[key],v=>item[key]=v);
        const terms=row();
        optional(terms,"最短剩余时长",item,"min_remaining",0);
        if (allowed?.scheduled || item.stage) terms.append(label("关系阶段",select("关系阶段",
          [["active","有效"],["scheduled","待生效"],["open","有效或已预约"]],item.stage||"active",state=>{
            if (state==="active") delete item.stage;
            else item.stage=state;
          })));
        if (this.relationFields.length) {
          const fields=this.relationFields;
          terms.append(label("属性条件",select("属性条件",[["","任意值"],...fields.map(f=>[f.name,f.name])],
            item.where?.attribute||"",attribute=>{
              const field=fields.find(f=>f.name===attribute);
              if (!field) delete item.where;
              else item.where={attribute,op:"eq",value:field.kind==="text"?"":field.kind==="bool"?true:0};
              this.render();
            })));
          if (item.where) {
            const kind=fields.find(f=>f.name===item.where.attribute)?.kind;
            terms.append(label("比较",select("比较",["bool","text"].includes(kind)?comparisons.slice(0,2):comparisons,
              item.where.op,value=>item.where.op=value)),
              label("目标值",scalar("目标值",kind,item.where.value,value=>item.where.value=value)));
          }
        }
        target.append(row(choose("from"),choose("to")),this.text("关系名称",item,"label"),terms,
          toggle("开始时和每次行动后都要求满足",!!item.throughout,value=>item.throughout=value),
          label("期望关系",select("期望关系",[[true,"存在"],[false,"不存在"]],item.present,v=>item.present=v)),
          this.command("移除关系目标",()=>remove(goal,"relations",item),id+"-goal"));
      }
      target.append(this.command("＋ 关系状态",()=>{
        (goal.relations??=[]).push({from:role.actor_id,to:this.catalog.actors[0][0],label:"",present:true});
      },id+"-goal"));
      const available=this.rules.filter(([n])=>includes(role.rule_ids,n));
      const timed=available.filter(([n])=>this.catalog.rules.some(r=>same(r.id,n)&&r.action?.duration));
      for (const item of goal.pending||[]) {
        const counts=row();
        optional(counts,"至少",item,"min",0);
        optional(counts,"至多",item,"max",0);
        target.append(label("正在进行的行动",select("行动",timed,item.rule_id,v=>item.rule_id=v)),counts,
          this.command("移除未决目标",()=>remove(goal,"pending",item),id+"-goal"));
      }
      const process=this.command("＋ 未决行动数量",()=>{(goal.pending??=[]).push({rule_id:timed[0][0],min:1});},id+"-goal");
      process.disabled=!timed.length;
      target.append(process);
      const interruptible=timed.filter(([rid])=>this.catalog.rules.find(rule=>same(rule.id,rid))?.action?.cancellable!==false);
      if (interruptible.length || goal.allow_cancel?.length) {
        const ids=goal.allow_cancel||[];
        const interrupt=pickMany("允许主动取消的持续行动",interruptible,ids);
        interrupt.oninput=()=>{
          if (ids.length) goal.allow_cancel=ids;
          else delete goal.allow_cancel;
        };
        target.append(interrupt);
      }
      const rules=section(id+"-rules","行动与成本范围",open);
      const selected=goal.rules||[];
      const picks=pickMany("可选行动 · 不勾选时按角色权限",available,selected);
      picks.oninput=()=>{
        if (selected.length) goal.rules=selected;
        else delete goal.rules;
      };
      const dynamic=goalBindings(goal,available.map(([rule_id,title])=>({rule_id,title,
        arguments:this.catalog.rules.find(rule=>same(rule.id,rule_id))?.action?.arguments})),memory);
      target.addEventListener("input",dynamic.refresh);
      rules.append(picks,dynamic);
      for (const [n,name] of available) {
        const line=row();
        const cost=number(name+" · 单次成本",goal.costs?.[n]??"",value=>{
          if (cost.value==="") {
            if (goal.costs) delete goal.costs[n];
            if (!Object.keys(goal.costs||{}).length) delete goal.costs;
          } else (goal.costs??={})[n]=value;
        },1,1000000);
        cost.required=false;
        line.append(label(name+" · 单次成本",cost));
        const action=this.data.actions?.find(a=>same(a.rule_id,n));
        const inputs=this.catalog.rules.find(rule=>same(rule.id,n))?.action?.arguments;
        if (inputs?.length) {
          candidateSets(line,inputs,goal.parameters?.[n]||[],rows=>{
            if (!rows) return;
            if (rows.length) (goal.parameters??={})[n]=rows;
            else if (goal.parameters) {
              delete goal.parameters[n];
              if (!Object.keys(goal.parameters).length) delete goal.parameters;
            }
          });
        } else if (action?.parameter) {
          const candidates=node("input");
          candidates.value=goal.parameters?.[n]?.join(", ")||"";
          candidates.oninput=()=>{
            const values=candidates.value.trim().split(/[,，\s]+/).filter(Boolean);
            const ok=values.every(v=>/^-?\d+$/.test(v) && Number.isSafeInteger(Number(v)) &&
              Number(v)>=action.parameter.min && Number(v)<=action.parameter.max);
            candidates.setCustomValidity(ok?"":"请输入行动参数范围内的整数。");
            if (!values.length) {
              if (goal.parameters) delete goal.parameters[n];
              if (!Object.keys(goal.parameters||{}).length) delete goal.parameters;
            } else if (ok) (goal.parameters??={})[n]=values.map(Number);
          };
          line.append(label("候选参数 · 用逗号分隔",candidates));
        }
        rules.append(line);
      }
      optional(rules,"总成本限制",goal,"max_cost",0,32000000);
      optional(rules,"最多推演步数",goal,"max_depth",1,32);
      optional(rules,"最多候选行动",goal,"max_evaluations",1,32768);
      box.append(target,rules);
      const buttons=row();
      if (at) buttons.append(this.command("提高优先级",()=>{
        [list[at],list[at-1]]=[list[at-1],list[at]];
      },id));
      buttons.append(this.command("移除职责",()=>remove(role,"directives",entry),key));
      box.append(buttons);area.append(box);
    }
    return area;
  }

  controls(open) {
    const group=section("controls","共享对象的行动裁定",open);
    const shared=this.catalog.actors.filter(([id])=>this.data.roles.some(r=>same(r.actor_id,id)&&r.shared));
    const apply=(actor,control)=>{
      const rules=(this.data.controls||[]).filter(c=>!same(c.actor_id,actor));
      if (control) rules.push(control);
      if (rules.length) this.data.controls=rules;
      else delete this.data.controls;
    };
    if (!shared.length) group.append(node("p","可在角色与权限中开启共享。","wl-hint"));
    const modes=[["","任一获准席位行动"],["priority","按角色顺序优先"],["turns","按角色轮流"],["quorum","多人会签"]];
    for (const [id,title] of shared) {
      const roles=this.data.roles.filter(r=>same(r.actor_id,id));
      const rule=this.data.controls?.find(c=>same(c.actor_id,id));
      const key="control:"+id;
      const box=section(key,title+" · "+modes.find(([k])=>k===(rule?.mode||""))?.[1],open);
      group.append(box);
      box.append(label("裁定方式",select("裁定方式",modes,rule?.mode||"",mode=>{
        const next={actor_id:id,mode};
        if (rule?.rule_ids) next.rule_ids=rule.rule_ids;
        if (mode==="quorum") next.votes=2;
        apply(id,mode?next:null);
        this.render(key);
      })));
      if (!rule) continue;
      if (rule.mode==="quorum") {
        box.append(label("同意人数",number("同意人数",rule.votes,v=>rule.votes=v,2,64)),
          toggle("同一玩家和队友可分别计票",!!rule.separate_seats,on=>{
            if (on) rule.separate_seats=true;
            else delete rule.separate_seats;
          }),node("p","同一修订下的相同行动达到票数后执行。离席或世界改变会结束当前会签。","wl-hint"));
      } else {
        const order=rule.order||roles.map(r=>r.id);
        if (rule.mode==="priority") box.append(label("同一角色的席位顺序",select("优先席位",
          [["","不区分"],["player","玩家席位优先"],["companion","队友席位优先"]],rule.prefer||"",value=>{
            if (value) rule.prefer=value;
            else delete rule.prefer;
          })));
        else box.append(node("p","每次成功行动后轮到下一个有在席成员且获准使用该行动的角色。","wl-hint"));
        const actual=roles.map(r=>r.id);
        if (actual.length!==order.length || actual.some(name=>!order.includes(name)))
          box.append(this.command("按当前角色重新排列",()=>{delete rule.order;},key));
        order.forEach((name,i)=>{
          const line=row(node("span",(i+1)+" · "+(roles.find(r=>r.id===name)?.title||"已移除角色")));
          if (i) line.append(this.command("上移",()=>{
            rule.order=[...order];
            [rule.order[i-1],rule.order[i]]=[rule.order[i],rule.order[i-1]];
          },key));
          box.append(line);
        });
      }
      const choices=this.rules.filter(([rid])=>roles.some(r=>includes(r.rule_ids,rid)));
      const selected=rule.rule_ids||[];
      const scope=pickMany("适用行动 · 留空表示全部",choices,selected);
      scope.oninput=()=>{
        if (selected.length) rule.rule_ids=selected;
        else delete rule.rule_ids;
      };
      box.append(scope);
      if (selected.some(rid=>!choices.some(([item])=>same(item,rid))))
        box.append(this.command("清除已失去权限的行动",()=>{
          const keep=selected.filter(rid=>choices.some(([item])=>same(item,rid)));
          if (keep.length) rule.rule_ids=keep;
          else delete rule.rule_ids;
        },key));
    }
    for (const rule of this.data.controls||[]) if (!shared.some(([id])=>same(id,rule.actor_id)))
      group.append(this.command("移除已取消共享的对象设置 #"+rule.actor_id,()=>apply(rule.actor_id,null),"controls"));
    return group;
  }

  invalidRange(vision) {
    const values=[vision.x_field,vision.y_field];
    if (vision.z_field) values.push(vision.z_field);
    return !(vision.distance>0) || new Set(values.map(String)).size!==values.length ||
      values.some(id=>!id || vision.fields && !includes(vision.fields,id) ||
        !this.catalog.axes.some(([key])=>same(key,id)));
  }

  vision(role,open) {
    const key="vision:"+role.id;
    const box=section(key,"观察范围",open), spec=role.vision;
    const choices=[["","公开观察"],["world","全局"],["self","仅自己"],["objects","指定对象"],
      ["network","关系网络"],["range","空间距离"]];
    const render=()=>this.render();
    const choose=(option,items,field,defaultValue,handler)=>label(option,
      select(option,items,spec?.[field]??defaultValue,handler||((id)=>spec[field]=id)));
    const input=(name,field,max)=>{
      const item=number(name,spec[field],n=>spec[field]=n,1,max);
      if (max===undefined) {
        item.step="any";
        item.min=String(Number.MIN_VALUE);
        item.removeAttribute("max");
      }
      return label(name,item);
    };
    const {axes,actors,predicates,layers}=this.catalog;
    box.append(choose("可见对象",choices,"scope","",scope=>{
      if (!scope) delete role.vision;
      else {
        const vision={scope};
        if (spec?.fields) vision.fields=spec.fields;
        if (spec?.layers) vision.layers=spec.layers;
        if (spec?.scheduled) vision.scheduled=true;
        if (scope==="objects") vision.objects=[];
        if (scope==="network") Object.assign(vision,{hops:1,links:"visible"});
        if (scope==="range") Object.assign(vision,{metric:"plane",x_field:axes[0]?.[0],y_field:axes[1]?.[0],distance:1});
        role.vision=vision;
      }
      render();
    }));
    if (!spec) {
      box.append(node("p","可见全局公开属性和与自身有关的关系。","wl-hint"));
      return box;
    }
    if (spec.scope==="objects") box.append(pickMany("除自身以外可见",actors,spec.objects));
    if (spec.scope==="network") box.append(row(
      choose("追踪方向",[["both","双向"],["out","从自身出发"],["in","指向自身"]],"direction","both"),
      label("最大跳数",number("最大跳数",spec.hops??1,n=>spec.hops=n,1,32))),this.text("关系名 · 留空不限",spec,"label",true));
    if (spec.scope==="range") {
      const metric=spec.metric||"plane";
      box.append(choose("度量方式",[["plane","直角坐标"],["torus","双向环绕"],["sphere","球面"],["poincare","庞加莱圆盘"]],
        "metric","plane",value=>{
          spec.metric=value;
          for (const field of ["width","height","radius","z_field"]) delete spec[field];
          if (value==="torus") Object.assign(spec,{width:1,height:1});
          if (value==="sphere" || value==="poincare") spec.radius=1;
          render();
        }));
      if (axes.length<2) box.append(node("p","需要至少两个公开的数值属性。","wl-hint"));
      else box.append(row(choose(metric==="sphere"?"经度 · 毫度":"横坐标",axes,"x_field",null),
        choose(metric==="sphere"?"纬度 · 毫度":"纵坐标",axes,"y_field",null)));
      if (metric==="plane") box.append(choose("第三坐标",[["","二维"],...axes],"z_field","",value=>{
        if (value) spec.z_field=value;
        else delete spec.z_field;
      }));
      if (metric==="torus") box.append(row(input("横向周期","width"),input("纵向周期","height")));
      if (metric==="poincare") box.append(node("p","横纵坐标位于单位圆盘内部，空间半径决定距离单位。","wl-hint"));
      box.append(row(input("最大距离","distance"),...(["poincare","sphere"].includes(metric)?[input("空间半径","radius")]:[])));
    }
    box.append(choose("可见关系",[["self","与自身有关"],["visible","可见对象之间"],["none","不显示"]],
      "links",spec.scope==="network"?"visible":"self",key=>{
        spec.links=key;
        if (key==="none") delete spec.scheduled;
        render();
      }));
    if (spec.links!=="none") box.append(toggle("可见尚未生效的预约关系",!!spec.scheduled,on=>{
      if (on) spec.scheduled=true;
      else delete spec.scheduled;
      render();
    }));
    const limit=(name,field,items)=>{
      if (!items.length && !spec[field]) return;
      box.append(toggle("仅显示指定"+name,!!spec[field],on=>{
        if (on) spec[field]=items.map(([id])=>id);
        else delete spec[field];
        render();
      }));
      if (spec[field]) box.append(pickMany("可见"+name,items,spec[field]));
    };
    limit("公开属性","fields",predicates);
    limit("连续场","layers",layers);
    box.append(node("p","视野内的对象会随世界变化。本人专属属性只对自己开放。图层依赖的对象、属性和上游图层都须可见。","wl-hint"));
    return box;
  }

  newCondition(id = this.catalog.predicates[0][0]) {
    const kind = this.blueprint.kinds[id-1];
    return {entity_id:this.catalog.actors[0][0],field_id:id,op:"eq",value:kind === "bool" ? false : kind === "text" ? "" : 0};
  }

  conditions(owner,box,key,required) {
    const conditions = owner.conditions || [];
    if (conditions.length) box.append(node("p",required ? "以下条件全部成立时达成" : "以下条件全部成立时可用","wl-hint"));
    for (const c of conditions) {
      const grid = node("div",null,"gp-condition");
      const kind = this.blueprint.kinds[c.field_id-1];
      const choices = ["bool","text"].includes(kind) ? comparisons.slice(0,2) : comparisons;
      grid.append(select("判定实体",this.catalog.actors,c.entity_id,id => c.entity_id = id),
        select("判定属性",this.catalog.predicates,c.field_id,id => {
          Object.assign(c,this.newCondition(id),{entity_id:c.entity_id});
          this.render(key);
        }),
        select("比较方式",choices,c.op,op => c.op = op),
        scalar("比较值",kind,c.value,value => c.value = value));
      const remove = this.command("×",() => {
        conditions.splice(conditions.indexOf(c),1);
        if (!conditions.length) delete owner.conditions;
      });
      remove.setAttribute("aria-label","删除条件");
      remove.disabled = required && conditions.length === 1;
      grid.append(remove);
      box.append(grid);
    }
    const add = this.command("＋ 添加条件",() => (owner.conditions ??= []).push(this.newCondition()),key);
    add.disabled = !this.catalog.predicates.length || conditions.length >= 32;
    box.append(add);
  }

  actionInputs(box,rule) {
    const ports=rule.action?.arguments||[];
    const key="action:"+rule.id;
    const edit=(title,apply)=>this.command(title,apply,key);
    const reset=()=>this.render(key);
    const sources=()=>[rule.action?.computation,...(rule.action?.population||[]).map(row=>row.computation)]
      .flatMap(graph=>graph?.bindings||[]);
    const bound=id=>sources().some(binding=>binding.guard==="argument:"+id || binding.inputs.includes("argument:"+id));
    const roleInputs=()=>this.data.roles.flatMap(role=>role.directives||[]).flatMap(d=>d.goal.parameters?.[rule.id]||[]);
    const area=node("div",null,"tool-stack");
    area.append(node("strong","具名参数 · "+ports.length));
    const kinds=[["int","整数"],["real","实数"],["bool","开关"],["text","文字"]];
    const scalarDefault=kind=>kind==="bool"?false:kind==="text"?"":0;
    const fieldsFor=kind=>this.catalog.fields.filter(([id])=>this.blueprint.kinds[id-1]===kind);
    ports.forEach((port,i)=>{
      const group=node("div",null,"gp-effect");
      const field=this.text("参数标识",port,"id");
      field.lastChild.maxLength=64;
      field.lastChild.pattern="[^\\s:]+";
      const fixed=bound(port.id)||roleInputs().length>0||[rule.action?.communication?.message,rule.action?.communication?.claim].includes(port.id);
      field.lastChild.disabled=fixed;
      const type=select("参数类型",kinds,port.kind,value=>{
        port.kind=value;
        for (const name of ["default","samples","options","min","max","max_bytes","write"]) delete port[name];
        const choices=fieldsFor(value);
        if (choices.length) port.write={to:"actor",field:choices[0][0],op:"set"};
        reset();
      });
      type.disabled=fixed;
      group.append(row(field,this.text("向玩家显示的名称",port,"label",true),label("类型",type)),
        row(this.text("语义 · 可选",port,"semantic",true),this.text("单位 · 可选",port,"unit",true)));
      const options=fieldsFor(port.kind);
      const to=select("输入用途",[
        ["","供计算或消息通道读取"],...(options.length?[["actor","写入行动者"],["target","写入行动目标"],
          ...this.catalog.actors.map(([id,title])=>[id,"写入 · "+title])]:[])
      ],port.write?.to??"",target=>{
        if (target==="") delete port.write;
        else port.write={to:target,field:port.write?.field||options[0][0],op:port.write?.op||"set"};
        reset();
      });
      const line=row(label("输入用途",to));
      const numeric=port.kind==="int"||port.kind==="real";
      if (port.write) {
        line.append(label("接收属性",select("接收属性",options,port.write.field,id=>port.write.field=id)));
        if (numeric) line.append(label("操作",select("写入方式",[["set","设为输入值"],["add","加上输入值"]],
          port.write.op||"set",op=>port.write.op=op)));
      }
      group.append(line);
      const optionalNumber=(title,attr,min,max)=>{
        const value=number(title,port[attr]??"",n=>{
          if (!value.value) delete port[attr];else port[attr]=n;
        },min,max);
        if (port.kind==="real") value.step="any";
        value.required=false;
        return label(title,value);
      };
      if (numeric) group.append(row(optionalNumber("下限","min"),optionalNumber("上限","max")));
      if (port.kind==="text") group.append(optionalNumber("最多字节数","max_bytes",1,1024));
      const valueRow=row(toggle("提供默认值",Object.hasOwn(port,"default"),active=>{
        if (active) port.default=port.options?.[0]??port.min??scalarDefault(port.kind);
        else delete port.default;
        reset();
      }));
      if (Object.hasOwn(port,"default")) valueRow.append(label("默认值",scalar("默认值",port.kind,port.default,v=>port.default=v)));
      group.append(valueRow);
      const choices=(attr,title)=>{
        const values=port[attr]||[];
        const controls=node("div",null,"tool-stack");
        values.forEach((value,n)=>{
          controls.append(row(label(title+" "+(n+1),scalar(title,port.kind,value,v=>values[n]=v)),
            edit("移除",()=>{values.splice(n,1);if (!values.length) delete port[attr];})));
        });
        const add=edit("＋ "+title,()=>{
          const initial=attr==="samples"?port.options?.find(v=>!values.includes(v)):undefined;
          (port[attr]??=[]).push(initial??port.min??scalarDefault(port.kind));
        });
        add.disabled=values.length>=128;
        controls.append(add);
        group.append(controls);
      };
      choices("options","限制玩家可选值");
      choices("samples","供 Agent 规划的候选值");
      group.append(node("p","接入计算时使用 argument:"+port.id+"。"+(fixed?"请先调整引用此参数的计算或角色职责，再改标识和类型。":""),"wl-hint"));
      const remove=edit("移除参数",()=>{
        ports.splice(i,1);
        if (!ports.length) {
          delete rule.action.arguments;
          if (Object.keys(rule.action).every(k=>k==="name")) delete rule.action;
        }
      });
      remove.disabled=fixed;
      group.append(remove);
      area.append(group);
    });
    const add=edit("＋ 具名参数",()=>{
      const {fields}=this.catalog;
      let n=ports.length+1;
      while (ports.some(port=>port.id==="input_"+n)) ++n;
      const target=fields.find(([id])=>!ports.some(port=>port.write?.to==="actor" && same(port.write.field,id)) &&
        !rule.effects.some(effect=>effect.selector==="actor" && same(effect.field,id)));
      const next={id:"input_"+n,kind:target?this.blueprint.kinds[target[0]-1]:"int"};
      if (target) next.write={to:"actor",field:target[0],op:"set"};
      (rule.action??={name:rule.title}).arguments=ports;
      ports.push(next);
    });
    add.disabled=ports.length>=16 || hasParameter(rule);
    area.append(add);
    if (ports.length) {
      const speech=rule.action?.communication;
      const controls=node("div",null,"gp-effect");
      const channel=(ruleID)=>this.data.roles.filter(r=>r.knowledge?.channels?.some(item=>same(item.rule_id,ruleID)));
      const set=(id,kind)=>{
        if (channel(rule.id).length) throw Error("请先在角色的消息通道中解除这项行动。");
        const spoken=rule.action.communication??={audience:"target"};
        if (!id) delete spoken[kind];
        else {
          if (spoken.message===id) delete spoken.message;
          if (spoken.claim===id) delete spoken.claim;
          spoken[kind]=id;
        }
        if (!spoken.message&&!spoken.claim) delete rule.action.communication;
        reset();
      };
      const usages=ports.filter(p=>p.id).map(p=>[p.id,p.label||p.id,p.kind]);
      const message=select("对白参数",[["","无对白"],...usages.filter(p=>p[2]==="text")],speech?.message||"",id=>set(id,"message"));
      const claim=select("声称参数",[["","无声称"],...usages],speech?.claim||"",id=>set(id,"claim"));
      const linked=channel(rule.id);
      message.disabled=claim.disabled=!!linked.length;
      controls.append(node("strong","交流"),row(label("原文传递",message),label("对属性的声称",claim)));
      if (speech) {
        const receiver=select("交流范围",[["target","只发给本次行动目标"],["named","发给配置了接收通道的角色"]],speech.audience,value=>{
          speech.audience=value;
          for(const listener of linked) for(const item of listener.knowledge.channels)
            if (same(item.rule_id,rule.id)) item.audience=value;
          reset();
        });
        controls.append(label("交流范围",receiver),node("p",linked.length?
          "接收角色 · "+linked.map(item=>item.title).join("、")+"。修改传递内容前请先解除相关通道。":
          "在接收角色的「观察、遗忘与消息通道」中选择这项行动。对白使用文字参数的原文。","wl-hint"));
      }
      area.append(controls);
    }

    if (hasParameter(rule)) area.append(node("p","此行动已使用单个整数参数。改用具名输入前请解除原参数的绑定。","wl-hint"));
    box.append(area);
  }

  actionDefinition(box,rule,action) {
    const model = this.blueprint;
    const name = this.text("行动名称",rule,"title");
    const field = name.lastChild;
    field.maxLength = 48;
    field.id = this.prefix+"name-"+rule.id;
    field.className = "gp-action-title";
    field.addEventListener("input",() => {
      const text = rule.title || "未命名行动";
      box.firstChild.textContent = text;
      for (const ref of this.box.querySelectorAll("[data-rule]"))
        if (same(ref.dataset.rule,rule.id)) ref.lastChild.textContent = text;
      for (const option of this.box.querySelectorAll(".gp-restart option"))
        if (same(option.value,rule.id)) option.textContent = text;
    });
    box.append(name);
    if (rule.action) {
      const effects=[];
      if (rule.action.elapsed) effects.push("耗时 "+rule.action.elapsed);
      if (rule.action.duration) effects.push("持续 "+rule.action.duration+(rule.action.cancellable===false?" · 无法中止":" · 可中止"));
      if (rule.action.reserve) effects.push("扣除 "+rule.action.reserve.amount+" "+this.catalog.fields[rule.action.reserve.field-1][1]+" · 其中启动消耗 "+(rule.action.reserve.spent||0));
      if (rule.action.computation) effects.push("计算 "+rule.action.computation.bindings.length);
      if (rule.action.links) effects.push("关系变化 "+rule.action.links.length);
      box.append(node("p",effects.join(" · "),"wl-hint"));
    }
    this.actionInputs(box,rule);
    const refresh = () => {
      if (!hasTarget(rule)) delete action.targets;
      if (!hasParameter(rule)) delete action.parameter;
    };
    rule.effects.forEach((effect,index) => {
      const item = node("div",null,"gp-effect");
      item.dataset.key = "effect:"+effect.index;
      const header = row(node("strong","效果 "+(index+1)));
      if (rule.effects.length > 1 || rule.action) header.append(this.command("移除效果",() => {
        model.removeEffect(rule,index);
        refresh();
      }));
      item.append(header);
      triggerWindow(item,this.domains,effect);
      const control = (title,key,input) => {
        input.id = "compose-law-"+(effect.index+1)+"-"+key;
        return label(title,input);
      };
      const value = (title,key,min) => control(title,key,number(title,effect[key],n => effect[key] = n,min));
      const kind = model.kinds[effect.field-1];
      const attribute = (title,key) => control(title,key,
        select(title,key === "source" ? this.catalog.integers : this.catalog.fields,effect[key],id => {
          if (key === "source") effect[key] = id;
          else {
            model.setField(effect,id);
            refresh();
            this.render();
          }
        }));
      const options = [...this.catalog.actors.map(([id,title]) => [id,"固定 · "+title]),
        ["actor","角色自身"],["target","玩家自选目标"]];
      const selected = !effect.selector || effect.selector === "fixed" ? effect.entity : effect.selector;
      const target = select("作用对象",options,selected,choice => {
        if (typeof choice === "number") {
          effect.entity = choice;
          delete effect.selector;
        } else effect.selector = choice;
        refresh();
        this.render();
      });
      const operator = select("效果类型",kind === "int" ? operations : [["set","设定"]],effect.op,op => {
        model.setOperation(effect,op);
        refresh();
        this.render();
      });
      item.append(row(control("作用对象","selector",target),attribute("属性","field")));
      const op = control("效果类型","op",operator);
      if (kind !== "int") {
        item.append(row(op,control("设定值","amount",scalar("设定值",kind,effect.amount,n => effect.amount=n))));
      } else if (effect.op === "when") {
        item.append(row(op,attribute("判断属性","source")),value("判断属性至少为","threshold"),
          row(value("满足时增加","amount"),value("否则增加","otherwise")));
      } else {
        const amount = effect.op === "set" ? "设定值" : "增量";
        item.append(row(op,value((effect.use_parameter && this.enabled ? "默认" : "")+amount,"amount")));
        if (effect.op === "cycle") item.append(value("循环周期","period",2));
        else if (!rule.action?.arguments?.length) item.append(toggle(amount+"由玩家输入",this.enabled && effect.use_parameter,on => {
          effect.use_parameter = on;
          if (on) {
            this.enabled = true;
            action.parameter ??= {label:"数量",min:Math.min(0,effect.amount),max:Math.max(10,effect.amount)};
          }
          refresh();
          this.render();
        }));
      }
      box.append(item);
    });
    const add = this.command("＋ 添加效果",() => {
      model.addEffect(rule);
      return "effect:"+rule.effects.at(-1).index;
    });
    add.id = this.prefix+"add-effect-"+rule.id;
    add.disabled = model.size >= 512 || !this.catalog.fields.length || !this.catalog.actors.length;
    box.append(add);
  }

  actionSettings(box,rule,action) {
    const {actors} = this.catalog;
    box.append(this.text("向玩家说明效果",action,"description",true));
    if (hasTarget(rule) || action.targets) {
      const selected = action.targets || [];
      const targets = pickMany("可选目标 · 留空表示不限",actors,selected);
      targets.oninput = () => {
        if (selected.length) action.targets = selected;
        else delete action.targets;
      };
      box.append(targets);
    }
    if (hasParameter(rule) || action.parameter) {
      const p = action.parameter ??= {label:"数量",min:1,max:10};
      if (rule.effects?.filter(effect => effect.use_parameter).length > 1)
        box.append(node("p","这次行动的所有可调效果共用同一个数值。","wl-hint"));
      box.append(this.text("整数参数",p,"label"),row(
        label("最小值",number("最小值",p.min,n => p.min = n)),
        label("最大值",number("最大值",p.max,n => p.max = n))));
    }
  }

  actions(open) {
    const model = this.blueprint;
    const rules = this.catalog.rules.filter(rule => this.enabled || rule.effects);
    const group = section("actions","行动与效果"+" · "+rules.length,open);
    const add = this.command("＋ 添加行动",() => "action:"+model.add().id);
    add.id = this.prefix+"add-action";
    add.disabled = model.size >= 512 || !this.catalog.fields.length || !this.catalog.actors.length;
    if (!rules.length) group.open = true;
    const dialogue=this.command("＋ 添加对白行动",()=>"action:"+model.addDialogue().id);
    dialogue.disabled=!this.catalog.actors.length || rules.length>=512;
    group.append(row(add,dialogue));
    if (this.enabled) group.append(node("p",null,"gp-unassigned wl-hint"));
    if (add.disabled) group.append(node("p",!this.catalog.actors.length ? "请先添加行动者。" :
      !this.catalog.fields.length ? "属性效果需要先定义属性。关系行动可在「关系变化」里创建。" :
      "自动法则与行动效果合计最多 512 条。","wl-hint"));
    const actions = this.data.actions ??= [];
    for (const rule of rules) {
      const key = "action:"+rule.id;
      const box = section(key,rule.title,open);
      let action = actions.find(a => same(a.rule_id,rule.id));
      if (!action) {
        action = {rule_id:rule.id};
        actions.push(action);
      }
      if (rule.effects) this.actionDefinition(box,rule,action);
      if (this.enabled) {
        this.actionSettings(box,rule,action);
        this.conditions(action,box,key,false);
      }
      if (rule.effects) {
        const remove = this.command("删除行动",() => model.remove(rule,this.data));
        remove.id = this.prefix+"remove-action-"+rule.id;
        remove.classList.add("gp-remove");
        remove.title = "一并移除此行动的角色授权、条件和重玩设置";
        box.append(remove);
      }
      group.append(box);
    }
    return group;
  }

  conditionalText(open,ending) {
    const type = ending ? "ending" : "scene";
    const key = type+"s", labelText = ending ? "结局" : "场景";
    const entries = this.data[key] || [];
    const group = section(key,(ending ? "结局与重玩" : "场景与提示")+" · "+entries.length,open);
    if (ending) {
      group.append(node("p","按顺序判断，首个满足的结局结束本局。没有结局时可持续游玩。","wl-hint"));
    } else {
      const hide = toggle("隐藏条件未满足的行动",this.data.hide_unavailable === true,on => {
        this.data.hide_unavailable = on;
      });
      hide.firstChild.id = this.prefix+"hide-unavailable";
      group.append(hide,node("p","显示第一个满足条件的场景。可以用它写剧情，也可以提示轮到谁行动。","wl-hint"));
    }
    entries.forEach((entry,i) => {
      const item = type+":"+i;
      const box = section(item,(i+1)+" · "+entry.title,open);
      const title = this.text(labelText+"名",entry,"title");
      title.lastChild.addEventListener("input",() => box.firstChild.textContent = (i+1)+" · "+entry.title);
      if (ending) box.append(row(title,label("结果",select("结果",outcomes,entry.outcome,v => entry.outcome = v))));
      else box.append(title,this.text("场景描述",entry,"text",false,true));
      this.conditions(entry,box,item,true);
      const buttons = row();
      if (i) buttons.append(this.command("上移",() => {
        [entries[i-1],entries[i]] = [entry,entries[i-1]];
      },type+":"+(i-1)));
      buttons.append(this.command("移除"+labelText,() => {
        entries.splice(i,1);
        if (!entries.length) {
          delete this.data[key];
          if (ending) delete this.data.restart_rule_id;
        }
      }));
      box.append(buttons);
      group.append(box);
    });
    const add = this.command("＋ 添加"+labelText,() => (this.data[key] ??= []).push({
      title:labelText+" "+(entries.length+1),conditions:[this.newCondition()],...(ending ? {outcome:"win"} : {text:""}),
    }),type+":"+entries.length);
    add.id = this.prefix+"add-"+type;
    add.disabled = !this.catalog.predicates.length || entries.length >= (ending ? 32 : 64);
    group.append(add);
    if (ending && entries.length) {
      const choices = [["","无"],...this.catalog.rules.filter(rule=>!rule.action?.duration).map(r=>[r.id,r.title])];
      const restart = select("重玩动作",choices,this.data.restart_rule_id,id => {
        if (id) this.data.restart_rule_id = id;
        else delete this.data.restart_rule_id;
      });
      restart.className = "gp-restart";
      group.append(label("重玩动作",restart),
        node("p","该动作仅在结局后开放。请选择能恢复开局的法则，并给角色开放它。","wl-hint"));
    }
    return group;
  }
}
