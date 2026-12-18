import {mcpRpc} from "./api.js";
import {openWorkbench} from "./mcp-console.js";
import {parseProposal,requestID} from "./authoring-tools.js";

function el(parent,tag,text,cls) {
  const node=document.createElement(tag);
  if (text!=null) node.textContent=text;
  if (cls) node.className=cls;
  parent.append(node);
  return node;
}
const stack=p=>el(p,"div",null,"tool-stack");
const note=(p,text)=>el(p,"p",text,"wl-hint");
function area(parent,title) {
  const panel=el(parent,"section",null,"tool-block mcp-console");
  el(panel,"h3",title);
  return panel;
}
function field(parent,title,options) {
  const input=el(el(parent,"label",title),options?"select":"input");
  if (options) input.replaceChildren(...options.map(([value,label])=>new Option(label,value)));
  return input;
}
function folded(parent,title,value) {
  const box=el(parent,"details",null,"tool-record");
  el(box,"summary",title);
  el(box,"pre",JSON.stringify(value,null,2));
  return box;
}
const title=project=>project.title+" · "+project.draft.resource.id+" · r"+project.draft.revision;

export async function versions(root,context,signal) {
  const services=await openWorkbench(signal);
  const reads=async uri=>{
    const result=await mcpRpc("resources/read",{uri},{signal});
    return parseProposal(result.contents[0].text);
  };
  if (signal.aborted) return;
  const keys=new Map();
  const run=async(name,input,scope=services.project)=>{
    const signature=JSON.stringify([name,input,scope.scope]);
    const id=keys.get(signature)||requestID();
    keys.set(signature,id);
    try {
      const result=await services.call(name,input,scope,id);
      keys.delete(signature);
      return result;
    } catch(error) {
      if (error.details) keys.delete(signature);
      throw error;
    }
  };
  const error=el(root,"output",null,"input-error");
  error.setAttribute("role","status");
  let busy=false;
  const command=(p,label,fn,primary=false)=>{
    const button=el(p,"button",label,primary?"btn btn-primary":"btn");
    button.type="button";
    button.onclick=async()=>{
      if (busy || signal.aborted) return;
      busy=true;
      error.textContent="";
      root.inert=true;
      root.setAttribute("aria-busy","true");
      try {await fn();}
      catch(e) {
        if (!signal.aborted) {error.textContent=e.message;error.scrollIntoView({block:"nearest"});}
      } finally {busy=false;root.inert=false;root.removeAttribute("aria-busy");}
    };
    return button;
  };
  const projects=await reads("worldloom://studio/projects");
  const show=async draft=>{
    await context.refreshProjects();
    await context.openWorld({draft});
  };
  if (services.has("create_draft_branch")) {
    const section=area(root,"从已保存的修订建立分支");
    if (!projects.length) note(section,"保存作品后可以创建分支。");
    else {
      const pick=field(section,"来源作品",projects.map((project,i)=>[i,title(project)]));
      const current=projects.findIndex(p=>p.draft.resource.id===context.composer.draft?.resource.id);
      if (current>=0) pick.selectedIndex=current;
      const id=field(section,"新分支标识");
      id.maxLength=128;
      command(section,"创建并打开分支",async()=>{
        const project=projects[pick.selectedIndex].draft;
        if (!id.value.trim()) throw Error("请填写新分支标识。");
        const record=await run("create_draft_branch",{base_draft:project.resource,
          expected_revision:project.revision,new_branch_id:id.value.trim()});
        await show(record.draft);
      });
    }
  }
  if (services.has("merge_world_draft")) {
    const candidates=projects.filter(p=>p.origin && projects.some(parent=>parent.draft.resource.id===p.origin.resource.id));
    if (candidates.length) {
      const section=area(root,"合并作品分支");
      const pick=field(section,"来源分支",candidates.map((p,i)=>[i,title(p)]));
      const target=note(section,"");
      const view=stack(section);
      const decisions=stack(section);
      const buttons=el(section,"div",null,"compose-line");
      const choices=new Map();
      let request;
      const reset=()=>{
        const child=candidates[pick.selectedIndex];
        const trunk=projects.find(p=>p.draft.resource.id===child.origin.resource.id);
        target.textContent="合入 "+title(trunk)+" · 共同起点 r"+child.origin.revision;
        request={target_draft:trunk.draft,branch_draft:child.draft};
        choices.clear();
        decisions.replaceChildren();
        view.replaceChildren();
      };
      pick.onchange=reset;
      reset();
      command(buttons,"比较并试运行",async()=>{
        const resolutions=Object.fromEntries([...choices].filter(([,el])=>el.value).map(([path,el])=>[path,el.value]));
        const result=await run("merge_world_draft",{op:"plan",...request,resolutions});
        view.replaceChildren();
        if (result.conflicts) {
          for (const conflict of result.conflicts) {
            if (choices.has(conflict.path)) continue;
            const card=el(decisions,"section",null,"tool-record");
            el(card,"strong",conflict.path);
            for (const [side,label] of [["base","共同起点"],["target","目标作品"],["source","来源分支"]])
              if (Object.hasOwn(conflict,side)) folded(card,label,conflict[side]);
              else note(card,label+" · 此处已删除");
            const choice=field(card,"保留哪一边",[["","请选择"],["target","目标作品"],["source","来源分支"]]);
            choice.onchange=()=>view.replaceChildren();
            choices.set(conflict.path,choice);
          }
          note(view,"还有 "+result.conflicts.length+" 处冲突。选择后重新比较。");
          return;
        }
        const preview=result.preview;
        const definition=preview.proposal;
        el(view,"strong",definition.title);
        note(view,"已处理 "+result.resolved+" 处差异。"+(preview.event_driven?"世界由行动驱动。":"按合并后的法则推进了 "+preview.steps+" 步。"));
        folded(view,"合并后的定义",definition);
        folded(view,"独立试运行的状态",preview.preview);
        command(view,"确认并保存合并修订",async()=>{
          if (!window.confirm("将这份定义保存为目标作品的新修订？来源分支会保留。")) return;
          const edit=await run("merge_world_draft",{op:"apply",...request,plan_id:result.plan_id,resolutions,confirm:true});
          await show(edit.draft.draft);
        },true);
      });
    }
  }
  const releases=await reads("worldloom://studio/releases");
  if (!releases.length || signal.aborted) return;
  const options=releases.map((r,i)=>[i,(projects.find(p=>p.draft.resource.id===r.draft.resource.id)?.title||r.draft.resource.id)+
    " · r"+r.draft.revision+" · "+r.reference.resource.id]);
  const releasePanel=area(root,"已发布的游戏");
  const source=field(releasePanel,"发行版",options);
  const identity=el(releasePanel,"code");
  const select=()=>identity.textContent=releases[source.selectedIndex].reference.content_id;
  source.onchange=select;select();
  const doc=()=>{
    const row=releases[source.selectedIndex];
    return {title:projects.find(p=>p.draft.resource.id===row.draft.resource.id)?.title||row.draft.resource.id,
      description:"发行版 "+row.reference.resource.id+" · 作品修订 "+row.draft.revision,
      body:{release_ref:row.reference}};
  };
  if (services.supports("worldloom_authoring_compose")) {
    command(releasePanel,"从发行版开局游玩",()=>context.playRelease(doc()));
    command(releasePanel,"编排角色行动",()=>context.directRelease(doc()));
  }
  if (services.supports("worldloom_authoring_delivery")) command(releasePanel,"导出此发行版",()=>context.exportRelease(doc()),true);
  const world=services.scopes.find(s=>s.world_key && s.world_key===context.session.key);
  if (!world || !services.has("plan_world_migration")) return;
  const section=area(root,"运行世界的发行版本");
  note(section,world.title+" · "+world.world_key);
  const pick=field(section,"目标发行版",options);
  const output=stack(section);
  pick.onchange=()=>output.replaceChildren();
  command(section,"预览发行版变更",async()=>{
    const spec={world:world.scope.world,target_release:releases[pick.selectedIndex].reference};
    const plan=await run("plan_world_migration",spec,world);
    output.replaceChildren();
    for (const summary of plan.definition_changes || []) for (const change of summary || []) note(output,change);
    folded(output,"待采用编辑",plan.edits);
    if (!services.has("apply_world_migration")) return;
    command(output,"确认应用到当前世界",async()=>{
      if (!window.confirm("把列出的编辑应用到 "+world.title+"？原世界将从当前进度继续演化。")) return;
      await run("apply_world_migration",{...spec,plan_id:plan.plan_id,confirm:true},world);
      output.replaceChildren();
      note(output,"已采用 "+spec.target_release.resource.id);
      await context.editor.request("open");
    },true);
  });
}
