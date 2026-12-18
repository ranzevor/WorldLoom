import {projectView} from "./surface-session.js";
import {objectProperties} from "./property-inspector.js";
import {showPairing,showPool} from "./population.js";
import {packageEditor} from "./work-editors.js";
import {updateAction} from "./blueprint-actions.js";
import {creatorTool} from "./api.js";
import {parseProposal,requestID} from "./authoring-tools.js";
import {DefinitionForm} from "./definition-form.js";
import {removeStep} from "./world-laws.js";
import {writesTo} from "./computation-graph.js";
import {formatOption} from "./spatial-tools.js";

const $ = id => document.getElementById(id);

function summarizeChanges(before, after) {
  const groups = {title:"名称",summary:"简介",fields:"属性",relation_fields:"关系属性",entities:"对象",links:"关系",
    objects:"对象与关系",application:"表现与交互",laws:"法则",population:"对象演化与关系分配",actions:"行动计算与关系",step_links:"自动关系变化",clock:"推进时钟",semantics:"世界语义约束",computation:"模型与计算",gameplay:"参与方式",views:"作品视图",params:"参数",policy:"环境",structures:"结构",cells:"空间"};
  const changes = [];
  for (const [key,label] of Object.entries(groups)) {
    const a = before[key], b = after[key];
    if (JSON.stringify(a) === JSON.stringify(b)) continue;
    if (key === "title") {
      changes.push("作品更名为「"+b+"」");
    } else if (Array.isArray(b) && Array.isArray(a) && a.length !== b.length) {
      changes.push(label+" "+a.length+" → "+b.length);
    } else if (key === "entities" && Array.isArray(a) && Array.isArray(b)) {
      const changed = b.flatMap((item,i) => {
        if (item.name !== a[i].name) return ["对象「"+a[i].name+"」改名为「"+item.name+"」"];
        return item.values.flatMap((v,j) => {
          const previous = a[i].values[j], field = after.fields[j];
          return previous !== undefined && previous !== v ? [item.name+" · "+field.name+" "+(previous===null?"未设置":previous)+" → "+(v===null?"移除":v)] : [];
        });
      });
      changes.push(changed.length === 1 ? changed[0] : label);
    } else if (key === "laws" && Array.isArray(a) && Array.isArray(b)) {
      const names = new Set(b.filter((law,i) => JSON.stringify(law) !== JSON.stringify(a[i])).map(law => law.name));
      changes.push(names.size === 1 ? "法则「"+[...names][0]+"」" : label);
    } else changes.push(label);
  }
  return changes.join("、") || "更新设定";
}

function element(tag,text,cls) {
  const el = document.createElement(tag);
  if (text != null) el.textContent = text;
  if (cls) el.className = cls;
  return el;
}

function trialTimeline({initial,preview,steps:total}) {
  const trace = preview.trace;
  if (preview.spatial || !Array.isArray(trace?.steps) || !Array.isArray(trace.tracks)) return null;
  const steps = trace.steps.map(Number);
  if (steps.length < 2 || steps[0] !== 0 || steps.at(-1) !== Number(total) ||
      steps.some((s,i) => !Number.isInteger(s) || i > 0 && s <= steps[i-1])) return null;
  const fields = new Map(preview.fields.map(f => [String(f.field_id),f.name]));
  const series = new Map();
  for (const {entity_id,field_id,values} of trace.tracks) {
    const id = String(entity_id), name = fields.get(String(field_id));
    if (!name || !Array.isArray(values) || values.length !== steps.length) return null;
    if (!series.has(id)) series.set(id,new Map());
    const numbers = values.map(Number);
    const low = Math.min(...numbers), high = Math.max(...numbers);
    const trend = high > low ? numbers.map(n => (high-n)/(high-low)) : null;
    series.get(id).set(name,{values,trend});
  }
  const frames=trace.frames,intervals=trace.intervals;
  const frameAt=index=>{
    const mark=frames[index],revision=BigInt(mark.revision);
    const rows=new Map(initial.entities.map(item=>[String(item.id),{...item,fields:{...item.fields}}]));
    for (let i=1;i<=index;++i) {
      const frame=frames[i];
      for (const id of frame.retired||[]) rows.delete(String(id));
      for (const item of frame.created||[]) rows.set(String(item.id),{...item,fields:{...item.fields}});
      for (const patch of frame.writes||[]) {
        const entity=rows.get(String(patch[0])),name=fields.get(String(patch[1]));
        if (!entity || !name) continue;
        if (patch.length>2) entity.fields[name]=patch[2];
        else delete entity.fields[name];
      }
    }
    for (const [id,tracks] of series) {
      const entity=rows.get(id);
      if (entity) for (const [name,track] of tracks) {
        const value=track.values[index];
        if (value==null) delete entity.fields[name];
        else entity.fields[name]=value;
      }
    }
    const links=[],planned=[];
    for (const span of intervals) {
      if (!rows.has(String(span.from)) || !rows.has(String(span.to)) ||
          BigInt(span.created_revision)>revision || (span.closed_revision && BigInt(span.closed_revision)<=revision) ||
          (span.until!=null && span.until<=mark.time)) continue;
      const pending=span.begin>mark.time;
      const edge={from:span.from,to:span.to,label:span.label,properties:span.properties,relation_id:span.relation_id,begin:span.begin,until:span.until,
        stage:pending?"scheduled":"active"};
      (pending?planned:links).push(edge);
    }
    return {...(index===frames.length-1?preview:initial),world_time:mark.time,local_times:mark.local_times||[],
      revision:mark.revision,entities:[...rows.values()],links,scheduled_links:planned};
  };
  return {steps,series,positions:steps.map(s=>s/total),frames,intervals,frameAt,opening:initial.entities};
}

