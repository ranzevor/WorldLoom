import {canLinkOpening} from "./graph.js";
import {apiGet, apiPost, clearActivePrincipalToken, watchStudio, getActivePrincipalToken, setActivePrincipalToken} from "./api.js";
import {CreationSurface} from "./creation-surface.js";
import {AuthoringTools} from "./authoring-tools.js";
import {StarterLibrary} from "./starter-library.js";
import {ProjectDraft} from "./project-draft.js";
import {InstanceTrial} from "./instance-trial.js";
import {Delivery,offerOriginal} from "./delivery.js";
import {Toolbox} from "./toolbox.js";

const $ = id => document.getElementById(id);
const session = {user:null, worlds:[], unavailable:[], projects:[], persistent:false, recent:[], key:"", version:0, loading:false};
const compact = matchMedia("(max-width: 835px), (max-height: 575px)");
const surface = new CreationSurface();
const catalog = new AuthoringTools(surface);
const editor = new InstanceTrial({surface,catalog:catalog,toast:notify,openTask,applied:() => refreshWorlds().catch(report)});
const composer = new ProjectDraft({surface,catalog,offerOriginal,saved,created,openTask,openDock:() => setDock(true),
  returnToWorld:async key => {
    await navigate(key,true);
    if (!editor.active || editor.key!==key) return;
    openTask("changes");
    setDock(true);
    notify("编辑已送入独立试运行，确认应用前原世界保持原状。");
  }});
const library = new StarterLibrary(composer,openTask);
const toolbox = new Toolbox({session,editor,composer,catalog,notify,pause,editOpening,refreshProjects,
  previewAssembly:async composed=>{
    if (!canLeave()) return;
    const version=session.version;
    await refreshProjects();
    if (session.version!==version || !session.user) return;
    const source=composed.draft_id ? session.projects.find(p=>p.draft.resource.id===composed.draft_id) : null;
    if (composed.draft_id && String(source?.draft?.revision)!==composed.expected_revision)
      throw Error("作品已有新修订，请在最新修订上重新组合。");
    await navigate(source||"new",true);
    if (!composer.active || (composer.draft?.resource.id||"")!==(composed.draft_id||"")) return;
    await composer.preview("assembly",false,composed.proposal);
    refreshPicker();
  },
  exportRelease:doc=>delivery.openExport(doc),playRelease:doc=>delivery.playtest(doc),
  directRelease:doc=>toolbox.open("rehearsal",false,doc.body),openWorld:key => navigate(key).catch(report)});
catalog.planner.showSequence=(proposal,sequence)=>toolbox.open("rehearsal",false,{proposal,sequence});
const delivery = new Delivery({source:opening,pause,notify,review:() => openTask("changes")});
let toastTimer,refreshTimer,draftTimer,worldRequest=0,draftRequest=0,loginRequest=0,navigation=0;
let desktopDock = true, task = "settings", tab = "projects", lastProposal;

function notify(message,kind="ok") {
  const toast = $("studio-toast");
  clearTimeout(toastTimer);
  toast.hidden = false;
  toast.textContent = message;
  toast.dataset.kind = kind;
  toastTimer = setTimeout(()=>toast.hidden=true,kind==="err"?5200:2800);
}

function report(error) {
  if (error.name!=="AbortError") notify(error.message,"err");
}

function pause() {
  surface.document?.pause();
}

function canLeave() {
  if (composer.active) return composer.canLeave();
  if (!editor.active) return true;
  return !(editor.unfinished || surface.planner?.unfinished) || window.confirm("放弃尚未预览的输入并切换作品？");
}

function opening() {
  return session.user && !session.loading ? surface.document?.opening() : null;
}

function setDock(open) {
  if (open && compact.matches) {
    toolbox.close();
    pause();
  }
  $("toggle-editor").setAttribute("aria-expanded",String(open));
  $("world-editor-dock").hidden = !open;
  $("panel-world").classList.toggle("focus-world",!open);
}

