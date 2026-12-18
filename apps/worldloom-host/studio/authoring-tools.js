import {creatorTool,authoringEndpoint} from "./api.js";
import {AuthoringPlanner} from "./authoring-planner.js";

const $ = id => document.getElementById(id);

export function parseProposal(text) {
  return JSON.parse(text, (_key,v) => {
    if (Number.isInteger(v) && !Number.isSafeInteger(v))
      throw new RangeError("大整数请用十进制字符串，避免编号或数值被舍入。");
    return v;
  });
}

export function requestID() {
  return crypto.randomUUID?.() || Date.now().toString(36) + Math.random().toString(36).slice(2);
}

function toggle(button,content,open) {
  $(content).hidden = !open;
  $(button).setAttribute("aria-expanded",String(open));
}

export class AuthoringTools {
  packages = [];
  nativeExtensions=[];
  packageIssues=[];
  classes=[];

  constructor(surface) {
    this.surface = surface;
    this.planner = surface.planner = new AuthoringPlanner(surface,this);
    const current = () => surface.document;
    for (const [id,submit] of [["agent-edits","agent-preview"],["compose-external","compose-import"]]) {
      $(id).oninput = () => current()?.inputChanged();
      $(id).onkeydown = event => {
        if (event.key === "Enter" && (event.ctrlKey || event.metaKey) && !event.isComposing) {
          event.preventDefault();
          $(submit).click();
        }
      };
    }
    $("agent-preview").onclick = () => current()?.revise();
    $("agent-cancel").onclick = () => current()?.cancel?.();
    $("agent-copy").onclick = () => current()?.copyContext?.();
    $("catalog-retry").onclick = () => this.loadCatalog();
    $("compose-external-toggle").onclick = () => {
      toggle("compose-external-toggle","compose-import-panel",$("compose-import-panel").hidden);
      if (!$("compose-import-panel").hidden) $("compose-external").focus();
    };
    $("compose-copy-format").onclick = () => this.copyFormat();
    $("compose-import").onclick = () => current()?.preview?.("import");
  }

  reset(signOut = false) {
    this.planner.reset();
    this.surface.graphics=[];
    this.graphs=[];
    this.copy = null;
    $("agent-edits").value = $("compose-external").value = "";
    $("agent-output").replaceChildren();
    $("compose-copy-format").textContent = "复制提案格式";
    toggle("compose-external-toggle","compose-import-panel",false);
    if (!signOut) return;
    this.request?.abort();
    this.request = this.blueprintSchema = this.computation = this.projectBehaviors = this.planning = null;
    this.packages = [];
    this.nativeExtensions=[];
    this.packageIssues=[];
    this.classes=[];
    $("catalog-retry").hidden = true;
    $("catalog-status").textContent = "";
  }

  get behaviors() {
    const active=this.surface.document;
    const local=active && active.sourceKind==="instance" && this.planner?.doc===active ? this.planner.loaded?.world_models : null;
    if (!local?.length) return this.projectBehaviors;
    const known=new Map();
    for (const entry of [...local,...this.projectBehaviors||[]]) {
      if (entry.level==="L4_CORE_SEMANTICS") continue;
      const id=entry.content_id||JSON.stringify(entry.model);
      if (!known.has(id)) known.set(id,entry);
    }
    return Array.from(known.values());
  }

