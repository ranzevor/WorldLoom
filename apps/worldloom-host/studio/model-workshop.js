import {jointPanel} from "./joint.js";
import {schemaInput} from "./schema-input.js";
import {creatorTool,mcpRpc} from "./api.js";
import {openWorkbench} from "./mcp-console.js";
import {modelVersion,nextVersion} from "./computation-graph.js";
import {requestID,parseProposal} from "./authoring-tools.js";

const labels={
  declared:"已声明",updated:"源码已保存",built:"已构建",build_failed:"构建失败",loaded:"已加载",
  tested:"契约已通过",test_failed:"契约未通过",registered:"已登记",open:"待领取",claimed:"已领取",
  completed:"已接收",submitted:"待审核",rejected:"已拒绝",cancelled:"已取消"
};
const profiles={
  worldloom_scalar:["portable","类型化公式、响应或组合"],
  wasm_c_subset:["wasm32","可移植 C 函数 · WebAssembly"],
  native_cxx:["native_shared","原生 C++ 动态库"],
  worker_cxx:["worker_process","C++ 独立进程"]
};
const level=id=>id==="L4_CORE_SEMANTICS" ? "核心语义" : "领域模型";
const status=name=>labels[name] || name;
const leaseBooks=new WeakMap();
const pin=model=>model.capability_id+" @"+model.model.version;
const typedInteger=(text,name)=>{
  const n=String(text).trim();
  if (!/^-?(0|[1-9]\d*)$/.test(n) || BigInt.asIntN(64,BigInt(n))!==BigInt(n))
    throw Error(name+" 需要 64 位范围内的整数。");
  return n;
};
function el(parent,tag,text,cls) {
  const a=document.createElement(tag);
  if (text!=null) a.textContent=text;
  if (cls) a.className=cls;
  parent.append(a);
  return a;
}
const stack=p=>el(p,"div",null,"tool-stack");
const line=p=>el(p,"div",null,"compose-line");
const note=(p,text)=>el(p,"p",text,"wl-hint");
function panel(p,title,open=false) {
  const card=el(p,"details",null,"tool-record");
  card.open=open;
  el(card,"summary",title);
  return stack(card);
}
function field(p,label,initial,options) {
  const group=el(p,"label",label);
  const f=el(group,Array.isArray(options)?"select":options==="code"?"textarea":"input");
  f.spellcheck=false;
  if (Array.isArray(options)) f.replaceChildren(...options.map(([k,v])=>new Option(v,k)));
  if (options==="code") {f.className="mono";f.rows=14;f.wrap="off";}
  if (initial!=null) f.value=initial;
  return f;
}
function button(p,title,click,accent=false) {
  const b=el(p,"button",title,accent?"btn btn-primary":"btn");
  b.type="button";
  b.onclick=click;
  return b;
}
function ports(input,empty=false) {
  const list=input.value.split(/[\s,，]+/).filter(Boolean);
  if ((!list.length && !empty) || list.length>16 || new Set(list).size!==list.length ||
      list.some(k=>!/^[a-zA-Z_]\w{0,47}$/.test(k))) throw Error("请填写 1 至 16 个互不重复的参数名。参数名用英文标识符。");
  return list;
}
function scalarField(parent,title,initial) {
  const group=stack(parent);
  const type=field(group,title+" · 类型",typeof initial==="boolean"?"boolean":typeof initial==="string"?"string":"number",
    [["number","数值"],["string","文本"],["boolean","开关"]]);
  const value=field(group,title,initial??"");
  const flag=field(group,"开关值",String(initial===true),[["true","开启"],["false","关闭"]]);
  const adapt=()=>{
    flag.parentElement.hidden=type.value!=="boolean";
    value.parentElement.hidden=type.value==="boolean";
    value.type=type.value==="number"?"number":"text";
    value.step="any";
  };
  type.onchange=adapt;
  adapt();
  return ()=>{
    if (type.value==="boolean") return flag.value==="true";
    if (type.value==="string") return value.value;
    const n=value.valueAsNumber;
    if (!Number.isFinite(n) || Math.abs(n)>Number.MAX_SAFE_INTEGER) throw Error(title+" 的数值无效。");
    return n;
  };
}

function modelSource(model) {
  const body={profile:model.profile,...(model.contract?{contract:model.contract}:{})};
  if (model.profile==="typed") return {...body,expression:model.expression};
  if (model.profile==="composition") return {...body,nodes:model.nodes,output:model.output};
  if (["conversion","response","distribution"].includes(model.profile)) return {...body,[model.profile]:model[model.profile]};
  throw Error("请选择公式、单位换算、响应、概率或组合定义。");
}
function scalarSource(parent,task,prior,editor) {
  const existing=task.source_code || prior?.source_code;
  let body;
  if(existing) try {body=parseProposal(existing);} catch { /* Keep invalid source editable in the source area. */ }
  const type=field(parent,"计算方式",body?.contract?"source":body?.profile||"typed",[["typed","类型化公式"],["response","数值响应"],["distribution","概率分布"],
    ["composition","节点组合"],["conversion","单位换算"],["source","计算主体 JSON"]]);
  const expression=field(parent,"公式",body?.expression??"","code");
  expression.rows=4;
  const info=note(parent,"");
  const required=()=>type.value==="typed" ? JSON.stringify({profile:"typed",expression:expression.value.trim(),...(body?.contract?{contract:body.contract}:{})}) : editor.value;
  const mode=()=>{
    expression.parentElement.hidden=type.value!=="typed";
    editor.parentElement.hidden=type.value==="typed";
    info.textContent=type.value==="typed"?"公式中可直接使用 "+(task.inputs.join("、")||"常量")+"。":
      type.value==="conversion"?"填写 conversion、contract 和换算比例。":
      type.value==="distribution"?"填写 profile 与 distribution，包括种子、流名及分布参数。":
      type.value==="response"?"填写 profile 与 response，或从作品中选取该模型。":
      type.value==="composition"?"填写 profile、nodes 与 output，各节点使用确切模型定义。":"只填写计算主体。标识、版本和端口采用本次声明。";
  };
  let previous=type.value;
  type.oninput=()=>{
    if(previous==="typed") editor.value=JSON.stringify({profile:"typed",expression:expression.value.trim(),...(body?.contract?{contract:body.contract}:{})},null,2);
    if(type.value==="typed" && editor.value.trim()) {
      try {const v=parseProposal(editor.value);if (v.profile==="typed") {expression.value=v.expression;body=v;}} catch {}
    }
    previous=type.value;
    mode();
  };
  mode();
  return ()=>{
    if (type.value==="typed" && !expression.value.trim()) throw Error("请填写公式。");
    const raw=required();
    if (!raw.trim()) return "";
    const value=parseProposal(raw);
    if (type.value!=="source" && value.profile!==type.value) throw Error("计算方式与 profile 不一致。");
    return JSON.stringify(value);
  };
}

