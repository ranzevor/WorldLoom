import {pointLayers} from "/play/application.js";
import {memoryChoices} from "/play/probe-editor.js";
import {PortSheet} from "./port-contract.js";
import {probeEditor,goalBindings} from "/play/probe-editor.js";
import {ActionInputs} from "/play/action-inputs.js";
import {roleMetrics} from "/play/role-metrics.js";
import {showCoordination,stepTitle} from "/play/blueprint-agent.js";
import {showPairing,showPool} from "./population.js";
import {relationMetrics} from "./computation-graph.js";
import {showAdaptation} from "./adaptation.js";
import {browseWorld} from "./world-browser.js";
import {accessDesk} from "./access.js";
import {connectionDesk} from "./connections.js";
import {showResponse} from "./response.js";
import {taskDesk} from "./tasks.js";
import {policyDesk} from "./policies.js";
import {executionDesk} from "./execution.js";
import {applicationDesk} from "./applications.js";
import {versions} from "./versions.js";
import {modelWorkshop} from "./model-workshop.js";
import {apiGet,creatorTool} from "./api.js";
import {parseProposal} from "./authoring-tools.js";
import {worldReader,openWorkbench} from "./mcp-console.js";
import {creationDesk} from "./creation-desk.js";

const $=id=>document.getElementById(id);
const tools=[
  ["branches","世界与分支","选择运行中的分支","M6 8v8m0 0c0-5 12-1 12-8M6 8a2.5 2.5 0 1 0 0-5 2.5 2.5 0 0 0 0 5Zm0 13a2.5 2.5 0 1 0 0-5 2.5 2.5 0 0 0 0 5ZM18 8a2.5 2.5 0 1 0 0-5 2.5 2.5 0 0 0 0 5Z"],
  ["tasks","创作任务","编排工具、执行任务与接手结果","M9 6h11M9 12h11M9 18h11M3 5l1 1 2-2M3 11l1 1 2-2M3 17l1 1 2-2"],
  ["versions","作品版本","创建分支、合并草稿与选择发行版","M6 6v12m0-7h8a4 4 0 0 0 4-4V6M3 4h6v4H3zM15 2h6v4h-6zM3 18h6v4H3z"],
  ["read","世界查询","按属性和关系筛选，汇总完整结果","M3 4h13v13H3zM3 9h13m-8-5v13m7-2 6 6m-1-8a5 5 0 1 1-10 0 5 5 0 1 1 10 0"],
  ["events","演化记录","追溯法则、计算和关系变化","M4 4v16m4-13h12M8 12h9M8 17h6M2 7h4M2 12h4M2 17h4"],
  ["relations","对象关系","查看对象之间的关联","M7 6l10 2M6 8l4 9m3 0 5-6M5 8a2.5 2.5 0 1 0 0-5 2.5 2.5 0 0 0 0 5ZM19 11a2.5 2.5 0 1 0 0-5 2.5 2.5 0 0 0 0 5Zm-8 10a2.5 2.5 0 1 0 0-5 2.5 2.5 0 0 0 0 5Z"],
  ["layers","空间场","查看图层、坐标和空间范围","m3 7 9-4 9 4-9 4zM3 12l9 4 9-4M3 17l9 4 9-4"],
  ["rehearsal","角色行动","切换视角，编排行动和队友决策","M3 20v-2a5 5 0 0 1 5-5h3a5 5 0 0 1 5 5v2M9 3a4 4 0 1 0 0 8 4 4 0 1 0 0-8M17 4l5 4-5 4z"],
  ["cognition","角色认知","查看角色的信念和记忆","M12 4a9 9 0 0 1 9 9v4h-4v4H6v-5a8 8 0 0 1 6-12Zm-3 6h6m-6 3h3"],
  ["catalog","能力目录","按实例、端口和版本查看可用能力","M3 4h7v7H3zM14 4h7v7h-7zM3 15h7v5H3zM14 15h7v5h-7z"],
  ["models","模型","查找可复用的计算模型","m12 2 9 5v10l-9 5-9-5V7zM3 7l9 5 9-5M12 12v10"],
  ["extensions","扩展开发","编辑类型、连接模型与处理计算任务","m8 6-6 6 6 6m8-12 6 6-6 6M14 3l-4 18"],
  ["connections","世界连接","跨世界交换、外部记录和双向操作","M3 8h15l-4-4M21 16H6l4 4"],
  ["applications","应用与订阅","管理对象控制、应用依赖和订阅进度","M4 3h16v12H4zm4 17h8m-4-5v5M7 7h5m-5 4h9"],
  ["execution","运行与预算","设置推进条件、分配额度和读取计量回执","M12 3a9 9 0 1 0 9 9M12 7v5l4 2M16 3h5v5M14 10l7-7"],
  ["policies","采用策略","设置采用规则、审阅和撤回变更","M12 2 3 6v5c0 5 5 9 9 11 4-2 9-6 9-11V6zM8 12l3 3 5-6"],
  ["members","协作成员","分配职责、权限和可访问的实例","M15 20v-2a5 5 0 0 0-5-5H8a5 5 0 0 0-5 5v2M13 7a4 4 0 1 1-8 0 4 4 0 1 1 8 0M19 6v8m-4-4h8"],
  ["mcp","MCP 接入","调用工具，查阅资源与接入配置","M8 4v6m8-6v6M6 10h12v2a6 6 0 0 1-12 0zM12 18v4"],
];

function append(parent,tag,text,cls) {
  const el=document.createElement(tag);
  if(text!=null)el.textContent=text;
  if(cls)el.className=cls;
  parent.append(el);
  return el;
}

function section(parent,title) {
  const area=append(parent,"section",null,"tool-block");
  append(area,"h3",title);
  return area;
}

function row(parent,title,detail) {
  const el=append(parent,"div",null,"data-line");
  append(el,"strong",title);
  if(detail)append(el,"span",detail,"wl-hint");
  return el;
}

function empty(parent,text) {
  append(parent,"p",text,"wl-hint");
}

function searchable(parent,entries,label,render) {
  const input=append(parent,"input");
  input.type="search";
  input.placeholder=label;
  input.setAttribute("aria-label",label);
  const list=append(parent,"div",null,"tool-stack");
  function filter() {
    const query=input.value.trim().toLowerCase();
    list.replaceChildren();
    for(const item of entries)if(!query || item.search.toLowerCase().includes(query))render(list,item);
    if(!list.childElementCount)empty(list,"没有匹配的结果。");
  }
  input.oninput=filter;
  filter();
}

function calculator(parent,ports,reference,signal,scalar=!reference.artifact) {
  const panel=append(parent,"details",null,"mcp-console");
  append(panel,"summary","按端口求值");
  const table=append(panel,"div",null,"tool-stack");
  const fields=ports.map(name=>{
    const field=append(append(table,"label",name),"input");
    field.spellcheck=false;
    field.placeholder=!scalar?"十进制整数":"数字、true、false 或带双引号的文字";
    return [name,field];
  });
  const submit=append(table,"button","计算","btn");
  submit.type="button";
  const response=append(table,"output");
  const reset=()=>{response.replaceChildren();};
  for (const [,field] of fields) field.oninput=reset;
  submit.onclick=async()=>{
    submit.disabled=true;
    try {
      const args=Object.fromEntries(fields.map(([key,field])=>{
        const text=field.value.trim();
        if (!text) throw Error("请填写 "+key);
        if (!scalar) {
          if (!/^-?(0|[1-9][0-9]*)$/.test(text)) throw Error(key+" 需要十进制整数。");
          return [key,text];
        }
        const value=parseProposal(text);
        if (!["boolean","number","string"].includes(typeof value)) throw Error(key+" 需要标量。");
        return [key,value];
      }));
      const signature=fields.map(([,field])=>field.value);
      response.textContent="计算中…";
      const result=await creatorTool("compose",{op:"calculate",...reference,arguments:args},{signal});
      if (signature.some((value,i)=>fields[i][1].value!==value)) return reset();
      response.className="";
      response.textContent=result.type==="i64"?result.value:JSON.stringify(result.value);
    } catch (error) {
      response.className="input-error";
      response.textContent=error.message;
    } finally {submit.disabled=false;}
  };
}

function compatibilityForm(card,entry,session,api,context,signal) {
  const box=append(card,"details",null,"tool-record mcp-console");
  append(box,"summary","比较使用要求");
  box.ontoggle=()=>{
    if (!box.open || box.dataset.ready) return;
    box.dataset.ready="true";
    const form=append(box,"div",null,"tool-stack");
    const value=(name,placeholder="",text=false)=>{
      const node=append(append(form,"label",name),text?"textarea":"input");
      node.placeholder=placeholder;
      if (text) {node.rows=3;node.spellcheck=false;}
      return node;
    };
    const check=name=>{
      const line=append(form,"label",null,"gp-toggle");
      const control=append(line,"input");
      control.type="checkbox";
      line.append(name);
      return control;
    };
    const {reference,execution,combination}=entry;
    const data=combination.value,category=execution.value;
    const adopted=check("仅使用当前实例已采用的内容");
    let ports,config,output,dependencies,destination,bindings,signature;
    if (Array.isArray(data.inputs)) {
      ports=value("调用方端口顺序","按名称用逗号分隔");
      ports.value=data.inputs.join(", ");
      if (data.contract || ["model","semantics"].includes(category)) {
        signature=new PortSheet(form,()=>data.inputs,{contract:data.contract},"比较端口语义、单位与数值范围");
        if (data.contract) empty(form,"已填入提供方的声明。请按调用方的实际要求修改后比较。");
      }
    }
    if (entry.dependencies.length) dependencies=check("固定当前依赖的确切版本");
    if (category==="package") config=value("实例参数 · 可选","JSON 对象",true);
    if (category==="provider") {
      config=value("请求内容 · 可选","JSON",true);
      output=value("可处理的结果 · 可选","JSON",true);
    }
    if (["model","semantics"].includes(category) && data.profile && (session.world_key || context.composer?.result?.proposal)) {
      const constraint=category==="semantics";
      destination=check("判断能否接入"+(session.world_key?"所选实例的开局":"当前作品"));
      bindings=value(constraint?"语义约束":"目标对象与属性",
        constraint?"填写 id、phase、scope、message 和 inputs":"填写 entity、field 和可选的 inputs，支持名称",true);
      bindings.parentElement.hidden=true;
      destination.onchange=()=>{bindings.parentElement.hidden=!destination.checked;};
    }
    const isolated=check("要求隔离执行进程");
    const sandbox=check("要求受控内存");
    const custom=value("其他要求 · 可选","按需填写 mapping、properties 等 JSON 属性",true);
    const submit=append(form,"button","比较此版本","btn");
    const result=append(form,"div",null,"tool-stack");
    let serial=0;
    form.oninput=()=>{++serial;result.replaceChildren();submit.disabled=false;};
    submit.onclick=async()=>{
      const stamp=++serial;
      submit.disabled=true;
      result.replaceChildren();
      try {
        const requirements=custom.value.trim()?parseProposal(custom.value):{};
        if (!requirements || Array.isArray(requirements) || typeof requirements!=="object") throw Error("使用要求需要 JSON 对象。");
        if (signature?.enabled.checked) Object.assign(requirements,signature.read());
        if (ports) requirements.ports=ports.value.split(/[,，]/).map(s=>s.trim()).filter(Boolean);
        if (dependencies?.checked) requirements.dependencies=entry.dependencies;
        if (adopted.checked) requirements.availability="adopted";
        if (config?.value.trim()) requirements[category==="package"?"parameters":"task_input"]=parseProposal(config.value);
        if (output?.value.trim()) requirements.task_output=parseProposal(output.value);
        if (destination?.checked) {
          if (session.world_key) requirements.source={world_key:session.world_key};
          else {
            const active=context.composer;
            if (active?.busy || active?.form?.unfinished || !active?.result) throw Error("请先结束当前作品的编辑。");
            requirements.source={proposal:active.form.read()};
          }
          requirements[category==="semantics"?"constraint":"goal"]=parseProposal(bindings.value);
        }
        const report=await api.call("check_compatibility",{capability_id:reference.resource.id,reference,category,
          requirements,require_controlled_memory:sandbox.checked,require_process_fault_isolation:isolated.checked},session);
        if (stamp!==serial || signal.aborted) return;
        const scope={composition:"作品组合",execution_binding:"执行环境",declaration:"能力声明"};
        append(result,"strong",(scope[report.stage]||"目录版本")+" · "+
          (report.compatible?"符合当前要求":"有 "+report.missing_guarantees.length+" 项不符"));
        for (const item of report.findings) {
          const line=append(result,"div",null,item.met?"wl-hint":"input-error");
          line.append((item.met?"✓ ":"× ")+item.reason);
          if (!item.met && item.actual!==undefined) append(line,"pre",JSON.stringify(item.actual,null,2));
        }
        for (const change of report.bindings||[]) row(result,change.summary);
        const details=append(result,"details");
        append(details,"summary","判定范围与版本");
        append(details,"pre",JSON.stringify(report,null,2));
      } catch (error) {
        if (serial===stamp && !signal.aborted) append(result,"p",error.message,"input-error");
      } finally {if (stamp===serial) submit.disabled=false;}
    };
  };
}

