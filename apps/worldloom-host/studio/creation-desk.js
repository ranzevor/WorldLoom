import {mcpRpc} from "./api.js";
import {mcpConsole} from "./mcp-console.js";
import {parseProposal} from "./authoring-tools.js";

function el(parent,tag,text,cls) {
  const child=document.createElement(tag);
  if (text!=null) child.textContent=text;
  if (cls) child.className=cls;
  parent.append(child);
  return child;
}
function field(parent,label,tag="input") {
  return el(el(parent,"label",label),tag);
}
function button(parent,text,fn,primary=false) {
  const btn=el(parent,"button",text,primary?"btn btn-primary":"btn");
  btn.type="button";
  btn.onclick=fn;
  return btn;
}
function status(parent) {
  const output=el(parent,"output","","wl-hint");
  output.setAttribute("aria-live","polite");
  return output;
}

function collaboration(parent,context,role,endpoint,signal) {
  const {user}=context.session;
  const roles=user.creationRoles;
  const coordinator=!role || role.id==="director";
  const box=el(parent,"details",null,"tool-block creation-collaboration");
  el(box,"summary","协作提交");
  const state=status(box);
  const controls=el(box,"div",null,"compose-line");
  const project=field(controls,"共同作品号");
  project.maxLength=128;
  project.placeholder="按作品号筛选";
  const taskID="creation-projects-"+(role?.id||"studio");
  const known=el(box,"datalist");known.id=taskID;
  project.setAttribute("list",taskID);
  const source=field(controls,"基准修订","select");
  source.add(new Option("新作品",""));
  let available=[],rows=[],active=false,loading=0,dirty=false;
  const picks=new Set();
  const list=el(box,"div",null,"creation-items");
  const review=el(box,"div");
  const form=el(box,"div",null,"tool-stack");
  const selectedSource=()=>available.find(p=>p.draft.resource.id===source.value)?.draft;
  const base=()=>{
    const draft=selectedSource();
    return draft?{draft_id:draft.resource.id,expected_revision:String(draft.revision)}:{};
  };
  const run=async(name,args)=>{
    const result=await mcpRpc("tools/call",{name,arguments:args},{endpoint,signal});
    const response=result.structuredContent;
    if (result.isError || !response?.ok) throw Error(response?.error?.reason||response?.error||"未能完成协作操作");
    return response;
  };
  const parts=args=>run("worldloom_creation_parts",args);
  async function collect(fn) {
    const data=[],seen=new Set();
    let cursor;
    do {
      if (seen.has(cursor)) throw Error("提交目录已变化，请重新加载。");
      seen.add(cursor);
      const page=await fn(cursor?{cursor}:{});
      data.push(...(page.items||page.projects||[]));
      cursor=page.next_cursor;
    } while(cursor);
    return data;
  }
  const act=fn=>async event=>{
    if (active || signal.aborted) return;
    active=true;
    const control=event?.currentTarget;
    if (control) control.disabled=true;
    try {await fn();}
    catch (e) { if (!signal.aborted) state.textContent=e.message; }
    finally { active=false;if (control) control.disabled=false; }
  };
  const request=()=>{
    const id=project.value.trim();
    if (!id) throw Error("请填写各角色共用的作品号。");
    return {project_id:id,...base()};
  };
  const title=field(form,coordinator?"作品名称":"提交标题");
  const payload=field(form,coordinator?"作品简介":"负责字段 · JSON","textarea");
  payload.rows=coordinator?3:8;
  payload.spellcheck=false;
  if (!coordinator) payload.className="mono";
  payload.oninput=title.oninput=()=>{dirty=true;};
  let previous="";
  const matching=item=>item.project_id===project.value.trim() && (item.draft_id||"")===source.value;
  const mine=item=>item.owner?.subject===user.principal.subject && item.role===role?.id;
  function render() {
    list.replaceChildren();review.replaceChildren();
    const draft=selectedSource();
    const visible=rows.filter(row=>!project.value.trim() || matching(row));
    for (const row of visible) {
      const card=el(list,"article",null,"creation-card");
      const name=roles.find(r=>r.id===row.role)?.title || row.role;
      const outdated=row.draft_id && !available.some(p=>p.draft.resource.id===row.draft_id &&
        String(p.draft.revision)===row.expected_revision);
      const line=el(card,"div",null,"compose-line");
      if (coordinator) {
        const pick=el(line,"input");pick.type="checkbox";pick.disabled=!!outdated;
        pick.checked=picks.has(row.part_id) && !outdated;
        pick.setAttribute("aria-label","选用"+row.title);
        pick.onchange=()=>{
          if (!project.value.trim()) {project.value=row.project_id;source.value=row.draft_id||"";}
          if (pick.checked) picks.add(row.part_id);else picks.delete(row.part_id);
          render();
        };
      }
      el(line,"strong",row.title);
      el(card,"small",[name,row.owner?.subject,row.project_id,row.expected_revision?"r"+row.expected_revision:"新作品",
        outdated?"修订已更新":""].filter(Boolean).join(" · "));
      el(card,"small",[...row.fields,...(row.remove||[]).map(n=>"移除 "+n)].join("、"));
      const actions=el(card,"div",null,"compose-line");
      if (coordinator || row.role===role.id) button(actions,"查看",act(async()=>{
        const {part}=await parts({op:"read",part_id:row.part_id});
        review.replaceChildren();
        el(review,"strong",row.title);
        el(review,"pre",JSON.stringify(part,null,2));
        button(review,"收起",()=>review.replaceChildren());
      }));
      if (mine(row)) {
        button(actions,"继续编辑",act(async()=>{
          if (dirty && !confirm("用这份提交替换输入框中的内容？")) return;
          const {part}=await parts({op:"read",part_id:row.part_id});
          project.value=row.project_id;source.value=row.draft_id||"";
          previous=row.part_id;
          title.value=row.title;payload.value=JSON.stringify(part.sections,null,2);
          remove.value=(part.remove||[]).join(", ");
          dirty=false;render();
          state.textContent=outdated?"基准已变化，请对照当前修订调整内容。":"正在编辑本人已提交的版本。";
        }));
        button(actions,"撤回",act(async()=>{
          if (!confirm("从协作列表撤回「"+row.title+"」？")) return;
          await parts({op:"withdraw",part_id:row.part_id});
          if (previous===row.part_id) previous="";
          await refresh();
        }));
      }
    }
    if (!visible.length) el(list,"small","暂无符合条件的协作提交。","wl-hint");
    if (coordinator && draft && !dirty) {
      title.value="";payload.value="";title.placeholder="沿用原名";payload.placeholder="沿用原简介";
    }
  }
  async function refresh() {
    const seq=++loading;
    state.textContent="读取协作内容…";
    try {
      const [projects,items]=await Promise.all([
        collect(page=>run("worldloom_authoring_catalog",{section:"projects",...page})),
        collect(page=>parts({op:"list",...page}))
      ]);
      if (signal.aborted || seq!==loading) return;
      available=projects;rows=items;
      const selected=source.value;
      source.replaceChildren(new Option("新作品",""),...available.map(p=>
        new Option(p.title+" · r"+p.draft.revision,p.draft.resource.id)));
      if (selected && available.some(p=>p.draft.resource.id===selected)) source.value=selected;
      for (const id of picks) if (!rows.some(r=>r.part_id===id)) picks.delete(id);
      known.replaceChildren(...[...new Set(rows.map(row=>row.project_id))].map(id=>new Option(id,id)));
      render();
      state.textContent=rows.length+" 份协作提交";
    } catch (e) {if (!signal.aborted && seq===loading) state.textContent=e.message;}
  }
  project.oninput=source.onchange=()=>{previous="";picks.clear();render();};
  button(controls,"刷新",refresh);
  let remove;
  if (coordinator) {
    button(form,"组合选中内容并打开试运行",act(async()=>{
      const args=request();
      args.part_ids=rows.filter(row=>matching(row)&&picks.has(row.part_id)).map(row=>row.part_id);
      if (!args.part_ids.length) throw Error("请选中要组合的提交。");
      if (title.value.trim()) args.title=title.value.trim();
      if (payload.value.trim()) args.summary=payload.value.trim();
      if (!source.value && (!args.title || !args.summary)) throw Error("请为新作品填写名称和简介。");
      const composed=await run("worldloom_director_assemble",args);
      if (!signal.aborted) await context.previewAssembly(composed);
    }),true);
  } else {
    remove=field(form,"需移除的可选字段，用逗号分隔");
    remove.oninput=()=>{dirty=true;};
    el(form,"small","可提交 "+role.fields.join("、"),"wl-hint");
    button(form,"读取当前职责字段",act(async()=>{
      if (!source.value) throw Error("请选择一份已有作品。");
      if (dirty && !confirm("用作品内容替换当前输入？")) return;
      const data=await parts({op:"context",...base()});
      payload.value=JSON.stringify(data.sections,null,2);
      remove.value="";
      review.replaceChildren();
      el(review,"strong","可引用的对象与字段");
      el(review,"pre",JSON.stringify(data.index,null,2));
      dirty=false;
    }));
    button(form,"提交给创作统筹",act(async()=>{
      const args=request();
      args.title=title.value.trim();args.sections=parseProposal(payload.value);
      if (previous) args.previous=previous;
      if (remove.value.trim()) args.remove=remove.value.split(/[,，]/).map(x=>x.trim()).filter(Boolean);
      const data=await run(role.tool,args);
      previous=data.part_id;
      dirty=false;
      await refresh();
      state.textContent="已提交 · "+args.title;
    }),true);
  }
  box.ontoggle=()=>{if (box.open) refresh();};
  window.addEventListener("worldloom:parts-changed",()=>{if (box.open) refresh();},{signal});
  return ()=>dirty;
}