function argumentsForm(parent,names,values={},scalar=false) {
  const box=el(parent,"div",null,"extension-ports");
  const inputs=names.map(name=>{
    if (scalar) return scalarField(box,name,values[name]);
    const control=field(box,name,values[name]??"");
    return ()=>typedInteger(control.value,name);
  });
  return ()=>Object.fromEntries(names.map((name,i)=>[name,inputs[i]()]));
}
export function contractForm(parent,task) {
  const cases=panel(parent,"计算契约 · "+task.ports.join("、"),!task.test_inputs.length);
  const rows=stack(cases);
  const readers=new Map();
  const add=(row={})=>{
    const block=el(rows,"div",null,"extension-case");
    const values=Object.fromEntries(task.ports.map((k,i)=>[k,row.args?.[i]]));
    const scalar=task.toolchain==="worldloom_scalar";
    const read=argumentsForm(block,task.ports,values,scalar);
    const expected=scalar?scalarField(block,"期望输出",row.expected??(task.extension_level==="L4_CORE_SEMANTICS"?false:undefined)):
      field(block,"期望输出",row.expected);
    if (row.result!=null) note(block,"上次输出　"+row.result);
    if (row.artifact_args) note(block,"传给末端函数的参数　"+row.artifact_args.join(" · "));
    button(block,"移除",()=>{block.remove();readers.delete(block);});
    readers.set(block,()=>{
      const args=read();
      return {args:task.ports.map(k=>args[k]),expected:scalar?expected():typedInteger(expected.value,"期望输出")};
    });
  };
  for (const row of task.test_inputs) add(row);
  if (!task.test_inputs.length) add();
  button(cases,"增加一组",()=>add());
  return ()=>{
    if (!readers.size) throw Error("请先指定至少一组输入和期望输出。");
    return [...readers.values()].map(read=>read());
  };
}

function sourceChoices(app,parent) {
  const options=[];
  const add=(model,project,semantic=false)=>{
    if (!["typed","response","distribution","composition","wasm_c_subset"].includes(model?.profile)) return;
    if (options.some(it=>it.semantic===semantic && JSON.stringify(it.model)===JSON.stringify(model))) return;
    options.push({model,project,semantic});
  };
  const collect=(project,source)=>{
    for (const model of source?.computation?.models||[]) add(model,project);
    for (const model of source?.semantics?.models||[]) add(model,project,true);
    for(const action of source?.actions||[]) collect(project+" · "+action.name,action);
    for(const change of source?.population||[]) collect(project+" · 对象变化",change);
  };
  if (app.fromTask) add(app.fromTask.model,app.fromTask.title);
  collect("当前作品",app.context.composer.result?.proposal);
  for(const item of app.context.catalog.computation?.library||[])
    if (!item.artifact) add(item.model,item.project,item.level==="L4_CORE_SEMANTICS");
  if (!options.length) return;
  const pane=panel(parent,"将模型登记为独立版本",!!app.fromTask);
  const selection=field(pane,"定义来源","",[["","请选择模型"],...options.map(({model,project},i)=>
    [i,model.id+" @"+model.version+" · "+project])]);
  const form=stack(pane);
  selection.onchange=()=>{
    form.replaceChildren();
    if (selection.value==="") return;
    const {model,semantic}=options[Number(selection.value)];
    const version={capability_id:model.id,source_model:true,inputs:[...model.inputs],description:model.description,
      model_version:String(model.version),entry:model.entry||"value",extension_level:semantic?"L4_CORE_SEMANTICS":"L3_MODEL",
      toolchain:model.profile==="wasm_c_subset"?"wasm_c_subset":"worldloom_scalar",
      source_code:model.profile==="wasm_c_subset"?model.source:JSON.stringify(modelSource(model),null,2)};
    el(form,"pre",version.source_code);
    declaration(app,form,version);
  };
  if (app.fromTask && options[0]?.model===app.fromTask.model) {
    selection.value="0";
    selection.onchange();
  }
}

function declaration(app,parent,prior) {
  const form=panel(parent,prior?"派生新版本":"新建扩展",Boolean(prior));
  const cap=field(form,"能力标识",prior?.capability_id);
  const rev=field(form,"版本",prior?.source_model?prior.model_version:prior ? nextVersion(prior.model_version,app.catalog().filter(m=>m.capability_id===prior.capability_id).map(m=>m.model.version)) : 1);
  const description=field(form,"用途",prior?.description);
  const kind=field(form,"扩展级别",prior?.extension_level,[["L3_MODEL","领域计算"],["L4_CORE_SEMANTICS","状态与变化约束"]]);
  const tool=field(form,"目标",prior?.toolchain,Object.entries(profiles).map(([id,v])=>[id,v[1]]));
  const entry=field(form,"导出函数",prior?.entry);
  const params=field(form,"原始参数名 · 按声明顺序填写",prior?.inputs.join(", "));
  const info=note(form,"");
  const adapt=()=>{
    const constraint=kind.value==="L4_CORE_SEMANTICS";
    for (const opt of tool.options) opt.disabled=constraint && !["worldloom_scalar","wasm_c_subset"].includes(opt.value);
    if (tool.selectedOptions[0]?.disabled) tool.value="worldloom_scalar";
    entry.readOnly=tool.value==="native_cxx" || tool.value==="worldloom_scalar";
    if (tool.value==="native_cxx") entry.value="worldloom_ext_query_i64";
    if (tool.value==="worldloom_scalar") entry.value="value";
    info.textContent=tool.value==="worldloom_scalar"?
      (constraint?"语义谓词返回开关值。":"模型支持数字、文字和开关。")+"输入可留空，也可接入其他可移植定义。":
      constraint?"整数约束用 0 表示拒绝，1 表示允许。":
      entry.readOnly?"动态库接口接收两个 64 位整数。原生产物通过计算任务与宿主协作。":
      tool.value==="wasm_c_subset"?"整数函数可随作品交付，函数参数可以连接到其他可移植整数模型。":
      "工作进程按入口名与参数处理请求，通过计算任务与宿主协作。";
  };
  kind.onchange=tool.onchange=adapt;
  adapt();
  app.action(form,"创建版本","create_extension",async()=>{
    const args=ports(params,tool.value==="worldloom_scalar");
    if (!entry.value.trim() || !/^[\w.-]{1,96}$/.test(cap.value.trim())) throw Error("请填写有效的能力标识和导出函数。");
    if (tool.value==="native_cxx" && args.length!==2) throw Error("动态库接口需要两个参数。");
    const spec={capability_id:cap.value.trim(),model_version:String(modelVersion(rev.value)),description:description.value.trim(),
      extension_level:kind.value,entry:entry.value.trim(),inputs:args,toolchain:tool.value,
      target_platform:profiles[tool.value][0],abi_version:"1"};
    if (prior?.task_ref) spec.parent_task=prior.task_ref;
    const created=await app.invoke("create_extension",spec);
    await app.extensions(created.task_ref,prior?.toolchain===spec.toolchain?prior:undefined);
  },true);
}