function timelineChanges(trace,outcome,initial,showStep) {
  if (!trace) return;
  const labels=new Map(initial.entities.map(e=>[String(e.id),e.name]));
  const names=id=>labels.get(String(id))||"#"+id;
  const events=[];
  const add=(time,index,name)=>events.push({time,index,name});
  const onOrAfter=(time,revision)=>trace.frames.findIndex(mark=>mark.time>=time &&
    (!revision || BigInt(mark.revision)>=BigInt(revision)));
  for (const [i,frame] of trace.frames.entries()) {
    const resumed=new Set((frame.resumed||[]).map(String));
    const suspended=new Set((frame.suspended||[]).map(String));
    for (const entity of frame.created||[]) {
      labels.set(String(entity.id),entity.name);
      add(frame.time,i,(resumed.has(String(entity.id))?"再次展开 ":"新增 ")+entity.name);
    }
    for (const id of frame.retired||[]) add(frame.time,i,(suspended.has(String(id))?"收回 ":"退出 ")+names(id));
    for (const turn of frame.intents||[]) add(Number(turn.world_time),i,
      "第 "+turn.round+" 轮 · "+turn.role+" · "+turn.title+" → "+turn.action_title+
      (turn.action_id?" · 行动 #"+turn.action_id:" · 未执行")+(turn.message?" · "+turn.message:""));
  }
  for (const edge of trace.intervals) {
    const pair=names(edge.from)+" → "+names(edge.to)+" · "+edge.label;
    if (edge.created_at<edge.begin && BigInt(edge.created_revision)>BigInt(trace.frames[0].revision))
      add(edge.created_at,onOrAfter(edge.created_at,edge.created_revision),"预约 "+pair+" · 生效时刻 "+edge.begin);
    if (edge.stage!=="cancelled" && (edge.begin>trace.frames[0].time || BigInt(edge.created_revision)>BigInt(trace.frames[0].revision))) {
      const index=onOrAfter(edge.begin,edge.created_revision);
      if (index>0) add(edge.begin,index,"生效 "+pair);
      else if (index<0 && edge.stage==="scheduled") add(edge.begin,trace.steps.length-1,"待生效 "+pair);
    }
    if (edge.stage==="expired") add(edge.until,onOrAfter(edge.until),"到期 "+pair);
    else if (edge.ended!=null) add(edge.ended,onOrAfter(edge.ended,edge.closed_revision),
      (edge.stage==="cancelled"?"撤销预约 ":"结束 ")+pair);
  }
  if (!events.length) return;
  events.sort((a,b)=>a.time-b.time || a.index-b.index);
  const summary=element("details"),list=element("div"),more=element("button","显示更多");
  summary.append(element("summary","对象、关系与采样时刻的行动 · "+events.length),list,more);
  let i=0;
  const append=()=>{
    const end=Math.min(i+40,events.length);
    for (;i<end;i++) {
      const entry=events[i],jump=element("button","t "+entry.time+" · "+entry.name);
      jump.type="button";
      jump.disabled=entry.index<0;
      jump.onclick=()=>showStep(entry.index);
      if (!jump.disabled) jump.title="查看对应采样点 · 第 "+trace.steps[entry.index]+" 步";
      list.append(jump);
    }
    more.hidden=i===events.length;
  };
  more.type="button";more.onclick=append;
  append();outcome.append(summary);
}

function bindLayer(source,{from,to}={}) {
  if (!from || from===to) return;
  const reference=(key,owner)=>{
    if (key!==from) return key;
    if (!to) throw Error("「"+owner+"」仍在使用图层 "+from+"，请先解除引用。");
    return to;
  };
  const application=source.application;
  const surfaces=application?.surfaces;
  if (surfaces && Object.hasOwn(surfaces,from)) {
    if (to) {
      if (Object.hasOwn(surfaces,to)) throw Error("目标图层已有表现定义。");
      Object.defineProperty(surfaces,to,{value:surfaces[from],enumerable:true,writable:true,configurable:true});
    }
    delete surfaces[from];
  }
  for (const [name,surface] of Object.entries(surfaces||{})) {
    for (const [slot,layer] of Object.entries(surface.inputs||{})) surface.inputs[slot]=reference(layer,name);
  }
  for (const space of application?.spaces||[]) {
    if (space.layer) space.layer=reference(space.layer,space.title);
    if (space.layers) space.layers=space.layers.map(key=>reference(key,space.title));
  }
  for (const board of source.views||[]) for (const panel of board.panels) {
    if (panel.layer) panel.layer=reference(panel.layer,board.title);
  }
  for (const role of source.gameplay?.roles||[]) {
    const name=role.title||role.name||role.id;
    if (role.vision?.layers) role.vision.layers=role.vision.layers.map(key=>reference(key,name));
    for (const directive of role.directives||[]) for (const reading of directive.goal?.readings||[]) {
      if (reading.layer) reading.layer=reference(reading.layer,name);
    }
  }
}