surface.canvas.connectObjects=(left,right,filter)=>{
  const doc=surface.document,view=surface.canvas.doc;
  if (!doc || !view || !canLinkOpening(left) || !canLinkOpening(right)) return;
  pause();
  const modal=$("edge-dialog"),form=$("edge-edit"),issue=$("edge-issue");
  form.reset();
  issue.textContent="";
  const known=[...(view.links||[]),...(view.scheduled_links||[]),...(view.frame?.intervals||[])];
  const objects=view.objects,labels=objects?.relations;
  $("edge-operation").hidden=!objects;
  $("edge-delay").closest(".compose-line").hidden=Boolean(objects);
  $("edge-heading").textContent=objects?"修改对象关系":"建立开局关系";
  $("edge-labels").replaceChildren(...Array.from(new Set(labels?.length?labels:known.map(r=>r.label)),name=>new Option(name,name)));
  const display=()=>{
    $("edge-ends").textContent=left.name+" → "+right.name;
    issue.textContent="";
  };
  display();
  const existing=known.find(row=>row.from===left.id && row.to===right.id && (!filter || row.label===filter));
  $("edge-name").value=filter||existing?.label||"";
  if (objects && existing) $("edge-op").value="disconnect";
  $("edge-reverse").onclick=()=>{[left,right]=[right,left];display();};
  $("edge-cancel").onclick=()=>modal.close();
  form.onsubmit=async event=>{
    event.preventDefault();
    if (surface.document!==doc || surface.canvas.doc!==view) {
      modal.close();
      return notify("画面已更新，请重新选择连线对象。","err");
    }
    const label=$("edge-name").value.trim(),delay=$("edge-delay").valueAsNumber;
    const duration=$("edge-duration").value?$("edge-duration").valueAsNumber:null;
    if (!label || !Number.isSafeInteger(delay) || delay<0 ||
        duration!==null && (!Number.isSafeInteger(duration) || duration<1))
      return issue.textContent="请填写关系名称，时间以整刻度计。";
    const planner=surface.planner;
    planner.panel.open=true;
    planner.sync();
    if (planner.blocked || planner.job) return issue.textContent="请先完成当前编辑或规划。";
    const link={from:Number(left.id),to:Number(right.id),label};
    if (delay) link.delay=delay;
    if (duration) link.duration=duration;
    if (labels?.length && !labels.includes(label)) return issue.textContent="请选择世界包声明的关系。";
    const edits=objects?[{op:"append",path:["objects"],value:{kind:"objects",values:[],
      links:[{...link,op:$("edge-op").value}]}}]:[{op:"append",path:["links"],value:link}];
    modal.close();
    setDock(true);
    planner.panel.scrollIntoView({block:"nearest"});
    await planner.plan({edits});
    if (surface.document===doc) $(planner.result?"agent-plan":"agent-message").scrollIntoView({block:"nearest"});
  };
  modal.showModal();
  $("edge-name").focus();
};

function toggleDock(show) {
  if (!compact.matches) desktopDock = show;
  setDock(show);
}

function syncTask() {
  const definition = composer.active && composer.result?.proposal.kind === "blueprint";
  const tasks = {settings:true,laws:definition || editor.active && (!$("world-actions").hidden || !$("world-steps").hidden),
    models:surface.computation.available,participation:definition,changes:true};
  if (!tasks[task]) task = "settings";
  for (const el of $("task-switcher").children) {
    el.hidden = !tasks[el.dataset.task];
    el.setAttribute("aria-pressed",String(el.dataset.task === task));
  }
  for (const el of document.querySelectorAll("[data-pane]"))
    el.hidden = el.dataset.pane !== task || el.id === "world-context" && !editor.active;
  $("compose-fields").hidden = !composer.active || task === "changes" || task === "models";
  surface.computation.sync();
  $("world-refresh").hidden = !editor.active;
  if (task === "participation" && !composer.rendering) composer.form.editParticipation();
}

function openTask(name) {
  task = name;
  setDock(true);
  syncTask();
  catalog.sync();
  const container = document.querySelector(".wl-dock-body");
  container.scrollTop = Math.max(0,$("task-switcher").getBoundingClientRect().top-
    container.getBoundingClientRect().top+container.scrollTop);
}

