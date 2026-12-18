import {mcpRpc} from "./api.js";
import {parseProposal,requestID} from "./authoring-tools.js";

function node(parent,tag,text,cls) {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (cls) el.className=cls;
  parent.append(el);
  return el;
}

function command(parent,title,click,accent=false) {
  const button=node(parent,"button",title,accent?"btn btn-primary":"btn");
  button.type="button";
  button.onclick=click;
  return button;
}

function control(parent,title,choices,initial) {
  const caption=node(parent,"label",title);
  const el=node(caption,"select");
  el.replaceChildren(...choices.map(([key,name])=>new Option(name,key)));
  if (choices.some(([value])=>String(value)===String(initial))) el.value=String(initial);
  return el;
}

const pretty=value=>JSON.stringify(value,null,2);
function result(parent,value,title) {
  parent.replaceChildren();
  const text=typeof value==="string"?value:pretty(value);
  const bar=node(parent,"div",null,"compose-line");
  node(bar,"strong",title);
  const copy=command(bar,"复制",async()=>{
    try {await navigator.clipboard.writeText(text);copy.textContent="已复制";}
    catch {
      const range=document.createRange();
      range.selectNodeContents(view);
      window.getSelection().removeAllRanges();
      window.getSelection().addRange(range);
      copy.textContent="已选中";
    }
  });
  const view=node(parent,"pre",text);
  view.tabIndex=0;
}

function fold(parent,title,contents) {
  const panel=node(parent,"details",null,"tool-record");
  node(panel,"summary",title);
  node(panel,"pre",pretty(contents));
  return panel;
}

function problem(parent,error) {
  parent.replaceChildren();
  node(parent,"p",error.message,"input-error");
  if (error.details) fold(parent,"响应内容",error.details);
}

async function fetchEntries(method,name,signal,rpc=mcpRpc) {
  const collected=[],seen=new Set();
  let cursor;
  do {
    if (seen.has(cursor)) throw Error("目录游标重复，请刷新目录。");
    seen.add(cursor);
    const part=await rpc(method,cursor?{cursor}:{},{signal});
    collected.push(...part[name]);
    cursor=part.nextCursor;
  } while (cursor);
  return collected;
}

