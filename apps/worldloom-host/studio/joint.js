import {creatorTool} from "./api.js";
import {parseProposal} from "./authoring-tools.js";
import {watchExecution} from "./commission.js";
import {schemaInput} from "./schema-input.js";

function append(parent,tag,text,style) {
  const item=document.createElement(tag);
  if (text!=null) item.textContent=text;
  if (style) item.className=style;
  parent.append(item);
  return item;
}

export function convergenceReport(parent,value) {
  if (!value) return;
  const panel=append(parent,"div",null,"tool-stack");
  append(panel,"strong","连续达标 "+value.successes+" / "+value.consecutive+" 轮");
  const table=append(panel,"table",null,"solve-errors");
  const header=append(append(table,"thead"),"tr");
  for (const title of ["读数","输入","输出","差值","允许偏差"]) append(header,"th",title);
  const body=append(table,"tbody");
  for (const [name,item] of Object.entries(value.terms)) {
    const row=append(body,"tr");
    append(row,"th",name);
    for (const n of ["from","to","delta","bound"]) append(row,"td",item[n],n==="delta"&&!item.met?"input-error":"");
  }
}

export function jointPanel(app,parent,models,sources,budgets,ui) {
  if (!app.services.supports("worldloom_authoring_agent") ||
      !["create_task","get_task","get_model_task","control_task"].every(service=>app.services.has(service,app.scope))) return;
  const {panel,stack,line,field,note,button,scalarField,pin}=ui;
  const root=panel(parent,"联合求值 · 将多个模型的结果传给彼此");
  const setup=stack(root);
  const title=field(setup,"任务名称");
  const pinning=field(setup,"来源修订",null,sources.map((s,i)=>[i,s.title+" · r"+s.draft.revision]));
  const order=field(setup,"计算顺序","simultaneous",[["simultaneous","各自读取上一轮，同轮申请一起发出"],
    ["sequential","依次更新，后面的节点可读取本轮已有值"]]);
  function number(p,name,value,min,max,step="any") {
    const element=field(p,name,value);
    element.type="number";element.step=step;element.required=true;
    if (min!=null) element.min=min;
    if (max!=null) element.max=max;
    return ()=>{
      if (!element.reportValidity()) throw Error("请填写有效的"+name);
      return element.valueAsNumber;
    };
  }
  const bounds=line(setup);
  const rounds=number(bounds,"最多几轮",12,2,128,1);
  const consecutive=number(bounds,"连续达标轮数",2,1,128,1);
  const budget=budgets.length?field(setup,"计算预算","",[["","按当前范围执行"],...budgets.map(r=>[r.budget_ref.id,r.budget_ref.id+" · "+r.unit])]):null;
  const nodes=stack(setup);
  const current=[];
  const linkChoices=new Set();
  function updateLinks() {
    for (const port of linkChoices) {
      const selected=port.choose.value;
      port.choose.replaceChildren(new Option("常量",""),...(port.reading?[new Option("世界读数","@world")]:[]),...current.map(row=>new Option(row.id.value||"未命名",row.uid)));
      if (selected && (port.reading && selected==="@world" || current.some(row=>row.uid===selected))) port.choose.value=selected;
      else if (selected) port.choose.add(new Option("请选择新的来源",selected,true,true));
      port.choose.onchange();
    }
  }
  let counter=0;
  function add() {
    if (current.length>=16) throw Error("一组最多 16 个模型。");
    const root=stack(nodes);
    const head=line(root);
    const id=field(head,"输出名","v"+(++counter));
    const model=field(root,"选择能力版本",null,models.map((m,i)=>[i,pin(m)]));
    const params=line(root);
    const readInitial=number(params,"初值",0);
    const readBound=number(params,"绝对误差",0,0);
    const readRatio=number(params,"相对误差",0,0,.999999999999);
    const pins=stack(root);
    const row={uid:String(counter),id};
    current.push(row);
    const ports=new Set();
    const drop=()=>{for (const p of ports) linkChoices.delete(p);ports.clear();};
    id.oninput=updateLinks;
    button(head,"移除",()=>{
      current.splice(current.indexOf(row),1);
      drop();root.remove();
      updateLinks();invalidate();
    });
    model.onchange=()=>{
      pins.replaceChildren();drop();
      const chosen=models[Number(model.value)];
      const remote=chosen.kind==="contract";
      const output=remote?field(pins,"读数在结果中的路径 · 首项序号为 1","[]"):null;
      if (remote) append(panel(pins,"可读取的结果格式"),"pre",JSON.stringify(chosen.output_schema,null,2));
      const execution=remote?null:field(pins,"执行方式","host",[["host","宿主执行所选制品"],["leased","交由提供者领取"]]);
      const provider=field(pins,"领取者 · 可留空",null,remote?[["","任一获准的提供者"],
        ...(chosen.providers||[]).map(name=>[name,name])]:undefined);
      if (execution) {
        execution.onchange=()=>provider.parentElement.hidden=execution.value==="host";
        execution.onchange();
      }
      const bindings=remote && chosen.input_schema.type!=="object"?null:ui.worldPorts(app,pins,()=>sources[Number(pinning.value)].draft,pinning);
      function inputPort(name,schema) {
        const box=stack(pins);
        const choose=field(box,name+" · 读入",null,[]);
        const slot={choose,reading:bindings?.select(box,name)};
        linkChoices.add(slot);ports.add(slot);
        const literal=stack(box);
        const raw=schema?null:scalarField(literal,name,undefined);
        const text=field(box,"遇到数值文本时","number",[["number","转成数值"],["raw","按原类型传递"]]);
        let readValue;
        choose.onchange=()=>{
          literal.hidden=!!choose.value;text.parentElement.hidden=!choose.value||choose.value==="@world";
          if (slot.reading) slot.reading.pane.hidden=choose.value!=="@world";
          if (!choose.value && schema && !readValue) readValue=schemaInput(literal,name,schema);
        };
        return ()=>{
          if (!choose.value) return (readValue||raw)();
          if (choose.value==="@world") {slot.reading.bind();return undefined;}
          const from=current.find(source=>source.uid===choose.value);
          if (!from) throw Error("请为 "+name+" 补选来源。");
          return {$output:from.id.value.trim(),...(text.value==="raw"?{raw:true}:{})};
        };
      }
      const schema=chosen.input_schema;
      let input;
      if (remote && schema.type!=="object") input=inputPort("输入",schema);
      else {
        const names=remote?Object.keys(schema.properties||{}):chosen.inputs;
        const map=names.map(name=>{
          const optional=remote&&!schema.required?.includes(name);
          const use=optional?field(pins,name+" · 可选","no",[["no","省略"],["yes","传入"]]):null;
          const read=inputPort(name,remote?schema.properties[name]:null);
          const container=pins.lastElementChild;
          if (use) {use.onchange=()=>container.hidden=use.value==="no";use.onchange();}
          return [name,()=>!use||use.value==="yes"?read():undefined];
        });
        input=()=>Object.fromEntries(map.map(([name,read])=>[name,read()]).filter(([,value])=>value!==undefined));
      }
      const advanced=panel(pins,"自定义嵌套输入");
      note(advanced,'可选。填写后使用这里的输入。用 {"$output":"输出名"} 引用其他节点。');
      const direct=field(advanced,"完整输入 · JSON","","code");
      row.read=()=>{
        bindings?.reset();
        const task={id:id.value.trim(),capability_id:chosen.capability_id,model:chosen.model,
          execution:execution?.value||"leased",input:direct.value.trim()?parseProposal(direct.value):input(),
          initial:readInitial(),absolute:readBound(),relative:readRatio()};
        bindings?.attach(task);
        if (output) task.path=parseProposal(output.value);
        if (task.execution==="leased" && provider.value.trim())
          task.provider={authority:app.scope.scope.project.authority,subject:provider.value.trim()};
        return task;
      };
      updateLinks();
    };
    model.onchange();
  }
  const actions=line(setup);
  const summary=stack(root);
  const output=stack(root);
  function invalidate() {summary.replaceChildren();}
  setup.oninput=invalidate;
  button(actions,"＋ 加入计算",()=>app.run(()=>{add();invalidate();}));
  app.action(actions,"生成计划","create_task",async()=>{
    invalidate();
    if (!current.length || !title.value.trim()) throw Error("请输入任务名称并添加计算。");
    const solve={world:sources[Number(pinning.value)].draft,order:order.value,nodes:current.map(row=>row.read()),
      max_rounds:rounds(),consecutive:consecutive()};
    const result=await creatorTool("agent",{op:"couple",solve},{signal:app.signal});
    const {program,repeat,completion,max_steps,max_evaluations}=result;
    const request={title:title.value.trim(),program,repeat,completion};
    if (budget?.value) request.budget_ref=budgets.find(row=>row.budget_ref.id===budget.value).budget_ref;
    note(summary,"固定在 r"+solve.world.revision+" · 最多 "+max_evaluations+" 次求值 · "+max_steps+" 个工具步骤");
    append(panel(summary,"查看计算输入、取值、误差和交付条件"),"pre",JSON.stringify(request,null,2));
    app.action(summary,"保存为任务","create_task",async()=>{
      const {task_ref}=await app.invoke("create_task",request);
      invalidate();
      setup.inert=true;
      const refresh=async()=>{
        const task=await app.invoke("get_task",{task:task_ref});
        if (app.signal.aborted || !output.isConnected) return;
        output.replaceChildren();
        append(output,"strong",task.title+" · "+task_ref.id);
        const round=task.round_input?.number||1;
        note(output,"第 "+round+" / "+repeat.max_rounds+" 轮 · 本轮已完成 "+(task.results?.length||0)+" / "+program.length+" 步");
        if (task.problem) note(output,task.problem);
        const record=task.outcome?.convergence || task.rounds?.at(-1)?.convergence;
        if (record) {
          if (!task.outcome?.convergence) note(output,"上一轮结果");
          convergenceReport(output,record);
        }
        if (task.state==="completed") note(output,"求解已收敛。可在任务面板读取各项交付物，或将它们用于后续任务。");
        else if (task.state==="unmet") note(output,"未满足停止条件。可以在任务面板调整约定。");
        const call=command=>app.run(async()=>{
          const active=command==="start" || command==="resume";
          await app.invoke("control_task",{command,task:task_ref,expected_plan_revision:task.plan_revision,
            ...(active?{max_steps,background:true,continue_on_result:true}:{})});
          await refresh();
        });
        const commandBar=line(output);
        if (task.state==="planned") button(commandBar,"开始求解",()=>call("start"),true);
        if (!task.awaiting && ["paused","blocked","waiting"].includes(task.state)) button(commandBar,"继续求解",()=>call("resume"),true);
        if (task.state==="running" || task.awaiting) button(commandBar,"暂停",()=>call("pause"));
        if (!["completed","cancelled","cancelling"].includes(task.state)) button(commandBar,"取消任务",()=>call("cancel"));
        button(commandBar,"刷新进度",()=>app.run(refresh));
        if (["cancelled","completed","unmet"].includes(task.state)) button(commandBar,"编辑新计划",()=>{
          setup.inert=false;output.replaceChildren();
        });
        watchExecution(output,app.services,app.scope,task,app.signal,refresh,error=>{app.message.textContent=error.message;});
      };
      await refresh();
    },true);
  },true);
}
