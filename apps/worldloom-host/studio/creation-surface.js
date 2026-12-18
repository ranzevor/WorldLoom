import {packageEditor} from "./work-editors.js";
import {creatorTool} from "./api.js";
import {PropertyInspector} from "./property-inspector.js";
import {ComputationEditor} from "./computation-editor.js";
import {WorldCanvas} from "./world-canvas.js";
import {regionEditor} from "./regions.js";
import {policyFields} from "./spatial-tools.js";

const $ = id => document.getElementById(id);
function options(select, rows, preferred = select.value) {
  select.replaceChildren(...rows.map(([id,label]) => new Option(label,id)));
  if (rows.some(([id]) => String(id) === String(preferred))) select.value = preferred;
}

// A project and a running instance lend their current view to the same canvas.
// Only the active document handles commands and owns the state being edited.
export class CreationSurface {
  constructor() {
    this.canvas = new WorldCanvas($("world-canvas"), item => this.select(item),
      (x,row) => this.document?.locate?.(x,row), zoom => $("world-zoom-level").textContent = zoom+"%");
    this.canvas.editRegions=(browser,signal)=>regionEditor(this,browser,signal);
    this.canvas.sample=(query,signal)=>{
      const doc=this.document;
      if (doc.sourceKind==="instance")
        return creatorTool("trial",{op:"sample",world_key:doc.key,expected_revision:doc.doc.revision,query},{signal});
      const at_step=doc.stage==="initial" ? 0 : doc.stage==="sample" ? doc.timeline.steps[doc.frame] : doc.result.steps;
      return creatorTool("compose",{op:"sample",proposal:doc.result.proposal,query,at_step:Number(at_step)},{signal});
    };
    this.properties = new PropertyInspector(this);
    this.computation = new ComputationEditor(this);
    this.bindControls();
  }

  attach(document) {
    this.document?.workView?.reset();
    this.document = document;
    this.properties.reset();
    this.computation.reset();
    this.canvas.clear();
    this.releaseEditor();
    for (const id of ["world-step-count","world-step","world-play","world-policy","compose-fields","world-properties"])
      $(id).disabled = false;
    $("commit-edits").disabled = true;
    $("commit-edits").hidden = false;
    for (const id of ["world-discard","compose-create","compose-return","compose-save-as","compose-reload"]) $(id).hidden = true;
    $("commit-hint").textContent = "";
    $("world-stage").dataset.stale = "false";
    $("panel-world").dataset.trial = "false";
    $("world-entity").replaceChildren();
    $("policy-values").replaceChildren();
    $("agent-scope").hidden = true;
    $("world-visible").hidden=$("world-object-view").hidden=true;
    $("world-change-count").textContent = "0";
    $("world-preview-changes").replaceChildren();
    $("world-diff-note").textContent = $("world-origin").textContent = "";
    const instance = document?.sourceKind === "instance";
    $("world-step-count").value = instance ? 20 : 8;
    for (const id of ["world-camera","world-tools","world-timebar",
      "world-policy","world-properties","world-actions","world-steps","compare-opening",
      "compose-timeline","compose-outcome","show-changes","world-clock","world-reset"]) $(id).hidden = true;
    $("world-play").setAttribute("aria-pressed","false");
    $("world-play").textContent = instance ? "连续试跑" : "播放";
    $("world-step").textContent = instance ? "推进" : "重新试跑";
    this.notice("");
    this.blank("正在打开世界","读取画布和编辑能力…");
  }

  blank(title,detail,action,onClick) {
    this.canvas.clear();
    this.releaseEditor();
    $("world-blank").hidden = false;
    $("world-canvas").hidden = $("world-canvas-help").hidden = true;
    $("world-blank-title").textContent = title;
    $("world-blank-detail").textContent = detail;
    $("world-blank-action").hidden = !action;
    $("world-blank-action").textContent = action || "";
    $("world-blank-action").onclick = onClick || null;
  }

  notice(message) {
    $("world-notice").hidden = !message;
    $("world-notice").textContent = message;
  }

  releaseEditor() {
    this.editorEvents?.abort();
    this.editorEvents=null;
    this.extension=null;
  }