function sourceEditor(app,parent,task,prior) {
  const fixed=task.stage==="registered";
  const code=stack(parent);
  const description=field(code,"模型用途",task.description);
  description.readOnly=fixed;
  const editor=field(code,"源码",task.source_code || prior?.source_code || "","code");
  editor.readOnly=fixed;
  const sourceText=!fixed && task.toolchain==="worldloom_scalar"?scalarSource(code,task,prior,editor):()=>editor.value;
  const candidates=app.catalog().filter(m=>(task.extension_level==="L4_CORE_SEMANTICS" || m.level==="L3_MODEL") &&
      (task.toolchain==="worldloom_scalar"?["wasm","worldloom_scalar"].includes(m.format):
       task.toolchain==="wasm_c_subset"?m.format==="wasm":m.format!=="worldloom_scalar"));
  const present=prior?.dependencies || task.dependencies;
  const portRows=panel(code,"参数连接 · "+task.inputs.length,present.length>0);
  const bindings=task.inputs.map(name=>{
    const dep=present.find(d=>d.role==="input:"+name)?.reference;
    const choices=[["","直接输入"],...candidates.map(m=>[m.model.content_id,pin(m)+" · "+m.inputs.join("、")])];
    if (dep && !candidates.some(m=>m.model.content_id===dep.content_id)) choices.push([dep.content_id,"未提供 · "+dep.version]);
    const select=field(portRows,name,dep?.content_id || "",choices);
    select.disabled=fixed;
    return {name,select};
  });
  const graph=note(code,"");
  const resolve=()=>{
    const inputs=new Set();
    const dependencies=[];
    for (const {name,select} of bindings) {
      if (!select.value) {inputs.add(name);continue;}
      const match=candidates.find(m=>m.model.content_id===select.value);
      if (!match) throw Error("请为 "+name+" 选择可用的依赖。");
      for (const port of match.inputs) inputs.add(port);
      dependencies.push({role:"input:"+name,reference:match.model});
    }
    graph.textContent="公开输入　"+[...inputs].join(" · ");
    return dependencies;
  };
  if (fixed) {graph.textContent="公开输入　"+task.ports.join(" · ");return;}
  const dirty=()=>{
    try {resolve();} catch (error) {graph.textContent=error.message;}
    let sourceChanged;
    try {sourceChanged=sourceText()!==task.source_code;}
    catch {sourceChanged=!!editor.value || !!task.source_code;}
    const changed=prior || description.value!==task.description || sourceChanged ||
      bindings.some(({name,select})=>select.value!==(task.dependencies.find(d=>d.role==="input:"+name)?.reference.content_id || ""));
    app.unsaved=Boolean(changed);
    if (save) save.disabled=!app.unsaved;
    ops.hidden=app.unsaved;
  };
  const save=app.action(code,"保存源码与连接","update_extension",async()=>{
    const source=sourceText();
    if (!source.trim()) throw Error("请填写源码。");
    await app.invoke("update_extension",{extension_task:task.task_ref,source_code:source,
      description:description.value.trim(),dependencies:resolve()});
    app.unsaved=false;
    await app.extensions(task.task_ref);
  },true);
  const ops=stack(parent);
  code.addEventListener("input",dirty);
  code.addEventListener("change",dirty);
  dirty();
  const advance=(title,name,input=()=>({}),accent=true)=>app.action(ops,title,name,async()=>{
    const values=input();
    try {
      await app.invoke(name,{extension_task:task.task_ref,...values});
    } catch (error) {
      if (error.details) await app.extensions(task.task_ref);
      throw error;
    }
    if (name==="register_model") await app.refreshCatalog();
    await app.extensions(task.task_ref);
  },accent);
  if (["updated","build_failed"].includes(task.stage)) advance("构建该版本","build_extension",()=>({expected_source:task.implementation_id}));
  if (["built","loaded","tested","test_failed"].includes(task.stage)) {
    const read=contractForm(ops,task);
    advance("执行契约","test_extension",()=>({tests:read(),expected_artifact:task.built_artifact_ref}),task.stage!=="tested");
    if (task.stage==="tested") advance("登记到模型库","register_model",()=>({
      artifact:task.built_artifact_ref,capability_id:task.capability_id
    }));
  }
}

function extensionDetails(app,parent,task,prior) {
  el(parent,"strong",task.capability_id+" @"+task.model_version);
  note(parent,[level(task.extension_level),status(task.stage),profiles[task.toolchain]?.[1],task.task_ref.id].join(" · "));
  el(parent,"code",task.entry+"("+task.inputs.join(", ")+")");
  for (const error of task.diagnostics) el(parent,"pre",error,"input-error");
  if (task.built_artifact_content_id) note(parent,task.built_artifact_content_id);
  if (task.work_order) note(parent,"来自协作任务 "+task.work_order.id+" · "+
    (task.workspace_writable===false?"当前工作区只读":"由任务执行人继续开发"));
  if (task.workspace_writable===false) {
    if (task.description) note(parent,task.description);
    if (task.source_code) el(panel(parent,"查看源码"),"pre",task.source_code);
    for (const dep of task.dependencies||[]) el(parent,"pre",JSON.stringify(dep,null,2));
  } else sourceEditor(app,parent,task,prior);
  if (task.stage==="registered") {
    const cases=panel(parent,"契约结果 · "+task.test_inputs.length);
    for (const c of task.test_inputs) note(cases,c.args.join(" · ")+" → "+c.result);
    if(!app.context.session.user?.workspace) button(parent,"打开模型库",app.openModels,true);
    if (app.services.has("create_extension")) declaration(app,parent,task);
  }
}