export class ProjectDraft {
  sourceKind = "project";

  constructor({surface,catalog,saved,created,openTask,openDock,offerOriginal,returnToWorld}) {
    this.surface = surface;
    this.workView=projectView(this,$("project-surfaces"));
    this.canvas = surface.canvas;
    this.catalog = catalog;
    this.offerOriginal = offerOriginal;
    this.saved = saved;
    this.created = created;
    this.returnToWorld = returnToWorld;
    this.openTask = openTask;
    this.openDock = openDock;
    this.form = new DefinitionForm({surface,openTask,changed:composing => this.change(composing)});
    this.reset();
    this.bind();
  }

  bind() {
    $("compose-save-as").onclick = () => this.commit(false,true);
    $("compose-return").onclick = () => this.sendDefinition();
    $("compose-create").onclick = () => {
      $("launch-summary").textContent = "保存「"+this.result.proposal.title+"」并将开局交给新的运行实例。玩家进度将单独保留。";
      $("launch-dialog").showModal();
    };
    $("launch-cancel").onclick = () => $("launch-dialog").close();
    $("launch-submit").onclick = () => {
      $("launch-dialog").close();
      this.commit(true);
    };
    $("compose-initial").onclick = () => this.display("initial");
    $("compose-after").onclick = () => this.display("preview");
    $("compose-scrub").onpointerdown = () => this.pause();
    $("compose-scrub").oninput = e => {
      this.pause();
      this.seek(e.target.valueAsNumber);
    };
    $("compose-fields").oninput = e => this.change(e.isComposing);
    $("compose-fields").oncompositionend = () => this.schedulePreview();
    $("compose-fields").addEventListener("proposal-dirty",() => {
      if (this.active && !this.rendering) this.schedulePreview();
    });
    $("world-step-count").oninput = e => { if (this.active) this.schedulePreview(e.isComposing); };
    $("compose-revert").onclick = () => {
      this.stopPreview();
      this.showResult();
    };
  }

  async sendDefinition() {
    if (!this.active || this.job || !this.origin || $("compose-return").disabled) return;
    this.pause();
    this.error("");
    const job=this.job={op:"return"};
    const {key:world_key,id}=this.origin;
    this.update();
    try {
      const start=await creatorTool("trial",{op:"open",world_key,intent_only:true});
      if (this.job!==job) return;
      if (String(start.revision)!==this.origin.revision || start.draft_id!==this.origin.draftID)
        throw Error("试运行已有新的编辑，请重新打开世界定义。");
      const edit={kind:"definition",expected:id,value:this.result.proposal};
      await creatorTool("trial",{op:"edit",world_key,draft_id:start.draft_id,
        expected_revision:String(start.revision),edits:[edit]});
      if (this.job!==job) return;
      this.job=null;
      await this.returnToWorld(world_key);
    } catch (error) {
      if (this.active) this.error(error.message);
    } finally {
      if (this.job===job) this.job=null;
      if (this.active) this.update();
    }
  }

  inputChanged() { this.update(); }
  get active() { return this.surface.document === this; }
  get clean() { return Boolean(this.draft && this.savedJSON === this.proposalJSON); }
  get pending() { return Boolean($("compose-external").value.trim() || this.form.unfinished); }
  get stale() {
    return Boolean(this.modified || this.result && !this.result.projection_only && $("world-step-count").valueAsNumber !== Number(this.result.steps));
  }
  get busy() { return Boolean(this.job && !this.job.automatic); }
  get profile() {
    const id = this.result?.proposal.package_id;
    return this.catalog.packages.find(p => p.package_id === id);
  }

  canLeave() {
    if (this.job && !this.job.cancel || !this.workView.canLeave()) return false;
    return !(this.surface.planner?.unfinished || this.pending || this.stale || this.result && !this.clean) ||
      window.confirm("还有未保存的创作内容。放弃并切换作品？");
  }

  reference() {
    return {draft_id:this.draft.resource.id,expected_revision:String(this.draft.revision)};
  }

  opening() {
    if (this.job || this.stale || this.pending) return null;
    if (this.readonly || this.clean && !this.conflict) {
      return {title:this.readonly || this.result.proposal.title,body:this.reference(),
        description:"使用已保存的作品 · 修订 "+this.draft.revision};
    }
    if (!this.result) return null;
    const {proposal,steps,preview_id} = this.result;
    return {title:proposal.title,body:{proposal,steps,preview_id},description:"使用当前通过预览的设定"};
  }