function collaborationContext(parent,prompts,signal,rpc) {
  if (!prompts.length) return node(parent,"p","当前身份没有可读取的协作上下文。","wl-hint");
  const select=control(parent,"上下文",prompts.map(p=>[p.name,p.title || p.name]));
  const description=node(parent,"div",null,"wl-hint");
  const form=node(parent,"form",null,"tool-stack");
  const output=node(parent,"div");
  let current,operation;
  select.onchange=()=>{
    current?.abort();
    const life=current=new AbortController();
    const prompt=prompts.find(p=>p.name===select.value);
    description.textContent=prompt.description;
    form.replaceChildren();
    output.replaceChildren();
    const fields=new Map();
    const values=except=>Object.fromEntries([...fields].filter(([key,el])=>key!==except && el.value && (key!=="note" || !except))
      .map(([key,el])=>[key,el.value]));
    for (const item of prompt.arguments) {
      const label=node(form,"label",item.description+(item.required?"":" · 可选"));
      const control=node(label,item.name==="note"?"textarea":"input");
      control.required=Boolean(item.required);
      fields.set(item.name,control);
      if (item.name==="note") {
        control.rows=3;
        continue;
      }
      control.autocomplete="off";
      const choices=node(form,"datalist");
      choices.id="context-"+requestID();
      control.setAttribute("list",choices.id);
      const caption=node(form,"small","","wl-hint");
      let timeout,reading;
      const lookup=async()=>{
        const pending=reading={};
        try {
          const {completion}=await rpc("completion/complete",{
            ref:{type:"ref/prompt",name:prompt.name},argument:{name:item.name,value:control.value},
            context:{arguments:values(item.name)}
          },{signal:life.signal});
          if (reading!==pending || life.signal.aborted) return;
          choices.replaceChildren(...completion.values.map(text=>new Option(text,text)));
          caption.textContent=completion.hasMore?"共有 "+completion.total+" 项，继续输入以缩小范围。":
            completion.values.length===1 && completion.values[0]!==control.value?"可选 · "+completion.values[0]:"";
        } catch (error) {if (pending===reading && !life.signal.aborted) caption.textContent=error.message;}
      };
      control.onfocus=lookup;
      control.oninput=()=>{
        reading=null;
        clearTimeout(timeout);
        timeout=setTimeout(lookup,170);
      };
      life.signal.addEventListener("abort",()=>clearTimeout(timeout),{once:true});
    }
    const open=node(form,"button","读取上下文","btn btn-primary");
    open.type="submit";
    form.oninput=()=>{operation=null;open.disabled=false;output.replaceChildren();};
    form.onsubmit=async event=>{
      event.preventDefault();
      const pending=operation={};
      open.disabled=true;
      try {
        const answer=await rpc("prompts/get",{name:prompt.name,arguments:values()},{signal:life.signal});
        if (pending!==operation || life.signal.aborted) return;
        output.replaceChildren();
        const revision=answer._meta?.["worldloom/revision"];
        if (revision) {
          const row=node(output,"div",null,"compose-line");
          command(row,"固定此修订",()=>{fields.get("revision").value=revision;});
        }
        for (const {content} of answer.messages) {
          if (content.type==="text") node(output,"blockquote",content.text);
          else if (content.type==="resource") {
            const info=content.resource;
            let data=info.text;
            try {data=parseProposal(data);} catch {}
            result(node(output,"div"),data,answer.description+" · "+info.uri);
          }
        }
        fold(output,"完整 MCP 消息",answer);
      } catch (error) {
        if (operation===pending && !life.signal.aborted) problem(output,error);
      } finally {if (operation===pending) open.disabled=false;}
    };
  };
  signal.addEventListener("abort",()=>current?.abort(),{once:true});
  select.onchange();
}

