import {surfaceLayers} from "./application.js";
import {ViewFeedback} from "./feedback-playback.js";
import { objectViews,panelViews } from "./presentations.js";
import {authoredViews} from "./blueprint-board.js";
import "./blueprint-diagram.js";
import "./blueprint-directory.js";
import "./blueprint-space.js";

const $ = id => document.getElementById(id);
function text(tag, value) {
  const node = document.createElement(tag);
  node.textContent = value;
  return node;
}

function valueText(value, unit) {
  if (value == null) return "—";
  if (typeof value === "boolean") return value ? "是" : "否";
  return String(value) + (unit ? " " + unit : "");
}

// Keep the player's visible world separate from the companion's projection,
// control lease and session. IDs stay strings, including large identities.
function project(view) {
  const fields = new Map(view.fields.map(field => [field.name,field]));
  const cast = new Map(view.roles.map(role => [role.actor_id,role.title]));
  const ours = view.player?.actor_id, theirs = view.companion?.actor_id;
  const objects = new Map(view.entities.map(({id,name,category,fields:values}) => {
    const seat = id === ours ? (id === theirs ? "你和队友" : "你") : id === theirs ? "AI 队友" : "";
    const metrics = Object.entries(values || {}).map(([key,value]) => {
      const field = fields.get(key);
      return {key,value,label:field?.label || key,reading:valueText(value,field?.unit)};
    });
    return [id,{id,name,category,kind:category === "entity" ? "" : category || "",seat,metrics,connections:[]}];
  }));
  const relations = [];
  for (const link of [...view.relations||[],...view.scheduled_relations||[]]) {
    const from = objects.get(link.from_entity), to = objects.get(link.to_entity);
    if (from && to && link.stage!=="scheduled") relations.push(link);
    const label = (link.label || "关联")+(link.stage==="scheduled"?" · "+link.begin+" 生效":"")+
      (link.until!=null?" · "+link.until+" 到期":"")+Object.entries(link.properties||{}).map(([k,v])=>" · "+k+" "+v).join("");
    if(from) from.connections.push({id:link.to_entity,title:label+" → "+(to?.name||link.to_name||link.to_entity)});
    if (from!==to && to) to.connections.push({id:link.from_entity,title:label+" ← "+(from?.name||link.from_name||link.from_entity)});
  }
  return {objects,fields,relations,scheduled:view.scheduled_relations||[],cast,window:view.window,actor:ours,role:view.player?.role_id,kind:view.kind,layers:surfaceLayers(view.layers,view.application),application:view.application,revision:view.revision,
    choices:view.choices||[],views:view.views||[],time:view.world_time};
}

export class BlueprintScene {
  constructor(onSelect, signal, toast, sample, choose) {
    this.choose=choose;
    this.sample=sample;
    this.onSelect = onSelect;
    this.toast = toast;
    this.root = $("blueprint-scene");
    this.picker = $("bp-views");
    this.notices=new ViewFeedback(signal,toast);
    this.details = $("blueprint-object");
    this.stats = $("bp-stats");
    panelViews.addEventListener("change",()=>{
      if (this.projection) this.show(this.active||this.choices[0]);
    },{signal});
    objectViews.addEventListener("change",() => {
      if (this.projection) this.discover();
    },{signal});
  }

  update(view) {
    this.notices.update(view);
    const previous = this.projection;
    const projection = this.projection = project(view);
    if (!projection.objects.has(this.selected))
      this.selected = projection.objects.has(projection.actor) ? projection.actor : view.entities[0]?.id;
    this.discover();
    const entry = this.choices.find(item=>item.id===this.active?.id) || this.choices[0];
    if (previous?.role !== projection.role || previous?.actor !== projection.actor) {
      this.targeting(null);
      this.detach();
    }
    this.show(entry);
  }

  discover() {
    const signature=JSON.stringify([this.projection.views,this.projection.application]);
    if (this.signature!==signature) {
      this.boards=authoredViews(this.projection.views);
      const entry=this.projection.application?.entry;
      const first=this.boards.findIndex(board=>board.id==="board:"+entry);
      if (first>0) this.boards.unshift(...this.boards.splice(first,1));
      this.signature=signature;
    }
    const builtins=objectViews.matching(this.projection,entry => {
      if (this.choices?.includes(entry)) this.toast("当前无法使用「"+entry.label+"」。",true);
    });
    const tools=this.projection.application?.tools;
    const choices=this.boards.concat(tools?tools.flatMap(id=>builtins.filter(tool=>tool.id===id)):builtins);
    if (!choices.length) {
      this.unbound??={id:"empty",label:"视图",mount:({root})=>{
        root.append(text("p","当前角色没有可用的作品视图。","bp-hint"));
        return {update(){},select(){}};
      }};
      choices.push(this.unbound);
    }
    if (this.choices?.length === choices.length && choices.every((item,i) => item === this.choices[i])) return;
    this.choices = choices;
    this.picker.hidden = choices.length < 2;
    this.picker.replaceChildren(...choices.map(item => {
      const button = text("button",item.label);
      button.type = "button";
      button.dataset.view = item.id;
      button.setAttribute("aria-controls","blueprint-scene");
      button.setAttribute("aria-pressed",String(item === this.active));
      button.onclick = () => this.show(item);
      return button;
    }));
  }