  reset() {
    this.workView.reset();
    this.stopPreview();
    this.job?.cancel?.();
    this.job = this.result = this.draft = this.release = this.timeline = this.saveRequest = null;
    this.origin = null;
    this.intent = "";
    this.savedJSON = this.proposalJSON = this.readonly = "";
    this.conflict = this.modified = false;
    this.historyEntries = [];
    this.cursor = -1;
    this.form.reset();
    $("new-world-id").value = "";
    $("launch-dialog").close();
    $("compose-readonly").hidden = true;
    for (const id of ["readonly-title","readonly-note","readonly-summary","compose-outcome"])
      $(id).replaceChildren();
    $("new-world").reset();
    this.error("");
  }

  open(source) {
    this.reset();
    if (source) return this.preview("resume",false,source);
    this.update();
    $("new-title").focus({preventScroll:true});
  }

  change(composing=false) {
    this.modified = true;
    this.schedulePreview(composing);
  }

  cancel() {
    this.pause();
    if (!this.job?.cancel) return;
    this.job.cancel();
    this.job = null;
    this.update();
    this.error("已取消，输入已保留。");
  }

  stopPreview() {
    this.pause();
    clearTimeout(this.timer);
    this.timer = null;
    if (this.job?.automatic) {
      this.job.cancel();
      this.job = null;
    }
  }

  schedulePreview(composing = false) {
    this.stopPreview();
    this.error("");
    if (this.active && this.result && !this.job && !this.form.unfinished && !composing &&
        (this.modified || Number(this.result.steps) !== $("world-step-count").valueAsNumber) &&
        $("world-step-count").validity.valid && this.surface.properties.valid && !$("compose-fields").querySelector(":invalid")) {
      this.timer = setTimeout(() => this.preview("preview",true), 350);
    }
    this.update();
  }

  error(message) {
    const el = $("compose-error");
    el.textContent = message;
    el.hidden = !message;
    if (message && this.active) {
      if (this.result) this.openDock();
      el.scrollIntoView({block:"nearest"});
    }
  }

  update() {
    if (!this.active) return;
    const {busy,stale} = this;
    const refreshing = Boolean(this.timer || this.job?.automatic);
    const blocked = busy || refreshing || stale || !this.result || this.pending;
    const manual = Boolean(this.result?.event_driven);
    $("home").inert = busy && !this.result && this.job.op === "resume";
    $("start-actions").inert = busy;
    for (const id of ["world-step-count","world-properties","world-policy"]) $(id).disabled = busy;
    this.workView.disable(blocked || !this.clean || Boolean(this.conflict));
    this.surface.extension?.enabled(busy || refreshing || stale);
    $("world-undo").disabled = busy || this.pending || (!this.modified && this.cursor < 1);
    $("world-redo").disabled = busy || this.modified || this.pending || this.cursor+1 >= this.historyEntries.length;
    $("compare-opening").hidden = manual || !!this.result?.projection_only;
    $("world-step-count").parentElement.hidden = manual;
    $("world-step").hidden = manual && !stale;
    $("world-step").disabled = busy || !this.result || this.surface.computation.dirty;
    $("compose-fields").disabled = busy;
    $("compose-fields").inert = this.surface.computation.dirty;
    $("compose-revert").disabled = busy || this.surface.computation.dirty;
    $("world-play").hidden = !this.timeline;
    $("world-play").disabled = busy || refreshing || stale;
    $("compose-scrub").disabled = busy || refreshing;
    $("compose-timeline").hidden = !this.timeline;
    $("simulation-result").hidden = manual || !!this.result?.projection_only;
    $("compose-outcome").hidden = manual || !!this.result?.projection_only;
    $("world-preview-state").textContent = refreshing ? "预览更新中" : stale ? "等待预览" : manual || this.result?.projection_only ? "开局" : "独立试运行";
    $("world-stage").dataset.stale = String(stale);
    $("commit-edits").hidden = $("compose-create").hidden = Boolean(this.conflict);
    $("commit-edits").disabled = blocked || this.clean;
    $("compose-save-as").hidden = $("compose-reload").hidden = !this.conflict;
    $("compose-save-as").disabled = blocked;
    $("compose-reload").disabled = busy;
    $("compose-create").disabled = blocked || Boolean(this.conflict);
    $("compose-return").hidden = !this.origin || this.result?.proposal.kind !== "blueprint";
    $("compose-return").disabled = blocked || this.origin?.initial === this.proposalJSON;
    $("compose-return").title = this.origin ? "在 "+this.origin.key+" 的实时状态上预览明确改动，确认后才写入" : "";
    $("commit-edits").textContent = this.persistent ? (this.clean && !stale ? "已保存" : "保存作品") :
      (this.clean && !stale ? "已暂存" : "暂存作品");
    $("compose-create").textContent = this.release ? "重试创建" : "创建运行世界";
    $("world-origin").textContent = this.origin ? "来自 "+this.origin.key+(this.origin.pending?" · 含 "+this.origin.pending+" 项待应用编辑":"") : this.draft ? "修订 "+this.draft.revision : "新作品";
    $("commit-hint").textContent =
      this.surface.computation.dirty ? "请先在「模型」里接入或取消计算。" :
      this.form.unfinished ? "请先确认或取消正在编辑的内容。" :
      refreshing ? "正在更新开局…" : stale ? "请检查设定后重新预览。" :
      this.pending ? "请先预览或清空尚未处理的输入。" : this.conflict || (!this.persistent ?
        "临时工作台，作品保留到本次宿主退出。" : "");
    if (busy && !this.job.cancel)
      $("commit-hint").textContent = {return:"正在建立独立试运行…",save:"正在保存作品…",publish:"正在校验开局…",create:"正在创建运行世界…"}[this.job.op] || "";
    this.onchange?.();
  }