function resourceView(parent,items,signal,rpc) {
  let task=null;
  if (!items.length) return node(parent,"p","当前身份没有可见资源。","wl-hint");
  const finder=node(parent,"input");
  finder.type="search";
  finder.placeholder="查找作品、试运行、提议或能力";
  finder.setAttribute("aria-label",finder.placeholder);
  const choose=control(parent,"资源",[]);
  const info=node(parent,"div",null,"wl-hint");
  const actions=node(parent,"div",null,"compose-line");
  const output=node(parent,"div");
  const read=command(actions,"读取资源",async()=>{
    const uri=choose.value;
    const pending=task={};
    read.disabled=true;
    output.textContent="正在读取…";
    try {
      const {contents}=await rpc("resources/read",{uri},{signal});
      if (task!==pending) return;
      output.replaceChildren();
      for (const entry of contents) {
        let data=entry.text;
        try {data=parseProposal(data);} catch {}
        result(node(output,"div"),data,entry.uri);
      }
    } catch (error) {if (task===pending) problem(output,error);}
    finally {if (task===pending) read.disabled=false;}
  },true);
  const updates=node(parent,"div",null,"tool-stack");
  let watch;
  const close=async()=>{
    const old=watch;
    if (!old) return;
    watch=null;
    clearTimeout(old.timer);
    observe.textContent="关注更新";
    const options={keepalive:true,suppressAuthEvent:true};
    const release=[rpc("resources/unsubscribe",{uri:old.uri,subscriptionId:old.id},options)];
    if (old.id) release.push(rpc("subscriptions/close",{subscriptionId:old.id},options));
    await Promise.allSettled(release);
  };
  const observe=command(actions,"关注更新",async()=>{
    if (watch) {await close();return;}
    const current=watch={uri:choose.value,id:"studio-"+requestID()};
    observe.textContent="停止关注";
    updates.replaceChildren();
    const poll=async()=>{
      if (watch!==current) return;
      if (signal.aborted || !updates.isConnected) return close();
      const page=await rpc("subscriptions/listen",{subscriptionId:current.id,events:["notifications/resources/updated"],
        ...(current.cursor?{afterCursor:current.cursor}:{startAtCurrent:true})},{signal});
      if (watch!==current) return;
      current.cursor=page.nextCursor;
      if (page.resyncRequired) node(updates,"p","通知窗口已变化，请重新读取资源。","wl-hint");
      for (const event of page.notifications) if (event.event==="notifications/resources/updated" &&
          event.payload.uri===current.uri) {
        const value=event.payload._meta?.["worldloom/revision"];
        updates.prepend(Object.assign(document.createElement("p"),{
          textContent:value?"新修订 "+value+" · 读取资源可查看当前内容":"资源不再可用",className:"wl-hint"}));
        while (updates.childElementCount>10) updates.lastChild.remove();
      }
      current.timer=setTimeout(()=>poll().catch(report),page.hasMore?50:1800);
    };
    const report=error=>{
      if (watch===current && !signal.aborted) {problem(updates,error);void close();}
    };
    try {
      const start=await rpc("resources/subscribe",{uri:current.uri,subscriptionId:current.id},{signal});
      if (watch!==current) {
        await rpc("subscriptions/close",{subscriptionId:current.id},{keepalive:true,suppressAuthEvent:true});
        return;
      }
      current.cursor=start.nextCursor;
      const initial=start._meta?.["worldloom/revision"];
      if (initial) node(updates,"p","正在关注 · "+initial,"wl-hint");
      await poll();
    } catch (error) {report(error);}
  });
  signal.addEventListener("abort",()=>{void close();},{once:true});
  choose.onchange=()=>{
    task=null;
    if (watch && watch.uri!==choose.value) {void close();updates.replaceChildren();}
    const entry=items.find(r=>r.uri===choose.value);
    info.textContent=entry?[entry.description,entry.uri,entry._meta?.["worldloom/revision"]].filter(Boolean).join(" · "):"没有匹配的资源。";
    read.disabled=observe.disabled=!entry;
    output.replaceChildren();
  };
  finder.oninput=()=>{
    const old=choose.value,term=finder.value.trim().toLowerCase();
    const subset=items.filter(r=>[r.name,r.description,r.uri].join(" ").toLowerCase().includes(term));
    choose.replaceChildren(...subset.map(r=>new Option(r.name+" · "+r.description,r.uri)));
    if (subset.some(r=>r.uri===old)) choose.value=old;
    choose.onchange();
  };
  finder.oninput();
}

function readOperation(entry,args) {
  if (entry.name==="worldloom_merge_world_draft") return args.input.op==="plan";
  if (entry.name==="worldloom_authoring_agent") return ["list","inspect","plan","synthesize"].includes(args.op) && !args.budget_ref;
  if (entry.name==="worldloom_authoring_compose")
    return ["source","opening","resume","preview","sample","calculate","resolve_artifact","rehearse"].includes(args.op) && !args.budget_ref;
  if (entry.name==="worldloom_creation_parts") return ["list","read","context"].includes(args.op);
  if (entry.annotations?.readOnlyHint || entry.name==="worldloom_authoring_catalog") return true;
  if (entry.name==="worldloom_authoring_delivery") return args.op==="targets" || args.op==="read";
  if (entry.name==="worldloom_play_agent") return ["status","plan","sample","receipt","recall"].includes(args.op);
  return /^worldloom_(?:get_|list_|query_|explain_|read_|check_|evaluate_|resolve_adoption_policy)/.test(entry.name);
}

function availableScopes(server) {
  const scopes=[...(server.worldloomScopes||[])];
  const permissions=server.worldloomAccess?.permissions || [];
  const add=area=>{
    if (!area?.scope?.instance) return;
    if (scopes.some(s=>s.world_key===area.world_key &&
        s.scope.application_binding?.id===area.scope.application_binding?.id)) return;
    if (server.worldloomStoredInstances?.some(s=>s.world_key===area.world_key)) return;
    scopes.push(area);
  };
  for (const item of server.worldloomAssignedScopes||[]) add(item);
  for (const {scope} of permissions) if (scope?.instance)
    add({scope,world_key:scope.instance.id,title:"授权实例",reference_only:true});
  return scopes;
}