async function capabilityCatalog(parent,context,signal,close) {
  const tools=await openWorkbench(signal);
  if (!tools.has("list_capabilities")) return empty(parent,"当前身份未获授权读取能力目录。");
  const box=section(parent,"发现能力");
  const types={model:"计算模型",property:"属性",category:"对象类别",rule:"行动",relation:"关系",space:"空间场",
    time:"时间",role:"参与角色",view:"表现视图",class:"类型",semantics:"核心语义",package:"世界包",
    provider:"提供者",extension:"扩展开发",authoring:"创作",relations:"关系语义",storage:"存储"};
  const stages={registered:"已登记",draft:"作品中",adopted:"世界已采用",disabled:"已停用",
    declared:"已声明",built:"已构建",tested:"已测试",updated:"已编辑",build_failed:"构建失败",test_failed:"测试失败"};
  const choose=(caption,items)=>{
    const field=append(append(box,"label",caption),"select");
    for (const [key,name] of items) field.add(new Option(name,key));
    return field;
  };
  const scope=choose("可见范围",tools.scopes.map((s,i)=>[i,s.world_key?s.title+" · "+s.world_key:"项目"]));
  const initial=tools.scopes.findIndex(s=>s.world_key===context.session.key);
  if (initial>=0) scope.value=String(initial);
  const category=choose("类别",[["","全部"],...Object.entries(types)]);
  const stage=choose("状态",[["","全部"],...Object.entries(stages)]);
  const ports=append(append(box,"label","需要的输入端口"),"input");
  ports.placeholder="输入端口名，用逗号分隔";
  const name=append(append(box,"label","能力标识"),"input");
  const version=append(append(box,"label","版本号或标签"),"input");
  const submit=append(box,"button","读取目录","btn btn-primary");
  const status=append(box,"p",null,"wl-hint");
  const entries=append(parent,"div",null,"tool-stack");
  const more=append(parent,"button","更多条目","btn");
  let cursor,serial=0;
  const inspect=(root,item,session)=>{
    const {reference:ref,execution,combination,availability,dependencies}=item;
    const category=execution.value,data=combination.value;
    const card=append(root,"details",null,"tool-record");
    append(card,"summary",ref.resource.id+" @"+ref.version+" · "+(stages[availability]||availability));
    empty(card,(types[category]||category)+(data.project?" · "+data.project:""));
    if (data.description||data.title) empty(card,data.description||data.title);
    if (data.inputs) row(card,"端口",data.inputs.join(" · "));
    for (const dep of data.native_extensions||[]) row(card,"原生扩展",dep.id+" @ "+dep.version);
    for (const dep of dependencies)
      row(card,dep.role+" · "+dep.reference.resource.id,dep.reference.version+" · "+dep.reference.content_id);
    if (data.definition) append(card,"pre",JSON.stringify(data.definition,null,2));
    if (tools.has("check_compatibility")) compatibilityForm(card,item,session,tools,context,signal);
    if (["model","semantics"].includes(category) && data.profile && tools.has("get_world_draft")) {
      const show=append(card,"button","读取这版模型","btn");
      show.onclick=async()=>{
        show.disabled=true;
        try {
          const page=await tools.call("list_capabilities",{categories:[category],content_id:ref.content_id,
            capability_id:ref.resource.id,version:ref.version,include_model:true,limit:8},session);
          const model=page.entries.find(e=>e.combination.value.model_spec)?.combination.value.model_spec;
          if (!model) throw Error("当前身份看不到这个模型的内容。");
          show.remove();
          if (model.response) showResponse(card,model);
          append(card,"pre",JSON.stringify(model,null,2));
          if (category==="model") {
            const viaWorld=availability==="adopted" && session.world_key;
            calculator(card,model.inputs,viaWorld?{world_key:session.world_key,content_id:ref.content_id}:{model_spec:model,native_extensions:data.native_extensions},signal);
            const owner=context.editor.active?context.editor:context.composer;
            if (owner?.result?.proposal?.kind==="blueprint" || context.editor.active) {
              const adopt=append(card,"button","连接到当前定义","btn btn-primary");
              adopt.onclick=()=>{
                if (owner.busy || owner.form?.unfinished) return empty(card,"请先完成手头的编辑。");
                const editor=owner.surface.computation;
                if (!editor.available || editor.dirty) return empty(card,"请先在计算图中结束当前绑定的编辑。");
                close();
                owner.openTask("models");
                if (!editor.panel.disabled && editor.scope?.fields.size) editor.edit(null,model);
              };
            }
          }
        } catch (error) {if (!signal.aborted) empty(card,error.message);show.disabled=false;}
      };
    }
    const details=append(card,"details");
    append(details,"summary","能力契约");
    append(details,"pre",JSON.stringify(item,null,2));
  };
  const load=async restart=>{
    const session=tools.scopes[Number(scope.value)];
    if (!session) return;
    const id=++serial;
    if (restart) {cursor=undefined;entries.replaceChildren();}
    more.hidden=true;
    submit.disabled=true;
    status.textContent="读取中…";
    try {
      const input={limit:48};
      if (cursor) input.cursor=cursor;
      if (category.value) input.categories=[category.value];
      if (stage.value) input.availability=stage.value;
      if (ports.value.trim()) input.ports=ports.value.trim().split(/[,，\s]+/);
      if (name.value.trim()) input.capability_id=name.value.trim();
      if (version.value.trim()) input.version=version.value.trim();
      const page=await tools.call("list_capabilities",input,session);
      if (signal.aborted || serial!==id) return;
      for (const item of page.entries) inspect(entries,item,session);
      cursor=page.next_cursor;
      more.hidden=!cursor;
      status.textContent="已列出 "+entries.childElementCount+" 项 · 目录修订 "+page.catalog.revision;
    } catch (error) {
      if (!signal.aborted && serial===id) status.textContent=error.message;
    } finally {if (serial===id) submit.disabled=false;}
  };
  box.oninput=()=>{++serial;submit.disabled=false;more.hidden=true;status.textContent="条件有变化，读取目录以更新。";};
  submit.onclick=()=>load(true);
  more.onclick=()=>load(false);
  await load(true);
}

function compareBoundaries(parent,read,signal) {
  const block=section(parent,"对比世界状态");
  const controls=append(block,"div",null,"compose-line");
  const from=append(append(controls,"label","从存档"),"select");
  const to=append(append(controls,"label","到"),"select");
  const rowTools=append(block,"div",null,"compose-line");
  const refresh=append(rowTools,"button","更新存档目录","btn");
  const run=append(rowTools,"button","对比变化","btn btn-primary");
  const status=append(block,"div",null,"wl-hint");
  status.setAttribute("role","status");
  const list=append(block,"div",null,"tool-stack");
  const more=append(block,"button","读取更多变化","btn");
  let epoch=0,next,revision;
  const render=value=>value==null?"∅":JSON.stringify(value);
  const reset=()=>{
    epoch++;
    next=undefined;
    revision="0";
    list.replaceChildren();
    more.hidden=true;
    run.disabled=!from.value || from.value===to.value;
  };
  const catalog=async()=>{
    reset();
    const stamp=epoch;
    refresh.disabled=run.disabled=true;
    status.textContent="正在读取存档…";
    try {
      const records=[];
      let cursor,boundary="0";
      do {
        const page=await read("checkpoints",{limit:128,...(cursor?{cursor}:{})},boundary);
        if (epoch!==stamp || signal.aborted) return;
        records.push(...page.checkpoints);
        boundary=page.revision;
        cursor=page.next_cursor;
      } while (cursor);
      const option=ck=>new Option((ck.label||ck.checkpoint_id)+" · t "+ck.world_time+" · r"+ck.revision,ck.checkpoint_id);
      const selected=[from.value,to.value];
      from.replaceChildren(...records.map(option));
      to.replaceChildren(new Option("当前世界",""),...records.map(option));
      for (const [i,select] of [from,to].entries())
        if (records.some(item=>item.checkpoint_id===selected[i])) select.value=selected[i];
      status.textContent=records.length?"可选 "+records.length+" 份存档。":"此分支还没有存档。";
    } catch(error) {if (!signal.aborted) status.textContent=error.message;}
    finally {
      refresh.disabled=false;
      run.disabled=!from.value || from.value===to.value;
    }
  };
  const load=async fresh=>{
    if (fresh) reset();
    const stamp=epoch;
    more.disabled=run.disabled=true;
    try {
      const result=await read("compare",{limit:48,from_checkpoint:from.value,...(to.value?{checkpoint_id:to.value}:{}),
        ...(next?{cursor:next}:{})},revision);
      if (stamp!==epoch || signal.aborted) return;
      revision=result.revision;
      next=result.next_cursor;
      if (fresh) {
        status.textContent="世界时间 "+result.from.world_time+" → "+result.world_time+
          " · r"+result.from.revision+" → r"+result.revision;
        if (result.before_pending.length || result.after_pending.length) {
          const pending=append(list,"details",null,"tool-record");
          append(pending,"summary","未决行动 "+result.before_pending.length+" → "+result.after_pending.length);
          const after=new Map(result.after_pending.map(a=>[a.action_id,a]));
          const before=new Map(result.before_pending.map(a=>[a.action_id,a]));
          const state=a=>a?"剩余 "+a.remaining+" · "+a.state:"无";
          for (const id of new Set([...before.keys(),...after.keys()])) {
            const a=before.get(id),b=after.get(id);
            row(pending,"#"+id+" · "+(a||b).title,state(a)+" → "+state(b));
          }
        }
      }
      for (const change of result.differences) {
        if (change.kind==="field") row(list,(change.name||"#"+change.entity_id)+" · "+
          (change.label||"属性 "+change.field_id),render(change.before)+" → "+render(change.after));
        else if (change.kind==="object") {
          const label=(value,retired)=>value==null?"无":value+(retired?" · 已退出":"");
          row(list,"对象 #"+change.entity_id,label(change.before,change.before_retired)+" → "+label(change.after,change.after_retired));
        } else {
          const link=append(list,"details",null,"tool-record");
          append(link,"summary","关系 #"+change.relation_id+" · "+(!change.before?"建立":!change.after?"结束":"更新"));
          for (const value of [change.before,change.after]) if (value) {
            row(link,value.attributes["1"]||"关系类型 "+value.type_id,value.endpoints.map(e=>"#"+e.entity_id).join(" → "));
            append(link,"pre",JSON.stringify(value.attributes,null,2));
          }
        }
      }
      if (!list.childElementCount) empty(list,"两端的对象、属性与关系相同。");
      more.hidden=!next;
    } catch (error) {if (!signal.aborted) status.textContent=error.message;}
    finally {
      more.disabled=false;
      run.disabled=!from.value || from.value===to.value;
    }
  };
  from.onchange=to.onchange=reset;
  run.onclick=()=>load(true);
  more.onclick=()=>load(false);
  refresh.onclick=catalog;
  catalog();
}