function syncHeader() {
  const online = Boolean(session.user);
  const mode = !online ? "locked" : editor.active ? "world" :
    composer.readonly ? "readonly" : composer.result ? "project" : "start";
  const editing = mode === "project" || mode === "world";
  const panel = $("panel-world");
  $("studio").dataset.signedIn = String(online);
  const workspace=Boolean(session.user?.workspace);
  $("collaboration").hidden=!workspace;
  $("author-home").hidden=workspace;
  $("world-select").parentElement.hidden=workspace;
  $("home").hidden = mode !== "start";
  $("compose-readonly").hidden = mode !== "readonly";
  $("world-stage").hidden = !editing && mode !== "locked";
  $("toggle-editor").hidden = $("history").hidden = !editing;
  $("btn-playtest").hidden = $("btn-export-game").hidden = !editing && mode !== "readonly";
  if (panel.dataset.surface !== mode) {
    panel.dataset.surface = mode;
    setDock(editing && !compact.matches && desktopDock);
    panel.scrollTop = $("home").scrollTop = document.querySelector(".wl-dock-body").scrollTop = 0;
  }
  if (editing) syncTask();
  catalog.sync();
  panel.setAttribute("aria-busy",String(Boolean(session.loading || surface.document?.busy ||
    composer.job?.automatic)));
  const saving = session.loading || Boolean(composer.job && !composer.job.cancel);
  $("btn-tools").disabled = !online || session.loading;
  $("new-project").disabled = $("studio-home").disabled = $("world-select").disabled = !online || saving || workspace;
  $("btn-save-disk").hidden = !online || !session.persistent;
  $("btn-open-auth").disabled = session.loading;
  $("btn-open-auth").title = online ? session.user.label || session.user.principal?.subject : "登录工作台账户";
  $("auth-current").textContent = online ? "已登录 · "+$("btn-open-auth").title : "使用工作台凭证登录。";
  $("auth-title").textContent = online ? "工作台账户" : "进入创作工作台";
  $("btn-auth-logout").hidden = !online;
  const current = opening();
  $("btn-export-game").disabled = $("edit-opening").disabled = !current;
  $("edit-opening").textContent = editor.doc?.spatial ? "从世界包开局创建作品" : "编辑世界定义";
  $("btn-playtest").disabled = !current || !!current.unfinished;
  $("btn-playtest").title = current?.trial ? "在独立窗口试玩待应用的编辑" : "在独立窗口试玩";
  $("project-state").textContent = workspace?"协作任务":editor.active ? (editor.doc?.changes?.length ?
    "待应用 · "+editor.doc.changes.length : "运行世界") : composer.readonly ? "只读作品" :
    !composer.result ? "" : composer.clean && !composer.stale && !composer.pending ?
    (session.persistent ? "已保存" : "已暂存") : "未保存";
  const option = $("world-select").querySelector('option[value="current"]');
  if (option && composer.result) option.textContent = composer.result.proposal.title;
}

compact.addEventListener("change",() => {
  if (!$("toggle-editor").hidden) setDock(!compact.matches && desktopDock);
});
for (const button of $("task-switcher").children) button.onclick = () => openTask(button.dataset.task);
editor.onchange = syncHeader;
composer.onchange = () => {
  if (lastProposal === composer.result) return syncHeader();
  lastProposal = composer.result;
  refreshPicker();
  if (composer.active && !toolbox.panel.hidden) toolbox.open(toolbox.active);
};

function authDialog(open) {
  if(open) {
    pause();
    $("auth-token-input").value = "";
    $("auth-modal-status").textContent = "";
  } else {
    ++loginRequest;
    $("btn-auth-login-token").disabled=false;
    $("auth-token-input").value="";
  }
  $("modal-auth").hidden = !open;
  $("studio").inert = open;
  if (open) $("auth-token-input").focus();
  else $("btn-open-auth").focus();
}