function canCall(server,tool,area) {
  if (!tool || !area) return false;
  if (area.task_only && !/model_task|model_result|model_lease|provider_contract/.test(tool.name)) return false;
  const grants=server.worldloomAccess?.permissions;
  if (!grants) return true;
  const allowed=action=>grants.some(g=>(g.action==="*" || g.action===action) &&
    ["project","world","instance","branch","application_binding"].every(key=>{
      const ref=g.scope?.[key],here=area.scope?.[key];
      return !ref || ref.id==="*" || Boolean(here && ref.id===here.id && ref.kind===here.kind && ref.authority===here.authority);
    }));
  if (tool.anyPermission) return tool.anyPermission.some(allowed);
  if (tool.allPermissions) return tool.allPermissions.every(allowed);
  return !tool.requiredPermission || allowed(tool.requiredPermission);
}

function toolView(parent,entries,allScopes,context,signal,schemas,server,rpc) {
  if (!entries.length) return node(parent,"p","当前身份没有可调用的工具。","wl-hint");
  const finder=node(parent,"input");
  finder.type="search";
  finder.placeholder="输入关键字、权限或工具名";
  finder.setAttribute("aria-label",finder.placeholder);
  const choose=control(parent,"工具",[]);
  const desk=node(parent,"div",null,"tool-stack");
  const output=node(parent,"div");
  const drafts=new Map();
  let job=null;
  const show=()=>{
    desk.replaceChildren();
    const entry=entries.find(t=>t.name===choose.value);
    if (!entry) return node(desk,"p","没有匹配的工具。","wl-hint");
    const schema=entry.inputSchema;
    const enabled=entry.serviceProfile!=null;
    const fields=enabled?schema?.properties?.input:schema;
    node(desk,"strong",entry.description || entry.name);
    const permissions=entry.requiredPermission || entry.anyPermission?.join(" 或 ") || entry.allPermissions?.join(" 与 ");
    if (permissions) node(desk,"small",[permissions,entry.completionScope].filter(Boolean).join(" · "),"mono");
    const scopes=allScopes.filter(scope=>canCall(server,entry,scope));
    if (enabled && !scopes.length) return node(desk,"p","当前没有符合该工具要求的作用范围。","wl-hint");
    const area=scopes.length ? control(desk,"作用范围",scopes.map(s=>[s.world_key||"",s.title+(s.world_key?" · "+s.world_key:"")]),
      drafts.get(entry.name)?.worldKey ?? context.session.key) : null;
    const names=fields?.required || [];
    if (names.length) node(desk,"small","必填项　"+names.join("、"),"wl-hint");
    const ops=fields?.properties?.op?.enum;
    const op=ops?.length?control(desk,"操作",ops.map(o=>[o,o])):null;
    const text=node(desk,"textarea",null,"mono");
    text.setAttribute("aria-label","MCP 工具参数 JSON");
    text.rows=12;
    text.spellcheck=false;
    const actions=node(desk,"div",null,"compose-line");
    const remember=()=>drafts.set(entry.name,{worldKey:area?.value,text:text.value});
    const object=()=>{
      const body=parseProposal(text.value);
      if (!body || typeof body!=="object" || Array.isArray(body)) throw Error("参数必须是 JSON 对象。");
      return body;
    };
    const fill=()=>{
      const scope=scopes.find(s=>s.world_key===area?.value) || scopes[0];
      const props=fields?.properties || {};
      const data={};
      for (const name of names) {
        const spec=props[name] || {};
        data[name]=spec.enum?.[0] ?? (spec.type==="array"?[]:spec.type==="object"?{}:spec.type==="string"?"":null);
      }
      if (op) data.op=op.value;
      if (scope?.world_key) {
        if (props.world) data.world=scope.scope.world;
        if (props.world_key && entry.name!=="worldloom_authoring_catalog") data.world_key=scope.world_key;
        if (props.instance_id) data.instance_id=scope.scope.instance.id;
        if (props.branch_id) data.branch_id=scope.scope.branch.id;
      }
      if (entry.name==="worldloom_query_world") {
        data.world=scope?.world_key ? {resource:scope.scope.world,revision:"0"} : null;
        data.view={schema:schemas.identifier,value:scope?.author?"author":"actor"};
        data.query={schema:schemas.value,value:{op:"status"}};
      }
      if (entry.name==="worldloom_submit_model_result") data.result={schema:schemas.value,value:null};
      if (scope?.world_key && ["worldloom_request_model_task","worldloom_submit_action"].includes(entry.name))
        data.world={resource:scope.scope.world,revision:scope.revision};
      if (entry.name==="worldloom_create_world") data.initial={schema:schemas.value,value:{initial_time:"0"}};
      if (["save","offer"].includes(data.op)) data.request_id=requestID();
      const args=enabled?{contract_version:"1",context:{scope:scope.scope,service_profile:entry.serviceProfile,
        expected:[],budget_refs:[],purpose:"worldloom_host_studio",business_key:requestID()},input:data}:data;
      text.value=pretty(args);
      remember();
    };
    if (area) area.onchange=()=>{
      const scope=scopes.find(s=>(s.world_key||"")===area.value);
      try {
        const args=object();
        const data=enabled?args.input:args;
        const props=fields?.properties || {};
        if (enabled) args.context.scope=scope.scope;
        for (const [field,value] of [["world",scope.scope.world],["world_key",scope.world_key],
          ["branch_id",scope.scope.branch?.id],["instance_id",scope.scope.instance?.id]]) {
          if (!props[field]) continue;
          if (value==null) delete data[field]; else data[field]=value;
        }
        if (entry.name==="worldloom_query_world") {
          data.world=scope?.world_key ? {resource:scope.scope.world,revision:"0"} : null;
          if (data.view && !scope?.author) data.view.value="actor";
          if (data.query?.value?.cursor) delete data.query.value.cursor;
        }
        if (scope?.world_key && ["worldloom_request_model_task","worldloom_submit_action"].includes(entry.name))
          data.world={resource:scope.scope.world,revision:scope.revision};
        if (enabled) args.context.business_key=requestID();
        text.value=pretty(args);
        remember();
      } catch (error) {
        area.value=drafts.get(entry.name)?.worldKey || "";
        problem(output,error);
      }
    };
    if (op) op.onchange=()=>{
      try {
        const args=object(),data=enabled?args.input:args;
        data.op=op.value;
        if (["save","offer"].includes(op.value)) data.request_id ||= requestID();
        text.value=pretty(args);
        remember();
      } catch (error) {problem(output,error);}
    };
    text.oninput=()=>{
      remember();
      if (op) {
        try {const args=object();op.value=(enabled?args.input:args).op;} catch {}
      }
    };
    if (drafts.has(entry.name)) {text.value=drafts.get(entry.name).text;text.oninput();}
    else fill();
    command(actions,"重新填入",()=>{
      if (window.confirm("按当前范围和操作重置参数？")) fill();
    });
    command(actions,"整理格式",()=>{
      try {text.value=pretty(object());text.oninput();} catch (error) {problem(output,error);}
    });
    if (enabled) command(actions,"新操作编号",()=>{
      try {
        const args=object();
        args.context.business_key=requestID();
        text.value=pretty(args);remember();
      } catch (error) {problem(output,error);}
    });
    const submit=command(actions,"调用工具",async()=>{
      if (job) return;
      let args;
      try {
        args=object();
        const actual=args.context?.scope?.instance?.id || args.world_key || args.context?.scope?.project?.id || "工作台";
        if (!readOperation(entry,args) &&
          !window.confirm("确认提交 "+entry.name+" "+(args.op||"")+" ？\n作用范围　"+actual+"\n"+entry.description)) return;
      } catch (error) {return problem(output,error);}
      const request=job=new AbortController();
      const stop=()=>request.abort();
      signal.addEventListener("abort",stop,{once:true});
      const controls=[choose,finder,area,op,text,...actions.querySelectorAll("button")].filter(Boolean);
      for (const el of controls) el.disabled=true;
      cancel.hidden=false;
      cancel.disabled=false;
      output.textContent="正在处理…";
      try {
        const answer=await rpc("tools/call",{name:entry.name,arguments:args},{
          signal:request.signal,progress:p=>{if (!request.signal.aborted) output.textContent=p.message;}
        });
        result(output,answer.structuredContent??answer.content,answer.isError?"操作未完成":"操作结果");
        if (!answer.isError && ["worldloom_register_model","worldloom_publish_world"].includes(entry.name))
          context.catalog.loadCatalog();
      } catch (error) {
        if (request.signal.aborted) output.textContent="已停止等待。可按原操作编号查询进度。";
        else problem(output,error);
      } finally {
        signal.removeEventListener("abort",stop);
        job=null;
        for (const el of controls) el.disabled=false;
        cancel.hidden=true;
        submit.focus();
      }
    },true);
    const cancel=command(actions,"停止",()=>job?.abort());
    cancel.hidden=true;
    fold(desk,"参数契约",schema || entry.inputSchemaRef);
  };
  choose.onchange=show;
  finder.oninput=()=>{
    const term=finder.value.trim().toLowerCase(),old=choose.value;
    const matched=entries.filter(t=>[t.name,t.description,t.requiredPermission,t.anyPermission,t.allPermissions].join(" ").toLowerCase().includes(term));
    choose.replaceChildren(...matched.map(t=>new Option(t.name,t.name)));
    if (matched.some(t=>t.name===old)) choose.value=old;
    if (choose.value!==old || !desk.childElementCount) show();
  };
  finder.oninput();
}

