import {packageEditor} from "./work-editors.js";
import {extensionEditor} from "./native-extensions.js";
import {applicationEditor} from "./application-editor.js";
import {bindClock,ruleNumbers} from "./blueprint-actions.js";
import {objectEdits} from "./property-inspector.js";
import {chronologyEditor} from "./chronology.js";
import {populationEditor} from "./population.js";
import {lawEditor,relationEditor,processEditor} from "./world-laws.js";
import {structureEditor} from "./blueprint-structure.js";
import {semanticEditor} from "./world-semantics.js";
import {packageSettings} from "./spatial-tools.js";

const $ = id => document.getElementById(id);
function element(tag,text,cls) {
  const el = document.createElement(tag);
  if (text != null) el.textContent = text;
  if (cls) el.className = cls;
  return el;
}

function group(parent,title,fold = false) {
  const box = element(fold ? "details" : "div",null,"compose-group");
  box.append(element(fold ? "summary" : "strong",title));
  parent.append(box);
  return box;
}

function choices(select, options, preferred) {
  select.replaceChildren(...options.map(([value,label]) => new Option(label,value)));
  if (options.some(([value]) => value === preferred)) select.value = preferred;
}


// A sampled step is a real trial boundary. Never infer intermediate values
// by interpolating between the initial state and the final state.
export class DefinitionForm {
  constructor({surface,openTask,changed}) {
    this.properties = surface.properties;
    this.computation = surface.computation;
    this.surface = surface;
    this.openTask = openTask;
    this.changed = changed;
    this.reset();
  }

  reset() {
    this.source = this.participation = this.loading = null;
    this.readers = [];
    this.stepNotes = new Map();
    this.policy = {};
    this.packageEdits = [];
    this.properties.reset();
    for (const id of ["definition-fields","definition-laws","definition-participation"])
      $(id).replaceChildren();
  }

  get editingForm() { return Boolean($("compose-fields").querySelector('details[data-dirty="true"]')); }
  get unfinished() { return this.editingForm || this.computation.dirty; }

  read(applyingModel = false) {
    if (this.editingForm || this.computation.dirty && !applyingModel)
      throw new Error("请先确认或取消还在编辑的内容。");
    const proposal = structuredClone(this.source);
    for (const read of this.readers) read(proposal);
    const requested=proposal.clock?.rule_id;
    if (requested!=null && proposal.kind==="blueprint") proposal.clock.rule_id=ruleNumbers(this.source).advance;
    this.participation?.apply(proposal);
    if (requested!=null && proposal.kind==="blueprint") bindClock(proposal,requested);
    if (this.packageEdits.length) packageEditor(this.surface.document.profile.authoring).applyEdits(proposal,this.packageEdits);
    if (Object.keys(this.policy).length) proposal.policy = {...proposal.policy,...this.policy};
    return proposal;
  }

  // Actor permissions are relevant only when an author asks to edit participation.
  async editParticipation() {
    const source = this.source;
    if (source?.kind !== "blueprint" || this.participation || this.loading) return;
    const view = $("definition-participation");
    const request = this.loading = {};
    view.textContent = "正在读取参与方式…";
    try {
      if (!$("participation-style")) {
        const style = element("link");
        style.rel = "stylesheet";
        style.id = "participation-style";
        style.href = new URL("./participation.css",import.meta.url).href;
        document.head.append(style);
      }
      const {ParticipationEditor} = await import("./participation.js");
      if (this.loading !== request) return;
      view.replaceChildren();
      this.participation = new ParticipationEditor(view,"compose",source,this.surface.graphics);
    } catch {
      if (this.loading !== request) return;
      const retry = element("button","重新加载参与方式","btn");
      retry.onclick = () => this.editParticipation();
      view.replaceChildren(retry);
    } finally {
      if (this.loading === request) this.loading = null;
    }
  }