export async function creationDesk(parent,context,signal) {
  const {user}=context.session;
  const assigned=user.creationRole;
  const roles=user.creationRoles || [];
  const owner=user.project_actions?.some(name=>name==="world:publish" || name==="*") && !user.proposalsOnly;
  const options=assigned?[assigned]:[{id:"studio",endpoint:"/mcp",title:"工作台",description:"以当前工作台身份连接。"},...(owner?roles:[])];
  const intro=el(parent,"section",null,"tool-block creation-entry");
  const picker=field(intro,"MCP 服务","select");
  picker.replaceChildren(...options.map(item=>new Option(item.title,item.id)));
  const purpose=el(intro,"p",null,"wl-hint");
  const bar=el(intro,"div",null,"creation-address");
  const url=el(bar,"input");url.readOnly=true;url.className="mono";
  url.setAttribute("aria-label","MCP 接口地址");
  url.onclick=()=>url.select();
  const copy=button(bar,"复制地址",async()=>{
    try {await navigator.clipboard.writeText(url.value);copy.textContent="已复制";}
    catch {url.select();copy.textContent="请复制选中地址";}
  });
  const hint=el(intro,"small",null,"wl-hint");
  const content=el(parent,"div",null,"tool-stack");
  let current,life,dirty;
  signal.addEventListener("abort",()=>life?.abort(),{once:true});
  const select=async()=>{
    const choice=options.find(item=>item.id===picker.value);
    if (dirty?.() && !confirm("切换角色将放弃当前未提交的输入。继续吗？")) {picker.value=current.id;return;}
    current=choice;
    life?.abort();life=new AbortController();
    const active=life.signal;
    content.replaceChildren();dirty=null;
    const role=choice.id==="studio"?null:choice;
    url.value=new URL(choice.endpoint,location.origin).href;
    copy.textContent="复制地址";
    purpose.textContent=choice.description;
    hint.textContent=role?"Streamable HTTP · 使用「"+role.title+"」专属凭证。成员管理可按职责独立授权。":"Streamable HTTP · 外部创作 Agent 使用对应角色地址。";
    if (user.project_actions?.includes("task:manage") && user.project_actions.includes("draft:read"))
      dirty=collaboration(content,context,role,choice.endpoint,active);
    const tools=el(content,"div",null,"tool-stack");
    try {await mcpConsole(tools,context,active,choice.endpoint);}
    catch(error) {if (!active.aborted) el(tools,"p",error.message,"gp-issue");}
  };
  picker.onchange=select;
  await select();
}
