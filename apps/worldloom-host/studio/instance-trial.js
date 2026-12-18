import {packageEditor} from "./work-editors.js";
import {objectEdits,objectProperties} from "./property-inspector.js";
import {ObjectWindow} from "./object-window.js";
import {ActionInputs,argumentLabel} from "/play/action-inputs.js";
import {creatorTool,authoringEndpoint} from "./api.js";
import {formatOption} from "./spatial-tools.js";
import {parseProposal,requestID} from "./authoring-tools.js";

const $ = id => document.getElementById(id);
const texts = {
  sequence:"试运行已执行行动序列", act:"试运行已执行行动", edit:"编辑已进入独立试运行", undo:"已撤销编辑", redo:"已重做编辑",
  reset:"已重置模拟进度", discard:"已放弃试运行", apply:"已将编辑应用到原世界",
};

function options(select, rows, preferred = select.value) {
  select.replaceChildren(...rows.map(([id,label]) => new Option(label,id)));
  if (rows.some(([id]) => String(id) === String(preferred))) select.value = preferred;
}

function proposal(text, doc) {
  if (!text) throw new Error("请粘贴结构化编辑提案。");
  if (!/^[\[{]/.test(text)) return null;
  const data = parseProposal(text);
  for (const [key,expected] of Object.entries({
    world_key:doc.world_key, draft_id:doc.draft_id, expected_revision:doc.revision,
    revision:doc.revision, source_revision:doc.source_revision,
  })) {
    if (data?.[key] != null && String(data[key]) !== String(expected))
      throw new Error("提案针对其他世界或修订。请复制当前上下文并核对修订号。");
  }
  const edits = Array.isArray(data) ? data : data?.edits ?? [data];
  if ((data?.op && data.op !== "edit") || !Array.isArray(edits) || !edits.length ||
      !edits.every(e => ["definition","objects","policy","field","rule_amount","computation","clock"].includes(e?.kind) || extensionEdit(doc,e)))
    throw new Error("提案需要包含当前作品支持的编辑操作。");
  return edits;
}

function extensionEdit(doc,change) {
  return !!packageEditor(doc.spatial?.authoring)?.editKinds?.includes(change?.kind);
}

function editableOperation(op) {
  return ["add","set","cycle","when"].includes(op.op) && /^-?\d+$/.test(op.amount_expr);
}

function operationName(op, fields) {
  const field = fields.find(f => f.field_id === op.field_id);
  const label = {add:"增加",set:"设为",cycle:"循环增量",when:"条件成立时增加"};
  return (field?.label || field?.name || "#" + op.field_id) + " " + (label[op.op] || op.op);
}

function describe(change, doc) {
  if (change.kind==="objects") {
    const name=id=>doc.entities.find(item=>item.id===id)?.name || "#"+id;
    return [...change.values.map(row=>name(row.entity)+" · "+row.field+" → "+row.value),
      ...change.links.map(row=>(row.op==="connect"?"建立":"结束")+" "+name(row.from)+" → "+name(row.to)+" · "+row.label)].join("，");
  }
  if (change.kind === "definition") return "世界定义 · "+change.value.title;
  if (change.kind === "clock")
    return change.value ? "自动推进 · 每 "+change.value+" 毫秒一步" : "改为手动推进";
  if (change.kind === "policy") {
    return Object.entries(change.values).map(([k,v]) => {
      const spec = doc.spatial?.authoring?.policy?.[k];
      return (spec?.title || k)+" → "+formatOption(spec,v);
    }).join(" · ");
  }
  if (extensionEdit(doc,change)) return packageEditor(doc.spatial.authoring).describeEdit(change,doc);
  if (change.kind === "field") {
    const entity = doc.entities.find(e => e.id === change.entity_id);
    const field = doc.fields.find(f => f.field_id === change.field_id);
    return (change.scope==="instance"?"仅此实例 · ":"")+`${entity?.name || "#" + change.entity_id} · ${field?.label || field?.name || change.field_id} → ${change.value}`;
  }
  if (change.kind === "computation") {
    const graph = change.value;
    if (!graph) return "移除每步计算";
    const layers = graph.layers?.map(l=>l.title).join("、");
    return (layers ? "连续场 · "+layers+"  " : "")+"每步计算 · "+graph.bindings.map(b => {
      const target = doc.entities.find(e => e.id === b.entity)?.name || "#"+b.entity;
      const field = doc.fields.find(f => f.field_id === b.field)?.name || "#"+b.field;
      return target+" · "+field+" ← "+b.model+" v"+b.version;
    }).join("、");
  }
  if (change.kind === "rule_amount") {
    const rule = doc.rules?.find(r => String(r.rule_id) === String(change.rule_id));
    const op = rule?.ops[change.op_index];
    return `${rule?.title || rule?.name || "#" + change.rule_id} · ${op ? operationName(op,doc.fields) : "操作 #" + change.op_index} ${change.amount}`;
  }
  return JSON.stringify(change);
}

function describeAll(list, doc, locate) {
  list.replaceChildren(...doc.changes.map((change,index) => {
    const li = document.createElement("li");
    const label = describe(change,doc);
    if (locate && (["definition","field","rule_amount","computation","clock"].includes(change.kind) || extensionEdit(doc,change))) {
      const button = document.createElement("button");
      button.type = "button";
      button.title = "定位编辑";
      button.textContent = label;
      button.onclick = () => locate(change);
      li.append(button);
    } else li.textContent = label;
    if (change.kind === "definition" && doc.definition_changes?.[index]?.length) {
        const changes=document.createElement("ul");
        for (const text of doc.definition_changes[index]) {
          const record=document.createElement("li");
          record.textContent=text;
          changes.append(record);
        }
        li.append(changes);
    }
    return li;
  }));
}

function fieldValue(item, field) {
  return item?.fields?.[field.name] ?? item?.fields?.[field.field_id];
}

class ActionSequence {
  constructor(editor) {
    this.editor=editor;
    this.panel=$("world-steps");
    this.input=$("world-inputs");
    this.actor=$("world-spatial-owner");
    this.rule=$("world-spatial-operation");
    this.target=$("world-spatial-target");
    this.payload=$("world-spatial-arguments");
    this.actor.onchange=()=>this.selectActor();
    this.rule.onchange=()=>this.selectRule();
    const use=fn=>async()=>{
      try {await fn();}
      catch(error) {editor.notice(error.message);}
    };
    $("world-spatial-run").onclick=use(()=>editor.request("act",this.command()));
    $("world-input-add").onclick=use(()=>this.add({op:"act",...this.command()}));
    $("world-input-tick").onclick=use(()=>this.add({op:"step"}));
    $("world-input-clear").onclick=()=>{this.input.value="";};
    $("world-input-run").onclick=use(async()=>{
      const commands=this.commands();
      if (!commands.length || commands.length>1000) throw Error("请输入 1 至 1000 项行动。");
      await editor.request("sequence",{trial_inputs:commands});
    });
  }

  show(doc) {
    if (this.world!==doc.world_key) {
      this.world=doc.world_key;
      this.input.dataset.world=doc.world_key;
      this.input.value=this.payload.value=this.target.value="";
      this.current=null;
    }
    this.sets=doc.action_sets||[];
    const actors=this.sets.flatMap(set=>set.actors);
    const spatial=$("world-spatial-actions");
    spatial.hidden=!actors.length;
    this.panel.hidden=!actors.length && !doc.rules?.length && !doc.objects;
    $("world-input-add").hidden=!actors.length && !doc.rules?.length;
    $("world-input-tick").hidden=!doc.spatial && !doc.objects && !doc.rules?.some(r=>r.activation==="advance");
    if (actors.length) {
      options(this.actor,actors.map(row=>[row.id,(row.name||row.category||"对象")+" · #"+row.id]));
      this.selectActor();
    }
    const turns=$("world-input-results");
    turns.replaceChildren();
    turns.hidden=!doc.turns?.length;
    if (!turns.hidden) {
      const title=document.createElement("summary");
      title.textContent="本次执行 · "+doc.turns.length+" 项";
      turns.append(title);
      for (const item of doc.turns) {
        const line=document.createElement("p");
        const status={RUNNING:"进行中",COMPLETED:"已完成",CANCELLED:"已取消"}[item.state]||item.state;
        line.textContent=[item.op==="step"?"时钟推进":"行动 #"+item.action_id,status,
          "t "+item.world_time,"r"+item.revision].filter(Boolean).join(" · ");
        turns.append(line);
      }
    }
  }

  selectActor() {
    this.rules=this.sets.find(set=>set.actors.some(a=>String(a.id)===this.actor.value))?.actions||[];
    options(this.rule,this.rules.map(entry=>[entry.rule_id,entry.behavior+" · #"+entry.rule_id]));
    this.selectRule();
  }

  selectRule() {
    const choice=this.rules.find(entry=>String(entry.rule_id)===this.rule.value);
    if (!choice) return;
    if (this.current!==choice.rule_id) this.payload.value="";
    this.current=choice.rule_id;
    $("world-spatial-contract").textContent=JSON.stringify(choice,null,2);
  }

  command() {
    if (!this.sets.length) {
      const rule=this.editor.currentRule();
      if (!rule) throw Error("请选择行动。");
      if (rule.activation==="advance") return {op:"step"};
      const input={actor:$("world-subject").value};
      if (!this.editor.doc?.objects && rule.title) input.action_name=rule.title;
      else input.rule_id=rule.rule_id;
      if (rule.uses_target) input.target=$("world-recipient").value;
      if (rule.arguments?.length) input.parameters=this.editor.namedInputs.read();
      else if (rule.uses_parameter) {
        const value=$("world-argument");
        if (!value.reportValidity()) throw Error("请填写有效的行动参数。");
        input.parameters=value.value;
      }
      return input;
    }
    const parameters=this.payload.value.trim()?parseProposal(this.payload.value):{};
    if (!parameters || typeof parameters!=="object" || Array.isArray(parameters))
      throw Error("行动参数需要 JSON 对象。");
    const result={actor:this.actor.value,rule_id:this.rule.value,parameters};
    if (this.target.value.trim()) {
      if (!/^[1-9]\d*$/.test(this.target.value.trim())) throw Error("请填写有效的目标编号。");
      result.target=this.target.value.trim();
    }
    return result;
  }

  commands() {
    const commands=this.input.value.trim()?parseProposal(this.input.value):[];
    if (!Array.isArray(commands)) throw Error("行动序列需要 JSON 列表。");
    return commands;
  }

  add(command) {
    const commands=this.commands();
    if (commands.length>=1000) throw Error("每个序列最多 1000 项。");
    commands.push(command);
    this.input.value=JSON.stringify(commands,null,2);
    this.input.scrollTop=this.input.scrollHeight;
  }
}

export class InstanceTrial {
  sourceKind = "instance";

  constructor({surface,catalog,toast,applied,openTask}) {
    this.surface = surface;
    this.catalog = catalog;
    this.canvas = surface.canvas;
    this.toast = toast;
    this.applied = applied;
    this.openTask = openTask;
    this.shell = $("panel-world");
    this.epoch = 0;
    this.objects=new ObjectWindow(this);
    this.sequence=new ActionSequence(this);
    this.bindClock();
    this.bindFields();
    this.bindConfirmation();
  }

  inputChanged() { this.enabled(); }
  get active() { return this.surface.document === this; }
  get clockDirty() { return $("world-clock-edit").dataset.dirty === "true"; }

  bindClock() {
    const form = $("world-clock-edit"), input = $("clock-interval");
    input.oninput = () => {
      form.dataset.dirty = String(!input.validity.valid || input.valueAsNumber !== this.interval);
      this.pause();
      this.enabled();
    };
    $("clock-reset").onclick = () => {
      input.value = this.interval;
      delete form.dataset.dirty;
      this.enabled();
      this.sync();
    };
    form.onsubmit = event => {
      event.preventDefault();
      if (this.pending) return this.notice("有新的协作编辑，请先还原输入并读取最新修订。");
      if (this.clockDirty && input.reportValidity())
        this.edit({kind:"clock",expected:this.interval,value:input.valueAsNumber});
    };
  }

  showClock(doc) {
    const step = doc?.rules?.find(r => r.activation==="advance");
    this.interval = Number(step?.interval_ms || 0);
    $("clock-interval").value = this.interval;
    $("world-clock-edit").hidden = !step;
    delete $("world-clock-edit").dataset.dirty;
    $("clock-error").hidden = !doc?.clock_error;
    $("clock-error").textContent = doc?.clock_error || "";
  }

  get unfinished() {
    return Boolean(this.clockDirty || $("agent-edits").value.trim() || this.surface.properties.dirty || this.surface.computation.dirty ||
      $("world-amount").dataset.dirty || $("world-policy").querySelector(":invalid"));
  }

  opening() {
    if (!this.active || !this.key || this.busy || this.doc?.world_key !== this.key ||
        this.pending || this.doc.conflict) return null;
    const doc = this.doc;
    const trial = doc.changes?.length ? {draft_id:doc.draft_id,expected_revision:doc.revision,
      confirmation_id:doc.confirmation_id} : null;
    return {body:{world_key:this.key},title:$("source-title").textContent || this.key,
      description:"基于已应用的开局",unconfirmed:Boolean(trial || this.unfinished),trial,unfinished:this.unfinished};
  }

  close() {
    ++this.epoch;
    this.pause();
    this.key = "";
    this.doc = this.pending = null;
    this.showClock(null);
    this.busy = false;
    this.view = {};
    $("world-confirm").close();
    delete $("world-amount").dataset.dirty;
    $("world-amount").value = "";
    $("world-rule").replaceChildren();
    $("world-operation").replaceChildren();
    $("source-title").textContent = $("source-description").textContent = "";
  }

  open(world) {
    this.key = world.world_key;
    this.view = world.is_spatial?{}:{objects:{limit:384}};
    $("source-title").textContent = world.title || world.world_id || this.key;
    const context = world.is_spatial ? world.dimensions+"D 空间" :
      world.entity_count+" 个对象 · "+world.relation_count+" 条关系";
    $("source-description").textContent = world.package_id
      ? [context,world.branch_id === "main" ? "主分支" : world.branch_id].filter(Boolean).join(" · ")
      : world.summary || context;
    $("link-open-client").href = "/play/?world="+encodeURIComponent(this.key);
    $("world-discard").hidden = false;
    $("commit-edits").textContent = "应用到原世界";
    return this.request("open");
  }

  notice(message) { this.surface.notice(message); }
  blank(...args) { this.surface.blank(...args); }
  home() {return this.doc?.canvas_window ? this.objects.show({limit:384}) : this.request("open",{view:{}});}
  editPackage(edits) { return this.edit(...edits); }
  async setComputation(value) {
    const step = this.doc.rules.find(r => r.activation==="advance");
    if (this.pending) throw Error("协作编辑已更新，请先读取最新状态。");
    if (!this.surface.computation.available) throw Error("此世界无法接入每步计算。");
    if (!value && !step) throw Error("当前世界尚未定义自动推进。");
    return !!(await this.edit({kind:"computation",expected:step?.computation || null,value}));
  }
  setPolicy(values) {
    if (this.pending) throw new Error("协作修改已到达，请重新读入试运行后再编辑。");
    if (this.doc?.policy && Object.keys(values).some(key => JSON.stringify(values[key]) !== JSON.stringify(this.doc.policy[key])))
      return this.edit({kind:"policy",values});
  }
  history(op) { return this.request(op); }
  step() {
    const input = $("world-step-count");
    if (input.reportValidity()) return this.request("step",{steps:input.valueAsNumber});
  }
  resetSimulation() { return this.request("reset"); }
  commit() { this.confirm("apply"); }

  changed(data) {
    if (data?.world_key !== this.key || !this.key) return;
    this.pending = data;
    this.sync();
  }

  deferRefresh() {
    return !!document.querySelector("[data-work-editor][open]") || this.clockDirty || this.surface.extension?.editing || this.surface.computation.dirty || $("world-confirm").open ||
      document.activeElement?.matches("[data-policy], #property-values [data-field], #world-amount, #world-execute :is(input,select), #world-steps :is(input,select,textarea)") ||
      this.surface.properties.dirty || $("world-amount").dataset.dirty === "true";
  }

  sync() {
    if (!this.pending || this.busy) return;
    if (this.doc && String(this.pending.revision) === this.doc.revision) {
      this.pending = null;
      return;
    }
    if (this.deferRefresh()) {
      this.notice("有新的协作编辑。请先核对当前输入，再读取最新状态。");
      return;
    }
    this.pending = null;
    this.request("open");
  }

  enabled() {
    if (!this.active) return;
    const {doc,busy} = this;
    const computing = this.surface.computation.dirty;
    const typing = this.surface.properties.dirty;
    const clock = this.clockDirty;
    const unavailable = busy || !doc || doc.conflict || typing || computing || clock || !!$("world-amount").dataset.dirty;
    $("world-clock-controls").disabled = busy || !doc || doc.conflict || typing || computing || !!$("world-amount").dataset.dirty;
    $("clock-preview").disabled = $("clock-reset").disabled = !clock;
    this.shell.setAttribute("aria-busy",String(busy));
    $("world-policy").disabled=unavailable;
    this.surface.extension?.enabled(unavailable);
    $("world-properties").disabled = busy || !doc || doc.conflict || computing || clock || !!$("world-amount").dataset.dirty;
    $("world-steps").disabled=unavailable;
    $("world-actions").disabled = busy || !doc || doc.conflict || computing || clock || typing;
    $("world-execute-action").disabled=unavailable;
    for (const button of $("world-running").querySelectorAll("button")) button.disabled=unavailable;
    const canStep = doc?.spatial || doc?.objects || doc?.rules?.some(r => r.activation==="advance");
    for (const el of [$("world-step"),$("world-play"),$("world-step-count").parentElement])
      el.hidden = !canStep;
    $("world-reset").hidden = !canStep && doc?.mode !== "trial";
    $("world-step").disabled = unavailable || !canStep;
    $("world-play").disabled = !this.playback && $("world-step").disabled;
    $("world-step-count").disabled = !!this.playback || !canStep;
    $("world-refresh").disabled = busy || computing || clock || !this.key;
    this.objects.inputs.disabled=!!busy || !!this.pending;
    $("world-undo").disabled = busy || computing || clock || typing || !!$("world-amount").dataset.dirty || !doc?.can_undo;
    $("world-redo").disabled = unavailable || !doc.can_redo;
    $("world-reset").disabled = unavailable || doc.mode !== "trial";
    $("world-discard").disabled = busy || computing || clock || doc?.mode !== "trial";
    $("commit-edits").disabled = unavailable || this.unfinished || doc.can_apply === false || doc.mode !== "trial" || !doc.changes.length;
    $("commit-hint").textContent = clock ? "请先预览或还原自动推进间隔。" :
      computing ? "请先在「模型」里接入或取消计算。" :
      typing ? "预览或还原属性输入后，可以继续试跑。" : doc?.can_apply === false
      ? "可编辑和试跑。由有权限的作者确认应用。"
      : "只应用编辑，模拟进度留在试运行中。";
    this.onchange?.();
  }
  unavailable(err) {
    this.showClock(null);
    const {details} = err;
    const conflict = err.code === "edit_conflict" && details?.world_key === this.key &&
      details.draft_id && details.revision != null && Array.isArray(details.changes);
    this.canvas.setWorld(null);
    this.surface.releaseEditor();
    for (const id of ["world-camera","world-tools","world-timebar","world-policy","world-actions"])
      $(id).hidden = true;
    this.shell.dataset.trial = String(Boolean(conflict));
    this.doc = null;
    $("world-preview-changes").replaceChildren();
    $("world-change-count").textContent = "0";
    $("world-origin").textContent = "";
    $("world-diff-note").textContent = "当前未打开试运行。";
    if (conflict) {
      this.doc = {
        world_key:this.key, draft_id:details.draft_id, revision:String(details.revision), mode:"trial", conflict:true,
        can_undo:details.can_undo ?? Boolean(details.changes.length), changes:details.changes, fields:[], entities:[],
      };
      $("world-origin").textContent = "试运行冲突 · r" + this.doc.revision;
      $("world-change-count").textContent = details.changes.length;
      $("world-diff-note").textContent = "可撤销上次编辑，或放弃试运行后读取原世界。";
      describeAll($("world-preview-changes"),this.doc);
      this.blank("编辑与当前世界冲突","请核对待应用的编辑。撤销冲突项后可以继续试运行。",
        this.doc.can_undo ? "撤销上次编辑" : "放弃试运行",
        () => $(this.doc?.can_undo ? "world-undo" : "world-discard").click());
      return;
    }
    if (err.status === 403 || err.status === 404) {
      this.blank(err.status === 403 ? "当前账户无试运行权限" : "当前宿主未提供此世界的试运行",
        "切换作者账户后可以重新读取。","切换账户",() => $("btn-open-auth").click());
    } else this.blank("无法打开世界",err.message,"重新读取",() => this.request("open"));
  }

  async request(op, extra = {}, {passive = false, keepSelection = false, playing = false} = {}) {
    if (this.busy || !this.key || (op !== "open" && !this.doc)) return;
    if (!playing) this.pause();
    if (this.doc?.conflict && !["open","undo","discard"].includes(op)) return;
    const epoch = this.epoch;
    this.busy = true;
    this.enabled();
    this.notice("");
    const body = {world_key:this.key, op, view:this.view, ...extra};
    if (op !== "open") {
      body.expected_revision = this.doc.revision;
      body.draft_id = this.doc.draft_id;
    }
    try {
      const mutating=!["open","sample","receipt"].includes(op);
      if (mutating) {
        const signature=JSON.stringify(body);
        if(this.attempt?.signature!==signature) this.attempt={id:requestID(),signature};
        body.request_id=this.attempt.id;
      }
      let result;
      try {
        result=await creatorTool("trial",body);
      } catch (error) {
        if(!mutating || (error.status && error.code!=="invalid_json" && error.code!=="mcp_error")) throw error;
        const saved=await creatorTool("trial",{op:"receipt",world_key:body.world_key,request_id:body.request_id}).catch(()=>null);
        if(!saved?.receipt) throw error;
        result=saved;
      }
      if(result.receipt_only && epoch===this.epoch) result=await creatorTool("trial",{op:"open",world_key:body.world_key,view:body.view});
      if(mutating && epoch===this.epoch) this.attempt=null;
      if (epoch !== this.epoch) return;
      if (passive && this.deferRefresh()) return;
      if (result.world_key !== this.key) throw new Error("返回的世界与当前世界不一致。");
      const spatial = result.spatial;
      this.doc = {entities:[], fields:[], rules:[], changes:[], ...result, revision:String(result.revision)};
      this.view=spatial?packageEditor(spatial.authoring).viewport(spatial):result.canvas_window?body.view:{};
      this.render(Boolean(extra.view) && !keepSelection);
      if (texts[op]) this.toast(texts[op]);
      if (op === "apply") this.applied();
      return true;
    } catch (err) {
      if (epoch !== this.epoch) return;
      const message = (err.status === 409 && err.code !== "edit_conflict" ? "请读取最新状态。 " : "") + err.message;
      this.notice(message);
      if (!this.doc || (err.code === "edit_conflict" && err.details?.world_key === this.key) ||
          (op === "open" && [401,403,404].includes(err.status)))
        this.unavailable(err);
      else if (op === "edit") this.surface.renderPolicy(this.doc);
      this.surface.extension?.restore();
    } finally {
      if (epoch === this.epoch) {
        this.busy = false;
        this.enabled();
        this.sync();
      }
    }
  }

  edit(...edits) {
    return this.request("edit",{edits});
  }

  render(recenter) {
    const doc = this.doc, s = doc.spatial, trial = doc.mode === "trial";
    this.showClock(doc);
    this.shell.dataset.trial = String(trial);
    $("world-preview-state").textContent = trial ? "独立试运行" : "原世界";
    $("world-time").textContent = "t = "+doc.world_time;
    $("world-origin").textContent = trial ? `原世界 r${doc.source_revision} · 试运行 r${doc.revision}` : "原世界 r" + doc.source_revision;
    $("world-change-count").textContent = doc.changes.length;
    $("show-changes").hidden = !trial;
    $("show-changes").textContent = doc.changes.length ? `改动 ${doc.changes.length}` : "查看试跑";
    $("world-diff-note").textContent = !trial ? "改动会先在独立试运行中显示。" :
      doc.changes.length ? "原世界尚未修改。确认后仅应用以上编辑。" : "仅在试运行中演化，暂无可应用的编辑。";
    describeAll($("world-preview-changes"),doc, change => this.locateChange(change));
    this.surface.renderPolicy(doc);
    $("world-actions").hidden = true;
    this.sequence.show(doc);
    this.surface.properties.reset();
    if (!s) {
      $("world-actions").hidden=!doc.rules.length || !doc.entities.length;
      options($("world-rule"),doc.rules.map(r => [r.rule_id,r.title || r.name || "#" + r.rule_id]));
      const actors=doc.entities.map(item=>[item.id,item.name]);
      options($("world-subject"),actors);
      options($("world-recipient"),actors);
      const waiting=$("world-running");
      waiting.hidden=!doc.pending?.length && !doc.agents?.length;
      waiting.replaceChildren();
      if (doc.agents?.length) {
        const states={preempted:"结算时条件已变化",idle:"暂无待执行职责",acted:"已行动",started:"已开始持续行动",rejected:"行动未获接受",
          ended:"本局已结束",waiting:"等待行动结束",retired:"已离场",already_met:"已达成",found:"找到行动",
          outside_limits:"超出约束",budget_limit:"候选预算用完",depth_limit:"达到规划步数上限",
          cost_limit:"超出成本",invalid_goal:"目标设定有误",unreachable:"当前无法达成",no_plan:"当前没有可行路径"};
        const label=state=>states[state]||state;
        const box=document.createElement("details");
        box.className="tool-record";
        const title=document.createElement("summary");
        title.textContent="自主角色 · "+doc.agents.length;
        box.append(title);
        for (const {title:name,last,max_evaluations} of doc.agents) {
          const line=document.createElement("p");
          line.textContent=name+" · "+(last ? label(last.state)+" · t "+last.world_time+" · r"+last.revision+
            " · 候选 "+last.evaluated+" / "+max_evaluations : "尚未轮到");
          if (last?.position) line.textContent+=" · 第 "+last.round+" 轮第 "+last.position+" 位 · 观察 r"+last.from_revision+
            (last.settled_from!==last.from_revision?" → 结算起点 r"+last.settled_from:"");
          box.append(line);
          if (last?.trigger) {
            const reason=document.createElement("p");
            const trigger=last.trigger;
            reason.textContent="由行动 #"+trigger.action_id+" · "+({started:"开始",completed:"完成",cancelled:"取消"})[trigger.phase]+" 触发";
            box.append(reason);
          }
          for (const duty of last?.considered||[]) {
            const detail=document.createElement("p");
            detail.className="wl-hint";
            const target=doc.entities.find(e=>String(e.id)===String(duty.action?.target));
            detail.textContent=[duty.title,duty.action_title||label(duty.reason),target?.name,
              duty.action?.parameters!=null?"参数 "+argumentLabel(duty.action.parameters):"",
              duty.cost!=null?"成本 "+duty.cost:"",duty.message].filter(Boolean).join(" · ");
            box.append(detail);
          }
        }
        waiting.append(box);
      }
      for (const item of doc.pending||[]) {
        const row=document.createElement("div");
        row.className="wl-tool-row";
        const label=document.createElement("span");
        const actor=doc.entities.find(entity=>String(entity.id)===item.actor_id);
        label.textContent=(actor?.name||item.actor_id)+" · "+item.title+" · 到期 "+item.due_at+" · 剩余 "+item.remaining;
        row.append(label);
        if (item.cancellable) {
          const cancel=document.createElement("button");
          cancel.type="button";
          cancel.className="wl-text-btn";
          cancel.textContent="在试运行中取消";
          cancel.onclick=()=>this.request("act",{cancel_action:item.action_id});
          row.append(cancel);
        }
        waiting.append(row);
      }
      this.showOperations();
    }
    this.objects.render(doc,this.view.objects);
    this.surface.show(doc,{recenter});
  }

  properties(item) {
    if (this.doc.objects) return objectProperties(this.doc,item,true);
    const fields = this.doc.fields.filter(f => fieldValue(item,f) != null).map(f => ({
      ...f,id:f.field_id, title:f.label, label:f.unit ? (f.label || f.name)+"（"+f.unit+"）" : (f.label || f.name),
      kind:f.kind, value:fieldValue(item,f),
    }));
    if (item.generated) for (const field of fields) field.birthId=item.birth_id;
    return {id:item.id,fields,instanceScope:!item.generated,caption:item.generated?"生成对象 · 只修改当前实例":"试运行属性",manual:true};
  }

  propertyInput() {
    this.pause();
    this.enabled();
  }

  previewProperties(edits) {
    return this.doc.objects?this.edit(objectEdits(this.doc.objects,edits)):this.edit(...edits);
  }

  currentRule() {
    return this.doc.rules.find(r => String(r.rule_id) === $("world-rule").value);
  }

  showOperations() {
    const rule = this.currentRule();
    const choices = (rule?.ops || []).flatMap((op,index) =>
      editableOperation(op) ? [[index,operationName(op,this.doc.fields)]] : []);
    $("world-rule-edit").hidden = !choices.length;
    $("world-execute").hidden=!rule;
    const target=$("world-recipient"),argument=$("world-argument");
    target.required=!!rule?.uses_target;
    this.namedInputs??=new ActionInputs();
    if (!this.namedInputs.root.isConnected) argument.parentElement.after(this.namedInputs.root);
    this.namedInputs.show(rule?.arguments,this.previousInputRule===rule?.rule_id);
    this.previousInputRule=rule?.rule_id;
    argument.required=!!rule?.uses_parameter;
    target.parentElement.hidden=!target.required;
    argument.parentElement.hidden=!argument.required;
    $("world-execute-note").textContent=rule?.duration ?
      "持续 "+rule.duration+" 单位世界时间"+(rule.cost_field_id && rule.cost_expr?" · 预约 "+
      (this.doc.fields.find(f=>String(f.field_id)===String(rule.cost_field_id))?.name || rule.cost_field_id)+" × "+rule.cost_expr:"")+
      (rule.cancellable===false?" · 不可取消":" · 可取消"):"按当前法则在独立世界中执行。";
    $("world-execute-action").textContent=rule?.duration?"在试运行中启动":"试跑法则";
    options($("world-operation"),choices);
    this.showAmount();
  }

  showAmount() {
    const input = $("world-amount");
    delete input.dataset.dirty;
    input.value = this.currentRule()?.ops[$("world-operation").value]?.amount_expr || "";
    if (!this.busy) this.enabled();
  }

  locate(x,row) {
    if (!this.busy) return this.surface.extension?.locate(x,row);
  }

  locateChange(change) {
    if (this.busy) return;
    if (extensionEdit(this.doc,change)) return this.surface.extension?.focusChange(change);
    if (change.kind === "definition") return $("edit-opening").click();
    if (change.kind === "clock") {
      this.openTask("settings");
      return $("clock-interval").focus();
    }
    if (change.kind === "computation") return this.openTask("models");
    if (change.kind === "field") {
      const entity = this.doc.entities.find(e => String(e.id) === String(change.entity_id));
      if (!entity) return;
      this.canvas.select(entity,true);
      return this.surface.properties.focus(change.field_id);
    } else if (change.kind === "rule_amount") {
      this.openTask("laws");
      $("world-rule").value = change.rule_id;
      this.showOperations();
      $("world-operation").value = change.op_index;
      this.showAmount();
      $("world-amount").focus();
      return;
    }
    $("world-canvas").focus();
  }

  bindFields() {
    $("world-refresh").onclick = () => {
      if ((this.surface.properties.dirty || $("world-amount").dataset.dirty) &&
          !window.confirm("放弃尚未预览的属性和法则输入，读取最新状态？")) return;
      this.pending = null;
      this.request("open");
    };
    $("world-rule").onchange = () => this.showOperations();
    $("world-operation").onchange = () => this.showAmount();
    $("world-amount").oninput = e => {
      if (e.target.value !== this.currentRule()?.ops[$("world-operation").value]?.amount_expr) e.target.dataset.dirty = "true";
      else delete e.target.dataset.dirty;
      this.enabled();
    };
    $("world-execute").onsubmit=event=>{
      event.preventDefault();
      if (this.busy || $("world-execute-action").disabled) return;
      try {
        const input=this.sequence.command();
        if (input.op==="step") this.request("step",{steps:1});
        else this.request("act",input);
      } catch(error) {this.notice(error.message);}
    };
    $("world-rule-edit").onsubmit = e => {
      e.preventDefault();
      const rule = this.currentRule(), op_index = Number($("world-operation").value);
      if (rule && $("world-amount").value !== rule.ops[op_index].amount_expr) {
        this.edit({kind:"rule_amount",rule_id:rule.rule_id,op_index,amount:$("world-amount").value});
      } else {
        this.showAmount();
        this.sync();
      }
    };
  }
  pause() {
    if (!this.playback) return;
    clearTimeout(this.playback.timer);
    this.playback = null;
    $("world-play").textContent = "连续试跑";
    $("world-play").setAttribute("aria-pressed","false");
    this.enabled();
  }

  play() {
    if (this.playback) return this.pause();
    const input = $("world-step-count");
    if (!input.reportValidity() || this.busy || !this.doc || this.pending) return;
    const steps = input.valueAsNumber;
    const playing = this.playback = {};
    $("world-play").textContent = "暂停试跑";
    $("world-play").setAttribute("aria-pressed","true");
    const advance = async () => {
      if (this.playback !== playing) return;
      if (document.hidden || this.deferRefresh() || this.pending) return this.pause();
      const start = performance.now();
      const ok = await this.request("step",{steps},{playing:true});
      if (this.playback !== playing) return;
      if (!ok) return this.pause();
      playing.timer = setTimeout(advance,Math.max(100,1000-(performance.now()-start)));
    };
    advance();
  }

  bindConfirmation() {
    this.shell.addEventListener("pointerdown",e => {
      if (!e.target.closest("#world-play")) this.pause();
    },true);
    const dialog = $("world-confirm");
    $("world-confirm-cancel").onclick = () => dialog.close();
    $("world-discard").onclick = () => this.confirm("discard");
    dialog.addEventListener("close",() => this.sync());
  }

  confirm(op) {
    const dialog = $("world-confirm");
    const applying = op === "apply";
    this.pause();
    const doc = this.doc;
    $("world-confirm-title").textContent = applying ? "将编辑应用到原世界？" : "放弃本次试运行？";
    $("world-confirm-detail").textContent = applying
      ? `${this.key} 将接收以下 ${doc.changes.length} 项编辑。模拟进度和试跑结果不会写入原世界。`
      : `${this.key} 的待应用编辑和模拟进度将清除。原世界保持不变。`;
    describeAll($("world-confirm-changes"),doc);
    $("world-confirm-apply").hidden = !applying;
    $("world-confirm-discard").hidden = applying;
    $("world-confirm-"+op).onclick = () => {
      dialog.close();
      if (doc !== this.doc || this.pending) {
        this.pending = null;
        this.request("open").then(ok => {
          if (ok) this.notice("协作编辑已更新，请核对最新内容后重新确认。");
        });
        return;
      }
      this.request(op,{confirmation_id:doc.confirmation_id,confirm:true});
    };
    dialog.showModal();
  }

  async revise() {
    if (this.busy || !this.doc || this.doc.conflict || this.surface.computation.dirty) return;
    if (this.clockDirty) return this.notice("请先预览或还原时钟输入。");
    if (this.surface.properties.dirty || $("world-amount").dataset.dirty)
      return this.notice("请先预览或还原属性和法则的输入。");
    const input = $("agent-edits"), text = input.value.trim();
    const output = $("agent-output");
    const epoch = this.epoch;
    output.textContent = "";
    try {
      const edits=proposal(text,this.doc);
      if (!edits) throw new Error("请提交 JSON 对象或数组。");
      const ok = await this.request("edit",{edits});
      if (this.epoch !== epoch) return;
      if (ok) {
        if (input.value.trim() === text) input.value = "";
        this.enabled();
        output.textContent = "已预览 "+edits.length+" 项编辑 · 可撤销";
      } else output.textContent = "编辑未进入试运行，请核对后重试。";
    } catch (err) {
      if (this.epoch === epoch)
        output.textContent = err instanceof SyntaxError ? "请检查提案的 JSON 格式。" : err.message;
    }
  }

  async copyContext() {
    const displayed = this.doc, selected = this.canvas.selected;
    if (!displayed || this.busy) return;
    this.pause();
    const changed = () => this.doc !== displayed || selected !== this.canvas.selected;
    let doc = displayed, item = selected;
    // Export explicit edits independently of simulation progress.
    if (displayed.mode === "trial") {
      const view=this.surface.extension?.pointWindow(selected);
      try {
        doc = await creatorTool("trial",{op:"open",world_key:this.key,intent_only:true,
          view:displayed.canvas_window?{objects:{limit:384,...(selected?.id?{pins:[String(selected.id)]}:{})}}:view});
        if (changed()) return;
        if (doc.draft_id !== displayed.draft_id || doc.revision !== displayed.revision)
          throw new Error("草稿已更新，请刷新世界后重新复制。");
        item = doc.spatial ? this.surface.extension.readSelection(doc) : doc.entities.find(e => e.id === selected?.id);
        if (selected && !item) throw new Error("该选区没有对应的初始对象，请选择其他位置。");
      } catch (err) {
        if (!changed()) $("agent-output").textContent = err.message;
        return;
      }
    }
    const s = doc.spatial;
    const context = {
      world_key:this.key,draft_id:doc.draft_id,expected_revision:doc.revision,source_revision:displayed.source_revision,
      mode:doc.mode,world_time:doc.world_time,policy:doc.policy,intent_only:true,
      ...(s?this.surface.extension.context(doc,item):{selection:item}),
      fields:s ? undefined : doc.fields, rules:s ? undefined : doc.rules,
      links:s ? undefined : doc.links,
      entities:!s && !$("model-editor").hidden ? doc.entities : undefined,
      endpoint:authoringEndpoint(),tool:"worldloom_authoring_trial",op:"edit",
    };
    try {
      await navigator.clipboard.writeText(JSON.stringify(context,null,2));
      if (!changed()) $("agent-output").textContent = "已复制选区、当前修订及明确编辑后的状态。";
    } catch {
      if (changed()) return;
      $("agent-output").textContent = "请手动复制以下上下文。";
      const copy = document.createElement("textarea");
      copy.value = JSON.stringify(context,null,2);
      copy.readOnly = true;
      copy.setAttribute("aria-label","协作上下文");
      $("agent-output").append(copy);
      copy.select();
    }
  }
}