function detach() {
  ++navigation;
  pause();
  delivery.clear();
  library.close();
  if (editor.active) editor.close();
  if (composer.active) composer.reset();
  catalog.reset();
  surface.attach(null);
  task = "settings";
  $("simulation-result").hidden = true;
  lastProposal = null;
}

let stopStudio;
function clearSession() {
  stopStudio?.();stopStudio=null;
  $("ws-status-pill").dataset.online="false";
  ++session.version;
  ++loginRequest;
  ++worldRequest;
  ++draftRequest;
  clearTimeout(refreshTimer);
  clearTimeout(draftTimer);
  detach();
  clearActivePrincipalToken();
  Object.assign(session,{user:null,worlds:[],unavailable:[],projects:[],persistent:false,recent:[],key:"",loading:false});
  catalog.reset(true);
  toolbox.close();
  $("collaboration").replaceChildren();
  tab = "projects";
  renderHome();
  $("world-select").replaceChildren(new Option("打开作品",""));
  $("studio").inert = false;
  surface.blank("进入织界工作台","登录后选择要创作的世界。","登录",() => authDialog(true));
  syncHeader();
}

async function login(token, restoring=false) {
  const request = ++loginRequest;
  const submit = $("btn-auth-login-token");
  submit.disabled = true;
  $("auth-modal-status").textContent = "正在核对创作身份…";
  try {
    const current = await apiPost("/api/v1/auth/session",{token},{sendAuth:false,suppressAuthEvent:true});
    if (request!==loginRequest) return;
    if (current.role==="player" || current.principal?.subject?.startsWith("player:"))
      throw new Error("这是玩家身份。请使用作者凭证，或进入游玩模式。");
    const entitled=current.project_actions||[];
    const workspace=!!current.creation_role && current.creation_role.id!=="director" || !entitled.includes("*") && !["draft:edit","draft:read","world:preview","capability:list"].every(action=>entitled.includes(action));
    if (session.user && !canLeave()) {
      authDialog(false);
      return;
    }
    if (token!==getActivePrincipalToken() || session.user?.workspace!==workspace) clearSession();
    session.user = {role:current.role,label:current.label,principal:current.principal,actions:current.actions||[],
      project_actions:entitled,workspace,proposalsOnly:current.proposals_only,
      creationRole:current.creation_role,creationRoles:current.creation_roles||[]};
    toolbox.workspace($("collaboration"));
    session.loading = true;
    stopStudio?.();
    setActivePrincipalToken(token,current.creation_role?.endpoint,current.creation_roles);
    stopStudio=startStudioFeed();
    $("auth-token-input").value = $("auth-modal-status").textContent = "";
    syncHeader();
    authDialog(false);
    if (workspace) return;
    const version=session.version;
    const state = await Promise.allSettled([refreshWorlds(),refreshProjects(),catalog.loadCatalog()]);
    if (session.version !== version) return;
    for (const task of state) if (task.status === "rejected") report(task.reason);
    const params = new URL(location.href).searchParams;
    const requested = params.get("world"), draft = params.get("draft");
    const initial = requested && session.worlds.find(w => w.world_key === requested ||
      w.world_id === requested && w.branch_id === "main");
    const target = draft && session.projects.some(d => d.draft.resource.id === draft) ?
      "draft:"+draft : initial?.world_key || "new";
    await navigate(target,true);
    if (target === "new" && params.has("create")) await library.openLink(params.get("create"));
    else if (target === "new" && (requested || draft)) notify("未找到指定的作品或世界。","err");
  } catch(error) {
    if (request!==loginRequest) {
      if (session.user && session.loading) report(error);
      return;
    }
    if (restoring) clearSession();
    authDialog(true);
    $("auth-modal-status").textContent = error.status===401 ? "凭证未被接受，请重新输入。" : error.message;
  } finally {
    if (request===loginRequest || session.user || !getActivePrincipalToken()) submit.disabled=false;
    session.loading = false;
    syncHeader();
  }
}