async function worldEvents(container,worldKey,signal,inTrial,open) {
  const line=append(container,"div",null,"compose-line");
  const choose=append(line,"select");
  choose.setAttribute("aria-label","演化记录来源");
  for (const [value,title] of [["live","原世界"],["trial","独立试运行"]]) {
    const option=append(choose,"option",title);
    option.value=value;
  }
  choose.value=inTrial?"trial":"live";
  const status=append(line,"span","","wl-hint");
  const parent=append(container,"div",null,"tool-stack");
  let session;
  const select=async()=>{
    session?.abort();
    session=new AbortController();
    const active=session.signal,trial=choose.value==="trial";
    status.textContent="读取中…";
    parent.replaceChildren();
    try {
      const read=trial?await trialEvents(worldKey,active,status):await worldReader(worldKey,active);
      if (active.aborted) return;
      if (!trial) {
        status.textContent="";
        compareBoundaries(parent,read,active);
      }
      await eventLog(parent,read,active,trial,open,worldKey);
    } catch(error) {
      if (!active.aborted) status.textContent=error.message;
    }
  };
  signal.addEventListener("abort",()=>session?.abort(),{once:true});
  choose.onchange=select;
  await select();
}

async function trialEvents(worldKey,signal,status) {
  let head;
  const open=async()=>{
    head=await creatorTool("trial",{op:"open",detail:"summary",world_key:worldKey},{signal});
    if (head.mode!=="trial") throw Error("在画布中编辑世界或推进试运行后，可在这里查看演化记录。");
    if (!signal.aborted) status.textContent="试运行草稿 r"+head.revision;
  };
  return async(op,params,revision)=>{
    if (!head || (op==="events" && revision==="0")) await open();
    const answer=await creatorTool("trial",{op:"observe",world_key:worldKey,
      draft_id:head.draft_id,expected_revision:head.revision,query:{op,...params}},{signal});
    if (revision && revision!=="0" && String(answer.revision)!==String(revision))
      throw Error("试运行已推进，请刷新记录。");
    return answer;
  };
}

const participationSource={player:"玩家",companion:"队友",takeover:"接管",autonomous:"自主角色"};

function decisionShelf(parent,open,read,signal) {
  const basket=append(parent,"div",null,"tool-stack decision-sequence");
  const title=append(basket,"strong");
  const rows=append(basket,"ol");
  const actions=append(basket,"div",null,"compose-line");
  const play=append(actions,"button","在当前开局编排行动","btn btn-primary");
  const clear=append(actions,"button","清空选择","wl-text-btn");
  const note=append(basket,"output");
  const selected=new Map(),triggers=new Map();
  const sorted=()=>[...selected.values()].sort((a,b)=>{
    const x=BigInt(a.event.revision),y=BigInt(b.event.revision);
    return x===y?0:x<y?-1:1;
  });
  const refresh=()=>{
    basket.hidden=!selected.size;
    title.textContent="已选 "+selected.size+" 项角色行动";
    rows.replaceChildren();
    for (const entry of sorted()) {
      const {event}=entry;
      const row=append(rows,"li");
      append(row,"span","r"+event.revision+" · "+event.participation.title+" · "+event.rule_title);
      const remove=append(row,"button","移除","wl-text-btn");
      remove.type="button";
      remove.onclick=()=>{selected.delete(event.revision);refresh();};
      for (const {key,input} of entry.inputs) {
        const label=append(row,"label",key==="target"?"当前开局的目标名称":key.slice(11)+" · 本次行动文本");
        label.append(input);
      }
    }
    for (const [id,button] of triggers) {
      if (!button.isConnected) {triggers.delete(id);continue;}
      button.textContent=selected.has(id)?"移出行动序列":"加入行动序列";
    }
    note.textContent="";
  };
  clear.type=play.type="button";
  clear.onclick=()=>{selected.clear();refresh();};
  play.onclick=async()=>{
    const decisions=[];
    for (const {event,inputs} of sorted()) {
      const supply={};
      for (const {key,input} of inputs) {
        if (!input.reportValidity()) return;
        supply[key]=input.value;
      }
      decisions.push({revision:event.revision,action_id:event.action_id,supply});
    }
    if (!decisions.length || signal.aborted) return;
    play.disabled=true;
    note.textContent="按修订组装角色和会签…";
    try {
      const answer=await read("rehearsal",{decisions});
      if (signal.aborted) return;
      if (!answer.ready) throw Error("请填写 "+answer.missing.map(entry=>"r"+entry.revision+" "+entry.input).join("、"));
      open({sequence:answer.sequence});
    } catch (error) {
      if (!signal.aborted) note.textContent=error.message;
    } finally {play.disabled=false;}
  };
  refresh();
  return (box,event)=>{
    const data=event.participation;
    if (!data) return;
    const pane=section(box,data.title+" · "+(participationSource[data.source]||data.source));
    const terms=[data.directive?"职责 "+data.directive:"",data.turn?"第 "+data.turn+" 轮":"",
      data.goal_index?"目标 "+data.goal_index:"",data.evaluated?"考察 "+data.evaluated+" 项":"",
      data.cost?"成本 "+data.cost:""].filter(Boolean);
    row(pane,"角色 "+data.role_id,terms.join(" · ")||event.rule_title);
    if (data.signers?.length>1)
      for (const person of data.signers) row(pane,person.title,[participationSource[person.source],person.directive,
        person.cost?"成本 "+person.cost:""].filter(Boolean).join(" · "));
    if (!data.action || !data.signers?.length) return;
    if (data.action.target) row(pane,"目标","#"+data.action.target);
    if (data.action.parameters!=null) row(pane,"参数",JSON.stringify(data.action.parameters));
    const add=append(pane,"button",selected.has(event.revision)?"移出行动序列":"加入行动序列","btn");
    add.type="button";
    triggers.set(event.revision,add);
    add.onclick=()=>{
      if (selected.has(event.revision)) selected.delete(event.revision);
      else {
        const inputs=(data.missing||[]).map(key=>{
          const input=document.createElement(key==="target"?"input":"textarea");
          input.required=true;
          return {key,input};
        });
        selected.set(event.revision,{event,inputs});
      }
      refresh();
    };
  };
}