export async function openWorkbench(signal) {
  const [server,tools]=await Promise.all([mcpRpc("server/discover",{},{signal}),fetchEntries("tools/list","tools",signal)]);
  const scopes=availableScopes(server);
  const direct=new Set(tools.filter(t=>!t.serviceProfile).map(t=>t.name));
  const directory=new Map(tools.filter(t=>t.serviceProfile).map(t=>[t.name.slice(10),t]));
  const has=(name,area)=>directory.has(name) && (!area || canCall(server,directory.get(name),area));
  const scopesFor=name=>scopes.filter(s=>has(name,s));
  async function call(name,input,session,operationID=requestID(),options={}) {
    const item=directory.get(name);
    if (!item || !session || !has(name,session)) throw Error("当前身份或作用范围无法调用 "+name);
    const context={scope:session.scope,service_profile:item.serviceProfile,expected:options.expected||[],budget_refs:options.budgetRefs||[],
      purpose:"worldloom_host_studio",business_key:operationID};
    const response=await mcpRpc("tools/call",{name:item.name,arguments:{contract_version:"1",context,input}},{signal,cancelSignal:options.cancelSignal,progress:options.progress});
    const result=response.structuredContent;
    if (response.isError || result?.error || !result?.data) {
      const error=Error(result?.error?.reason || result?.error?.message || response.content?.[0]?.text || "操作未返回数据。");
      error.details=result;
      throw error;
    }
    return result.data.value;
  }
  async function entries(name,session,options={}) {
    let cursor;
    const items=[],seen=new Set();
    do {
      if (seen.has(cursor)) throw Error("目录游标重复，请刷新目录。");
      seen.add(cursor);
      const page=await call(name,{...options,...(cursor ? {cursor} : {}),limit:128},session);
      items.push(...page.items);
      cursor=page.next_cursor;
    } while (cursor);
    return items;
  }
  const programTools=tools.filter(t=>server.worldloomTaskTools?.includes(t.name)).map(tool=>({
    ...tool,approval:server.worldloomTaskInputReviews?.includes(tool.name)
  }));
  return {scopes,scopesFor,supports:name=>direct.has(name),access:server.worldloomAccess,stored:server.worldloomStoredInstances||[],project:scopes.find(s=>!s.world_key),schemas:server.worldloomSchemas,has,call,entries,programTools};
}