function setTab(next) {
  tab = next;
  const projects = tab === "projects";
  $("tab-projects").setAttribute("aria-pressed",String(projects));
  $("tab-worlds").setAttribute("aria-pressed",String(!projects));
  $("recent-projects").hidden = !projects || !session.projects.length;
  $("running-worlds").hidden = projects || !(session.worlds.length+session.unavailable.length);
  $("home-empty").hidden = Boolean(projects ? session.projects.length : session.worlds.length+session.unavailable.length);
  $("home-empty").textContent = projects ? "保存的作品会出现在这里。" : "创建运行世界后，可从这里继续调整。";
}

$("tab-projects").onclick = () => setTab("projects");
$("tab-worlds").onclick = () => setTab("worlds");
function renderHome() {
  const fill = (id,items,action) => {
    const group = $(id);
    group.hidden = !items.length;
    group.querySelector(".home-list").replaceChildren(...items.map(([key,name,detail,missing]) => {
      const button = document.createElement("button");
      button.type = "button";
      button.className = "home-entry";
      button.dataset.key = key;
      const title = document.createElement("strong"), note = document.createElement("small");
      const go = document.createElement("span");
      title.textContent = name;
      note.textContent = detail;
      go.textContent = missing?"等待依赖":action+" →";
      button.disabled=Boolean(missing);
      button.append(title,note,go);
      button.onclick = () => navigate(key).catch(report);
      return button;
    }));
  };
  fill("recent-projects",session.projects.map(({draft,title}) => {
    const id = draft.resource.id;
    return ["draft:"+id,title || id,(id === session.recent[0] ? "最近保存 · " : "")+"修订 "+draft.revision];
  }),"继续编辑");
  fill("running-worlds",[...session.worlds.map(w => [w.world_key,w.title || w.world_id || w.world_key,w.world_key]),
    ...session.unavailable.map(w=>[w.world_key,w.title || w.world_key,w.reason+"。安装确切版本后重新打开工作区。",true])],"打开画布");
  setTab(tab);
}

function refreshPicker() {
  const picker = $("world-select");
  const group = (title,options) => {
    if (!options.length) return;
    const el = document.createElement("optgroup");
    el.label = title;
    el.append(...options);
    picker.append(el);
  };
  picker.replaceChildren();
  const draft = composer.draft;
  picker.add(new Option("作品首页","new"));
  if (composer.active && composer.result && !draft) picker.add(new Option(composer.result.proposal.title,"current"));
  group("已保存的作品",session.projects.map(({draft,title}) =>
    new Option((title || draft.resource.id)+" · r"+draft.revision,"draft:"+draft.resource.id)));
  group("运行世界",session.worlds.map(w => new Option((w.title || w.world_id || w.world_key)+
    (w.branch_id && w.branch_id !== "main" ? " · "+w.branch_id : ""),w.world_key)));
  picker.value = session.key || (draft ? "draft:"+draft.resource.id : composer.result ? "current" : "new");
  syncHeader();
}

function updateLocation() {
  const url = new URL(location.href);
  url.searchParams.delete("world");
  url.searchParams.delete("draft");
  url.searchParams.delete("create");
  if (session.key) url.searchParams.set("world",session.key);
  else if (composer.draft) url.searchParams.set("draft",composer.draft.resource.id);
  history.replaceState(null,"",url);
}

async function navigate(value,force=false) {
  if (!session.user) return authDialog(true);
  if (value === "current") return;
  const source = typeof value === "object" ? value :
    value.startsWith("draft:") ? session.projects.find(d => "draft:"+d.draft.resource.id === value) : null;
  const world = session.worlds.find(w => w.world_key === value);
  if (!source && !world && value !== "new") {
    refreshPicker();
    return notify("找不到所选的作品或世界。","err");
  }
  if (!force && !canLeave()) return refreshPicker();
  const followWorld = editor.active && world && !toolbox.panel.hidden;
  if (!followWorld) toolbox.close();
  detach();
  const current = navigation;
  session.key = world?.world_key || "";
  surface.attach(world ? editor : composer);
  if (!world && !source) setTab(session.projects.length || !session.worlds.length ? "projects" : "worlds");
  refreshPicker();
  const loading = world ? editor.open(world) : composer.open(source);
  if (followWorld) toolbox.worldChanged(loading);
  await loading;
  if (current !== navigation) return;
  updateLocation();
  refreshPicker();
}

