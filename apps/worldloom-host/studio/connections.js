import {ActionInputs} from "/play/action-inputs.js";
import {openWorkbench} from "./mcp-console.js";
import {parseProposal,requestID} from "./authoring-tools.js";
import {schemaInput} from "./schema-input.js";

function el(parent,tag,text,cls) {
  const node=document.createElement(tag);
  if (text!==undefined) node.textContent=text;
  if (cls) node.className=cls;
  parent.append(node);
  return node;
}
const stack=p=>el(p,"div",undefined,"tool-stack");
const line=p=>el(p,"div",undefined,"compose-line");
const note=(p,msg)=>el(p,"p",msg,"wl-hint");
function fold(p,title,open=false) {
  const details=el(p,"details",undefined,"tool-record");
  details.open=open;
  el(details,"summary",title);
  return stack(details);
}
const show=(p,title,data)=>el(fold(p,title),"pre",JSON.stringify(data,null,2));
function field(p,title,value="",multi=false) {
  const node=el(el(p,"label",title),multi?"textarea":"input");
  node.value=value;
  if (multi) {node.rows=4;node.spellcheck=false;node.className="mono";}
  return node;
}
function choose(p,title,entries,initial) {
  const node=el(el(p,"label",title),"select");
  node.append(...entries.map(([key,title])=>new Option(title,key)));
  if (entries.some(([key])=>key===initial)) node.value=initial;
  return node;
}
function button(p,title,run,primary=false) {
  const btn=el(p,"button",title,primary?"btn btn-primary":"btn");
  btn.type="button";
  btn.onclick=async()=>{
    btn.parentElement?.querySelector(":scope > .field-issue")?.remove();
    try {await run();}
    catch (err) {if (btn.isConnected) el(btn.parentElement,"p",err.message,"field-issue input-error");}
  };
  return btn;
}
function take(node) {
  if (!node.value.trim()) {
    node.focus();
    throw Error("请填写"+node.parentElement.firstChild.textContent+"。");
  }
  return node.value.trim();
}
function integer(node,positive=false) {
  const value=take(node);
  if (!/^(0|-?[1-9]\d*)$/.test(value) || (positive && (value==="0" || value.startsWith("-"))))
    throw Error(positive?"请输入正整数。":"请输入十进制整数。");
  return value;
}

function declaration(parent,title) {
  const fieldset=fold(parent,title);
  const type=choose(fieldset,"数据类型",[["","不限"],["integer","整数"],["number","数值"],["string","文字"],
    ["boolean","开关"],["object","对象"],["array","列表"],["json","完整 JSON Schema"]]);
  const rules=field(fieldset,"JSON Schema","",true);
  type.onchange=()=>{rules.parentElement.hidden=type.value!=="json";};
  type.onchange();
  return ()=>type.value==="json"?parseProposal(take(rules)):type.value?{type:type.value}:undefined;
}
function payload(parent,title,schema) {
  if (schema) return schemaInput(parent,title,schema);
  const input=field(parent,title+" · JSON","",true);
  return ()=>parseProposal(take(input));
}