function providerContracts(app,parent,contracts) {
  const box=panel(parent,"提供者契约 · "+contracts.length);
  for (const contract of contracts) {
    const detail=panel(box,contract.capability_id+" @"+contract.version+" · "+(contract.enabled?"可用":"已停用"));
    note(detail,contract.description);
    note(detail,"任务类别 · "+contract.task_category);
    if (contract.providers) note(detail,"可领取 · "+contract.providers.join("、"));
    el(detail,"pre",JSON.stringify({input_schema:contract.input_schema,output_schema:contract.output_schema},null,2));
    if (contract.can_manage) app.action(detail,contract.enabled?"停用并收回租约":"启用","set_provider_contract",async()=>{
      if (contract.enabled && !window.confirm("停用此版本并结束它正在使用的租约？")) return;
      await app.invoke("set_provider_contract",{model:contract.model_ref,expected_revision:contract.revision,enabled:!contract.enabled});
      await app.jobs();
    });
  }
  if (!app.services.has("register_provider_contract")) return;
  const form=panel(box,"登记新版本");
  const id=field(form,"能力标识"),version=field(form,"版本"),category=field(form,"任务类别");
  const description=field(form,"用途与约定");
  const providers=field(form,"可领取的身份 · 用逗号分隔");
  const input=field(form,"输入 JSON Schema","","code"),output=field(form,"结果 JSON Schema","","code");
  input.rows=output.rows=5;
  note(form,"提供者从 MCP 领取输入，再提交符合契约的候选。登记的范围包括当前选择的范围及其下属实例。");
  form.addEventListener("input",()=>{app.unsaved=true;});
  app.action(form,"登记契约","register_provider_contract",async()=>{
    const payload={capability_id:id.value.trim(),version:version.value.trim(),task_category:category.value.trim(),
      description:description.value.trim(),providers:providers.value.split(/[,，]/).map(name=>name.trim()).filter(Boolean),
      input_schema:parseProposal(input.value),output_schema:parseProposal(output.value)};
    await app.invoke("register_provider_contract",payload);
    app.unsaved=false;
    await app.jobs();
  },true);
}

function worldPorts(app,parent,world,selector) {
  const canOpen=app.services.supports("worldloom_authoring_compose");
  if (!app.scope.world_key && !canOpen) return null;
  const author=app.scope.author || !app.scope.world_key;
  const view=field(parent,"世界读数视角",author?"author":"actor",
    [...(author?[["author","作者"]]:[]),...(app.scope.world_key?[["actor","参与者"]]:[])]);
  const identity=()=>JSON.stringify([world(),view.value]);
  const ensure=()=>{
    if (world().resource.kind!=="world" && view.value!=="author") throw Error("开局读数请使用作者视角。");
  };
  const schema=new Map();
  const bound=new Map();
  const query=async(op,fields={})=>{
    const {services}=app;
    ensure();
    const pin=world();
    if (pin.resource.kind!=="world") {
      const source=pin.resource.kind==="world_draft"?{draft_id:pin.resource.id,expected_revision:String(pin.revision)}:
        {world_key:app.scope.world_key,trial_revision:String(pin.revision),content_id:pin.resource.id};
      return creatorTool("compose",{op:"opening",...source,query:{op,...fields}},{signal:app.signal});
    }
    const answer=await services.call("query_world",{world:pin,view:{schema:services.schemas.identifier,value:view.value},
      query:{schema:services.schemas.value,value:{op,...fields}}},app.scope);
    return answer.answer.value;
  };
  const readFields=async()=>{
    const key=identity();
    if (!schema.has(key)) schema.set(key,query("fields").then(answer=>answer.fields).catch(error=>{
      schema.delete(key);throw error;
    }));
    return schema.get(key);
  };
  return {
    reset(){bound.clear();},
    attach(payload){
      if (!bound.size) return;
      ensure();
      payload.readings={view:view.value,ports:Object.fromEntries(bound)};
    },
    select(element,port) {
      const pane=stack(element);
      const kind=field(pane,"读取内容","field",[["field","对象属性"],["time","世界时间"],["revision","世界修订"]]);
      const pair=stack(pane);
      const entity=field(pair,"对象编号"),attribute=field(pair,"属性编号");
      let pinned=identity();
      const selected=note(pair,"");
      const synchronize=()=>{
        const next=identity();
        if (next===pinned) return;
        pinned=next;
        const active=entity.value||attribute.value;
        entity.value=attribute.value="";
        selected.textContent=active?"读取来源已改变，请重新指定对象和属性。":"";
      };
      for (const source of [view,selector]) source?.addEventListener("change",synchronize,{signal:app.signal});
      for (const control of [entity,attribute]) control.addEventListener("input",()=>{
        pinned=identity();selected.textContent="";
      });
      for (const box of [entity,attribute]) {box.pattern="[1-9][0-9]*";box.inputMode="numeric";box.required=true;}
      kind.onchange=()=>{pair.hidden=kind.value!=="field";};
      if (canOpen || app.services.has("query_world",app.scope)) {
        const menu=panel(pair,"按名称选择");
        const search=field(menu,"对象名称");
        const message=note(menu,"");
        const matches=stack(menu);
        let request=0;
        const find=button(menu,"读取可见对象",async()=>{
          const seq=++request,acting=identity();
          matches.replaceChildren();
          find.disabled=true;
          message.textContent="读取中…";
          try {
            const term=search.value.trim();
            const filter=term?{name:term}:{};
            const [objects,columns]=await Promise.all([query("entities",{filter,limit:64}),readFields()]);
            if (seq!==request || !pane.isConnected) return;
            if (acting!==identity()) throw Error("来源已改变，请重新读取。");
            if (!objects.entities?.length) throw Error("此修订没有可见的匹配对象。");
            const object=field(matches,"对象",null,objects.entities.map(e=>[e.entity_id,(e.name||e.category||"对象")+" · #"+e.entity_id]));
            const pick=field(matches,"属性",null,[]);
            const labels=new Map(columns.map(row=>[String(row.field_id),[row.label||row.name,row.unit].filter(Boolean).join(" · ")]));
            object.onchange=()=>{
              const values=objects.entities.find(e=>String(e.entity_id)===object.value)?.fields||{};
              const keys=Object.keys(values);
              pick.replaceChildren(...keys.map(key=>new Option((labels.get(key)||key)+" · "+String(values[key]).slice(0,80),key)));
              pick.disabled=!keys.length;
            };
            object.onchange();
            button(matches,"采用该读数",()=>{
              if (acting!==identity()) {message.textContent="来源已改变，请重新读取。";return;}
              if (!pick.value) {message.textContent="请选择有可读属性的对象。";return;}
              entity.value=object.value;attribute.value=pick.value;
              entity.dispatchEvent(new Event("input",{bubbles:true}));
              menu.parentElement.open=false;
            });
            message.textContent="r"+world().revision+" · 显示 "+objects.entities.length+" 项，可缩小范围";
          } catch (error) {message.textContent=error.message;}
          finally {find.disabled=false;}
        });
        for (const source of [view,selector]) source?.addEventListener("change",()=>{
          ++request;matches.replaceChildren();message.textContent="";
        },{signal:app.signal});
      }
      return {
        pane,
        bind(){
          let source=kind.value;
          if (source==="field") {
            synchronize();
            if (!entity.reportValidity() || !attribute.reportValidity()) throw Error("请填写 "+port+" 的对象和属性。");
            source={entity_id:entity.value,field_id:attribute.value};
          }
          bound.set(port,source);
        }
      };
    }
  };
}