async function refreshWorlds() {
  const request = ++worldRequest;
  const {worlds=[],unavailable=[]} = await apiGet("/api/v1/worlds");
  if (request !== worldRequest) return;
  session.worlds = worlds;
  session.unavailable = unavailable;
  renderHome();
  refreshPicker();
}

async function refreshProjects() {
  const request = ++draftRequest;
  const {projects,persistent} = await apiGet("/api/v1/authoring/projects");
  if (request !== draftRequest) return;
  const order = new Map(session.recent.map((id,index) => [id,index]));
  session.persistent = composer.persistent = persistent;
  session.projects = projects.reverse()
    .sort((a,b) => (order.get(a.draft.resource.id) ?? order.size) - (order.get(b.draft.resource.id) ?? order.size));
  renderHome();
  refreshPicker();
}

function saved(record) {
  ++draftRequest;
  const id = record.draft.resource.id;
  session.recent = [id,...session.recent.filter(other => other !== id)];
  const project = {draft:record.draft,title:record.content.value.title};
  session.projects = [project,...session.projects.filter(d => d.draft.resource.id !== id)];
  renderHome();
  refreshPicker();
  updateLocation();
  if (composer.result?.proposal.computation || catalog.computation?.library.length) catalog.loadCatalog();
  notify((session.persistent ? "已保存作品" : "已暂存到本次会话")+" · 修订 "+record.draft.revision);
}

async function created(key) {
  const version = session.version;
  try {
    await refreshWorlds();
    if (version !== session.version) return;
    await navigate(key,true);
    notify("已创建运行世界");
  } catch (error) { report(error); }
}

$("btn-open-auth").onclick = ()=>authDialog(true);
$("close-auth").onclick = ()=>authDialog(false);
$("author-login").onsubmit = e=>{
  e.preventDefault();
  const input=$("auth-token-input");
  if (input.value.trim()) login(input.value.trim());
};
$("btn-auth-logout").onclick = () => {
  if (canLeave()) { clearSession(); authDialog(true); }
};
$("world-select").onchange = e => navigate(e.target.value).catch(report);
$("studio-home").onclick = $("new-project").onclick = () => {
  if (composer.active && !composer.result && !composer.readonly && !composer.job) {
    toolbox.close();
    $("home").scrollTop = 0;
    return $("new-title").focus();
  }
  navigate("new").catch(report);
};
$("compose-reload").onclick = async () => {
  const current = composer.draft;
  try {
    await refreshProjects();
    if (composer.draft === current) await navigate("draft:"+current.resource.id);
  } catch (error) { report(error); }
};
function editOpening(suggested) {
  const source=opening();
  if (!source) return;
  if (source.unfinished) return notify("请先保存或放弃正在填写的内容。","err");
  pause();
  navigate(source.body).then(()=>{
    if (!composer.active || composer.origin?.key!==source.body.world_key || !composer.result || !suggested) return;
    openTask("settings");
    composer.form.focusSemantics?.(null,suggested);
  }).catch(report);
}
$("edit-opening").onclick = () => editOpening();
$("toggle-editor").onclick = () => toggleDock($("toggle-editor").getAttribute("aria-expanded") !== "true");
$("show-changes").onclick = () => openTask("changes");
$("dock-close").onclick = () => {
  toggleDock(false);
  $("toggle-editor").focus();
};
$("btn-tools").onclick = ()=>{
  if(compact.matches) setDock(false);
  toolbox.toggle();
};
$("btn-save-disk").onclick = async e=>{
  const button=e.currentTarget;
  const version=session.version;
  button.disabled=true;
  try {
    await apiPost("/api/v1/persistence/save");
    if(version===session.version)notify("已保存运行世界和草稿");
  } catch(err) { report(err); }
  finally { if(version===session.version)button.disabled=false; }
};