  step() { return this.preview("preview"); }
  setComputation(graph,replace,action,parameter,rename) {
    const next = this.form.read(true);
    if (!action && rename) bindLayer(next,rename);
    if (action) {
      if (graph && !graph.bindings.length) throw Error("请先移除行动中的连续场，再删除最后一项计算。");
      updateAction(next,action,{computation:graph},parameter);
    } else if (graph) {
      if (replace) next.laws = next.laws.filter(law => !writesTo(law,replace));
      next.computation = graph;
    }
    else {
      if (!next.step_links?.length && !next.laws.some(l => l.trigger === "step")) {
        try { removeStep(next,null,"最后一项计算"); }
        catch (err) {
          if (!err.references) throw err;
          if (!window.confirm(err.message+"继续删除？")) return false;
          removeStep(next,err.references,"最后一项计算");
        }
      }
      delete next.computation;
    }
    this.form.render(next,this.profile || {});
    this.change();
  }
  resetSimulation() { this.display("initial"); }
  setPolicy(values) {
    Object.assign(this.form.policy,values);
    this.change();
  }
  editPackage(edits) {
    packageEditor(this.profile.authoring).appendEdits(this.form.source,edits,this.profile,this.form.packageEdits);
    this.change();
  }

  history(action) {
    if (this.modified && action === "undo") {
      this.stopPreview();
      return this.showResult();
    }
    const index = this.cursor + (action === "undo" ? -1 : 1);
    const entry = this.historyEntries[index];
    if (entry) return this.preview("history",false,{...entry,index});
  }

  remember(source,entry) {
    const entries = this.historyEntries;
    const previous = entries[this.cursor];
    if (source === "history") {
      this.cursor = entry.index;
    } else if (previous?.json !== this.proposalJSON) {
      const description = previous ? summarizeChanges(JSON.parse(previous.json),this.result.proposal) : "";
      entries.length = this.cursor+1;
      entries.push({json:this.proposalJSON,description});
      ++this.cursor;
    } else return;
    const list = $("world-preview-changes");
    while (list.childElementCount > this.cursor) list.firstElementChild.remove();
    for (let index = list.childElementCount+1; index<=this.cursor; ++index) {
      list.prepend(element("li","第 "+index+" 次 · "+entries[index].description));
    }
    $("world-change-count").textContent = this.cursor;
    $("show-changes").hidden = !this.cursor;
    $("show-changes").textContent = "编辑 "+this.cursor+" 次";
    $("world-diff-note").textContent = this.cursor ? "仅记录本次打开作品以来的编辑。" : "还没有修改这份作品。";
  }