  editorFor(doc) {
    const Extension=packageEditor(doc.spatial?.authoring)?.EditorSurface;
    if (this.extension && this.extension.constructor===Extension) return this.extension;
    this.releaseEditor();
    if (!Extension) {
      if (doc.spatial) throw Error("未声明可处理此空间的作品编辑器");
      return null;
    }
    this.editorEvents=new AbortController();
    const {signal}=this.editorEvents;
    const mount=(name,markup)=>{
      const outlet=document.querySelector('template[data-editor-slot="'+name+'"]');
      if (!outlet) throw Error("创作工具位置未定义 "+name);
      const fragment=document.createElement("template");
      fragment.innerHTML=markup;
      const children=[...fragment.content.childNodes];
      outlet.before(fragment.content);
      signal.addEventListener("abort",()=>children.forEach(child=>child.remove()),{once:true});
    };
    const owner=this;
    const session=Object.freeze({
      api:"worldloom.editor/1",canvas:this.canvas,
      get document(){return owner.document;},
      notice:text=>owner.notice(text),select:item=>owner.select(item),
      selection:$("world-selection"),viewport:$("world-canvas")
    });
    this.extension=new Extension(session,mount,signal);
    return this.extension;
  }

  show(doc,{recenter=false,editSpace=true}={}) {
    const extension=this.editorFor(doc);
    const projection=extension?.show(doc,editSpace);
    $("world-blank").hidden = true;
    for (const id of ["world-canvas","world-tools","world-camera","world-canvas-help","world-timebar"]) $(id).hidden = false;
    const entities=(extension?.entities(doc)??doc.entities).map(e=>[e.id,e.name||"#"+e.id]);
    $("world-entity").hidden=!entities.length;
    options($("world-entity"),extension?[["","定位对象"],...entities]:entities);
    const clock = $("world-clock");
    const reading=extension?.time?.(doc);
    clock.hidden = !reading && !doc.local_times?.length;
    if (doc.local_times?.length) {
      let pick=clock.firstElementChild;
      if (!pick) {
        pick=document.createElement("select");
        pick.setAttribute("aria-label","查看本地时间");
        clock.replaceChildren(pick);
      }
      const last=pick.value;
      const readings=doc.local_times.map(d=>new Option(d.title+" · "+(d.error||
        [d.tick+" "+d.unit,"周期 "+d.cycle,d.phase_title?d.phase_title+" "+d.elapsed+"/"+d.length:d.position+"/"+d.period].join(" · ")),d.id));
      pick.replaceChildren(...readings);
      if (readings.some(option=>option.value===last)) pick.value=last;
    } else clock.textContent=reading||"";
    this.canvas.setWorld(doc,recenter,projection);
  }

  renderPolicy(doc) {
    policyFields(doc,values => this.document.setPolicy(values));
  }

  select(item) {
    this.computation.select(item);
    this.planner?.select(item);
    const scope = $("agent-scope");
    scope.hidden = !item;
    const values = $("selection-state");
    values.textContent = this.extension?.summary?.(item) ?? Object.entries(item?.fields||{})
      .map(([key,value]) => key+" "+value).join(" · ");
    values.hidden=!values.textContent;
    values.title = values.textContent;
    if (!item) {
      $("world-selection").textContent = "暂无对象";
      $("world-properties").hidden = $("focus-property").hidden = true;
      return;
    }
    const label = item.name || "#"+item.id;
    if (this.extension) this.extension.select(item,scope);
    else {
      scope.textContent="选区 · "+label;
      $("world-selection").textContent = label;
      $("world-entity").value = item.id;
      this.properties.show(this.document.properties(item));
    }
  }

  bindControls() {
    $("world-zoom-out").onclick = () => this.canvas.zoom(1/this.canvas.controls.factor);
    $("world-zoom-in").onclick = () => this.canvas.zoom(this.canvas.controls.factor);
    $("world-fit").onclick = () => {
      this.canvas.fit();
      $("world-canvas").focus({preventScroll:true});
    };
    $("world-entity").onchange = e => {
      const entity = this.canvas.doc.entities.find(item => String(item.id) === e.target.value);
      if (!entity) return;
      if (this.extension) {
        this.extension.reveal(entity);
        e.target.value="";
      } else this.canvas.select(entity,true);
    };
    for (const op of ["undo","redo"]) $("world-"+op).onclick = () => this.document.history(op);
    $("world-step").onclick = () => this.document.step();
    $("world-play").onclick = () => this.document.playback ? this.document.pause() : this.document.play();
    $("world-reset").onclick = () => this.document.resetSimulation();
    $("commit-edits").onclick = () => this.document.commit();
    document.addEventListener("visibilitychange",() => { if (document.hidden) this.document?.pause(); });
  }
}