  render(proposal, profile) {
    this.reset();
    this.source = proposal;
    this.profile = profile;
    const box = $("definition-fields");
    const input = (parent,label,value,write,settings = {}) => {
      const row = element("label",label);
      const el = element(settings.options ? "select" : settings.multiline ? "textarea" : "input");
      if (settings.options) choices(el,settings.options,String(value));
      else {
        if (settings.multiline) el.rows = 2;
        else el.type = typeof value === "number" ? "number" : "text";
        if (el.type === "number") {
          el.step = settings.step || "1";
          el.min = settings.min ?? Number.MIN_SAFE_INTEGER;
          el.max = settings.max ?? Number.MAX_SAFE_INTEGER;
        }
        el.required = !settings.optional;
        el.value = value;
      }
      if (settings.id) el.id = settings.id;
      row.append(el);
      parent.append(row);
      this.readers.push(p => {
        if (!el.validity.valid) {
          this.openTask(el.closest("[data-pane]")?.dataset.pane || "settings");
          const panel = el.closest("details");
          if (panel) panel.open = true;
          el.reportValidity();
          throw new Error("请检查“"+label+"”的值。");
        }
        const next = el.type === "number" ? el.valueAsNumber : typeof value === "boolean" ? el.value === "true" : el.value;
        if (next !== value) write(p,next);
      });
      return el;
    };
    input(box,"作品名称",proposal.title,(p,v) => p.title = v,{id:"compose-title"});
    input(box,"世界简介",proposal.summary,(p,v) => p.summary=v,{id:"compose-description",multiline:true});
    extensionEditor(box,proposal,profile,this.readers,this.surface.document?.catalog);
    if (proposal.kind === "package") {
      packageSettings(box,{proposal,profile},{input,group,readers:this.readers});
      if (profile?.authoring?.objects) this.readers.push(next=>{
        const changes=this.properties.read();
        if (changes.length) next.objects.push(objectEdits(profile.authoring.objects,changes));
      });
      return;
    }
    input(box,"自动推进间隔（毫秒）",proposal.clock?.interval_ms ?? 0,(p,value) => {
      if (value) p.clock = {...p.clock,interval_ms:value};
      else if (p.clock) {delete p.clock.interval_ms;if (!Object.keys(p.clock).length) delete p.clock;}
    },{id:"compose-clock",min:0,max:86400000});
    box.append(element("p","0 关闭自动推进。设置正数即可让世界时间持续前进，试运行仍按指定步数推进。","wl-hint"));
    const clock=group(box,"推进规则",true);
    const ids=ruleNumbers(proposal);
    input(clock,"时钟标识",proposal.clock?.rule_id??ids.advance,(target,value)=>{
      target.clock={...target.clock,rule_id:value};
    },{min:1});
    input(clock,"推进量",proposal.clock?.delta??1,(target,value)=>target.clock={...target.clock,delta:value},{min:1});
    input(clock,"标识名",proposal.clock?.name??"advance",(target,value)=>target.clock={...target.clock,name:value});
    input(clock,"显示名称",proposal.clock?.title??"推进一步",(target,value)=>target.clock={...target.clock,title:value});
    applicationEditor(box,proposal,this.readers);
    const commit = key => edit => {
      const next = this.read();
      const focus = edit(next);
      this.render(next,profile);
      this.changed(false);
      this[key](focus);
    };
    this.focusCalendars=chronologyEditor(box,proposal,commit("focusCalendars"));
    this.focusStructure = structureEditor(box,proposal,commit("focusStructure"));
    this.focusRelation = relationEditor(box,proposal,commit("focusRelation"));
    this.focusSemantics=semanticEditor(box,proposal,commit("focusSemantics"),this.changed,
      this.surface.planner?.catalog.computation?.library,this.surface.planner?.catalog.classes||[]);
    const fields = proposal.fields.map(f => f.unit ? `${f.name}（${f.unit}）` : f.name);
    this.readers.push(next => {
      for (const {entity_id,field_id,value} of this.properties.read())
        next.entities[entity_id-1].values[field_id-1] = value;
    });
    this.focusPopulation=populationEditor($("definition-laws"),proposal,commit("focusPopulation"),
      this.surface.planner?.catalog.computation?.library||[]);
    this.focusProcess=processEditor($("definition-laws"),proposal,commit("focusProcess"));
    this.focusLaw = lawEditor($("definition-laws"),proposal,commit("focusLaw"),(row,law,index) => {
      const edit = (key,label,min) => input(row,label,law[key],(p,v) => p.laws[index][key] = v,
        {id:`compose-law-${index+1}-${key}`,min});
      if (law.op === "when") edit("threshold",fields[law.source-1]+" ≥");
      if (law.op === "set") {
        const type = proposal.fields[law.field-1].kind;
        input(row,"设定值",law.amount,(p,v) => p.laws[index].amount = v,{
          id:"compose-law-"+(index+1)+"-amount",step:type === "real" ? "any" : "1",
          options:type === "bool" ? [["true","开启"],["false","关闭"]] : null,
          multiline:type === "text",optional:type === "text"
        });
      } else edit("amount",law.op === "when" ? "满足时增加" : "增加");
      if (law.op === "cycle") edit("period","循环周期",2);
      if (law.op === "when") {
        edit("otherwise","否则增加");
        const note = element("span");
        note.id = "compose-condition-"+(index+1);
        this.stepNotes.set(law.name,note);
        row.append(note);
      }
    });
  }
}