  async loadCatalog() {
    this.request?.abort();
    const request = this.request = new AbortController();
    const options = {signal:request.signal};
    const status = $("catalog-status");
    $("catalog-retry").hidden = true;
    status.textContent = "正在读取创作能力…";
    this.sync();
    try {
      const overview=await creatorTool("catalog",{},options);
      const data={};
      const read=async section=>{
        if (!overview.sections.includes(section)) return;
        let cursor;
        const seen=new Set();
        do {
          if (seen.has(cursor)) throw Error("创作目录游标重复");
          seen.add(cursor);
          const row=await creatorTool("catalog",{section,...(cursor?{cursor}:{})},options);
          if (section==="packages") data.package_issues=row.package_issues;
          if (Array.isArray(row[section])) (data[section]??=[]).push(...row[section]);
          else data[section]=row[section];
          cursor=row.next_cursor;
        } while (cursor);
      };
      await Promise.all(["packages","native_extensions","models","registered","classes","planning","computation","graphs","graphics"].map(read));
      const schema=await creatorTool("catalog",{section:"schema"},options);
      data.blueprint_schema=schema.blueprint_schema;
      data.computation={...data.computation,library:data.models||[],registered:data.registered||[]};
      if (this.request !== request) return;
      this.nativeExtensions=data.native_extensions||[];
      this.packageIssues=data.package_issues||[];
      this.packages = data.packages || [];
      this.classes=data.classes || [];
      this.planner.table?.updateTypes(this.classes);
      this.blueprintSchema = data.blueprint_schema;
      this.computation = data.computation;
      this.projectBehaviors = this.computation.library.filter(item=>item.level!=="L4_CORE_SEMANTICS");
      this.surface.graphics=data.graphics||[];
      this.graphs=data.graphs||[];
      this.planning = data.planning;
      if (this.planner.form) this.planner.form.refreshLibrary(this.behaviors);
      else this.planner.sync();
      this.planner.refresh();
      status.textContent = this.packageIssues.join("。");
      $("catalog-retry").hidden=!this.packageIssues.length;
      if (this.surface.document) this.surface.computation.sync();
    } catch (err) {
      if (this.request !== request) return;
      status.textContent = "未能读取创作能力。"+err.message;
      $("catalog-retry").hidden = false;
    } finally {
      if (this.request === request) {
        this.request = null;
        this.sync();
      }
    }
  }

  sync() {
    const doc = this.surface.document;
    if (!doc) return;
    const editing = doc.sourceKind === "instance";
    const starting = !editing && !doc.result;
    const locked = doc.busy || this.surface.computation.dirty || doc.clockDirty === true;
    const tools = $("authoring-tools");
    const parent = $(starting ? "home-editing" : "dock-editing");
    if (tools.parentNode !== parent) parent.append(tools);
    const toggleImport = $("compose-external-toggle");
    const actions = $(starting ? "start-actions" : "command-actions");
    if (toggleImport.parentNode !== actions) actions.append(toggleImport);
    toggleImport.hidden = editing;
    toggleImport.disabled = $("compose-external").disabled = locked;
    $("compose-import").disabled = locked || !$("compose-external").value.trim();
    $("compose-copy-format").disabled = locked || !this.blueprintSchema;
    $("new-world").inert = Boolean(doc.busy);
    if (starting) $("start-actions").inert = Boolean(doc.busy);

    const input = $("agent-edits");
    $("command-panel").hidden = starting;
    $("agent-label").hidden = input.hidden = $("agent-preview").hidden = !editing;
    input.disabled = locked || !editing || !doc.doc || Boolean(doc.doc?.conflict);
    input.placeholder = "粘贴 JSON 编辑或 edits 数组";
    $("agent-preview").disabled = input.disabled || !input.value.trim();
    $("agent-copy").hidden = !editing;
    $("agent-copy").disabled = locked || !doc.doc || doc.doc.conflict;
    this.planner.sync();
    $("compose-progress").hidden = !doc.busy || !doc.job?.cancel;
    $("compose-progress-text").textContent = doc.job?.op === "resume" ? "正在读取作品…" : "正在独立试运行…";
  }

  async copyFormat() {
    const project = this.surface.document;
    const copy = this.copy = {};
    const schemas = [];
    let proposal;
    try {
      if (project.result) proposal = project.form.read();
    } catch (err) { return project.error(err.message); }
    if (!proposal || proposal.kind === "blueprint") schemas.push(this.blueprintSchema);
    for (const pkg of this.packages)
      if (!proposal || proposal.package_id === pkg.package_id) schemas.push(pkg.proposal_schema);
    const text = JSON.stringify({endpoint:authoringEndpoint(),tool:"worldloom_authoring_compose",op:"preview",
      schemas,proposal},null,2);
    try {
      await navigator.clipboard.writeText(text);
      if (this.copy === copy) $("compose-copy-format").textContent = "格式已复制";
    } catch {
      if (this.copy !== copy) return;
      project.error("可手动复制以下提案格式。");
      const read = document.createElement("textarea");
      read.readOnly = true;
      read.setAttribute("aria-label","提案格式");
      read.value = text;
      $("compose-error").append(read);
      read.select();
    }
  }
}