async function actionPicker(parent,desk,scope,inbound=false) {
  const root=stack(parent);
  const call=options=>desk.api.call("get_connection_endpoints",{limit:128,...options},scope);
  const page=await call({});
  if (!page.actions.length) {
    note(root,"这个世界尚未开放可接到连接的行动。");
    return ()=>{throw Error("请先为作品定义可用行动。");};
  }
  const rule=choose(root,"行动",page.actions.map(a=>[a.rule_id,a.title+" · #"+a.rule_id]));
  const actor=choose(root,"行动者",[["","选择对象"]]);
  const target=choose(root,"目标",[["","无目标"]]);
  const known=new Set();
  const search=field(root,"按名称或编号查找更多对象");
  let next,query="";
  const controls=line(root);
  const add=(result)=>{
    for (const row of result.objects) {
      if (known.has(row.entity_id)) continue;
      known.add(row.entity_id);
      const name=(row.name||"对象")+" · #"+row.entity_id;
      if (row.actor) actor.append(new Option(name,row.entity_id));
      target.append(new Option(name,row.entity_id));
    }
    next=result.next_cursor;
    more.hidden=!next;
    if (actor.options.length===2 && page.package) actor.selectedIndex=1;
    info.textContent="已载入 "+known.size+" 个对象，可作行动者 "+(actor.options.length-1)+" 个。";
  };
  button(controls,"查找并加入",()=>desk.run(async()=>{
    query=search.value.trim();
    const result=await call(query?{search:query}:{});
    add(result);
    if (!result.objects.length) info.textContent="没有匹配对象。";
  }));
  const more=button(controls,"继续载入",()=>desk.run(async()=>add(await call({cursor:next,...(query?{search:query}:{})}))));
  const info=note(root,"");
  add(page);
  const details=stack(root);
  let read;
  rule.onchange=()=>{
    const spec=page.actions.find(a=>a.rule_id===rule.value);
    target.parentElement.hidden=spec.target==="none";
    target.parentElement.firstChild.textContent=spec.target==="required"?"目标":"目标 · 可选";
    details.replaceChildren();
    if (spec.parameters==="integer") {
      const modes=inbound?[["value","换算后的值"],["revision","来源修订"],["occurred_tick","发生时刻"],["received_tick","接收时刻"]]:
        [["body","整个输入"],["key","输入中的一项"]];
      const source=choose(details,"整数参数",[...modes,["fixed","固定整数"]]);
      const name=field(details,"输入键名"),amount=field(details,"整数");
      source.onchange=()=>{
        name.parentElement.hidden=source.value!=="key";
        amount.parentElement.hidden=source.value!=="fixed";
      };
      source.onchange();
      read=()=>source.value==="fixed"?integer(amount):
        {$input:source.value==="body"?"":source.value==="key"?take(name):source.value};
    } else if (spec.arguments?.length) {
      const columns=spec.arguments.map(port=>{
        const row=stack(details);
        const mode=choose(row,port.label||port.id,[["key","映射输入中的一项"],["body","使用整个输入"],
          ["literal","填写固定值"],...(Object.hasOwn(port,"default")?[["default","使用行动默认值"]]:[])]);
        const path=field(row,"输入键名");
        path.value=inbound?"value":port.id;
        const widget=new ActionInputs();
        widget.show([port]);
        row.append(widget.root);
        mode.onchange=()=>{
          path.parentElement.hidden=mode.value!=="key";
          widget.root.hidden=mode.value!=="literal";
        };
        mode.onchange();
        return ()=>mode.value==="default"?[]:[[port.id,mode.value==="literal"?widget.read()[port.id]:
          {$input:mode.value==="body"?"":take(path)}]];
      });
      read=()=>Object.fromEntries(columns.flatMap(column=>column()));
    } else if (spec.parameters==="object") {
      const values=field(details,"行动参数 · JSON 对象","",true);
      note(details,"用只包含 $input 的对象引用输入。空键读取整个输入，也可指定键名或键名与序号列表。");
      if (inbound) note(details,"输入包含 value、revision、record_id、occurred_tick、received_tick。");
      read=()=>parseProposal(take(values));
    } else read=null;
  };
  rule.onchange();
  return ()=>{
    const spec=page.actions.find(a=>a.rule_id===rule.value);
    const action={actor:take(actor),rule_id:spec.rule_id};
    if (spec.target==="required" || (spec.target!=="none" && target.value)) action.target=take(target);
    if (read) action.parameters=read();
    return action;
  };
}

function outboundContracts(parent) {
  const entries=new Set();
  const rows=stack(parent);
  button(parent,"＋ 声明对外操作",()=>{
    const row=stack(rows);
    const name=field(row,"操作名称");
    const input=declaration(row,"请求格式"),result=declaration(row,"成功结果格式"),rejection=declaration(row,"拒绝原因格式");
    const read=()=>({name:take(name),input:input(),result:result(),rejection:rejection()});
    entries.add(read);
    button(row,"移除操作",()=>{entries.delete(read);row.remove();});
    name.dispatchEvent(new Event("input",{bubbles:true}));
  });
  return ()=>{
    const operations=[],formats=Object.create(null);
    for (const read of entries) {
      const {name,input,result,rejection}=read();
      if (operations.includes(name)) throw Error("操作名称重复。");
      operations.push(name);
      if (input||result||rejection) formats[name]={input,result,rejection};
    }
    return {operations:operations.length?operations:undefined,operation_contracts:Object.keys(formats).length?formats:undefined};
  };
}