function boundArguments(app,parent,model,source,selector) {
  const remote=model.kind==="contract";
  const schema=remote?model.input_schema:null;
  const names=remote?Object.keys(schema?.properties||{}):model.inputs;
  if ((!app.scope.world_key && !app.services.supports("worldloom_authoring_compose")) || !names?.length || remote && schema?.type!=="object")
    return remote?schemaInput(parent,"任务输入",schema):argumentsForm(parent,model.inputs,{},model.format==="worldloom_scalar");
  const binding=worldPorts(app,parent,source,selector);
  const rows=names.map(name=>{
    const form=stack(parent);
    const optional=remote && !schema.required?.includes(name);
    const mode=field(form,name+" · 来源",optional?"skip":"literal",[
      ...(optional?[["skip","不提供"]]:[]),["literal","指定输入"],["world","世界读数"]]);
    const read=binding.select(form,name);
    const literal=stack(form);
    const value=remote?schemaInput(literal,name,schema.properties[name]):argumentsForm(literal,[name],{},model.format==="worldloom_scalar");
    mode.onchange=()=>{read.pane.hidden=mode.value!=="world";literal.hidden=mode.value!=="literal";};
    mode.onchange();
    return ()=>{
      if (mode.value==="skip") return [];
      if (mode.value==="world") {read.bind();return [];}
      const data=value();
      return [[name,remote?data:data[name]]];
    };
  });
  const input=()=>{binding.reset();return Object.fromEntries(rows.flatMap(take=>take()));};
  input.attach=payload=>binding.attach(payload);
  return input;
}

async function taskCreator(app,parent,contracts) {
  const models=app.catalog().map(m=>({...m,kind:"computation"}));
  for (const contract of contracts.filter(item=>item.enabled))
    models.push({...contract,model:contract.model_ref,kind:"contract"});
  if (!models.length) return;
  const form=panel(parent,"申请计算或委托提供者");
  const {scope,revision}=app.scope;
  let sources=[];
  if (scope.world) {
    sources=[{title:"运行状态 · "+app.scope.title,draft:{resource:scope.world,revision}}];
    if (app.scope.author && app.services.supports("worldloom_authoring_compose")) {
      try {
        const data=await creatorTool("compose",{op:"opening",world_key:app.scope.world_key},{signal:app.signal});
        sources.push({title:"开局与明确编辑 · "+(data.title||app.scope.title),draft:data.boundary});
      } catch (error) {
        if (app.signal.aborted) return;
        note(form,"无法选取开局 · "+error.message);
      }
    }
  }
  else if (app.services.has("get_world_draft")) {
    const reply=await mcpRpc("resources/read",{uri:"worldloom://studio/projects"},{signal:app.signal});
    sources=parseProposal(reply.contents[0].text);
  }
  if (!sources.length) {note(form,"可选择运行中的世界，或先保存一份作品草稿。");return;}
  const source=field(form,"固定来源",null,sources.map((s,i)=>[i,s.title+" · r"+s.draft.revision]));
  const selection=field(form,"能力版本",null,models.map((m,i)=>[i,pin(m)+" · "+(m.task_category||"计算")]));
  const budgets=app.services.has("list_resource_budgets",app.scope) ?
    (await app.services.entries("list_resource_budgets",app.scope)).filter(r=>r.active && !r.closed &&
      ["model_evaluations","compute_units"].includes(r.unit)) : [];
  jointPanel(app,parent,models,sources,budgets,{panel,stack,line,field,note,button,scalarField,pin,worldPorts});
  const budget=budgets.length?field(form,"计算预算","",[["","不指定"],...budgets.map(r=>[r.budget_ref.id,r.budget_ref.id+" · "+r.unit])]):null;
  const args=stack(form);
  let read,provider,execution,reuse;
  selection.onchange=()=>{
    args.replaceChildren();
    const m=models[Number(selection.value)];
    execution=null;
    reuse=null;
    note(args,m.description || m.model.content_id);
    if (m.kind==="contract") {
      el(panel(args,"输入格式"),"pre",JSON.stringify(m.input_schema,null,2));
      read=boundArguments(app,args,m,()=>sources[Number(source.value)].draft,source);
      provider=field(args,"领取者",null,[["","任一获准的提供者"],...(m.providers||[]).map(id=>[id,id])]);
    } else {
      read=boundArguments(app,args,m,()=>sources[Number(source.value)].draft,source);
      execution=field(args,"执行方式","host",[["host","宿主执行该计算版本"],["leased","由提供者领取"]]);
      if (["wasm","worldloom_scalar"].includes(m.format))
        reuse=field(args,"相同输入","fresh",[["fresh","重新求值"],["reuse","优先复用本人的同版本同边界结果"]]);
      provider=field(args,"指定提供者身份 · 可留空");
      execution.onchange=()=>{provider.parentElement.hidden=execution.value==="host";};
      execution.onchange();
    }
  };
  selection.onchange();
  app.action(form,"提交申请","request_model_task",async()=>{
    const {model,capability_id,task_category}=models[Number(selection.value)];
    const payload={model,capability_id,world:sources[Number(source.value)].draft,input:read()};
    read.attach?.(payload);
    if (task_category) payload.task_category=task_category;
    if (execution) payload.execution=execution.value;
    if (budget?.value) payload.budget_ref=budgets.find(item=>item.budget_ref.id===budget.value).budget_ref;
    if (payload.execution!=="host" && provider.value.trim()) payload.provider={authority:scope.project.authority,subject:provider.value.trim()};
    if (reuse?.value==="reuse") {
      if (payload.provider) throw Error("指定提供者的任务需要重新求值。");
      payload.reuse=true;
    }
    const task=await app.invoke("request_model_task",payload);
    await app.jobs(task.task_ref);
  },true);
}

function sendToCreator(app,task) {
  const result=task.result.value;
  if (!result || typeof result!=="object" || Array.isArray(result)) return;
  const data=result.kind==="blueprint" || result.kind==="package" ? {proposal:result} : structuredClone(result);
  if (!data.seed && !data.proposal && !data.edits && !data.goals && !data.constraints) return;
  const base=task.world_boundary;
  if (!data.seed && !data.proposal && base.resource.kind==="world_draft") {
    data.draft_id=base.resource.id;
    data.expected_revision=base.revision;
  } else if (!data.seed && !data.proposal) data.world_key=app.scope.world_key;
  return ()=>{
    const field=document.getElementById("agent-task");
    if (field.value.trim() && !window.confirm("用已接收的候选替换当前结构化任务？")) return;
    field.value=JSON.stringify(data,null,2);
    field.dispatchEvent(new Event("input",{bubbles:true}));
    document.getElementById("creation-agent").open=true;
    field.closest("details").open=true;
    field.focus();
  };
}