async function eventLog(parent,read,signal,trial,open,worldKey) {
  const sectionNode=section(parent,(trial?"试运行":"原世界")+" · 最近的演化记录");
  const filters=append(sectionNode,"form",null,"compose-line");
  const inputs={};
  for (const [id,label] of [["entity_id","对象编号"],["field_id","属性编号"],["rule_id","法则编号"]]) {
    const box=append(filters,"input");
    box.inputMode="numeric";box.placeholder=label;
    box.setAttribute("aria-label",label);
    box.pattern="[1-9][0-9]*";
    box.size=10;
    inputs[id]=box;
  }
  for (const [id,title] of [["participant_role","角色标识"],["directive_id","角色职责标识"],["model_id","模型标识"],["artifact_id","模型内容标识"]]) {
    const box=inputs[id]=append(filters,"input");
    box.placeholder=title;box.size=12;box.setAttribute("aria-label",title);
  }
  const source=inputs.decision_source=append(filters,"select");
  source.setAttribute("aria-label","行动来源");
  source.add(new Option("全部行动来源",""));
  for (const [value,caption] of Object.entries(participationSource)) source.add(new Option(caption,value));
  const role=inputs.model_role=append(filters,"select");
  role.setAttribute("aria-label","协作职责");
  for (const [id,title] of [["","全部职责"],["primary","主模型"],["select","按条件选用"],
    ["compare","对照"],["require","裁定"],["disagree","超出对照容差"],["task","模型任务交付"]]) role.add(new Option(title,id));
  append(filters,"button","筛选","btn").type="submit";
  const clear=append(filters,"button","清空","wl-text-btn");
  clear.type="button";
  let selection={};
  const toolbar=append(sectionNode,"div",null,"compose-line");
  const refresh=append(toolbar,"button","刷新","btn");
  const info=append(toolbar,"span","","wl-hint");
  const showDecision=decisionShelf(sectionNode,open,read,signal);
  const content=append(sectionNode,"div",null,"tool-stack");
  const more=append(sectionNode,"button","更早记录","btn");
  const text=value=>value==null?"∅":JSON.stringify(value);
  let cursor,revision,epoch=0;
function decisionDetailsForTrace(parent,trace) {
  const info=trace.collaboration;
  if (trace.evaluations!=null) {
    const notes=["模型求值 "+trace.evaluations+" 次"];
    if (trace.tolerance_ratio!=null) notes.push("最大误差与容差的比值 "+trace.tolerance_ratio);
    if (trace.refinements!=null) notes.push("缩步 "+trace.refinements+" 次","步长 "+trace.min_step+" – "+trace.max_step,
      "最大局部误差估计 "+trace.max_local_error);
    empty(parent,notes.join(" · "));
  }
  if (!info) return;
  row(parent,"主模型执行",info.primary_evaluations+" 次");
  const labels={select:"按条件选用",compare:"对照",require:"裁定"};
  for (const peer of info.participants) {
    const status=peer.evaluations?peer.evaluations+" 次":"未执行";
    const auto=peer.role==="select" && peer.evaluations;
    const box=append(parent,"details",null,"tool-record");
    append(box,"summary",labels[peer.role]+" · "+peer.model+" @"+peer.version+" · "+status);
    box.open=!!auto || !!peer.mismatches;
    row(box,peer.id,peer.content_id);
    if (peer.when) row(box,"启用条件",peer.when);
    if (peer.inputs) for (const [input,source] of Object.entries(peer.inputs)) row(box,input,source==="$result"?"本次候选结果":source);
    if (!peer.evaluations) continue;
    row(box,"末次结果",JSON.stringify(peer.value));
    if (peer.role==="compare") {
      row(box,peer.required?"须满足判据":"仅对照","不一致 "+peer.mismatches+" 次");
      if (peer.max_difference!=null) row(box,"最大差值",String(peer.max_difference));
      if (peer.absolute!=null) row(box,"容差","绝对 "+peer.absolute+" · 相对 "+peer.relative);
    }
  }
}
function showLaw(line,law) {
  const labels={cycle:"周期更新",set:"设置",set_bool:"设置",add:"增减",when:"条件增减",
    conditional_set:"按条件设置",argument:"行动输入",graph_flow:"关系传递",transfer_to_target:"转移",
    reserve:"预约",refund:"解约返还"};
  const title=[law.ordinal?"第 "+law.ordinal+" 条":"",law.label||labels[law.law]||law.law,law.input]
    .filter(Boolean).join(" · ");
  row(line,title,(law.writes==="add"?"增量 ":"赋值 ")+text(law.amount));
  const condition=law.reads.find(input=>input.port==="condition");
  if (condition) {
    const passed=law.comparison==="ge"?condition.value>=law.threshold:condition.value>law.threshold;
    row(line,"#"+condition.entity+" · 属性 "+condition.field,text(condition.value)+
      (law.comparison==="ge"?" ≥ ":" > ")+law.threshold+(passed?" · 成立":" · 未成立"));
  }
  if (law.period!=null) row(line,"周期",String(law.period));
  if (law.minimum!=null) row(line,"最低要求",String(law.minimum));
  if (law.schedule) row(line,"生效时刻",JSON.stringify(law.schedule));
}

  const showEvaluations=(where,items)=>{
    for (const record of items||[]) {
      const detail=append(where,"details",null,"tool-record");
      append(detail,"summary",record.argument+" ← "+record.model+" @"+record.version+" · "+record.output);
      row(detail,"求值边界",record.boundary.resource.id+" · r"+record.boundary.revision);
      row(detail,"任务",record.task.id+" · "+record.model_task.id);
      row(detail,"确切版本",record.content_id);
      row(detail,"计算来源",record.reused_from?"复用 "+record.reused_from.id:record.execution==="host"?"宿主执行":"提供者交付");
      if (record.readings) {
        row(detail,"读数视角",record.readings.view==="author"?"作者":"参与者");
        for (const [port,input] of Object.entries(record.readings.ports))
          row(detail,port,input==="time"?"世界时间":input==="revision"?"世界修订":"#"+input.entity_id+" · 属性 "+input.field_id);
      }
      const load=append(detail,"button","读取计算输入和结果","wl-text-btn");
      const info=append(detail,"div",null,"tool-stack");
      load.type="button";
      load.onclick=async()=>{
        load.disabled=true;
        info.replaceChildren();
        try {
          const api=await openWorkbench(signal);
          const scope=api.scopes.find(s=>s.world_key===worldKey);
          if (!scope || !api.has("get_model_task",scope)) throw Error("当前身份没有这项计算的读取权限。");
          const value=await api.call("get_model_task",{model_task:record.model_task},scope);
          if (signal.aborted || !detail.isConnected) return;
          if (!Object.hasOwn(value,"input") || value.model_ref?.content_id!==record.content_id ||
              String(value.world_boundary?.revision)!==String(record.boundary.revision))
            throw Error("当前范围没有这项计算的原始输入。");
          append(info,"strong","实际输入");
          append(info,"pre",JSON.stringify(value.input,null,2));
          if (value.result) {
            append(info,"strong","已接收的结果");
            append(info,"pre",JSON.stringify(value.result.value,null,2));
          }
          load.hidden=true;
        } catch (error) {
          if (!signal.aborted) empty(info,error.message);
        } finally {load.disabled=false;}
      };
    }
  };
  const explain=(cell,record,entity,field,stamp)=>{
    const trigger=append(cell,"button","追溯来源","wl-text-btn");
    trigger.type="button";
    let graph;
    trigger.onclick=async()=>{
      if (graph) {
        graph.hidden=!graph.hidden;
        trigger.textContent=graph.hidden?"追溯来源":"收起来源";
        return;
      }
      const display=append(cell,"div",null,"tool-stack causes");
      trigger.disabled=true;
      const load=async(depth,limit)=>{
        display.replaceChildren();
        trigger.disabled=true;
        try {
          const answer=await read("causes",{revision:record.revision,entity_id:entity,field_id:field,depth,limit});
          if (stamp!==epoch) return;
          graph=display;
          const {nodes,root,truncated}=answer.causes;
          const elements=new Map();
          const labels=new Map(nodes.map(n=>[n.id,n.change ?
              n.change.entity_name+" · "+n.change.field_label : "#"+n.entity_id+" · 属性 "+n.field_id]));
          const stop={absent:"尚未赋值",opening:"开局状态",limit:"超出本次范围",unrecorded:"更早记录不可读"};
          for (const node of nodes) {
            const line=append(display,"details",null,"tool-record");
            elements.set(node.id,line);
            const {change,model,birth}=node;
            append(line,"summary",node.id+" · "+labels.get(node.id)+" · r"+node.revision);
            line.open=node.id===root;
            row(line,node.rule_title,"世界时间 "+node.world_time+" · 行动 "+node.action_id);
            showEvaluations(line,node.evaluations);
            if (change) row(line,change.is_reservation?"预约资源":"实际变化",text(change.before)+" → "+text(change.after));
            if (birth) {
              row(line,"生成来源",(birth.origin==="world"?"世界":"#"+birth.source)+" · "+birth.category);
              const source=birth.initial_sources?.[node.field_id];
              if (source?.class_default) {
                const info=source.class_default;
                row(line,"类型默认值",info.class_name+" @"+info.reference.version+" · "+
                  info.component+"."+info.field+" = "+text(source.value));
                row(line,"类型内容",info.reference.content_id);
              }
              if (source?.from) row(line,"继承属性","#"+birth.source+" · 属性 "+source.from);
              if (source?.aggregate) row(line,"群体资源分配","来源属性 "+source.aggregate+" · "+
                (source.allocation==="fixed"?"固定额":"按余额均分"));
              if (source?.context) row(line,"初值依据",source.context);
              if (source && "literal" in source) row(line,"指定初值",text(source.literal));
            }
            for (const effect of node.contributions??[]) showLaw(line,effect);
            if (model) {
              if (model.initializing) row(line,"计算时机","初始赋值后 · 同批次位置 "+(birth?.ordinal ?? "—"));
              if (node.candidate) row(line,"候选来源",node.candidate+(model.skipped?" · 沿用期初属性":""));
              row(line,model.model+" @"+model.version,model.id+" · "+model.content_id);
              decisionDetailsForTrace(line,model);
              showAdaptation(line,model.adaptation);
              for (const [i,value] of model.args.entries()) row(line,model.ports[i]+" ← "+model.sources[i],text(value));
              if (model.extension) {
                row(line,"世界包",model.package+" · "+model.extension);
                for (const patch of node.patches) row(line,patch.op==="add"?"增量":"赋值",text(patch.value));
                if (model.parameters) row(line,"行动参数",JSON.stringify(model.parameters));
                if (node.spatial_truncated) empty(line,"空间读取较多，显示前 512 次位置读取。");
              } else row(line,node.candidate?"候选结果":"计算结果",text(model.value));
            }
            for (const edge of node.inputs) {
              const caption=[edge.port,edge.relation,relationMetrics.get(edge.metric)].filter(Boolean).join(" · ");
              if (edge.scope==="initial") {
                const source=edge.source;
                const how=source?.allocation==="fixed"?"固定配额":source?.allocation==="balanced"?"按剩余人数均分":
                  source?.from?"继承":source?.context ?? "指定";
                row(line,caption+" · #"+edge.entity_id+" · 属性 "+edge.field_id+" 的初值",
                    source?how+" · "+text(source.value):stop[edge.boundary]);
              } else if (edge.anchor) {
                row(line,caption+" · #"+edge.anchor+(edge.direction==="in"?" 入向":" 出向"),"匹配 "+edge.matches);
              } else if (edge.from) {
                row(line,caption+" · #"+edge.from+" → #"+edge.to,[edge.boundary?
                  stop[edge.boundary] : edge.rule_title,"r"+edge.at,"关系 #"+edge.relation_id,
                  edge.begin==null?"":edge.begin+" 至 "+(edge.until??"无固定期限")].filter(Boolean).join(" · "));
              } else if (edge.node) {
                const jump=append(line,"button",caption+" ← "+edge.node+" · "+labels.get(edge.node),"wl-text-btn");
                jump.type="button";
                jump.onclick=()=>{
                  const target=elements.get(edge.node);
                  if (!target) return;
                  target.open=true;
                  target.querySelector("summary").focus();
                  target.scrollIntoView({block:"nearest"});
                };
              } else row(line,caption+" · #"+edge.entity_id+" · 属性 "+edge.field_id,stop[edge.boundary]);
            }
          }
          if (truncated) {
            empty(display,"部分输入超过本次追溯范围。");
            if (limit<512 || depth<32) {
              const more=append(display,"button","继续向上追溯","btn");
              more.onclick=()=>load(Math.min(32,depth*2),Math.min(512,limit*2));
            }
          }
          trigger.textContent="收起来源";
        } catch (error) {
          if (!signal.aborted) empty(display,error.message);
          graph=display;
          trigger.textContent="收起来源";
        } finally {trigger.disabled=false;}
      };
      await load(6,48);
    };
  };
  const render=async (entry,record,stamp)=>{
    const box=append(entry,"div",null,"tool-stack");
    const fields=new Map();
    try {
      const {event}=await read("event",{...selection,revision:record.revision});
      if (stamp!==epoch) return;
      showDecision(box,event);
      showEvaluations(box,event.evaluations);
      for (const object of event.population_changes) {
        row(box,({created:"产生",retired:"退出",resumed:"重新展开",suspended:"收入群体"}[object.change]??object.change)+" · "+object.name,"#"+object.entity_id+
          " · "+object.category+(object.source?" · 来自 #"+object.source:"")+
          (object.population?" · 对象变化 #"+object.population:""));
      }
      const changes=event.field_changes;
      const key=(e,f)=>e+"/"+f;
      for (const change of changes) {
        const label=change.entity_name+" · "+change.field_label;
        fields.set(key(change.entity_id,change.field_id),label);
        const cell=append(box,"div",null,"tool-stack");
        row(cell,label,text(change.before)+" → "+text(change.after));
        explain(cell,record,change.entity_id,change.field_id,stamp);
      }
      for (const relation of event.relation_changes)
        row(box,({CREATE:"建立",SCHEDULE:"预约生效",ACTIVATE:"开始生效",EXPIRE:"到期",CANCEL:"撤销预约",CLOSE:"提前结束"}[relation.kind]||relation.kind)+
          "「"+(relation.note||relation.type_label)+"」"+(relation.effective_time==null?"":" · 时刻 "+relation.effective_time)+
          (relation.until==null || !["CREATE","SCHEDULE","ACTIVATE"].includes(relation.kind)?"":" 至 "+relation.until),
          "#"+relation.from_entity+" → #"+relation.to_entity);
      for (const trace of event.model_trace) {
        if (trace.materialization) {showPool(box,trace);continue;}
        if (trace.pairing) {showPairing(box,trace);continue;}
        const line=append(box,"details",null,"tool-record");
        if (trace.law) {
          const title=fields.get(key(trace.entity,trace.field));
          append(line,"summary",(title??("#"+trace.entity+" · 属性 "+trace.field))+" · "+(trace.label||"法则"));
          showLaw(line,trace);
          if (!title) explain(line,record,trace.entity,trace.field,stamp);
          continue;
        }
        if (trace.extension) {
          append(line,"summary",trace.model+" · "+trace.extension+" · "+trace.writes.length+" 项写入");
          row(line,trace.package+" @"+trace.version,trace.content_id);
          for (const [i,value] of trace.args.entries()) row(line,trace.ports[i]+" ← "+trace.sources[i],text(value));
          if (trace.parameters) row(line,"行动参数",JSON.stringify(trace.parameters));
          for (const patch of trace.writes) {
            const name=fields.get(key(patch.entity,patch.field));
            row(line,name??("#"+patch.entity+" · 属性 "+patch.field),(patch.op==="add"?"增量 ":"赋值 ")+text(patch.value));
            if (!name) explain(line,record,patch.entity,patch.field,stamp);
          }
          continue;
        }
        const label=fields.get(key(trace.entity,trace.field)) || "#"+trace.entity+" · 属性 "+trace.field;
        append(line,"summary",label+" ← "+trace.model+" @"+trace.version);
        empty(line,trace.id+" · "+trace.content_id+(trace.population?" · 对象变化 #"+trace.population:""));
        if (trace.executed && !fields.has(key(trace.entity,trace.field))) explain(line,record,trace.entity,trace.field,stamp);
        if (!trace.executed) empty(line,trace.skipped==="guard"?"条件未满足":"本次未到执行时刻");
        else {
          for (const [i,value] of trace.args.entries()) row(line,trace.ports[i]+" ← "+trace.sources[i],text(value));
          decisionDetailsForTrace(line,trace);
          if (trace.method) empty(line,[trace.method,trace.rounds+" 轮",trace.residual==null?null:"残差 "+trace.residual].filter(Boolean).join(" · "));
          row(line,trace.candidate?"候选结果":"写入结果",text(trace.before)+" → "+text(trace.value));
        }
      }
      if (!box.childElementCount) empty(box,"这次提交没有改动可记录的属性或关系。");
    } catch (error) {if (!signal.aborted) empty(box,error.message);}
  };
  const load=async(reset=false)=>{
    if (reset) {
      epoch++;cursor=undefined;revision="0";content.replaceChildren();
    }
    const stamp=epoch;
    refresh.disabled=more.disabled=true;
    more.hidden=true;
    try {
      const page=await read("events",{...selection,limit:25,...(cursor?{cursor}:{})},revision);
      if (stamp!==epoch || signal.aborted) return;
      revision=page.revision;cursor=page.next_cursor;
      info.textContent="修订 "+revision+" · 世界时间 "+page.world_time;
      for (const event of page.events) {
        const entry=append(content,"details",null,"tool-record");
        const actor=event.participation;
        append(entry,"summary",[actor?.title,actor?.directive,event.rule_title,"r"+event.revision].filter(Boolean).join(" · "));
        empty(entry,"时间 "+event.prior_time+" → "+event.world_time+" · "+
          event.objects_changed+" 项对象变化 · "+event.fields_changed+" 项属性 · "+event.relations_changed+" 条关系 · "+event.computations+" 项计算"+(event.task_inputs?" · "+event.task_inputs+" 项任务读数":""));
        entry.ontoggle=()=>{
          if (!entry.open) return;
          entry.ontoggle=null;
          render(entry,event,stamp);
        };
      }
      if (!content.childElementCount) empty(content,Object.keys(selection).length?"最近的记录中没有匹配的变化。":"本次运行尚无演化记录。");
      more.hidden=!cursor;
    } catch (error) {if (!signal.aborted) info.textContent=error.message;}
    finally {refresh.disabled=more.disabled=false;}
  };
  filters.onsubmit=e=>{
    e.preventDefault();
    selection=Object.fromEntries(Object.entries(inputs).filter(([,box])=>box.value).map(([key,box])=>[key,box.value]));
    load(true);
  };
  clear.onclick=()=>{filters.reset();selection={};load(true);};
  refresh.onclick=()=>load(true);
  more.onclick=()=>load();
  await load(true);
}