  async preview(source,automatic = false,input = null) {
    this.stopPreview();
    if (this.job || !this.active) return;
    const steps = $("world-step-count");
    if (!steps.reportValidity()) return;
    this.error("");
    const op = source === "resume" ? source : "preview";
    const body = source==="resume" && input?.draft?{}:{steps:steps.valueAsNumber};
    try {
      if (source === "resume") {
        if (input.draft) Object.assign(body,{draft_id:input.draft.resource.id,expected_revision:String(input.draft.revision)});
        else {
          body.world_key = input.world_key;
          if (input.original) body.original = true;
        }
      } else if (source === "history") {
        body.proposal = JSON.parse(input.json);
      } else if (input) {
        body.proposal = input;
      } else if (source === "import") {
        const external = parseProposal($("compose-external").value.trim());
        body.proposal = external?.proposal ?? external;
        if (!["blueprint","package"].includes(body.proposal?.kind)) throw new Error("请选择 blueprint 或 package 提案。");
      } else body.proposal = this.form.read();
    } catch (err) {
      return this.error(err instanceof SyntaxError ? "请检查粘贴的 JSON 提案格式。" : err.message);
    }
    const controller = new AbortController();
    const job = this.job = {op,automatic,cancel:() => controller.abort()};
    this.update();
    try {
      const result = await creatorTool("compose",{...body,op},{signal:controller.signal});
      if (this.job !== job) return;
      if (result.projection_only && result.initial) result.preview=result.initial;
      if ((!result.projection_only && !result.preview_id) || !result.proposal || !result.initial || !result.preview)
        throw new Error("宿主没有返回完整的独立试运行结果，请重试。");
      if (!Number.isInteger(Number(result.steps)) || Number(result.steps) !== (body.steps??0))
        throw new Error("试跑步数与请求不一致，请重新试跑。");
      const proposalJSON = JSON.stringify(result.proposal);
      if (proposalJSON !== this.proposalJSON) {
        this.release = this.saveRequest = null;
        this.proposalJSON = proposalJSON;
      }
      this.result = result;
      if (source === "resume") this.intent = result.intent || "";
      if (source === "resume" && input.world_key && result.definition_id)
        this.origin={key:input.world_key,id:result.definition_id,initial:proposalJSON,revision:String(result.trial_revision),
          draftID:result.trial_draft_id,pending:result.pending_edits};
      if (source === "resume" && input.draft) {
        this.draft = input.draft;
        this.savedJSON = proposalJSON;
      }
      if (source === "import") {
        $("compose-external").value = "";
        $("compose-import-panel").hidden = true;
        $("compose-external-toggle").setAttribute("aria-expanded","false");
      }
      this.remember(source,input);
      this.showResult(automatic);
      if (this.clean) this.workView.update(result.initial,this.draft.resource.id,source==="resume" && Boolean(input?.draft));
      else this.workView.reset();
      if (!automatic) document.querySelector(".wl-dock-body").scrollTop = 0;
      return true;
    } catch (err) {
      if (this.job !== job) return;
      if (err.code === "non_editable_source" && source === "resume" && input.draft && err.details?.content)
        this.readOnly(input,err.details.content);
      else {
        this.error(err.message);
        if (source === "resume") this.offerOriginal(err,body,$("compose-error"),"用原始开局创建副本",
          original => this.preview("resume",false,original));
      }
    } finally {
      if (this.job === job) {
        this.job = null;
        this.update();
      }
    }
  }

  readOnly(record,body) {
    this.draft = record.draft;
    this.readonly = body.title || this.draft.resource.id;
    $("compose-readonly").hidden = false;
    $("readonly-title").textContent = this.readonly;
    $("readonly-note").textContent = "当前版本支持查看、独立试玩和导出。转换为可编辑作品会丢失部分设定。";
    const info = $("readonly-summary");
    if (body.summary) info.append(element("p",body.summary));
    const pkg = body.package_source;
    if (pkg) info.append(element("p",pkg.package_id+" · "+pkg.version));
    if (body.gameplay?.objective) info.append(element("p",body.gameplay.objective));
    const list = (label,entries,describe) => {
      if (!entries?.length) return;
      const panel = element("details");
      panel.append(element("summary",label+" · "+entries.length));
      for (const row of entries) panel.append(element("p",describe(row)));
      info.append(panel);
    };
    const name = row => row.title || row.label || row.name || String(row.id);
    list("开局参数",Object.entries(pkg?.params || {}),([key,value]) => key+" · "+JSON.stringify(value));
    list("角色",body.gameplay?.roles,r => name(r)+(r.shared ? " · 共享" : " · 独立"));
    list("对象",body.entities,name);
    list("属性",body.fields,f => name(f)+(f.unit ? "（"+f.unit+"）" : ""));
    list("法则",body.rules,r => [name(r),r.description].filter(Boolean).join(" · "));
    list("结局",body.gameplay?.endings,name);
    list("作品视图",body.views,item=>item.title+" · "+item.panels.length+" 个面板");
  }

  async commit(create,saveAs = false) {
    if (!this.active || this.job || !this.result || $(saveAs ? "compose-save-as" : create ? "compose-create" : "commit-edits").disabled) return;
    this.pause();
    const job = this.job = {op:"save",world_id:$("new-world-id").value.trim()};
    this.error("");
    this.update();
    try {
      if (!this.clean || saveAs) {
        const {proposal,steps,preview_id} = this.result;
        this.saveRequest ||= requestID();
        const head = !saveAs && this.draft ? this.reference() : {};
        const data = await creatorTool("compose",{op:"save",proposal,steps,preview_id,
          request_id:this.saveRequest,intent:this.intent,...head});
        if (this.job !== job) return;
        const ref = data.draft?.draft;
        if (!ref?.resource?.id || ref.revision == null) throw new Error("宿主未返回作品修订。");
        this.draft = ref;
        this.release=this.releaseAttempt=this.instanceAttempt=null;
        this.savedJSON = this.proposalJSON;
        this.saveRequest = null;
        this.conflict = false;
        this.saved(data.draft);
        this.workView.update(this.result.initial,this.draft.resource.id);
      }
      if (!create) return;
      if (!this.release) {
        job.op = "publish";
        this.update();
        const identity=JSON.stringify(this.draft);
        if (this.releaseAttempt?.identity!==identity) this.releaseAttempt={identity,id:requestID()};
        const data=await creatorTool("release",{op:"publish",confirm:true,request_id:this.releaseAttempt.id,
          draft_id:this.draft.resource.id,expected_revision:String(this.draft.revision)});
        if (this.job !== job) return;
        if (!data.release?.reference) throw new Error("宿主未返回发行版引用。");
        this.release = data.release.reference;
      }
      job.op = "create";
      this.update();
      const identity=JSON.stringify([this.release,job.world_id]);
      if (this.instanceAttempt?.identity!==identity) this.instanceAttempt={identity,id:requestID()};
      const data=await creatorTool("release",{op:"create",confirm:true,request_id:this.instanceAttempt.id,
        release_ref:this.release,world_id:job.world_id});
      if (this.job !== job) return;
      if (!data.world_key) throw new Error("宿主未返回世界标识。");
      this.job = null;
      this.created(data.world_key);
    } catch (err) {
      if (this.job !== job) return;
      if (this.draft && ["revision_conflict","source_changed","non_editable_source"].includes(err.code))
        this.conflict = err.message;
      if (this.conflict || err.code === "save_conflict") this.saveRequest = null;
      if (err.code==="release_rejected") {
        if(job?.op==="create") this.instanceAttempt=null;
        else this.releaseAttempt=null;
      }
      this.error(err.message);
    } finally {
      if (this.job === job) {
        this.job = null;
        this.update();
      }
    }
  }