async function create(parent,desk,external) {
  parent.replaceChildren();
  const settings=stack(parent),review=stack(parent);
  const id=field(settings,"连接标识");
  const {scope}=desk;
  const kind=external?"external_connection":"world_connection";
  let read;
  if (external) {
    const system=field(settings,"系统名称"),provider=field(settings,"提供者身份");
    const inbound=choose(settings,"通道",[["both","外部输入与对外操作"],["in","仅接收输入"],["out","仅对外操作"]]);
    const receive=stack(settings);
    const unit=field(receive,"来源单位 · 可选"),divisor=field(receive,"精确整除系数 · 可选");
    const schema=declaration(receive,"原始值格式");
    const send=stack(settings);
    const operations=outboundContracts(send);
    let prepare;
    const showMode=async()=>{
      send.hidden=inbound.value==="in";
      receive.hidden=inbound.value==="out";
      if (!receive.hidden) prepare??=actionPicker(receive,desk,scope,true);
      if (prepare) await prepare;
    };
    inbound.onchange=()=>desk.run(showMode);
    await showMode();
    read=async()=>{
      const spec={target_system:take(system),provider_id:take(provider)};
      if (!receive.hidden) {
        spec.input_action=(await prepare)();
        spec.input_schema=schema();
        if (unit.value.trim()) spec.expected_unit=take(unit);
        if (divisor.value.trim()) spec.unit_divisor=integer(divisor,true);
      }
      if (!send.hidden) {
        Object.assign(spec,operations());
        if (!spec.operations) throw Error("请先声明对外操作。");
      }
      return spec;
    };
  } else {
    const peers=desk.all.filter(s=>s.world_key!==scope.world_key);
    if (!peers.length) return note(settings,"请先打开另一份世界或分支。");
    const target=choose(settings,"接收实例",peers.map(s=>[s.world_key,s.title+" · "+s.world_key]));
    const schema=declaration(settings,"两端共用的输入格式");
    const left=fold(settings,"源世界行动",true),right=fold(settings,"目标世界行动",true);
    let destination;
    const source=await actionPicker(left,desk,scope);
    const render=async()=>{
      right.replaceChildren();
      destination=actionPicker(right,desk,peers.find(s=>s.world_key===target.value));
      await destination;
    };
    target.onchange=()=>desk.run(render);
    await render();
    read=async()=>{
      const ends=peers.find(s=>s.world_key===target.value).scope;
      return {source_world:scope.scope.world.id,source_branch:scope.scope.branch.id,target_world:ends.world.id,
        target_branch:ends.branch.id,source_action:source(),target_action:(await destination)(),input_schema:schema()};
    };
  }
  const definition=async()=>({connection_id:take(id),...await read()});
  for (const event of ["input","change"]) settings.addEventListener(event,()=>review.replaceChildren());
  button(settings,"查看连接定义",()=>desk.run(async()=>{
    const input=await definition();
    const proposal=await desk.call("plan_"+kind,input);
    review.replaceChildren();
    note(review,"连接将固定当前世界定义和两端操作。更改定义后需重新选择行动。");
    show(review,"连接内容 · "+proposal.plan_id.slice(-10),proposal);
    button(review,"确认建立",()=>desk.run(async()=>{
      if (JSON.stringify(input)!==JSON.stringify(await definition())) throw Error("请先重新读取连接定义。");
      await desk.call("apply_"+kind,{...input,plan_id:proposal.plan_id});
      await desk.refresh(input.connection_id);
    }),true);
  }),true);
}