function jobDetails(app,parent,task) {
  const ref=task.task_ref,key=JSON.stringify([app.scope.scope,ref]);
  const held=app.leases.get(key);
  if (!task.held_by_caller) app.leases.delete(key);
  el(parent,"strong",pin({capability_id:task.capability_id,model:task.model_ref}));
  note(parent,[ref.id,status(task.status),task.task_category,task.world_boundary.resource.id+" · r"+task.world_boundary.revision].join(" · "));
  const contract=app.contracts.find(row=>row.model_ref.content_id===task.model_ref.content_id);
  if (task.reused_from) note(parent,"复用计算 · "+task.reused_from.id);
  else if (task.execution==="host") note(parent,"由宿主执行登记制品");
  if (task.budget_ref) note(parent,"预算 "+task.budget_ref.id+" · 已计 "+task.metered_units+" 单位"+
    (task.last_charge?" · 最近一次预约 "+task.last_charge:""));
  if (task.review_note) note(parent,"审核意见 · "+task.review_note);
  if (task.assigned_provider) note(parent,"指定提供者 · "+task.assigned_provider.subject);
  if (task.provider) note(parent,"当前领取者 · "+task.provider.subject);
  if (task.lease_expires_at_tick) note(parent,"租约至 "+new Date(Number(task.lease_expires_at_tick)*1000).toLocaleString());
  if (task.readings) {
    const kind={world:"运行状态",world_definition:"开局与明确编辑",world_draft:"作品草稿"}[task.world_boundary.resource.kind];
    const frame=panel(parent,kind+"读数 · r"+task.world_boundary.revision,true);
    note(frame,task.readings.view==="author"?"作者视角":"参与者视角");
    for (const [name,source] of Object.entries(task.readings.ports))
      note(frame,name+" ← "+(source==="time"?"世界时间":source==="revision"?"世界修订":
        "对象 #"+source.entity_id+" · 属性 "+source.field_id)+" · "+JSON.stringify(task.input[name]));
  }
  if (Object.hasOwn(task,"input")) el(panel(parent,"任务输入",true),"pre",JSON.stringify(task.input,null,2));
  if (task.result) {
    el(panel(parent,"已接收的结果",true),"pre",JSON.stringify(task.result.value,null,2));
    const handler=sendToCreator(app,task);
    if (handler) button(parent,"送到创作面板",handler);
  }
  const update=async(name,args)=>{
    const response=await app.invoke(name,{model_task:ref,...args});
    if (response.active_lease_token) app.leases.set(key,response.active_lease_token);
    else app.leases.delete(key);
    await app.jobs(ref);
  };
  if (task.requester_is_caller && task.eligible_providers && app.services.has("reassign_model_task")) {
    const form=panel(parent,"改派提供者 · 修订 "+task.revision);
    const order=task.eligible_providers;
    const pick=field(form,"下一位领取者",task.assigned_provider?.subject||"",[["","任一获准的提供者"],
      ...order.map(person=>[person.subject,person.subject])]);
    note(form,"确认后结束当前租约。原任务、输入、预算和作品修订不变。");
    app.action(form,"确认改派","reassign_model_task",()=>{
      const provider=order.find(person=>person.subject===pick.value);
      if (pick.value && !provider) throw Error("请选择有效提供者。");
      return update("reassign_model_task",{expected_revision:task.revision,...(provider?{provider}:{open:true})});
    });
  }
  if (task.candidate) {
    el(panel(parent,"待审候选",true),"pre",JSON.stringify(task.candidate.value,null,2));
    if (task.requester_is_caller) {
      const noteField=field(parent,"审核意见");
      const actions=line(parent);
      for (const [decision,text] of [["accept","接收"],["revise","退回修改"],["reject","拒绝"]])
        app.action(actions,text,"review_model_result",()=>update("review_model_result",
          {candidate_id:task.candidate_id,decision,note:noteField.value.trim()}),decision==="accept");
    }
  }
  if (task.can_claim || (task.status==="claimed" && task.held_by_caller && held)) {
    const duration=field(parent,"租期 · 秒",300);
    duration.type="number";
    duration.min="1";
    const seconds=()=>{
      if (!Number.isSafeInteger(duration.valueAsNumber) || duration.valueAsNumber<=0) throw Error("请输入正整数秒数。");
      return duration.valueAsNumber;
    };
    if (task.can_claim) app.action(parent,"领取任务","claim_model_task",()=>update("claim_model_task",
      {provider_capability:task.capability_id,lease_seconds:seconds()}),true);
    else {
      const buttons=line(parent);
      app.action(buttons,"续租","update_model_lease",()=>update("update_model_lease",
        {command:"renew",lease_seconds:seconds(),lease_token:held}));
      app.action(buttons,"归还","update_model_lease",()=>update("update_model_lease",{command:"release",lease_token:held}));
      const external=task.model_ref.resource.kind==="provider_contract";
      if (external && contract) el(panel(parent,"结果格式"),"pre",JSON.stringify(contract.output_schema,null,2));
      const candidate=external && contract?schemaInput(parent,"候选内容",contract.output_schema):null;
      const scalar=task.format==="worldloom_scalar";
      const answer=candidate?null:scalar?scalarField(parent,"计算结果"):field(parent,external?"候选 JSON":"计算结果","",external?"code":null);
      if (!external) app.action(parent,"用登记制品计算并提交","submit_model_result",()=>update("submit_model_result",
        {expected_model:task.model_ref,lease_token:held,evaluate:true}));
      app.action(parent,external?"提交候选":"提交计算结果","submit_model_result",()=>update("submit_model_result",
        {expected_model:task.model_ref,lease_token:held,result:{schema:app.services.schemas.value,
          value:candidate?candidate():external?parseProposal(answer.value):scalar?answer():typedInteger(answer.value,"计算结果")}}),true);
    }
  } else if (task.status==="claimed" && task.held_by_caller) note(parent,"请在领取任务的会话中提交结果或归还租约。");
  if (task.requester_is_caller && ["open","claimed"].includes(task.status))
    app.action(parent,"取消申请","cancel_model_task",()=>{
      if (window.confirm("取消此计算申请并结束现有租约？")) return update("cancel_model_task",{});
    });
}