  showResult(automatic=false,preserveView=false) {
    const {proposal,steps} = this.result;
    this.surface.notice("");
    this.error("");
    if (!automatic && !this.result.projection_only) $("world-step-count").value = steps;
    this.timeline = trialTimeline(this.result);
    if (this.timeline) {
      const samples = this.timeline.steps.length;
      $("compose-scrub").max = samples-1;
      $("compose-scrub").title = samples < Number(steps)+1 ? "共 "+samples+" 个采样点" : "拖动查看每一步的变化";
    }
    this.modified = false;
    this.update();
    if (!automatic) {
      this.rendering = true;
      try {
        this.form.render(proposal,this.profile || {});
        const {initial} = this.result;
        this.surface.renderPolicy({...initial,spatial:initial.spatial && {
          ...initial.spatial,authoring:initial.spatial.authoring || this.profile?.authoring}});
      } finally { this.rendering = false; }
    }
    const openingMap=!automatic && !preserveView && proposal.application?.defaultSpace;
    this.display(this.result.projection_only || proposal.kind==="package" || this.result.event_driven || openingMap ? "initial" : "preview",!automatic && !preserveView);
    if (!this.result.projection_only) {
      this.describeOutcome();
      this.describeConditions(proposal);
    }
    this.update();
  }

  describeConditions(proposal) {
    if (!this.timeline) return;
    const {series,steps} = this.timeline;
    const count = steps.length-1, sampled = steps.at(-1) !== count;
    proposal.laws.forEach(law => {
      const note = this.form.stepNotes.get(law.name);
      if (!note) return;
      const field = proposal.fields[law.source-1].name;
      const before = proposal.entities[law.entity-1].values[law.source-1];
      const track = series.get(String(law.entity))?.get(field);
      let met = 0;
      for (let i=0; i<count; ++i) {
        if (BigInt(track?.values[i] ?? before) >= BigInt(law.threshold)) ++met;
      }
      note.textContent = (sampled ? "采样步" : "试跑") + " · 条件满足 " + met + " 次，未满足 " + (count-met) + " 次";
      note.className = met === 0 || met === count ? "compose-one-branch" : "muted";
    });
  }

  pause() {
    clearTimeout(this.playback);
    this.playback = null;
    if (!this.active) return;
    $("world-play").setAttribute("aria-pressed","false");
    $("world-play").textContent = "播放";
    $("world-selection").setAttribute("aria-live","polite");
  }

  play() {
    if (!this.timeline || !this.active) return;
    const last = this.timeline.steps.length-1;
    if (this.frame === last) this.seek(0);
    $("world-play").setAttribute("aria-pressed","true");
    $("world-play").textContent = "暂停";
    $("world-selection").setAttribute("aria-live","off");
    const delay = Math.min(620,Math.max(105,4400/last));
    const advance = () => {
      if (document.hidden || !this.active || !this.timeline) return this.pause();
      this.seek(this.frame+1);
      if (this.frame === last) this.pause();
      else this.playback = setTimeout(advance,delay);
    };
    this.playback = setTimeout(advance,delay);
  }

  seek(index, recenter = false) {
    if (!this.timeline) return;
    const {steps,frameAt} = this.timeline;
    const step = steps[index], last = steps.length-1;
    this.frame = index;
    const slider = $("compose-scrub");
    slider.value = index;
    slider.setAttribute("aria-valuetext",`第 ${step} 步，共 ${steps[last]} 步`);
    slider.style.setProperty("--elapsed",index/last*100+"%");
    $("compose-position").textContent = `${step} / ${steps[last]} 步`;
    const doc=frameAt(index);
    const stage = index === 0 ? "initial" : index === last ? "preview" : "sample";
    this.showFrame(stage,{...doc,frame:{...this.timeline,index}},recenter);
  }