function sendWorld(p,desk,contract) {
  const form=fold(p,"跨世界提交");
  const identity=field(form,"业务唯一标识");
  const read=payload(form,"共同输入",contract.input_schema);
  note(form,"两端都接受各自行动时才会写入。重复标识只能用于完全相同的输入。");
  button(form,"提交到两端",()=>desk.submit("submit_connection_operation",{
    connection_id:contract.connection_id,unique_identity:take(identity),input:read()
  }),true);
}
function sendExternal(p,desk,contract) {
  const connection_id=contract.connection_id;
  if (contract.can_input) {
    const form=fold(p,"向世界提交来源记录");
    const record=field(form,"来源记录标识"),revision=field(form,"来源修订","1");
    const occurred=field(form,"发生时刻"),received=field(form,"接收时刻");
    const unit=field(form,"来源单位",contract.expected_unit||"");
    if (contract.expected_unit) unit.readOnly=true;
    if (contract.unit_divisor) note(form,"原始数值将精确除以 "+contract.unit_divisor+"。");
    const read=payload(form,"原始值",contract.input_schema);
    button(form,"提交记录",()=>desk.submit("submit_external_input",{connection_id,
      record_id:take(record),raw_value:read(),raw_unit:unit.value.trim(),revision:integer(revision,true),
      occurred_tick:integer(occurred),received_tick:integer(received)}),true);
  }
  if (!contract.can_submit || !contract.operations?.length) return;
  const form=fold(p,"创建对外请求");
  const op=choose(form,"操作",contract.operations.map(name=>[name,name]));
  const key=field(form,"业务唯一标识",requestID());
  const inputs=stack(form);
  let read;
  op.onchange=()=>{
    inputs.replaceChildren();
    read=payload(inputs,"请求内容",contract.operation_contracts?.[op.value]?.input);
  };
  op.onchange();
  button(form,"提交给提供者",()=>desk.submit("submit_external_operation",{
    op:"submit",connection_id,operation:op.value,input:read()
  },take(key)),true);
}

const states={pending:"待处理",completed:"已处理",committed:"已写入世界",rejected:"已拒绝",withdrawn:"已撤回"};
function operationView(p,desk,contract,entry) {
  const connection_id=contract.connection_id;
  const pending=entry.status==="pending";
  const box=fold(p,(states[entry.status]||entry.status)+" · "+(entry.operation||entry.unique_identity||
    entry.record_id+" · r"+entry.revision),pending);
  const operation_id=entry.operation_id;
  note(box,(entry.completed_at||entry.submitted_at||"")+" · "+operation_id);
  if (entry.kind==="outbound") {
    el(box,"pre",JSON.stringify(entry.input,null,2));
    if (!pending && "result" in entry) show(box,"处理结果",entry.result);
  } else {
    for (const [field,name] of [["source","源世界"],["target","目标世界"]])
      if (entry[field+"_revision"]) note(box,name+" · r"+entry[field+"_revision"]+" · 行动 #"+entry[field+"_action"]+
        " · "+entry[field+"_state"]);
    if (entry.kind==="inbound") note(box,"世界采用 "+JSON.stringify(entry.adopted_value));
  }
  show(box,"完整回执",entry);
  if (!pending) return;
  if (contract.can_respond && desk.api.has("submit_external_operation")) {
    const mode=choose(box,"处理决定",[["complete","已处理"],["reject","拒绝"]]);
    const value=stack(box);
    let read;
    mode.onchange=()=>{
      const format=contract.operation_contracts?.[entry.operation];
      value.replaceChildren();
      const success=mode.value==="complete";
      read=payload(value,success?"实际结果":"拒绝原因",format?.[success?"result":"rejection"]);
    };
    mode.onchange();
    button(box,"提交决定",()=>desk.submit("submit_external_operation",{op:mode.value,connection_id,operation_id,result:read()}),true);
  }
  if (entry.can_withdraw) button(box,"撤回请求",()=>desk.submit("submit_external_operation",
    {op:"withdraw",connection_id,operation_id}));
}