const turnStatus={JOINED:"入席",LEFT:"离席",WITHDRAWN:"已撤回",RUNNING:"进行中",COMPLETED:"已完成",
  PREPARED:"已准备表单",CANCELLED:"已取消",AWAITING_VOTES:"等待会签",NO_ACTION:"未选行动",NO_ACTIVE_DIRECTIVE:"暂无待处理职责"};
function seatCommand(turn) {
  if (turn.interaction) return (turn.op==="prepare"?"准备表单 · ":"视图行动 · ")+turn.interaction.id;
  if (turn.op==="join") return "入席";
  if (turn.op==="leave") return "离席";
  if (turn.withdraw_intent) return "撤回会签";
  if (turn.cancel_action) return "取消 #"+turn.cancel_action;
  if (turn.directive) return turn.directive==="*"?"按职责规划":"职责 · "+turn.directive;
  if (turn.goal) return "目标规划";
  if (turn.sign_intent) return "同意会签";
  return turn.op==="step"?"时钟推进":turn.action_name||"行动 #"+turn.rule_id;
}
async function rehearsal(parent,{editor,composer},signal,initial) {
  if (!initial?.proposal && !initial?.release_ref && (!editor.active && !composer.result || editor.active && !editor.doc)) {
    empty(parent,"打开作品或世界后可编排行动。");return;
  }
  const origin=initial?.release_ref?{release_ref:initial.release_ref}:initial?.proposal?{proposal:structuredClone(initial.proposal)}:editor.active?{world_key:editor.key,trial_revision:String(editor.doc.revision)}:
    {proposal:structuredClone(composer.result.proposal)};
  const header=section(parent,initial?.release_ref?"发行版 · "+initial.release_ref.resource.id:initial?.proposal?"提案 · "+initial.proposal.title:"从开局编排行动");
  empty(header,"每次从这份开局独立重放。可在任一项后插入新行动，或切换角色查看同一时刻。");
  const state=append(header,"output"),commands=[],undo=[];
  const script=append(header,"details",null,"tool-record");
  const count=append(script,"summary","行动序列");
  const menu=append(script,"div",null,"tool-stack");
  const text=append(script,"textarea");
  text.setAttribute("aria-label","行动序列 JSON");text.rows=7;
  const bar=append(script,"div",null,"agent-grid");
  const timeline=append(header,"div",null,"agent-grid");
  const transport=append(header,"div",null,"agent-grid");
  const view=append(parent,"div",null,"tool-stack");
  const body=append(parent,"div",null,"tool-stack");
  const history=append(parent,"div",null,"tool-stack");
  let position=0, chosen="", observer={},generation=0,query={}, current, actionID;
  const seats=new Map();
  const pick=(area,label,choices,selected)=>{
    const input=append(append(area,"label",label),"select");
    for (const [value,name] of choices) input.add(new Option(name,value));
    if (choices.some(([value])=>String(value)===String(selected))) input.value=selected;
    return input;
  };
  const click=(area,label,run,disabled=false)=>{
    const el=append(area,"button",label,"btn");el.type="button";el.disabled=disabled;
    el.onclick=async()=>{
      try {await run();}
      catch(error) {if (!signal.aborted) state.textContent=error.message;}
    };
    return el;
  };
  const title=id=>current?.roles?.find(entry=>entry.id===id)?.title||id;
  const print=(area,label,data)=>{
    const fold=append(area,"details",null,"tool-record");
    append(fold,"summary",label);append(fold,"pre",JSON.stringify(data,null,2));
    return fold;
  };
  const number=(area,name,min,max,value)=>{
    const input=append(append(area,"label",name),"input");
    Object.assign(input,{required:true,type:"number",min,max,step:"1",value});return input;
  };
  const notify=()=>{
    text.value=JSON.stringify(commands,null,2);
    count.textContent="编辑行动序列 · "+commands.length+" 项";
    menu.replaceChildren();
    commands.forEach((item,i)=>{
      const row=append(menu,"div",null,"agent-grid");
      const label=[(i+1)+".",title(item.role_id)||item.actor,seatCommand(item)].filter(Boolean).join(" ");
      const itemButton=click(row,label,()=>load(i+1));
      itemButton.setAttribute("aria-current",String(i+1===position));
      click(row,"移除",()=>replace(commands.filter((_,n)=>n!==i),position-(i<position?1:0)));
    });
  };
  async function replace(sequence,n) {
    if (!Array.isArray(sequence) || sequence.length>1000 || sequence.some(item=>!item || Array.isArray(item) || typeof item!=="object"))
      throw Error("请填写包含至多 1000 项操作的列表。");
    undo.push([commands.slice(),position]);
    if (undo.length>32) undo.shift();
    commands.splice(0,commands.length,...sequence);
    query={};notify();
    await load(n??commands.length);
  }
  function insert(item) {
    return replace([...commands.slice(0,position),item,...commands.slice(position)],position+1);
  }
  click(bar,"采用序列",()=>replace(parseProposal(text.value)));
  click(bar,"清空",()=>replace([]));
  click(bar,"撤销编辑",async()=>{
    if (!undo.length) return;
    const [sequence,n]=undo.pop();
    commands.splice(0,commands.length,...sequence);notify();await load(n);
  });
  function navigation() {
    timeline.replaceChildren();
    const next=number(timeline,"第几项后 · 共 "+commands.length+" 项",0,commands.length,position);
    click(timeline,"定位",()=>next.reportValidity()&&load(next.valueAsNumber));
    click(timeline,"上一步",()=>load(position-1),!position);
    click(timeline,"下一步",()=>load(position+1),position===commands.length);
    click(timeline,"到结尾",()=>load(commands.length),position===commands.length);
  }
  async function load(n=position) {
    const ticket=++generation;
    position=n;
    navigation();
    state.textContent="正在读取第 "+position+" 项后的视野…";
    for (const pane of [body,view,history,transport]) pane.replaceChildren();
    const scope=chosen?{role_id:chosen,view:observer}:{};
    try {
      const scene=await creatorTool("compose",{...origin,op:"rehearse",...scope,
        ...(Object.keys(query).length?{query}:{}),trial_inputs:commands.slice(0,n)},{signal});
      if (ticket!==generation || signal.aborted) return;
      current=scene;
      notify();
      state.textContent="时刻 "+scene.world_time+" · 修订 "+scene.revision+(scene.summary?" · "+scene.summary:"");
      if (scene.roles?.length) {
        chosen=scene.observer_role;
        controls(scene);
        observation(scene);
      } else if (scene.action_sets?.length) spatial(scene);
      else {
        empty(view,"当前开局未配置可参与的角色。");
        if (scene.entities) observation(scene);
      }
      results(scene);
    } catch(error) {
      if (ticket!==generation || signal.aborted) return;
      state.textContent=error.message;
      script.open=true;
      click(transport,"返回上一步",()=>load(Math.max(0,n-1)));
      click(transport,"恢复全部视野",()=>{query={};observer={};chosen="";return load(n);});
    }
  }
  function results(scene) {
    const rows=scene.turns||[];
    if (!rows.length) return;
    const list=section(history,"行动经过 · "+rows.length);
    for (const item of rows.slice().reverse()) {
      const fold=append(list,"details",null,"tool-record");
      const after=turnStatus[item.state]||item.state;
      append(fold,"summary",[item.turn&&"第 "+item.turn+" 项",title(item.role_id)||item.actor,
        item.as_agent?"Agent":"",item.rule_id&&"行动 #"+item.rule_id,after].filter(Boolean).join(" · "));
      empty(fold,[item.seat_id,item.directive,item.world_time!=null&&"t "+item.world_time,item.reason].filter(Boolean).join(" · "));
      if (item.plan) {
        showCoordination(fold,item.plan);
        const list=append(fold,"ol");
        for (const step of item.plan.actions||[]) append(list,"li",stepTitle(step,scene));
        if (item.plan.needs_input?.length) empty(fold,"需要候选参数的行动 "+item.plan.needs_input.join("、"));
      }
      print(fold,"行动详情",item);
    }
  }
  function viewInteractions(scene,actor,actions,perform) {
    const available=[];
    for (const board of scene.views||[]) for (const panel of board.panels||[]) for (const button of panel.interactions||[]) {
      const rule=actions?.find(move=>String(move.rule_id)===String(button.rule_id));
      if (rule) available.push({board,panel,button,rule});
    }
    if (!available.length) return;
    const box=section(body,"从作品视图准备行动");
    const choice=pick(box,"交互按钮",available.map(({board,panel,button},i)=>
      [i,[board.title,panel.title,button.title].filter(Boolean).join(" · ")]));
    const fields=append(box,"div",null,"tool-stack");
    const last=scene.turns?.at(-1);
    const prior=commands[position-1];
    if (last?.form && last.state==="PREPARED" && actor.role_id===last.role_id &&
        actor.seat_id===last.seat_id && actor.as_agent===last.as_agent) {
      const fill=last.form,action=fill.action;
      const move=actions.find(row=>row.rule_id===action.rule_id);
      const prepared=section(box,fill.title+" · 已准备");
      if (fill.missing?.length) empty(prepared,"待填写 · "+fill.missing.join("、"));
      if (move && prior?.interaction) {
        let target,fixed;
        const ports=new ActionInputs();
        if (move.requires_target) {
          const ids=[...scene.target_sets[move.target_set]||[]];
          if (action.target && !ids.includes(action.target)) ids.push(action.target);
          target=pick(prepared,"行动目标",[["","选择对象"],...ids.map(id=>[id,
            scene.entities.find(e=>String(e.id)===String(id))?.name||"#"+id])],action.target);
        }
        if (move.arguments?.length) {
          ports.show(move.arguments,false,action.parameters||{});
          prepared.append(ports.root);
        } else if (move.parameter) {
          fixed=number(prepared,move.parameter.label,move.parameter.min,move.parameter.max,action.parameters??move.parameter.min);
        }
        const build=()=>{
          const next={op:"act",interaction:structuredClone(prior.interaction)};
          if (target) {
            if (!target.value) throw Error("请选择行动目标。");
            if (action.target!==target.value) next.target=target.value;
          }
          if (fixed) {
            if (!fixed.reportValidity()) throw Error("请填入有效参数。");
            if (String(action.parameters)!==fixed.value) next.parameters=fixed.value;
          } else if (move.arguments?.length) {
            const values=ports.read();
            if (Object.keys(values).some(key=>values[key]!==action.parameters?.[key])) next.parameters=values;
          }
          return next;
        };
        click(prepared,"以此表单插入行动",()=>perform(build()));
      }
      print(prepared,"原表单",fill);
    }
    choice.onchange=()=>{
      const {board,panel,button,rule}=available[choice.selectedIndex];
      fields.replaceChildren();
      const sources=Object.values(button.inputs||{});
      let selected,layer,u,v;
      if (button.target==="selection" || sources.some(item=>["selection","selection_id"].includes(item.source))) {
        const list=scene.entities.filter(entry=>(!panel.category||entry.category===panel.category) &&
          (!panel.objects||panel.objects.some(id=>String(id)===String(entry.id))));
        selected=pick(fields,"组件选区",list.map(entry=>[entry.id,entry.name+" · #"+entry.id]));
        if (!list.length) empty(fields,"当前观测页没有符合组件条件的对象。");
      }
      if (sources.some(item=>["u","v"].includes(item.source))) {
        const ids=pointLayers(scene.application,panel,scene.layers);
        const space=scene.application?.spaces?.find(item=>item.id===(panel.space||scene.application.defaultSpace));
        const choices=ids.map(id=>[id,scene.layers?.find(field=>field.id===id)?.title||id]);
        layer=pick(fields,"坐标图层",choices,panel.layer||space?.layer||ids[0]);
        const pair=append(fields,"div",null,"agent-grid");
        u=number(pair,"水平比例",0,1,.5);
        v=number(pair,"垂直比例",0,1,.5);
        u.step=v.step="any";
        click(fields,"从地图标记读取",()=>{
          const detail={layers:ids,positions:[]};
          for (const source of document.querySelectorAll(".field-browser,.sphere-layer"))
            source.dispatchEvent(new CustomEvent("worldloom-coordinate",{detail}));
          if (detail.positions.length!==1) throw Error("请在指定图层选择一个位置。");
          layer.value=detail.positions[0].layer;
          u.value=detail.positions[0].u;v.value=detail.positions[0].v;
        });
      }
      if (rule.reason) empty(fields,rule.reason);
      click(fields,"插入表单准备操作",()=>{
        const interaction={view_id:board.id,id:button.id};
        if (selected) {
          if (!selected.value) throw Error("请选择组件中的一个对象。");
          interaction.selection=selected.value;
        }
        if (u) {
          if (!u.reportValidity() || !v.reportValidity()) return;
          if (!layer.value) throw Error("请选择坐标图层。");
          interaction.point={layer:layer.value,u:u.valueAsNumber,v:v.valueAsNumber};
        }
        return perform({op:"prepare",interaction});
      },!rule.available);
    };
    choice.onchange();
  }
  function controls(scene) {
    const selector=pick(transport,"观察角色",scene.roles.map(r=>[r.id,r.title]),chosen);
    selector.onchange=()=>{
      chosen=selector.value;observer=seats.get(chosen)||{};query={};actionID="";load();
    };
    const role=scene.roles.find(row=>row.id===chosen);
    if (role.autonomous) { empty(transport,"该角色依据世界安排自主行动。");return; }
    const active=scene.seats.filter(item=>item.role_id===chosen);
    const preferred=observer.seat_id?observer:active.at(-1);
    const seat=append(append(transport,"label","参与者"),"input");
    seat.value=preferred?.seat_id||chosen;
    seat.maxLength=128;
    const modes=[];
    if (role.player_allowed) modes.push(["player","玩家"]);
    if (role.agent_allowed) modes.push(["agent","Agent"]);
    const as=pick(transport,"操作身份",modes,(preferred?.as_agent??!!scene.companion)?"agent":"player");
    const choose=()=>{
      observer={seat_id:seat.value.trim()||chosen,as_agent:as.value==="agent"};
      seats.set(chosen,observer);load();
    };
    as.onchange=choose;
    seat.onchange=choose;
    const actor={role_id:chosen,seat_id:seat.value,as_agent:as.value==="agent"};
    const seated=active.some(item=>item.seat_id===actor.seat_id && item.as_agent===actor.as_agent);
    if (active.length>1) {
      const occupants=pick(transport,"已入席",active.map((s,i)=>[i,s.seat_id+(s.as_agent?" · Agent":" · 玩家")]),
        active.findIndex(s=>s.seat_id===actor.seat_id && s.as_agent===actor.as_agent));
      occupants.onchange=()=>{
        const row=active[occupants.selectedIndex];seat.value=row.seat_id;as.value=row.as_agent?"agent":"player";choose();
      };
    }
    const perform=command=>insert({...command,...actor});
    click(transport,seated?"离席":"入席",()=>perform({op:seated?"leave":"join"}),!seated&&!role.available);
    const panel=section(body,"可执行行动");
    if (!seated && !role.available) {
      empty(panel,"该角色目前无法接受新席位。");
      for (const taken of active) click(panel,"切换至 "+taken.seat_id+(taken.as_agent?" · Agent":" · 玩家"),()=>{
        as.value=taken.as_agent?"agent":"player";seat.value=taken.seat_id;choose();
      });
      return;
    }
    if (!seated) empty(panel,"提交第一项行动时自动入席。");
    const control={turns:"轮流",quorum:"会签",priority:"优先权",exclusive:"独占",shared:"共同操作"};
    empty(panel,"操作方式 · "+(control[role.control]||role.control));
    for (const vote of scene.control?.intents||[]) {
      row(panel,vote.title,vote.count+" / "+scene.control.votes+" 票");
      click(panel,vote.signed?"撤回会签":"签署行动",()=>perform(vote.signed?{withdraw_intent:vote.id}:vote.action));
    }
    for (const pending of scene.pending||[]) {
      row(panel,pending.title,"预计完成时刻 "+pending.due_at+(pending.terms_locked?" · 沿用开始时的约定":""));
      if (pending.reserve) empty(panel,pending.reserve.label+" · 取消返还 "+pending.reserve.refundable);
      if (pending.cancellable) click(panel,"取消 #"+pending.action_id,()=>perform({cancel_action:pending.action_id}));
    }
    const actions=actor.as_agent?scene.companion_choices:scene.choices;
    viewInteractions(scene,actor,actions,perform);
    if (actions?.length) {
      const action=pick(panel,"行动",actions.map(c=>[c.rule_id,c.title]),actionID);
      const form=append(panel,"div",null,"tool-stack");
      action.onchange=()=>{
        form.replaceChildren();
        const move=actions[action.selectedIndex];actionID=move.rule_id;
        if (move.description) empty(form,move.description);
        if (move.duration) empty(form,"持续 "+move.duration+" 个时间单位");
        if (move.reserve) empty(form,"扣除 "+move.reserve.label+" "+move.reserve.amount+" · 启动消耗 "+(move.reserve.spent||0));
        if (move.reason) empty(form,move.reason);
        let target,input;
        if (move.requires_target) {
          const ids=scene.target_sets[move.target_set]||[];
          target=pick(form,"目标",ids.map(id=>[id,scene.entities.find(e=>e.id===id)?.name||"#"+id]));
          if (move.more_targets || !ids.length) click(form,"查看可选目标",()=>{query={target_rule:move.rule_id};return load();});
        }
        const fields=new ActionInputs();
        if (move.arguments?.length) {fields.show(move.arguments);form.append(fields.root);}
        else if (move.parameter) input=number(form,move.parameter.label,move.parameter.min,move.parameter.max,move.parameter.min);
        click(form,"插入并执行",()=>{
          if (input && !input.reportValidity()) return;
          const command={rule_id:move.rule_id};
          if (target) command.target=target.value;
          if (input) command.parameters=input.value;
          if (move.arguments?.length) command.parameters=fields.read();
          return perform(command);
        },!move.available || target&&!target.value);
      };
      action.onchange();
    }
    if (!actor.as_agent) return;
    const agent=section(body,"队友决策");
    const limit=number(agent,"最多执行几项行动",1,32,1);
    const decide=part=>limit.reportValidity()&&perform({...part,max_actions:limit.valueAsNumber});
    if (scene.has_directives) {
      click(agent,"执行首个未完成职责",()=>decide({directive:"*"}));
      for (const job of scene.directives) {
        const info=print(agent,job.title||job.id,job.goal);
        click(info,"执行这项职责",()=>decide({directive:job.id}));
      }
    }
    const goal={};
    const metrics=roleMetrics(goal,{
      fields:scene.fields.filter(f=>f.visibility==="public").map(f=>[String(f.field_id),f.label||f.name,f.kind]),
      objects:scene.entities.map(e=>[String(e.id),e.name]),links:scene.relation_scope!=="none",relation:scene.relation_filter
    });
    const probes=probeEditor(goal,{actor:role.actor_id,layers:scene.layers||[],
      objects:scene.entities.map(e=>[String(e.id),e.name]),
      fields:scene.fields.filter(f=>f.visibility==="public"&&["int","real"].includes(f.kind))
        .map(f=>[String(f.field_id),f.label||f.name])});
    const dynamic=goalBindings(goal,actions,memoryChoices(scene.cognition));
    for (const panel of [metrics,probes]) panel.addEventListener("input",dynamic.refresh);
    agent.append(metrics,probes,dynamic);
    for (const move of actions.filter(item=>item.duration && item.cancellable)) {
      const input=append(append(agent,"label","允许主动取消 · "+move.title),"input");
      input.type="checkbox";
      input.onchange=()=>{
        if (input.checked) (goal.allow_cancel??=[]).push(move.rule_id);
        else {
          goal.allow_cancel=goal.allow_cancel.filter(id=>id!==move.rule_id);
          if (!goal.allow_cancel.length) delete goal.allow_cancel;
        }
      };
    }
    const advanced=append(agent,"details",null,"tool-record");
    append(advanced,"summary","追加目标条件与规划范围");
    const fields=append(advanced,"textarea");
    fields.setAttribute("aria-label","目标 JSON");fields.rows=6;
    empty(advanced,"可填写目标对象中的行动成本、关系、观测条件或候选参数。");
    click(agent,"按目标规划并执行",()=>{
      for (const panel of [metrics,probes,dynamic]) {
        const invalid=panel.querySelector(":invalid");
        if (invalid) {panel.open=true;invalid.reportValidity();return;}
      }
      const extra=fields.value.trim()?parseProposal(fields.value):{};
      if (!extra || Array.isArray(extra) || typeof extra!=="object") throw Error("目标需要一个 JSON 对象。");
      const data={...extra,...goal};
      if (!Object.keys(data).length) throw Error("请设置目标条件。");
      return decide({goal:data});
    });
  }
  function observation(scene) {
    if (scene.scene || scene.ending) {
      const chapter=scene.ending||scene.scene;
      row(view,chapter.title,chapter.text||chapter.outcome);
    }
    if (scene.changes?.length) {
      const changes=section(view,"上一项行动带来的变化");
      for (const change of scene.changes) row(changes,change.name+" · "+change.field,
        [change.before??"—","→",change.after,change.unit].join(" "));
    }
    const details=append(view,"details",null,"tool-record");
    const page=scene.window;
    append(details,"summary","可见对象 · "+scene.entities.length+(page?" / "+page.matched:""));
    if (page) {
      const filter=append(details,"input");
      filter.type="search";filter.placeholder="按名称筛选";filter.setAttribute("aria-label","视野中的对象名称");
      filter.value=query.name||"";
      const navigate=async data=>{
        query=data;await load();
        const next=view.querySelector("details");
        if (next) next.open=true;
      };
      click(details,"筛选",()=>navigate(filter.value.trim()?{name:filter.value.trim()}:{}));
      click(details,"全部对象",()=>navigate({}));
      if (page.next_after) click(details,"下一页",()=>navigate({...query,after:page.next_after,link_after:0}));
      if (page.next_link) click(details,"下一页关系",()=>navigate({...query,link_after:page.next_link}));
    }
    for (const e of scene.entities) row(details,e.name,Object.entries(e.fields||{}).map(([k,v])=>k+" "+v).join(" · "));
    if (scene.relations?.length) print(details,"可见关系",scene.relations);
    if (scene.scheduled_relations?.length) print(details,"预定关系",scene.scheduled_relations);
    if (scene.cognition) print(details,"角色记忆",scene.cognition);
    if (scene.local_times?.length) print(details,"各地时刻",scene.local_times);
  }
  function spatial(scene) {
    const area=section(body,"对象行动");
    const sets=scene.action_sets;
    const objects=sets.flatMap(set=>set.actors);
    if (objects.length) {
      const actor=pick(area,"对象",objects.map(e=>[e.id,(e.name||e.category||"对象")+" · #"+e.id]),commands[position-1]?.actor);
      const actions=append(area,"div",null,"tool-stack");
      actor.onchange=()=>{
        actions.replaceChildren();
        const choices=sets.find(set=>set.actors.some(e=>String(e.id)===actor.value)).actions;
        const action=pick(actions,"行动",choices.map(r=>[r.rule_id,r.behavior]),actionID);
        const inputs=append(actions,"div",null,"tool-stack");
        action.onchange=()=>{
          inputs.replaceChildren();
          const rule=choices[action.selectedIndex];actionID=rule.rule_id;
          print(inputs,"参数约定",rule);
          const target=append(append(inputs,"label","目标编号 · 按需填写"),"input");
          const value=append(append(inputs,"label","行动参数"),"textarea");value.rows=4;
          click(inputs,"插入并执行",()=>{
            const command={op:"act",actor:actor.value,rule_id:rule.rule_id,parameters:value.value.trim()?parseProposal(value.value):{}};
            if (target.value.trim()) command.target=target.value.trim();
            return insert(command);
          });
        };
        action.onchange();
      };
      actor.onchange();
    }
    click(area,"推进一个时刻",()=>insert({op:"step"}));
    if (scene.spatial) print(view,"当前空间",scene.spatial);
    if (scene.entities) observation(scene);
  }
  const sequences=append(script,"div",null,"tool-stack");
  const caption=append(append(sequences,"label","行动序列名称"),"input");
  caption.maxLength=120;
  caption.value=initial?.sequence?.title||"";
  const taskBox=$("agent-task");
  const readTask=()=>{
    const task=parseProposal(taskBox.value.trim()||"{}");
    if (!task || Array.isArray(task) || typeof task!=="object" ||
        (task.rehearsals && !Array.isArray(task.rehearsals)))
      throw Error("请先修正结构化任务与行动序列格式。");
    return task;
  };
  async function use(record) {
    if (!Array.isArray(record.trial_inputs)) throw Error("行动列表格式错误。");
    caption.value=record.title;
    const copy=structuredClone(record);
    query=copy.query||{};observer=copy.view||{};chosen=copy.role_id||"";
    commands.splice(0,commands.length,...copy.trial_inputs);
    undo.length=0;
    notify();
    await load(commands.length);
  }
  const library=append(sequences,"div",null,"agent-grid");
  const showLibrary=()=>{
    library.replaceChildren();
    for (const sequence of readTask().rehearsals||[]) click(library,"打开 · "+sequence.title,()=>use(sequence));
  };
  click(sequences,"附到创作 Agent 的结构化任务",()=>{
    if (taskBox.disabled) throw Error("请等待当前创作任务结束。");
    const name=caption.value.trim();
    if (!name) throw Error("请填写这个序列的名称。");
    if (!commands.length || parseProposal(text.value).length!==commands.length ||
        JSON.stringify(parseProposal(text.value))!==JSON.stringify(commands))
      throw Error("请先采用编辑后的非空序列。");
    const task=readTask();
    const groups=task.rehearsals??=[];
    const prior=groups.findIndex(row=>row.title===name);
    if (prior>=0 && !window.confirm("替换任务中同名的行动序列？")) return;
    const data={title:name,trial_inputs:commands};
    if (chosen) {
      data.role_id=chosen;
      if (Object.keys(observer).length) data.view=observer;
      if (Object.keys(query).length) data.query=query;
    }
    if (prior>=0) groups[prior]=data;else groups.push(data);
    if (groups.length>16 || groups.reduce((n,g)=>n+g.trial_inputs.length,0)>1000) throw Error("任务最多附 16 组序列，合计 1000 项。");
    taskBox.value=JSON.stringify(task,null,2);
    taskBox.dispatchEvent(new Event("input",{bubbles:true}));
    showLibrary();
    state.textContent="已加入结构化任务。可在创作需求中选择这组目标并指定协作方。";
  });
  click(sequences,"读取任务中的序列",showLibrary);
  if (initial?.sequence) await use(initial.sequence);
  else {notify();await load();}
}