  display(stage,recenter = !this.timeline) {
    this.pause();
    const doc = this.result[stage];
    if (this.timeline) this.seek(stage === "initial" ? 0 : this.timeline.steps.length-1,recenter);
    else this.showFrame(stage,doc,recenter);
  }

  showFrame(stage,doc,recenter) {
    for (const id of ["initial","after"]) {
      const active = id === "initial" ? stage === "initial" : stage === "preview";
      $("compose-"+id).classList.toggle("active",active);
      $("compose-"+id).setAttribute("aria-pressed",String(active));
    }
    $("world-time").textContent = this.result.event_driven ? "" : stage === "sample" ? `第 ${this.timeline.steps[this.frame]} 步` :
      (stage === "initial" ? "初始" : "已试跑 "+this.result.steps+" 步") + " · t = " + doc.world_time;
    this.stage = stage;
    const changes=packageEditor(this.profile?.authoring)?.openingChanges?.(this.result.proposal);
    const spatial = doc.spatial && {...doc.spatial,authoring:doc.spatial.authoring || this.profile?.authoring};
    this.surface.show({...doc,application:this.result.proposal.application??doc.application,spatial,changes},{recenter,editSpace:stage === "initial"});
    this.catalog.sync();
  }

  properties(item) {
    if (this.result?.initial.objects) {
      const initial=this.result.initial,object=initial.entities.find(object=>object.id===item.id);
      if (object) return objectProperties(initial,object,false);
    }
    if (item.generated) return {id:item.id,readOnly:true,caption:"演化对象 · 当前时刻",fields:Object.entries(item.fields)
      .map(([name,value])=>({label:this.canvas.doc.fields.find(f=>f.name===name)?.label||name,value}))};
    const index=Number(item.id)-1;
    const source = this.form.source;
    const entity = source?.entities?.[index];
    const fields = !entity ? [] : source.fields.map((field,j) => ({
      ...field,id:j+1, label:field.unit ? (field.label || field.name)+"（"+field.unit+"）" : field.label || field.name,
      kind:!field.kind || field.kind === "int" ? "integer" : field.kind, value:entity.values[j],
    })).filter(f=>f.value!==null);
    return {id:index+1,fields,caption:"开局属性"};
  }

  propertyInput(composing) { this.change(composing); }
  previewProperties() { return this.preview("preview"); }

  describeOutcome() {
    const {preview,initial,proposal} = this.result;
    const outcome = $("compose-outcome");
    outcome.replaceChildren();
    if (proposal.kind === "package") {
      packageEditor(this.profile?.authoring)?.details?.(outcome,preview,proposal);
      for (const model of this.profile?.extensions||[]) {
        const section=element("details");
        const policy=model.schedule;
        section.append(element("summary",model.capability_id+" · "+model.kind+" · "+(model.platform==="portable"?"跨平台":model.platform)));
        section.append(element("p",policy?"每 "+policy.every+" 刻执行 · 偏移 "+policy.offset:
          model.rule_id?"按行动触发 · #"+model.rule_id:"查询时计算"));
        section.append(element("code",model.model_id+" · "+model.entry));
        if (model.content_id) section.append(element("code",model.content_id));
        outcome.append(section);
      }
      const schema = this.profile?.authoring?.policy || {};
      for (const [key,spec] of Object.entries(schema)) {
        const value = preview.policy?.[key];
        if (value !== undefined) outcome.append(element("span",(spec.title || key)+" "+formatOption(spec,value)));
      }
      if (!preview.objects) return;
    }
    timelineChanges(this.timeline,outcome,initial,index=>{this.pause();this.seek(index);});
    for (const entry of preview.pools||[]) showPool(outcome,entry,proposal);
    for (const entry of preview.pairings||[]) showPairing(outcome,entry,proposal);
    const opened=new Map(initial.entities.map(entity=>[entity.id,entity.fields]));
    for (const entity of preview.entities) {
      if (!opened.has(entity.id)) continue;
      const before=opened.get(entity.id);
      for (const [key,value] of Object.entries(entity.fields)) {
        const track = this.timeline?.series.get(String(entity.id))?.get(key);
        if (value === before[key] && !track?.trend) continue;
        const field = preview.fields.find(f => f.name === key);
        const points = [before[key] ?? "—"];
        if (value === before[key]) {
          const distance = v => Math.abs(Number(v)-Number(value));
          points.push(track.values.reduce((peak,v) => distance(v) > distance(peak) ? v : peak));
        }
        points.push(value);
        const delta = element("button",`${entity.name} · ${field?.label || key}  ${points.join(" → ")}${field?.unit || ""}`);
        delta.title = "试跑 "+this.result.steps+" 步的变化";
        delta.type = "button";
        delta.onclick = () => {
          const current = this.canvas.doc.entities.find(e => e.id === entity.id);
          if (current) this.canvas.select(current,true);
        };
        outcome.append(delta);
      }
    }
    if (!outcome.childElementCount && !this.result.event_driven)
      outcome.append(element("span","试跑前后，实体属性值相同。"));
  }
}