window.addEventListener("worldloom:auth-required",()=>{clearSession();authDialog(true)});
document.addEventListener("keydown",e=>{
  if (composer.workView?.opened) return;
  if ((e.ctrlKey || e.metaKey) && !e.altKey && $("modal-auth").hidden && !$("history").hidden &&
      !e.target.closest("input,select,textarea,[contenteditable]") && !e.isComposing &&
      !document.querySelector("dialog[open]") && ["y","z"].includes(e.key.toLowerCase())) {
    e.preventDefault();
    $(e.shiftKey || e.key.toLowerCase() === "y" ? "world-redo" : "world-undo").click();
    return;
  }
  if (e.isComposing || document.querySelector("dialog[open]")) return;
  const dialog = !$("modal-auth").hidden && $("modal-auth");
  if (e.key === "Escape") {
    if (dialog) authDialog(false);
    else if (!$("toolbox").hidden) toolbox.close();
    else if (compact.matches && !$("toggle-editor").hidden) setDock(false);
  }
  if (e.key==="Tab" && dialog) {
    const items=[...dialog.querySelectorAll("a[href],button,input,select,textarea,summary,[tabindex='0']")]
      .filter(el=>!el.matches(":disabled") && el.getClientRects().length);
    if (document.activeElement===items.at(e.shiftKey?0:-1)) {
      e.preventDefault();
      items.at(e.shiftKey?-1:0)?.focus();
    }
  }
});

async function refreshAccess() {
  const user=session.user;
  if (!user) return;
  const current=await apiPost("/api/v1/auth/session",{});
  if (session.user!==user) return;
  const project=current.project_actions||[];
  user.actions=current.actions||[];
  user.project_actions=project;
  const workspace=!!current.creation_role && current.creation_role.id!=="director" || !project.includes("*") && !["draft:edit","draft:read","world:preview","capability:list"].every(action=>project.includes(action));
  user.creationRoles=current.creation_roles||[];
  if (workspace!==user.workspace || user.creationRole?.id!==current.creation_role?.id) {
    pause();
    toolbox.close();
    authDialog(true);
    $("auth-modal-status").textContent="工作台职责已变更，请用当前凭证重新进入。";
  } else {
    toolbox.workspace($("collaboration"));
    if(!toolbox.panel.hidden) toolbox.open();
    syncHeader();
  }
}
function startStudioFeed() {
  return watchStudio(frame=>{
  if (!session.user) return;
  if (frame.topic==="access_changed" || frame.topic==="resync") refreshAccess().catch(report);
  if (frame.topic==="creation_parts_changed") window.dispatchEvent(new Event("worldloom:parts-changed"));
  if (session.user.workspace) return;
  if (frame.topic==="resync") {
    refreshProjects().catch(report);refreshWorlds().catch(report);catalog.planner.refresh();
    if(editor.active) editor.changed({world_key:editor.key});
    return;
  }
  if(frame.topic==="offer_created" || frame.topic==="offer_closed" || frame.topic==="brief_changed") return catalog.planner.refresh();
  if(frame.topic==="trial_changed" && editor.active)return editor.changed(frame.data);
  if (/^draft_/.test(frame.topic)) {
    clearTimeout(draftTimer);
    draftTimer = setTimeout(() => refreshProjects().catch(report),250);
    return;
  }
  if (!/^(world_|branch_|restore|persistence_|package_)/.test(frame.topic)) return;
  clearTimeout(refreshTimer);
  refreshTimer = setTimeout(() => refreshWorlds().catch(report),240);
},online=>{
  $("ws-status-pill").dataset.online=String(online);
  $("ws-status-pill").title=online?"作品订阅已连接":"正在重连";
  });
}

surface.blank("进入织界工作台","登录后选择要创作的世界。","登录",() => authDialog(true));
syncHeader();
const token=getActivePrincipalToken();
if(token)login(token,true);
else authDialog(true);