export async function mcpConsole(parent,context,signal,endpoint) {
  const rpc=(method,params,options)=>mcpRpc(method,params,{...options,endpoint});
  const [server,tools]=await Promise.all([rpc("server/discover",{},{signal}),fetchEntries("tools/list","tools",signal,rpc)]);
  if (signal.aborted) return;
  const area=node(parent,"section",null,"tool-block mcp-console");
  node(area,"h3",(server.worldloomCreationRole?.title||"当前身份")+" · "+server.serverInfo.name);
  const tabs=node(area,"div",null,"compose-line");
  const toolBox=node(area,"div",null,"tool-stack");
  const resourceBox=node(area,"div",null,"tool-stack");
  const contract=node(area,"div",null,"tool-stack");
  const handoff=node(area,"div",null,"tool-stack");
  const pages=[toolBox,resourceBox,contract,handoff];
  const controls=pages.map((page,i)=>command(tabs,["工具 · "+tools.length,"资源","服务配置","协作上下文"][i],()=>{
    for (const [k,el] of pages.entries()) {
      el.hidden=k!==i;
      controls[k].setAttribute("aria-pressed",String(k===i));
    }
  }));
  toolView(toolBox,tools,[...availableScopes(server),...(server.worldloomStoredInstances||[])],context,signal,server.worldloomSchemas,server,rpc);
  controls[0].click();
  fold(contract,"服务与版本",server.serverInfo);
  fold(contract,"能力与范围",{capabilities:server.capabilities,access:server.worldloomAccess,scopes:availableScopes(server),events:server.worldloomEvents});
  for (const profile of server.serviceProfiles || []) fold(contract,profile.reference?.resource?.id || "服务配置",profile);
  if (server.capabilities.resources) {
    const templates=await rpc("resources/templates/list",{},{signal});
    if (templates.resourceTemplates.length) fold(contract,"当前资源模板",templates.resourceTemplates);
    const refresh=command(resourceBox,"刷新目录",async()=>{
      refresh.disabled=true;
      list.replaceChildren();
      try {
        const items=await fetchEntries("resources/list","resources",signal,rpc);
        resourceView(list,items,signal,rpc);
        controls[1].textContent="资源 · "+items.length;
      } catch (error) {if (!signal.aborted) problem(list,error);}
      finally {refresh.disabled=false;}
    });
    const list=node(resourceBox,"div",null,"tool-stack");
    controls[1].addEventListener("click",()=>refresh.click(),{once:true});
  } else controls[1].hidden=true;
  if (server.capabilities.prompts && server.capabilities.completions) {
    let opened;
    controls[3].addEventListener("click",async()=>{
      if (opened) return;
      opened=true;
      try {
        const prompts=await fetchEntries("prompts/list","prompts",signal,rpc);
        if (!signal.aborted) collaborationContext(handoff,prompts,signal,rpc);
      } catch (error) {opened=false;if (!signal.aborted) problem(handoff,error);}
    });
  } else controls[3].hidden=true;
}


export async function worldReader(worldKey,signal) {
  const workbench=await openWorkbench(signal);
  const session=workbench.scopes.find(s=>s.world_key===worldKey);
  if (!workbench.has("query_world") || !session) throw Error("当前身份无法查询这个世界。");
  const schemas=workbench.schemas;
  return async (op,fields={},revision="0")=>{
    const input={world:{resource:session.scope.world,revision:String(revision)},
      view:{schema:schemas.identifier,value:session.author?"author":"actor"},
      query:{schema:schemas.value,value:{op,...fields}}};
    const {answer,next_cursor}=await workbench.call("query_world",input,session);
    if (!answer?.value) throw Error("查询未返回可读取的内容。");
    return {...answer.value,next_cursor};
  };
}