function typeDeclaration(app,parent,versions,previous) {
  const form=panel(parent,previous?"从此版本派生":"新建对象类型",!versions.length);
  const previousRef=previous?.reference,old=previous?.definition.content.value;
  const name=field(form,"名称",previous?.class_name);
  name.maxLength=48;
  const id=field(form,"类型标识",previousRef?.resource.id);
  let next=1;
  if (previousRef) {
    try {next=nextVersion(previousRef.version,versions.filter(v=>v.reference.resource.id===previousRef.resource.id)
      .map(v=>v.reference.version));} catch {next="";}
  }
  const version=field(form,"版本",next);
  const ancestors=stack(form);
  const choices=versions.map((v,i)=>[String(i),v.class_name+" @"+v.reference.version+" · "+v.reference.resource.id]);
  const index=ref=>String(versions.findIndex(v=>v.reference.content_id===ref?.content_id &&
    v.reference.version===ref?.version && v.reference.resource.id===ref?.resource.id));
  const dependencies=previous?.definition.dependencies || [];
  const base=field(ancestors,"父类",index(dependencies.find(d=>d.role==="parent")?.reference),[["-1","独立类型"],...choices]);
  const traits=stack(ancestors);
  const addTrait=prior=>{
    const wrapper=line(traits);
    const pick=field(wrapper,"特征",index(prior),[["-1","选择特征"],...choices]);
    wrapper.value=()=>pick.value;
    button(wrapper,"移除",()=>wrapper.remove());
  };
  for (const d of dependencies) if (d.role==="trait") addTrait(d.reference);
  if (versions.length) button(ancestors,"＋ 混入特征",()=>addTrait());
  const declarations=stack(form);
  const add=(source={})=>{
    const row=el(declarations,"section",null,"extension-case");
    const header=el(row,"div",null,"extension-ports");
    const component=field(header,"组件",source.component);
    const property=field(header,"属性",source.id);
    const kind=field(row,"存储类型",source.type,[["integer","整数"],["number","小数"],["boolean","开关"],["string","文字"]]);
    const unit=field(row,"单位",source.unit);
    unit.maxLength=24;
    const value=field(row,"默认值",source.default);
    const flag=field(row,"默认开关",String(source.default??false),[["false","关闭"],["true","开启"]]);
    const minmax=el(row,"div",null,"extension-ports");
    const min=field(minmax,"下限",source.min),max=field(minmax,"上限",source.max);
    const limits=field(row,"允许值 · 可选 JSON 数组",source.allowed?JSON.stringify(source.allowed):"");
    const inherit=field(row,"沿用上游默认值",null);
    inherit.type="checkbox";
    inherit.checked=Boolean(old?.inherit_defaults?.some(f=>f.component===source.component && f.id===source.id));
    const numeric=()=>kind.value==="integer" || kind.value==="number";
    kind.onchange=()=>{
      unit.parentElement.hidden=minmax.hidden=!numeric();
      value.parentElement.hidden=kind.value==="boolean";
      flag.parentElement.hidden=kind.value!=="boolean";
      value.type=numeric()?"number":"text";
      for (const n of [min,max,value]) n.step=kind.value==="integer"?"1":"any";
      min.type=max.type="number";
    };
    kind.onchange();
    row.read=()=>{
      const item={component:component.value.trim(),id:property.value.trim(),type:kind.value,unit:numeric()?unit.value.trim():""};
      if (!item.component || !item.id) throw Error("请填写组件和属性标识。");
      const number=f=>{
        const n=f.valueAsNumber;
        if (!Number.isFinite(n) || !f.validity.valid || (Number.isInteger(n)&&!Number.isSafeInteger(n)))
          throw Error(item.id+" 需要有效的数值。");
        return n;
      };
      item.default=numeric()?number(value):kind.value==="boolean"?flag.value==="true":value.value;
      if (numeric() && min.value!=="") item.min=number(min);
      if (numeric() && max.value!=="") item.max=number(max);
      if (limits.value.trim()) {
        item.allowed=parseProposal(limits.value);
        if (!Array.isArray(item.allowed)) throw Error("允许值需要 JSON 数组。");
      }
      return {item,inherit:inherit.checked};
    };
    button(row,"移除声明",()=>row.remove());
  };
  for (const property of old?.fields||[]) add(property);
  if (!previous) add();
  button(form,"＋ 声明属性",()=>add());
  app.action(form,"登记类型版本","create_class_revision",async()=>{
    const spec={class_id:id.value.trim(),class_name:name.value.trim(),version:version.value.trim(),
      parents:[],fields:[],inherit_defaults:[]};
    if (!spec.class_id || !spec.class_name || !spec.version) throw Error("请填写名称、类型标识和版本。");
    if (base.value!=="-1") spec.parents.push({role:"parent",reference:versions[Number(base.value)].reference});
    for (const row of traits.children) {
      const item=versions[Number(row.value())];
      if (!item) throw Error("请选定特征版本。");
      spec.parents.push({role:"trait",reference:item.reference});
    }
    for (const row of declarations.children) {
      const {item,inherit}=row.read();
      spec.fields.push(item);
      if (inherit) spec.inherit_defaults.push({component:item.component,id:item.id});
    }
    const created=await app.invoke("create_class_revision",spec);
    await app.refreshCatalog();
    await app.types(created.reference);
  },true);
}

function showClass(list,entry) {
  const {definition,reference}=entry;
  const body=definition.content.value;
  el(list,"strong",entry.class_name+" @"+reference.version);
  note(list,reference.resource.id+" · "+reference.content_id);
  if (body.mro.length) {
    const ancestors=panel(list,"继承顺序");
    for (const parent of body.mro) el(ancestors,"code",parent.resource.id+" @"+parent.version);
  }
  const fields=panel(list,"生效属性 · "+body.effective_fields.length,true);
  for (const f of body.effective_fields) {
    const row=stack(fields);
    el(row,"strong",f.component+"."+f.id);
    note(row,[f.type,"默认值 "+JSON.stringify(f.default),f.unit,f.source==="self"?"本类型":
      f.source.resource.id+" @"+f.source.version].filter(Boolean).join(" · "));
    if (f.allowed) note(row,"允许 "+f.allowed.map(v=>JSON.stringify(v)).join("、"));
    if (f.min!=null || f.max!=null) note(row,"范围 "+(f.min??"−∞")+" 至 "+(f.max??"+∞"));
  }
}