async function inspect(parent,desk,row) {
  const {api}=desk;
  const external=row.kind==="external",key=row.kind+"_connection";
  const connection_id=row.connection_id;
  parent.replaceChildren();
  const data=await desk.call("get_"+key,{connection_id});
  if (!parent.isConnected) return;
  el(parent,"h3",connection_id+" · r"+data.revision);
  note(parent,data.source+" → "+(external?data.target_system:data.target));
  if (data.operation_count!=null) note(parent,"已记录 "+data.operation_count+" 项 · 待处理 "+data.pending_count+" 项");
  note(parent,!data.active?"连接已暂停":data.available?"可以提交新请求":"定义、权限或行动者已变化");
  show(parent,"连接内容",data);
  const controls=line(parent);
  if (data.can_manage && api.has("set_"+key)) {
    button(controls,data.active?"暂停连接":"恢复连接",()=>desk.run(async()=>{
      await desk.call("set_"+key,{connection_id,expected_revision:data.revision,enabled:!data.active});
      await desk.refresh(connection_id);
    }));
  }
  button(controls,"更新状态",()=>desk.run(()=>desk.refresh(connection_id)));
  if (data.available && external) sendExternal(parent,desk,data);
  if (data.available && !external && data.can_submit && api.has("submit_connection_operation")) sendWorld(parent,desk,data);
  if (!api.has("list_connection_operations")) return;
  const journal=stack(parent);
  const status=choose(journal,"操作记录",external?[["","全部状态"],...Object.entries(states)]:[["","全部状态"]]);
  const page=stack(journal);
  let next;
  const load=async more=>{
    const query={connection_id,limit:24};
    if (status.value) query.status=status.value;
    if (more && next) query.cursor=next;
    const rows=await desk.call("list_connection_operations",query);
    if (!more) page.replaceChildren();
    for (const entry of rows.items) operationView(page,desk,data,entry);
    if (!rows.items.length && !more) note(page,"没有可读取的记录。");
    next=rows.next_cursor;
    older.hidden=!next;
  };
  const older=button(journal,"继续读取",()=>desk.run(()=>load(true)));
  older.hidden=true;
  status.onchange=()=>desk.run(()=>load(false));
  await load(false);
}

export async function connectionDesk(parent,context,signal) {
  const api=await openWorkbench(signal);
  const all=api.scopes.filter(item=>item.world_key);
  if (signal.aborted) return;
  if (!all.length) return note(parent,"请先选择一个正在运行的世界。");
  const root=el(parent,"section",undefined,"tool-block mcp-console");
  const source=choose(root,"源世界与分支",all.map(row=>[row.world_key,row.title+" · "+row.world_key]),context.session.key);
  const toolbar=line(root);
  const alert=note(root,"");
  alert.setAttribute("role","status");
  const receipt=stack(root),selector=stack(root),body=stack(root);
  const desk={
    api,all,
    get scope(){return all.find(s=>s.world_key===source.value);},
    call(tool,data,id) {return api.call(tool,data,this.scope,id);},
    async run(fn) {
      if (root.inert || signal.aborted) return;
      root.inert=true;
      alert.textContent="";
      try {await fn();}
      catch (error) {
        if (!signal.aborted) {
          alert.textContent=error.message;
          alert.scrollIntoView({block:"nearest"});
        }
      } finally {root.inert=false;}
    },
    submit(name,data,id) {
      return this.run(async()=>{
        const result=await this.call(name,data,id);
        receipt.replaceChildren();
        el(receipt,"strong",(states[result.status]||"已收到回执")+" · "+result.operation_id);
        show(receipt,"本次回执",result);
        await this.refresh(data.connection_id);
      });
    },
    async refresh(preferred) {
      const rows=[];
      for (const kind of ["world","external"]) {
        const tool="list_"+kind+"_connections";
        if (api.has(tool)) rows.push(...await api.entries(tool,this.scope));
      }
      if (signal.aborted) return;
      selector.replaceChildren();
      body.replaceChildren();
      if (!rows.length) return note(body,"当前范围还没有可用连接。");
      const choice=choose(selector,"连接",rows.map(row=>[row.connection_id,(row.kind==="world"?"世界":"外部")+
        " · "+row.connection_id+" · "+(row.available?"可用":row.active?"需调整":"已暂停")]),preferred);
      const open=()=>inspect(body,this,rows.find(row=>row.connection_id===choice.value));
      choice.onchange=()=>this.run(open);
      await open();
    }
  };
  const start=external=>desk.run(async()=>{
    selector.replaceChildren();
    receipt.replaceChildren();
    await create(body,desk,external);
  });
  button(toolbar,"连接列表",()=>desk.run(()=>desk.refresh()));
  if (api.has("apply_world_connection")) button(toolbar,"＋ 连接世界",()=>start(false));
  if (api.has("apply_external_connection")) button(toolbar,"＋ 外部系统",()=>start(true));
  source.onchange=()=>desk.run(()=>{
    receipt.replaceChildren();
    return desk.refresh();
  });
  await desk.run(()=>desk.refresh());
}