const requiredTools={
  rehearsal:["world:preview"],members:["auth:manage"],read:["world:query"],tasks:["task:manage","operation:read"],extensions:["extension:develop","definition:read","model_task:request","model_task:claim"],
  connections:["connection:manage","external:manage","external:input","external:execute"],applications:["binding:read","binding:manage","control:manage","subscription:manage"],
  execution:["runtime:read","runtime:manage","budget:read","budget:manage","runtime:advance"],policies:["policy:read"],catalog:["capability:list"],
  versions:["draft:edit"],branches:["world:query"]
};
function permits(user,name) {
  if (!user) return false;
  if (name==="mcp") return true;
  if (user.creationRole && user.creationRole.id!=="director")
    return name==="extensions" && user.creationRole.id==="modeling";
  if (user.workspace && (!requiredTools[name] || ["branches","versions","rehearsal"].includes(name))) return false;
  const actions=name==="members"?user.project_actions:user.actions;
  return !requiredTools[name] || actions?.includes("*") || requiredTools[name].some(p=>actions?.includes(p));
}

class Toolbox {
  constructor(options) {
    this.context=options;
    this.panel=$("toolbox");
    this.view=$("tool-view");
    this.menu=$("tool-menu");
    for(const [name,title,detail,path] of tools) {
      const button=append(this.menu,"button",null,"tool-option");
      button.type="button";
      button.dataset.tool=name;
      button.innerHTML=`<svg class="wl-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="${path}"/></svg>`;
      const body=append(button,"span");
      append(body,"strong",title);
      append(body,"small",detail);
      button.onclick=()=>this.open(name);
    }
    $("tool-back").onclick=()=>this.open();
    $("tool-close").onclick=()=>this.close();
  }