class Workshop {
  constructor(parent,context,signal,openModels,services) {
    Object.assign(this,{parent,context,signal,openModels,services});
    this.pending=new Map();
    if (!leaseBooks.has(context.session)) leaseBooks.set(context.session,new Map());
    this.leases=leaseBooks.get(context.session);
    this.scope=services.project;
    this.unsaved=false;
    this.catalog=()=>this.registered || context.catalog.computation?.registered || [];
    this.tabs=line(parent);
    this.message=el(parent,"output",null,"input-error");
    this.message.setAttribute("role","status");
    this.body=stack(parent);
  }
  async invoke(name,input) {
    const signature=JSON.stringify([name,this.scope.scope,input]);
    const key=this.pending.get(signature) || requestID();
    this.pending.set(signature,key);
    try {
      const data=await this.services.call(name,input,this.scope,key);
      this.pending.delete(signature);
      return data;
    } catch (error) {
      if (error.details) this.pending.delete(signature);
      throw error;
    }
  }
  action(parent,label,required,fn,accent) {
    if (required && !this.services.has(required,["list_classes","list_extensions","list_model_tasks"].includes(required)?null:this.scope)) return null;
    return button(parent,label,()=>this.run(fn),accent);
  }
  async run(fn) {
    if (this.busy || this.signal.aborted) return;
    this.busy=true;
    this.message.textContent="";
    this.body.inert=this.tabs.inert=true;
    this.parent.setAttribute("aria-busy","true");
    try {await fn();}
    catch (error) {if (!this.signal.aborted) this.message.textContent=error.message;}
    finally {
      this.busy=false;
      this.body.inert=this.tabs.inert=false;
      this.parent.removeAttribute("aria-busy");
    }
  }
  async refreshCatalog() {
    if (!this.context.session.user?.workspace) return this.context.catalog.loadCatalog();
    if (!this.context.session.user?.project_actions?.includes("capability:list")) return;
    const resource=await mcpRpc("resources/read",{uri:"worldloom://studio/models"},{signal:this.signal});
    this.registered=parseProposal(resource.contents[0].text);
  }
  async begin(fromTask) {
    this.fromTask=fromTask;
    if (this.context.session.user?.workspace) await this.refreshCatalog();
    const available=this.services.has("list_extensions");
    const jobs=this.services.has("list_model_tasks");
    const classes=this.services.has("list_classes");
    this.action(this.tabs,"扩展版本","list_extensions",()=>this.extensions());
    this.action(this.tabs,"对象类型","list_classes",()=>this.types());
    this.action(this.tabs,"计算任务","list_model_tasks",()=>this.jobs());
    this.action(this.tabs,"刷新",null,async()=>{
      if (!this.leave()) return;
      const key=this.scope?.world_key;
      this.services=await openWorkbench(this.signal);
      this.scope=this.services.scopes.find(s=>s.world_key===key) || this.services.project;
      await this.refreshCatalog();
      await (this.page==="jobs"?this.jobs():this.page==="types"?this.types():this.extensions());
    });
    if (available) await this.extensions();
    else if (classes) await this.types();
    else if (jobs) await this.jobs();
    else note(this.body,"当前身份未获扩展或计算任务权限。");
  }
  leave() {
    if (this.unsaved && !window.confirm("放弃未保存的扩展源码和参数修改？")) return false;
    this.unsaved=false;
    return true;
  }
  async types(ref) {
    if (!this.leave()) return;
    this.scope=this.services.project;
    this.page="types";
    const directory=await this.services.entries("list_classes",this.scope);
    const classes=this.context.catalog.classes || [];
    const versions=[];
    for (const row of directory) {
      const full=classes.find(entry=>entry.reference.content_id===row.reference.content_id &&
        entry.reference.version===row.reference.version && entry.reference.resource.id===row.reference.resource.id);
      versions.push(full || await this.services.call("get_class_revision",{reference:row.reference},this.scope));
    }
    this.body.replaceChildren();
    const manage=this.services.has("create_class_revision");
    if (manage) typeDeclaration(this,this.body,versions);
    if (!versions.length) return note(this.body,"登记后可以在新作品的对象表中直接选择类型。");
    const select=field(this.body,"已登记版本",null,versions.map((row,i)=>[i,
      row.class_name+" @"+row.reference.version+" · "+row.reference.resource.id]));
    const details=stack(this.body);
    const at=versions.findIndex(row=>ref && row.reference.content_id===ref.content_id && row.reference.version===ref.version);
    if (at>=0) select.selectedIndex=at;
    select.onchange=()=>{
      const record=versions[select.selectedIndex];
      details.replaceChildren();
      showClass(details,record);
      if (manage) typeDeclaration(this,details,versions,record);
    };
    select.onchange();
  }
  async directory(type,ref,prior) {
    if (!this.leave()) return;
    const jobs=type==="jobs",changed=this.page!==type;
    this.page=type;
    const candidates=this.services.scopesFor(jobs?"list_model_tasks":"list_extensions");
    if (changed) this.scope=jobs ? candidates.find(s=>s.world_key===this.context.session.key) || candidates[0] : this.services.project;
    if (!this.scope || !candidates.includes(this.scope)) this.scope=candidates[0];
    if (!this.scope) {
      this.body.replaceChildren();
      note(this.body,"请先打开一个可以参与计算的世界。");
      return;
    }
    const list=await this.services.entries(jobs?"list_model_tasks":"list_extensions",this.scope);
    const area=document.createDocumentFragment();
    const choose=field(area,"作用范围",this.scope.world_key || "",candidates.map(s=>[s.world_key||"",s.title+(s.world_key?" · "+s.world_key:"")]));
    choose.onchange=()=>this.run(async()=>{
      const previous=this.scope;
      if (!this.leave()) {choose.value=previous.world_key || "";return;}
      this.scope=candidates.find(s=>(s.world_key||"")===choose.value);
      try {await this.directory(type);} catch(error) {this.scope=previous;choose.value=previous.world_key || "";throw error;}
    });
    if (jobs) {
      this.contracts=this.services.has("list_provider_contracts",this.scope)?
        await this.services.entries("list_provider_contracts",this.scope):[];
      providerContracts(this,area,this.contracts);
      if (this.services.has("request_model_task",this.scope) && (!this.scope.world_key || this.scope.revision)) await taskCreator(this,area,this.contracts);
    }
    if (!jobs && this.services.has("create_extension",this.scope)) {
      declaration(this,area);
      sourceChoices(this,area);
    }
    const options=list.map(t=>[t.task_ref.id,[t.capability_id+" @"+(t.version || t.model_ref.version),status(t.status),t.task_ref.id].join(" · ")]);
    if (options.length) {
      const picker=field(area,jobs?"任务":"版本",ref?.id,options);
      if (!picker.value) picker.selectedIndex=0;
      let last=picker.value;
      const view=stack(area);
      const load=async(value)=>{
        const target=list.find(t=>t.task_ref.id===picker.value)?.task_ref;
        if (!target) return;
        const task=await this.services.call(jobs?"get_model_task":"get_extension",
          jobs?{model_task:target}:{extension_task:target},this.scope);
        last=picker.value;
        view.replaceChildren();
        if (jobs) jobDetails(this,view,task);
        else extensionDetails(this,view,task,value);
      };
      picker.onchange=()=>this.run(async()=>{
        if (!this.leave()) {picker.value=last;return;}
        try {await load();} catch(error) {picker.value=last;throw error;}
      });
      await load(prior);
    } else note(area,jobs?"当前范围没有待处理的任务。":"当前范围还没有扩展。");
    this.body.replaceChildren(area);
  }
  extensions(ref,prior) {return this.directory("extensions",ref,prior);}
  jobs(ref) {return this.directory("jobs",ref);}
}

export async function modelWorkshop(parent,context,signal,openModels,fromTask) {
  const services=await openWorkbench(signal);
  if (signal.aborted) return;
  const card=el(parent,"section",null,"tool-block mcp-console extension-workshop");
  const app=new Workshop(card,context,signal,openModels,services);
  await app.run(()=>app.begin(fromTask));
}