  // The host may already have accepted an action. A presentation failure
  // must not be reported as an action failure or trigger resubmission.
  display(render) {
    try { return render(); }
    catch (error) {
      const name=this.active?.label || "表现组件";
      this.detach();
      const notice=text("p",name+"无法显示，请重新选择视图。");
      notice.setAttribute("role","alert");
      this.root.append(notice);
      this.toast(error.message || name+"无法显示。",true);
    }
  }

  show(entry) {
    this.display(() => this.render(entry));
  }

  render(entry) {
    if (this.active !== entry) {
      this.detach();
      this.active = entry;
      this.events = new AbortController();
      const signal = this.events.signal;
      this.root.dataset.view = entry.id;
      this.root.parentElement.scrollTop = 0;
      this.component = entry.mount({
        root:this.root, details:this.details, stats:this.stats, signal, sample:this.sample,
        choose:(rule,id,interaction)=>{if (!signal.aborted) this.choose(rule,id,interaction);},
        select:id => { if (!signal.aborted) this.select(id); },
      });
      for (const button of this.picker.children)
        button.setAttribute("aria-pressed",String(button.dataset.view === entry.id));
    }
    this.detail();
    this.component.update(this.projection,this.selected);
    this.notices.show(entry.id);
    this.component.targeting?.(this.target);
  }

  // A scene only selects a candidate. The active role's form validates it,
  // supplies the parameters and submits the player's explicit action.
  select(id, reveal = false) {
    if (!this.projection?.objects.has(id)) return;
    this.selected = id;
    this.detail();
    this.display(() => this.component?.select(id,reveal));
    this.onSelect(id);
  }

  targeting(choice) {
    const next = choice?.available && choice.requires_target ? choice : null;
    if (next === this.choice) return;
    this.choice = next;
    this.target = next && {id:next.rule_id,title:next.title,ids:new Set(next.targets.map(item => item.id))};
    this.display(() => this.component?.targeting?.(this.target));
  }

  detail() {
    const item = this.projection.objects.get(this.selected);
    this.details.hidden = !item;
    $("bp-object-title").textContent = item?.name || "";
    $("bp-object-kind").textContent = item?.kind || "";
    this.stats.replaceChildren();
    const links = $("bp-connections");
    links.replaceChildren();
    if (!item) return;
    for (const metric of item.metrics) {
      const row = document.createElement("div");
      row.append(text("dt",metric.label),text("dd",metric.reading));
      this.stats.append(row);
    }
    for (const {id,title} of item.connections) {
      const button = text("button",title);
      button.type = "button";
      if (!this.projection.objects.has(id)) button.title="单独查看关联对象";
      button.onclick = () => this.projection.objects.has(id)?this.select(id,true):this.followLink?.(id);
      links.append(button);
    }
  }

  feedback(message, changes = [], failed = false) {
    const notice = $("blueprint-feedback");
    notice.classList.toggle("error-text",failed);
    notice.replaceChildren();
    if (message) notice.append(text("p",message));
    if (!changes.length) return;
    const list = document.createElement("ul");
    for (const change of changes) {
      const label = this.projection.fields.get(change.field)?.label || change.field;
      const row = text("li",change.name+" · "+label);
      row.append(text("strong",valueText(change.before)+" → "+valueText(change.after,change.unit)));
      list.append(row);
      if (!matchMedia("(prefers-reduced-motion: reduce)").matches)
        this.display(() => this.component?.marker?.(change.entity_id)?.animate(
          [{filter:"brightness(1.75)"},{filter:"brightness(1)"}],{duration:800}));
    }
    notice.append(list);
  }

  detach() {
    this.events?.abort();
    try { this.component?.dispose?.(); }
    catch { this.toast("「"+this.active.label+"」未能正常关闭。",true); }
    this.root.replaceChildren();
    this.component = this.active = null;
  }

  dispose() {
    this.detach();
    this.picker.replaceChildren();
    this.details.hidden = true;
    $("bp-object-title").textContent = $("bp-object-kind").textContent = "";
    $("bp-connections").replaceChildren();
    this.stats.replaceChildren();
    this.feedback("");
  }
}