  workspace(parent) {
    parent.replaceChildren();
    const user=this.context.session.user;
    if (!user?.workspace) return;
    const header=append(parent,"div",null,"home-intro");
    const intro=append(header,"div");
    append(intro,"span","协作工作台","project-eyebrow");
    append(intro,"h1",user.label||user.principal.subject);
    append(intro,"p",user.actions?.length?"按当前授权处理任务和查看结果。":"当前没有生效的授权，请联系项目管理员。");
    const list=append(parent,"div",null,"workspace-options");
    for(const [name,title,detail] of tools) if (permits(user,name)) {
      const button=append(list,"button");
      button.type="button";
      append(button,"strong",title);append(button,"span",detail);
      button.onclick=()=>this.open(name);
    }
  }

  clear() {
    this.close();
  }

  close() {
    this.request?.abort();
    this.active="";
    this.panel.hidden=true;
    this.view.replaceChildren();
    $("btn-tools").setAttribute("aria-expanded","false");
    $("panel-world").classList.remove("with-tool");
  }

  toggle() {
    if(this.panel.hidden)this.open();
    else this.close();
  }

  worldChanged(loading) {
    if(this.active)this.open(this.active,loading);
  }

  async open(name="",loadingWorld,modelFromTask) {
    if (name && !permits(this.context.session.user,name)) return;
    this.context.pause();
    $("panel-world").scrollTop=0;
    this.request?.abort();
    const request=this.request=new AbortController();
    this.panel.hidden=false;
    $("btn-tools").setAttribute("aria-expanded","true");
    $("panel-world").classList.add("with-tool");
    this.active=name;
    this.menu.hidden=Boolean(name);
    this.view.hidden=!name;
    $("tool-back").hidden=!name;
    $("tool-title").textContent=tools.find(t=>t[0]===name)?.[1] || "工具箱";
    this.view.replaceChildren();
    const blueprint=this.context.composer.result?.proposal.kind==="blueprint";
    for(const option of this.menu.children) {
      const key=option.dataset.tool;
      option.hidden=!permits(this.context.session.user,key) || key==="rehearsal"&&!this.context.editor.active&&!this.context.composer.result || !this.context.session.key && (key==="events" || key==="cognition" || key==="layers"&&!this.context.composer.result || key==="relations"&&!blueprint);
    }
    if(!name)return;
    this.view.scrollTop=0;
    const {session,editor}=this.context, key=session.key;
    const signal=request.signal;
    const get=path=>apiGet(path,{signal});
    const query="?world_key="+encodeURIComponent(key);
    const loading=append(this.view,"span","读取中…","wl-hint");
    const body=append(this.view,"div",null,"tool-stack");
    try {
      if(name==="members") {
        await accessDesk(body,signal);
      } else if(name==="mcp") {
        await creationDesk(body,this.context,signal);
      } else if(name==="rehearsal") {
        await rehearsal(body,this.context,signal,modelFromTask);
      } else if(name==="read") {
        await browseWorld(body,this.context,signal);
      } else if(name==="tasks") {
        await taskDesk(body,this.context,signal,source=>this.open("extensions",undefined,source));
      } else if(name==="versions") {
        await versions(body,this.context,signal);
      } else if(name==="extensions") {
        await modelWorkshop(body,this.context,signal,()=>this.open("models"),modelFromTask);
      } else if(name==="events") {
        await worldEvents(body,key,signal,this.context.editor?.doc?.mode==="trial",source=>this.open("rehearsal",undefined,source));
      } else if(name==="branches") {
        const {worlds}=await get("/api/v1/worlds");
        searchable(body,worlds.map(w=>({...w,search:w.title+" "+w.world_key})),"搜索世界或分支",(list,w)=>{
          const button=append(list,"button",null,"branch-row");
          const selected=key===w.world_key;
          button.setAttribute("aria-current",String(selected));
          append(button,"strong",w.title || w.world_id);
          append(button,"span",w.world_key,"mono");
          append(button,"small",`${w.entity_count} 个实体 · ${w.relation_count} 条关系 · t = ${w.world_time}`);
          button.onclick=()=>{
            if(!selected) {
              this.context.openWorld(w.world_key);
            }
            this.close();
          };
        });
      } else if(name==="catalog") {
        await capabilityCatalog(body,this.context,signal,()=>this.close());
      } else if(name==="models") {
        const {catalog,composer}=this.context;
        const library=catalog.computation?.library || [];
        const models=section(body,"计算模型库 · "+library.length);
        if (!library.length) empty(models,"当前目录没有可复用的计算模型。");
        else searchable(models,library.map(({model,project,level,content_id})=>({
          model,project,level,content_id,search:[model.id,level,project,model.description,...model.inputs].join(" ")})),
          "搜索名称、用途或输入参数",(list,{model,project,level,content_id})=>{
            const record=append(list,"details",null,"tool-record");
            append(record,"summary",model.id+" · v"+model.version+" · "+(model.provider ? "内置" : project || "作品"));
            empty(record,model.description);
            const semantic=level==="L4_CORE_SEMANTICS";
            empty(record,[semantic?"核心语义约束":"领域计算",model.profile,model.entry,content_id].filter(Boolean).join(" · "));
            append(record,"pre",model.inputs.join(", ")+" → "+(model.provider || model.artifact || model.expression || model.source || model.output || model.id));
            if (model.contract) {
              const details=append(record,"details",null,"tool-record");
              append(details,"summary","端口与精度");
              for (const [port,spec] of [...Object.entries(model.contract.inputs),["输出",model.contract.output]])
                row(details,port,[spec.kind,spec.semantic,spec.unit,
                  (spec.min!=null||spec.max!=null)?(spec.min??"不限")+" 至 "+(spec.max??"不限"):"",
                  spec.multiple?"整除 "+spec.multiple:"",spec.absolute_error!=null?"误差上界 "+spec.absolute_error:"",
                  spec.gain!=null?"放大上界 "+spec.gain:""].filter(Boolean).join(" · "));
            }
            if (model.profile==="conversion") empty(record,"× "+model.conversion.numerator+" ÷ "+model.conversion.denominator+
              (model.conversion.offset?" · 偏移 "+model.conversion.offset:""));
            if (model.profile==="response") showResponse(record,model);
            if (model.profile==="composition") for (const n of model.nodes)
              row(record,n.id+" · "+n.model.id+" @"+n.model.version,
                Object.entries(n.arguments).map(([k,v])=>k+" ← "+(v.input||v.node||JSON.stringify(v.literal))).join(" · "));
            calculator(record,model.inputs,{content_id},signal);
            if (semantic) {
              if (!editor.active && composer.result?.proposal?.kind==="blueprint") {
                const use=append(record,"button","接入语义约束","btn");
                use.disabled=composer.form.unfinished || composer.busy;
                use.onclick=()=>{
                  this.close();
                  composer.openTask("settings");
                  composer.form.focusSemantics?.(null,model);
                };
              } else if (editor.active && editor.doc && !editor.doc.spatial) {
                const use=append(record,"button","编辑试运行的语义约束","btn");
                use.onclick=()=>{this.close();this.context.editOpening(model);};
              }
              return;
            }
            const owner=editor.active ? editor : composer;
            const panel=owner.surface.computation;
            if (!panel.available) return;
            const use=append(record,"button","接入当前世界","btn");
            use.disabled=panel.dirty || Boolean(owner.busy);
            use.onclick=()=>{
              this.close();
              owner.openTask("models");
              if (!panel.panel.disabled && !panel.dirty && panel.scope?.fields.size) panel.edit(null,model);
            };
          });
        const registered=section(body,"已注册的计算模型");
        const entries=catalog.computation?.registered || [];
        if (!entries.length) empty(registered,"当前目录没有可见的已登记计算模型。");
        else searchable(registered,entries.map(item=>({...item,
          search:[item.capability_id,item.model.version,item.entry,item.format,item.level,...item.inputs].join(" ")})),
          "查找计算能力、版本或端口",(list,item)=>{
            const record=append(list,"details",null,"tool-record");
            append(record,"summary",item.capability_id+" · "+item.model.version+(item.selected?" · 当前版本":""));
            empty(record,[item.level,item.format,item.entry].join(" · "));
            if (item.description) empty(record,item.description);
            row(record,"输入",item.inputs.join(" · "));
            append(record,"pre",item.model.content_id);
            if (item.dependencies.length) {
              const deps=append(record,"details");
              append(deps,"summary","版本依赖 · "+item.dependencies.length);
              for (const dep of item.dependencies) row(deps,dep.role+" · "+dep.reference.resource.id,dep.reference.version+" · "+dep.reference.content_id);
            }
            calculator(record,item.inputs,{artifact:item.model},signal,item.format==="worldloom_scalar");
          });
      } else if(name==="connections") {
        await connectionDesk(body,this.context,signal);
      } else if(name==="applications") {
        await applicationDesk(body,this.context,signal);
      } else if(name==="execution") {
        await executionDesk(body,this.context,signal);
      } else if(name==="policies") {
        await policyDesk(body,this.context,signal);
      } else if(name==="layers") {
        if (loadingWorld) await loadingWorld;
        if (signal.aborted || key!==session.key) return;
        const owner=editor.active?editor:this.context.composer;
        const canvas=owner.canvas,doc=canvas.doc;
        if (doc?.spatial) {
          owner.surface.extension?.tools(body,{section,row,append,close:()=>this.close()});
        } else {
          const layers=doc?.layers||[];
          const sectionNode=section(body,"连续场 · "+layers.length);
          if (!layers.length) empty(sectionNode,"当前定义没有连续场。");
          const labels={sphere:"球面",torus:"环面",plane:"平面",poincare:"庞加莱圆盘"};
          for (const layer of layers) {
            const pick=append(sectionNode,"button",null,"branch-row");
            append(pick,"strong",layer.title);
            append(pick,"small",[labels[layer.projection]||layer.projection,layer.low+" 至 "+layer.high,layer.unit].filter(Boolean).join(" · "));
            pick.onclick=()=>{this.close();canvas.focusLayer(layer.id);};
          }
          if (owner.surface.computation.available) {
            const setup=append(sectionNode,"button","编辑连续场","btn");
            setup.onclick=()=>{this.close();owner.openTask("models");owner.surface.computation.switchAction("");};
          }
        }
      } else if(!key && name==="relations" && blueprint) {
        const {showRelations}=await import("./graph.js");
        if(signal.aborted)return;
        const {canvas,result}=this.context.composer;
        if(!result)return;
        const doc={entities:canvas.doc.entities,relations:(result.proposal.links||[]).map(link=>
          ({from_entity:link.from,to_entity:link.to,note:link.label}))};
        showRelations(body,doc,canvas.selected?.id,id=>{
          if(signal.aborted)return;
          const item=canvas.doc?.entities.find(e=>String(e.id)===id);
          if(item)canvas.select(item,true);
        });
      } else if(!key)empty(body,"从作品列表打开运行世界后，可查看这里的数据。");
      else {
        const title=session.worlds.find(w=>w.world_key===key)?.title || key;
        empty(body,`${title} · 原世界只读视图`);
        if (loadingWorld) {
          await loadingWorld;
          if (signal.aborted || key!==session.key) return;
        }
        if(name==="cognition") {
          const inspect=await worldReader(key,signal);
          const {cognition:{actors}}=await inspect("cognition");
          if (!actors.length) {empty(body,"这个世界当前没有承担角色、记忆或行动的对象。");return;}
          const select=append(body,"select");
          select.setAttribute("aria-label","选择认知主体");
          for(const actor of actors)select.add(new Option(actor.name,String(actor.id)));
          if(!editor.doc?.spatial && actors.some(a=>String(a.id)===String(editor.canvas.selected?.id))) select.value=String(editor.canvas.selected.id);
          const detail=append(body,"div");
          let seq=0;
          const read=async()=>{
            const count=++seq;
            detail.replaceChildren();
            try {
              const {cognition:data}=await inspect("cognition",{actor_id:select.value});
              if(count!==seq || signal.aborted)return;
              for (const role of data.roles||[]) {
                const group=section(detail,role.title+" · 亲历与观察");
                for (const m of role.memories) row(group,m.summary,"时刻 "+m.time);
                for (const e of role.observations) row(group,e.subject+" · "+e.field+" = "+String(e.claim),
                  "时刻 "+e.observed_time+" · 修订 "+e.revision);
                if (!role.memories.length && !role.observations.length) empty(group,"还没有进入该角色视野的经历。");
              }
              const beliefs=section(detail,"信念");
              for(const b of data.beliefs||[])row(beliefs,b.subject_name+" · "+b.predicate_name,
                `认知 ${b.claim_value} · 实际 ${b.ground_truth_value}`);
              if(!data.beliefs?.length)empty(beliefs,"尚无信念。");
              const memories=section(detail,"记忆");
              for(const m of data.memories||[])row(memories,m.summary,`显著度 ${Number(m.significance).toFixed(2)}`);
              if(!data.memories?.length)empty(memories,"尚无记忆。");
              if (data.control?.action_history?.length) {
                const history=section(detail,"亲历行动");
                for (const event of data.control.action_history.slice().reverse()) row(history,event.summary,"修订 "+event.revision);
              }
            } catch(err) {if(count===seq&&!signal.aborted)empty(detail,err.message)}
          };
          select.onchange=read;
          await read();
        } else {
          const {showRelations}=await import("./graph.js");
          if(signal.aborted)return;
          {
            const stage=append(body,"div",null,"tool-stack");
            stage.id="graph-stage";
            const doc=await get("/api/v1/worlds/inspect"+query+"&perspective=author");
            if(signal.aborted || doc.world_key!==key)return;
            showRelations(stage,doc,!editor.doc?.spatial?editor.canvas.selected?.id:null,id=>{
              if(key!==session.key || !editor.doc || signal.aborted)return;
              const item=editor.doc.entities.find(e=>String(e.id)===id);
              if(!item)return;
              if(!editor.doc.spatial)editor.canvas.select(item,true);
              else editor.surface.extension?.reveal(item);
            });
          }
        }
      }
    } catch(err) {
      if(signal.aborted)return;
      body.replaceChildren();
      append(body,"p",err.message,"input-error");
      append(body,"button","重新读取","btn").onclick=()=>this.open(name);
    } finally { loading.remove(); }
  }
}

export {Toolbox};
