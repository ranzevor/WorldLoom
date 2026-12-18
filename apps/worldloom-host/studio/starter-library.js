import {packageParameter} from "./spatial-tools.js";
const $ = id => document.getElementById(id);

function newDefinition() {
  const title = $("new-title").value.trim() || "未命名作品";
  const name=$("first-entity").value.trim();
  const column=$("first-field").value.trim();
  const kind=$("first-kind").value;
  const fields=column?[{name:column,unit:"",kind}]:[];
  const values=fields.map(()=>kind==="text"?"":kind==="bool"?false:0);
  return {kind:"blueprint",title,summary:title,fields,entities:name?[{name,values}]:[],links:[],laws:[]};
}

function packageOpening(pkg) {
  const title = pkg.display_name || pkg.package_id;
  const params = Object.fromEntries(Object.entries(pkg.instantiation_params_schema || {})
    .filter(([,spec]) => spec.default !== undefined).map(([key,spec]) => [key,spec.default]));
  return {kind:"package",package_id:pkg.package_id,title,params,summary:title+" · "+pkg.version,
    ...structuredClone(pkg.authoring.initial)};
}

export class StarterLibrary {
  constructor(project,openTask) {
    this.project = project;
    this.openTask = openTask;
    this.dialog = $("starter-library");
    $("close-library").onclick = () => this.close();
    const sync=()=>$("first-kind").disabled=!$("first-field").value.trim();
    $("first-field").oninput=sync;
    sync();
    $("new-world").onsubmit = event => {
      event.preventDefault();
      this.start(newDefinition());
    };
    $("browse-packages").onclick = () => this.browse();
  }

  close() {
    this.dialog.close();
    $("starter-choices").replaceChildren();
  }

  async start(proposal,showParticipation=false) {
    if (!this.project.active || this.project.result || this.project.busy) return;
    if (this.project.surface.planner?.unfinished && !window.confirm("放弃未提交的创作任务，打开新作品？")) return;
    this.project.surface.planner?.reset();
    this.close();
    await this.project.preview("starter",false,proposal);
    if (showParticipation && this.project.active && this.project.result) this.openTask("participation");
  }

  openPackage(pkg) {
    const proposal=packageOpening(pkg);
    const fields=Object.entries(pkg.instantiation_params_schema||{});
    if (!fields.length || fields.every(([,spec])=>spec.default!==undefined)) return this.start(proposal);
    const choices=$("starter-choices"),form=document.createElement("form");
    form.className="tool-stack";
    $("starter-info").textContent=proposal.title+" · 选择本次开局参数";
    const reads=fields.map(([key,spec])=>[key,packageParameter(form,key,{...spec,...pkg.authoring?.parameters?.[key]})]);
    const submit=document.createElement("button"),back=document.createElement("button"),note=document.createElement("p");
    submit.className="btn btn-primary";
    submit.textContent="创建独立试运行";
    back.type="button";
    back.textContent="返回世界包";
    back.onclick=()=>this.browse();
    note.setAttribute("role","status");
    form.onsubmit=event=>{
      event.preventDefault();
      try {
        proposal.params=Object.fromEntries(reads.map(([key,read])=>[key,read()]).filter(([,value])=>value!==undefined));
        this.start(proposal);
      } catch (error) {note.textContent=error.message;}
    };
    form.append(note,submit,back);
    choices.replaceChildren(form);
    if (!this.dialog.open) this.dialog.showModal();
  }

  openLink(type) {
    const pkg = this.project.catalog.packages.find(pkg => pkg.package_id === type);
    if (pkg) return this.openPackage(pkg);
    if (type === "game" || type === "blueprint") return this.start(newDefinition(),type === "game");
  }

  browse() {
    const choices = $("starter-choices"), packages = this.project.catalog.packages;
    choices.replaceChildren();
    $("starter-info").textContent = packages.length ?
      "选择世界包和开局参数，打开独立试运行。" : "目前没有可供创作的世界包。";
    const refresh=document.createElement("button");
    refresh.className="btn";refresh.type="button";
    refresh.textContent="刷新作品包和扩展";
    refresh.onclick=async()=>{
      refresh.disabled=true;
      await this.project.catalog.loadCatalog();
      if (this.dialog.open && refresh.isConnected) this.browse();
    };
    choices.append(refresh);
    for (const issue of this.project.catalog.packageIssues||[]) {
      const error=document.createElement("p");
      error.className="form-error";error.textContent=issue;
      choices.append(error);
    }
    for (const pkg of packages) {
      const option = document.createElement("button");
      option.type = "button";
      option.dataset.pkgId = pkg.package_id;
      const title = document.createElement("strong"), note = document.createElement("span");
      title.textContent = pkg.display_name || pkg.package_id;
      note.textContent = [pkg.dimensions ? pkg.dimensions+"D" : "对象与关系",pkg.version,...(pkg.native_extensions||[]).map(dep=>dep.id+" @ "+dep.version)].filter(Boolean).join(" · ");
      option.append(title,note);
      option.onclick = () => this.openPackage(pkg);
      choices.append(option);
    }
    if (!this.dialog.open) this.dialog.showModal();
  }
}
