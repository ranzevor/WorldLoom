import {parseProposal} from "./authoring-tools.js";
import {querySet,combinedResults} from "./world-browser.js";
import {openWorkbench} from "./mcp-console.js";

function el(p,tag,text,cls) {
  const node=document.createElement(tag);
  if (text!=null) node.textContent=text;
  if (cls) node.className=cls;
  p.append(node);
  return node;
}
function field(p,label,value="",items) {
  const item=el(el(p,"label",label),items?"select":"input");
  if (items) item.replaceChildren(...items.map(([v,text])=>new Option(text,v)));
  if (value!==undefined) item.value=String(value);
  return item;
}
const row=p=>el(p,"div",null,"compose-line");
const stack=p=>el(p,"div",null,"tool-stack");
const note=(p,text)=>el(p,"p",text,"wl-hint");
function fold(p,title) {
  const item=el(p,"details",null,"tool-record");
  el(item,"summary",title);
  return stack(item);
}
function integer(input,name,signed=false) {
  if (!(signed?/^-?(0|[1-9]\d*)$/:/^(0|[1-9]\d*)$/).test(input.value.trim())) {
    input.focus();
    throw Error(name+"需要"+(signed?"整数":"非负整数")+"。");
  }
  return input.value.trim();
}

const stops={
  target_crossed:"角色行动结束时已过目标时刻",target_time:"达到目标时间",step_limit:"达到本次步数上限",condition_met:"已满足停止条件",
  condition_unavailable:"停止条件无法继续读取",rule_rejected:"世界法则拒绝继续",pending_action:"有待处理的到期行动",
  cancelled:"已停止推进",instance_changed:"实例已改变",boundary_changed:"世界发生其他变化",
  authorization_changed:"授权范围已改变",metering_unknown:"等待用量结算",suspended:"世界已暂停",
  persistence_failed:"保存失败",clock_mismatch:"实际时钟和预期步长不一致",clock_regressed:"世界时间倒退"
};

let nextChoice=1;
const measures=[["field","对象属性"],["present","对象存在"],["time","世界时刻"],["revision","世界修订"],
  ["relations","有效关系数"],["count","对象数"],["sum","合计"],["mean","平均"],["min","最小"],["max","最大"],
  ["any","任一为真"],["all","全部为真"]];

function objectiveCondition(parent,fields,items,remove) {
  const block=stack(parent);
  const group=row(block);
  const kind=field(group,"观察量","field",measures);
  const clear=el(group,"button","移除","wl-text-btn");
  clear.type="button";
  const controls=stack(block);
  const selectField=(p,title,list,optional=false)=>field(p,title,optional?"":list[0]?.field_id,
    [...(optional?[["","不限制"]]:[]),...list.map(f=>[f.field_id,(f.label||f.name)+" · #"+f.field_id])]);
  const selectEntity=(p,title)=>{
    const item=field(p,title);
    item.inputMode="numeric";
    const options=el(p,"datalist");
    options.id="objective-"+nextChoice++;
    item.setAttribute("list",options.id);
    for (const object of items) options.append(new Option(object.name||object.entity_id,object.entity_id));
    return item;
  };
  let take;
  const comparison=(box,readType)=>{
    let read;
    return {
      refresh() {
        box.replaceChildren();
        const type=readType();
        const numeric=type==="int" || type==="real";
        const choices=[["eq","等于"],["ne","不等于"]];
        if (numeric) choices.push(["gte","至少"],["lte","至多"],["gt","大于"],["lt","小于"]);
        const op=field(box,"比较","eq",choices);
        const value=field(box,"目标值",type==="bool"?"true":"",type==="bool"?[["true","是"],["false","否"]]:null);
        const tolerance=numeric?field(box,"数值容差","0"):null;
        read=()=>{
          const data={op:op.value,value:value.value};
          if (numeric) {
            data.value=type==="int"?integer(value,"目标值",true):value.value.trim();
            if (!data.value || !Number.isFinite(Number(data.value))) throw Error("请填写数值目标。");
            const margin=Number(tolerance.value);
            if (!Number.isFinite(margin) || margin<0) throw Error("请填写非负容差。");
            if (margin) data.tolerance=margin;
          } else if (type==="bool") data.value=value.value==="true";
          return data;
        };
      },
      read:()=>read()
    };
  };
  kind.onchange=()=>{
    controls.replaceChildren();
    const metric=kind.value;
    const subject=metric==="field" || metric==="present";
    const aggregate=["count","sum","mean","min","max","all","any"].includes(metric);
    const entity=subject?selectEntity(controls,"对象编号"):null;
    const bool=["any","all","present"].includes(metric);
    const available=fields.filter(f=>!aggregate || metric==="count" || (bool?f.kind==="bool":["int","real"].includes(f.kind)));
    const column=aggregate || metric==="field"?selectField(controls,"属性",available,metric==="count"):null;
    const ids=aggregate?field(controls,"限定对象编号 · 用空格分隔，留空观察全部"):null;
    let where;
    if (aggregate) {
      const filter=selectField(controls,"仅统计满足此属性条件的对象",fields,true);
      const condition=row(controls);
      const editor=comparison(condition,()=>fields.find(f=>String(f.field_id)===filter.value)?.kind);
      filter.onchange=()=>filter.value?editor.refresh():condition.replaceChildren();
      where=()=>filter.value?{field_id:filter.value,...editor.read()}:null;
    }
    let link;
    if (metric==="relations") {
      const label=field(controls,"关系名称 · 可选");
      const type=field(controls,"关系类型编号 · 可选");
      const pair=row(controls);
      const from=selectEntity(pair,"起点编号 · 可选"),to=selectEntity(pair,"终点编号 · 可选");
      link=()=>{
        const edge={};
        if (label.value.trim()) edge.label=label.value.trim();
        for (const [name,input] of [["type_id",type],["from",from],["to",to]])
          if (input.value.trim()) edge[name]=integer(input,"关系筛选");
        return edge;
      };
    }
    const target=comparison(row(controls),()=>bool?"bool":metric==="mean"?"real":
      !column || metric==="count"?"int":fields.find(f=>String(f.field_id)===column.value)?.kind);
    if (column) column.onchange=()=>target.refresh();
    target.refresh();
    take=()=>{
      const result={metric,...target.read(),...link?.()};
      if (entity) result.entity_id=integer(entity,"对象编号");
      if (column?.value) result.field_id=column.value;
      else if (column && metric!=="count") throw Error("当前视角缺少可比较的属性。");
      if (ids?.value.trim()) {
        result.entities=ids.value.trim().split(/[\s,，]+/u);
        if (result.entities.some(id=>!/^[1-9][0-9]*$/.test(id))) throw Error("请填写一组正整数编号。");
      }
      const condition=where?.();
      if (condition) result.where=condition;
      return result;
    };
  };
  kind.onchange();
  const read=()=>take();
  clear.onclick=()=>{remove(read);block.remove();};
  return read;
}

async function objectives(p,service,state) {
  const {scope,call,button,has,schemas}=service;
  if (!has("evaluate_objective",scope) || !state.resident) return {};
  const group=fold(p,"世界目标");
  const records=has("list_objectives",scope)?await service.listObjectives():[];
  let follow=false;
  const entries=records.map(entry=>[entry.objective.content_id,(entry.active?"生效中 · ":"")+entry.title+" · "+entry.objective.version+
    " · "+(entry.view==="author"?"作者":"参与者")]);
  const selected=field(group,"目标版本","",[["","自定义条件"],...entries]);
  const objective=()=>records.find(entry=>entry.objective.content_id===selected.value)?.objective;
  const stored=stack(group),editor=stack(group),panel=row(editor),clauses=stack(editor);
  const mode=field(panel,"判定","all",[["all","全部满足"],["any","任一满足"]]);
  const view=field(panel,"观察范围",scope.author?"author":"actor",
    [["actor","参与者视角"],...(scope.author?[["author","作者视角"]]:[])]);
  const checks=new Set();
  const criteria=()=>{
    if (!checks.size) throw Error("请先添加一项目标条件。");
    return {view:view.value,mode:mode.value,conditions:Array.from(checks,read=>read())};
  };
  let snapshot;
  view.onchange=()=>{
    snapshot=null;
    checks.clear();
    clauses.replaceChildren();
  };
  button(editor,"＋ 添加条件",async()=>{
    if (!snapshot) {
      const request={world:{resource:scope.scope.world,revision:"0"},view:{schema:schemas.identifier,value:view.value},
        query:{schema:schemas.value,value:{op:"group",items:[{id:"names",query:{op:"entities",limit:256}},{id:"meta",query:{op:"fields"}}]}}};
      const {items}= (await call("query_world",request)).answer.value;
      snapshot={fields:items.meta.answer.fields,entities:items.names.answer.entities};
    }
    checks.add(objectiveCondition(clauses,snapshot.fields,snapshot.entities,entry=>checks.delete(entry)));
  });
  const display=stack(group);
  if (has("register_objective",scope)) {
    const form=fold(editor,"登记为可复用的目标");
    const id=field(form,"目标标识"),title=field(form,"名称"),version=field(form,"版本","1");
    button(form,"登记目标版本",async()=>{
      const change={...criteria(),objective_id:id.value.trim(),version:version.value.trim(),title:title.value.trim()};
      if (!change.objective_id || !change.version || !change.title) throw Error("请填写标识、版本和名称。");
      const response=await call("register_objective",change);
      await service.refresh();
      return "已登记 "+response.title+" · "+response.objective.version;
    });
  }
  selected.onchange=()=>{
    follow=false;
    history.replaceChildren();
    editor.hidden=!!selected.value;
    stored.replaceChildren();
    display.replaceChildren();
    const ref=objective();
    if (!ref) return;
    el(stored,"code",ref.content_id);
    const entry=records.find(record=>record.objective.content_id===ref.content_id);
    const active=entry.active_objective;
    note(stored,entry.active?"这是当前采用的版本。":active?"当前采用 "+active.version:"尚无可读取的生效版本。");
    if (active) {
      const watch=field(stored,"评价依据","fixed",[["fixed","所选版本"],["active","读取时生效的版本"]]);
      watch.onchange=()=>{follow=watch.value==="active";};
    }
    if (has("get_objective",scope) && has("register_objective",scope)) {
      const copy=fold(stored,"在这份目标上修订");
      button(copy,"载入名称与判据",async()=>{
        const record=await call("get_objective",{objective:ref});
        if (selected.value!==ref.content_id) return;
        copy.replaceChildren();
        const title=field(copy,"新名称",record.title);
        const version=field(copy,"新版本");
        const criteria=el(el(copy,"label","目标判据"),"textarea");
        criteria.rows=10;
        criteria.spellcheck=false;
        criteria.value=JSON.stringify(record.criteria,null,2);
        button(copy,"登记修订",async()=>{
          const data=parseProposal(criteria.value);
          if (!title.value.trim() || !version.value.trim() || !Array.isArray(data?.conditions))
            throw Error("请填写新版本、名称和条件列表。");
          const result=await call("register_objective",{objective_id:ref.resource.id,title:title.value.trim(),
            version:version.value.trim(),view:data.view,mode:data.mode,conditions:data.conditions});
          await service.refresh();
          return "已登记 "+result.title+" · "+result.objective.version;
        });
      });
    }
    if (!entry.active && has("propose_objective",scope)) {
      const propose=fold(stored,"切换当前采用的目标");
      note(propose,"首次采用涉及名称与判据两类策略。变更时只需处理实际修改的类别。");
      const auto=field(propose,"处理方式","submit",[["submit","仅提交提议"],
        ...(has("adopt_change",scope)?[["auto","符合自动采用策略时立即切换"]]:[])]);
      button(propose,"提交版本 "+ref.version,async()=>{
        const request={objective:ref,...(active?{expected_active:active}:{initialize:true}),
          apply_if_automatic:auto.value==="auto"};
        if (request.apply_if_automatic && !window.confirm("若全部变动允许自动采用，将当前目标切换到 "+entry.title+" · "+ref.version+"？")) return;
        const result=await call("propose_objective",request);
        if (result.activated) {
          await service.refresh();
          return "已启用 "+entry.title+" · "+ref.version;
        }
        display.replaceChildren();
        el(display,"strong","已提交采用提议");
        for (const part of result.parts) {
          const key=part.category==="objective_title"?"title":"criteria";
          const text=key==="title"?"名称":"判据";
          const change=fold(display,text+"变化");
          el(change,"pre",JSON.stringify({原值:part.source_baseline_value?.[key],新值:part.proposed_value[key]},null,2));
        }
        el(display,"code",result.candidate_ref.id);
        return result.reason||"可在采用策略中查看或处理此提议。";
      });
    }
    button(stored,"读取判据",async()=>{
      const detail=await call("get_objective",{objective:ref});
      if (selected.value!==ref.content_id) return;
      display.replaceChildren();
      el(display,"pre",JSON.stringify(detail.criteria,null,2));
    });
  };
  button(group,"评价当前状态",async()=>{
    const choice=objective();
    const result=await call("evaluate_objective",choice?(follow?{active_id:choice.resource.id}:{objective:choice}):criteria());
    display.replaceChildren();
    el(display,"strong",(result.satisfied?"已满足":"未满足")+" · t "+result.evaluated_time+" · r"+result.revision);
    if (result.objective) note(display,"判据版本 "+result.objective.version+(result.activation?" · 按采用决定 "+result.activation.id:""));
    note(display,"满足 "+result.matched+" / "+result.conditions.length+" 项");
    for (const entry of result.conditions) {
      const title=measures.find(([id])=>entry.metric===id)?.[1]||entry.metric;
      const group=fold(display,(entry.satisfied?"✓ ":"× ")+title+" · "+entry.actual+" / "+entry.expected);
      el(group,"pre",JSON.stringify(entry,null,2));
    }
    el(display,"code",result.criteria_id);
  },true);
  const period=fold(group,"评价一段历史");
  period.parentElement.hidden=!scope.author;
  note(period,"区间包含起始时刻，不含截止时刻。每次已提交的变化各计一次，包括同一时刻先后发生的行动。");
  const range=row(period);
  const start=field(range,"起始时刻");
  const end=field(range,"截止时刻");
  const first=field(period,"起始修订 · 可选");
  const all=field(period,"时间要求","all",[["all","每次都达标"],["any","至少一次达标"]]);
  const history=stack(period);
  button(period,"读取区间",async()=>{
    const choice=objective();
    const record=records.find(item=>item.objective.content_id===selected.value);
    if ((record?.view||view.value)!=="author") throw Error("读取历史需要选择作者视角的目标。");
    const query=choice?(follow?{active_id:choice.resource.id}:{objective:choice}):criteria();
    const interval={start:integer(start,"起始时刻",true),end:integer(end,"截止时刻",true),mode:all.value};
    if (BigInt(interval.start)>=BigInt(interval.end)) throw Error("截止时刻需要晚于起始时刻。");
    if (first.value.trim()) interval.start_revision=integer(first,"起始修订");
    const data=await call("evaluate_objective",{...query,interval});
    history.replaceChildren();
    const title=data.complete?(data.satisfied?"区间达标":"区间未达标"):"区间尚不完整";
    el(history,"strong",title+" · "+data.matched+" / "+data.points.length+" 次达标");
    if (data.objective) note(history,"采用判据 "+data.objective.version+" · "+data.criteria_id);
    if (!data.complete) note(history,({
      end_pending:"世界尚未推进到截止时刻，当前时刻为 "+data.evaluated_time,
      missing_revision:"指定的起始修订不在这一时刻或已不可读。",
      history_gap:"现有变化记录未覆盖完整起点。可选定一个已有的时刻与修订作为起点。",
      missing_change:"缺少重建状态所需的变化记录。",
      missing_reading:"部分目标在指定时刻不能读取。",
      no_record:"这个区间内没有已提交的变化。"
    })[data.incomplete_reason]||data.incomplete_reason);
    if (data.points.length && !data.interval.anchored) {
      button(history,"从首个可读修订开始",()=>{
        first.value=data.points[0].revision;start.value=data.points[0].time;
        return "已选择起点修订 "+first.value+"，请按新范围读取。";
      });
    }
    let previous;
    for (const point of data.points) {
      const state=!point.complete?"未判定":point.satisfied?(previous===false?"恢复":"满足"):(previous?"失守":"未满足");
      previous=point.satisfied;
      const tick=fold(history,"t "+point.time+" · r"+point.revision+" · "+state);
      if (point.action_id && point.action_id!=="0") note(tick,"行动 #"+point.action_id+" · 法则 #"+point.rule_id);
      for (const [i,item] of point.conditions.entries()) {
        const clause=data.conditions[i];
        const method=clause.metric||"field";
        const label=measures.find(([key])=>key===method)?.[1]||method;
        note(tick,label+" · "+(!item.available?"缺少读数":String(item.actual)+" / "+clause.value+
          (item.satisfied?" · 满足":" · 未满足")));
      }
    }
  });
  for (const record of records) if (record.active) entries.push(["follow/"+record.objective.resource.id,
    "跟随 · "+record.objective.resource.id+" · 以推进开始时的版本为准"]);
  return {entries,records};
}

function condition(p,fields,entities,remove) {
  const box=stack(fold(p,"停止条件"));
  box.parentElement.open=true;
  const entity=field(box,"对象",entities[0]?.entity_id,entities.map(e=>[e.entity_id,e.name||"#"+e.entity_id]));
  const key=field(box,"属性","",[]);
  const values=row(box);
  let read;
  key.onchange=()=>{
    values.replaceChildren();
    const meta=fields.find(f=>String(f.field_id)===key.value);
    if (!meta) {read=null;return;}
    const actual=entities.find(e=>e.entity_id===entity.value).fields[key.value];
    const numeric=meta.kind==="int"||meta.kind==="real";
    const comparisons=[["eq","等于"],["ne","不等于"]];
    if (numeric) comparisons.push(["gte","至少"],["lte","至多"],["gt","高于"],["lt","低于"]);
    const op=field(values,"比较","eq",comparisons);
    const wanted=field(values,"目标值",actual,meta.kind==="bool"?[["true","是"],["false","否"]]:null);
    const tolerance=numeric?field(values,"容差","0"):null;
    read=()=>{
      let value=wanted.value;
      if (meta.kind==="bool") value=value==="true";
      else if (meta.kind==="int") value=integer(wanted,"目标值",true);
      else if (numeric) {
        if (!value.trim() || !Number.isFinite(Number(value))) throw Error("请填写有限数值。");
        value=Number(value);
      }
      const result={entity_id:entity.value,field_id:key.value,op:op.value,value};
      if (tolerance) {
        result.tolerance=Number(tolerance.value);
        if (!Number.isFinite(result.tolerance) || result.tolerance<0) throw Error("容差应为非负数。");
      }
      return result;
    };
  };
  entity.onchange=()=>{
    const item=entities.find(e=>e.entity_id===entity.value);
    key.replaceChildren(...fields.filter(f=>item && Object.hasOwn(item.fields,String(f.field_id)))
      .map(f=>new Option(f.label||f.name,String(f.field_id))));
    key.onchange();
  };
  entity.onchange();
  const take=()=>{if (!read) throw Error("对象缺少可比较的属性。");return read();};
  const clear=el(box,"button","移除条件","wl-text-btn");
  clear.type="button";
  clear.onclick=()=>{box.parentElement.remove();remove(take);};
  return take;
}

function budgets(p,records,service) {
  const {button,call,has,refresh}=service;
  if (!has("list_resource_budgets")) return;
  el(p,"strong","作用范围内的预算");
  if (!records.length) note(p,"还没有为此范围分配预算。");
  for (const rec of records) {
    const budget=rec.budget_ref;
    const panel=fold(p,budget.id+" · "+rec.available+" / "+rec.limit+" "+rec.unit);
    note(panel,(rec.closed?"已关闭":rec.parent_budget?"来自 "+rec.parent_budget.id:"独立额度")+
      " · 已用 "+rec.consumed+" · 在途 "+rec.direct_reserved+" · 子预算预留 "+rec.child_preallocated_reserved);
    if (rec.deficit!=="0") note(panel,"当前占用超出新额度 "+rec.deficit);
    const canManage=has("revise_resource_budget") && !rec.closed && (!rec.bound_world_branches.length ||
      rec.bound_world_branches.some(bound=>["project","instance","world","branch","application_binding"].every(k=>
        bound[k]?.id===service.scope.scope[k]?.id)));
    if (canManage) {
      const edit=fold(panel,"调整额度");
      const limit=field(edit,"新额度",rec.limit);
      const label=el(edit,"label","额度不足时撤销尚未开始的预留");
      const cancel=el(label,"input");
      cancel.type="checkbox";
      button(edit,"保存调整",async()=>{
        const change=await call("revise_resource_budget",{budget,new_limit:integer(limit,"新额度"),expected_limit:rec.limit,
          authorize_cancel_unsent:cancel.checked});
        await refresh();
        return "调整后可用 "+change.post_available+" "+rec.unit;
      });
      if (rec.parent_budget && has("close_resource_budget")) button(edit,"关闭子预算",async()=>{
        if (!window.confirm("关闭子预算「"+budget.id+"」并释放未用额度？")) return;
        await call("close_resource_budget",{budget,confirm:true});
        await refresh();
        return "子预算已关闭。";
      });
    }
    const usage=stack(panel);
    const load=async cursor=>{
      const page=await call("get_resource_budget",{budget,limit:32,cursor});
      if (!cursor) usage.replaceChildren();
      usage.querySelector("button")?.remove();
      for (const reservation of page.reservations) {
        const title=reservation.holding?"持有 "+reservation.reserved_amount:
          reservation.metering_receipt_ref?"消耗 "+reservation.consumed_amount:"已释放";
        const info=fold(usage,title+" · "+reservation.reservation_id);
        el(info,"pre",JSON.stringify(reservation,null,2));
      }
      if (!page.reservations.length) note(usage,"此预算没有直接预留。");
      if (page.next_cursor) button(usage,"继续读取",()=>load(page.next_cursor));
    };
    if (has("get_resource_budget")) button(panel,"读取用量与回执",()=>load());
  }
  if (!has("create_resource_budget")) return;
  const editor=fold(p,"新建或派生预算");
  const id=field(editor,"预算标识");
  const parent=field(editor,"额度来源","",[["","当前范围"],...records.filter(r=>r.active&&!r.closed)
    .map(r=>[r.budget_ref.id,r.budget_ref.id+" · "+r.unit])]);
  const mode=field(editor,"派生方式","preallocated",[["preallocated","预分配"],["shared","共享上级额度"]]);
  const unit=field(editor,"计量单位","simulation_steps",[["simulation_steps","世界步数"],["compute_units","计算单位"],["model_evaluations","制品求值或契约交付次数"]]);
  const limit=field(editor,"额度");
  parent.onchange=()=>{mode.parentElement.hidden=!parent.value;unit.parentElement.hidden=Boolean(parent.value);};
  parent.onchange();
  button(editor,"创建预算",async()=>{
    const budget_id=id.value.trim();
    if (!budget_id) throw Error("请填写独立的预算标识。");
    const source=parent.value?{parent_budget_id:parent.value,derivation_mode:mode.value}:{unit:unit.value};
    await call("create_resource_budget",{budget_id,limit:integer(limit,"额度"),...source});
    await refresh();
    return "已创建预算 "+budget_id;
  },true);
}

function checkpointDesk(p,service,state) {
  const {scope,has,call,button,schemas}=service;
  if (!scope.author || !state.resident || !has("query_world")) return;
  const block=fold(p,"存档、恢复与历史分支");
  const {world}=scope.scope;
  let revision=String(state.revision),cursor;
  const target=()=>({resource:world,revision});
  const notice=note(block,"只读取当前实例可见的存档。");
  const tools=row(block);
  const list=stack(block);
  const info=(parent,id,result)=>{
    const entry=fold(parent,id);
    el(entry,"pre",JSON.stringify(result,null,2));
  };
  const operate=async()=>{await service.refresh();};
  const load=async fresh=>{
    if (fresh) {cursor=undefined;list.replaceChildren();}
    const value={op:"checkpoints",limit:24};
    if (cursor) value.cursor=cursor;
    const snapshot={resource:world,revision:fresh?"0":revision};
    const page=await call("query_world",{world:snapshot,view:{schema:schemas.identifier,value:"author"},
      query:{schema:schemas.value,value}});
    const rows=page.answer.value.checkpoints;
    revision=page.boundary.revision;
    cursor=page.next_cursor;
    for (const record of rows) {
      const reference=record.reference;
      const box=fold(list,(record.label||record.checkpoint_id)+" · t "+record.world_time+" · r"+record.revision);
      note(box,(record.storage==="archive"?"压缩存储":"在线存储")+" · "+
        (record.bytes/1024).toLocaleString(undefined,{maximumFractionDigits:1})+" KiB · "+record.checkpoint_id);
      info(box,"内容与版本",record);
      if (has("create_world_branch")) {
        const branch=fold(box,"从这里建立分支");
        const id=field(branch,"新分支编号");
        button(branch,"建立分支",async()=>{
          if (!id.value.trim()) throw Error("请填写新分支编号。");
          await call("create_world_branch",{new_branch_id:id.value.trim(),checkpoint:reference,world});
          return "已从此存档创建分支 "+id.value.trim()+"。";
        });
      }
      if (has("plan_history_change")) {
        const branch=fold(box,"改写历史并建立分支");
        const id=field(branch,"独立分支编号");
        const actions=stack(branch);
        const rows=new Set();
        const decisions=stack(branch);
        const add=()=>{
          const entry=stack(actions);
          const type=field(entry,"操作","step",[["step","推进一步"],["act","提交行动"],["cancel","取消持续行动"]]);
          const area=stack(entry);
          let read;
          type.onchange=()=>{
            area.replaceChildren();
            if (type.value==="step") read=()=>({op:"step"});
            else if (type.value==="cancel") {
              const id=field(area,"正在进行的行动编号");
              read=()=>({op:"cancel",action_id:integer(id,"行动编号")});
            } else {
              const rule=field(area,"行动编号"),actor=field(area,"行动者编号");
              const target=field(area,"目标编号 · 按需填写"),amount=field(area,"整数或具名参数对象 · 按需填写");
              read=()=>({op:"act",rule_id:integer(rule,"行动编号"),actor:integer(actor,"行动者"),
                ...(target.value.trim()?{target:integer(target,"目标")}:{ }),
                ...(amount.value.trim()?{parameters:amount.value.trim().startsWith("{")?parseProposal(amount.value):integer(amount,"参数",true)}:{ })});
            }
          };
          type.onchange();
          const collect=()=>read();rows.add(collect);
          button(entry,"移除这一步",()=>{entry.remove();rows.delete(collect);decisions.replaceChildren();});
          decisions.replaceChildren();
        };
        branch.addEventListener("input",()=>decisions.replaceChildren());
        button(branch,"＋ 增加一步",add);
        button(branch,"规划历史分支",async()=>{
          if (!rows.size || !id.value.trim()) throw Error("请填写新分支编号和行动。");
          const input={checkpoint_id:record.checkpoint_id,new_branch_id:id.value.trim(),actions:Array.from(rows,take=>take())};
          const plan=await call("plan_history_change",input);
          decisions.replaceChildren();
          note(decisions,"原时刻 "+plan.initial_time+" → "+plan.world_time+" · "+plan.action_count+" 步");
          info(decisions,"历史变更计划",plan);
          if (has("apply_history_change")) button(decisions,"按本次计划建立分支",async()=>{
            const change=await call("apply_history_change",{...input,change_id:plan.change_id,confirm:true});
            info(decisions,"实际建立的分支",change);
            return "已建立独立历史分支。";
          },true);
        });
      }
      if (has("restore_checkpoint")) {
        const restore=button(box,"恢复至当前分支",async()=>{
          if (!window.confirm("恢复「"+scope.title+"」至存档 "+record.checkpoint_id+"？当前进度将被替换，参与者需要重新连接。")) return;
          await call("restore_checkpoint",{checkpoint:reference,target:target(),execution_profile:scope.execution_profile,
            storage_profile:scope.storage_profile});
          await operate();
          return "已恢复存档 "+record.checkpoint_id+"。";
        });
        restore.disabled=state.advancing;
      }
      if (has("plan_data_retention")) {
        const archive=fold(box,"调整存储");
        const result=stack(archive);
        button(archive,"读取存储计划",async()=>{
          const input={checkpoint_id:record.checkpoint_id};
          const plan=await call("plan_data_retention",input);
          result.replaceChildren();
          for (const message of plan.blockers) note(result,message);
          info(result,"存储影响",plan);
          if (plan.stage==="archived") return "已使用压缩存储。";
          if (plan.stage!=="planned" || !has("apply_data_retention")) return;
          note(result,"此存档将改由压缩存储读取，并释放在线文件。可继续查看、恢复和建立分支。");
          button(result,"确认采用压缩存储",async()=>{
            const answer=await call("apply_data_retention",{...input,plan_id:plan.plan_id,
              expected_storage_revision:plan.storage_revision,confirm:true});
            await load(true);
            return answer.stage==="archived"?"已转入压缩存储 · "+answer.retention_id:
              "变更已写入，在线文件尚待清理 · "+answer.reason+" · "+answer.retention_id;
          },true);
        });
      }
    }
    more.hidden=!cursor;
    notice.textContent="读取边界 r"+revision+" · 已列出 "+list.childElementCount+" 份存档";
  };
  const more=button(block,"更早的存档",()=>load(false));
  more.hidden=true;
  button(tools,"读取存档",()=>load(true));
  if (has("create_checkpoint")) {
    const label=field(tools,"存档名称");
    button(tools,"保存当前进度",async()=>{
      if (!label.value.trim()) throw Error("请为这份存档命名。");
      const answer=await call("create_checkpoint",{world:{resource:world,revision:"0"},
        destination:{schema:schemas.identifier,value:label.value.trim()},storage_profile:scope.storage_profile});
      label.value="";
      await load(true);
      return "已保存进度 · "+(answer.boundary?.revision?"r"+answer.boundary.revision:scope.title);
    },true);
  }
  if (has("get_data_retention")) {
    const ref=field(block,"已有存储操作编号");
    button(block,"读取处理结果",async()=>{
      const reply=await call("get_data_retention",{retention_id:ref.value.trim()});
      info(block,"处理结果",reply);
    });
  }
}

async function clock(p,records,service) {
  const {button,call,has,refresh,scope,schemas}=service;
  if (!scope.world_key || !has("get_world_runtime")) return;
  const world=scope.scope.world;
  const state=await call("get_world_runtime",{world,instance_id:scope.world_key});
  const paused=state.stage==="suspended";
  const labels={suspended:"已暂停",active:"运行中",unloaded:"已卸载",archived:"已归档"};
  el(p,"strong",(state.advancing?"请求推进中":labels[state.stage])+" · 时刻 "+state.world_time+" · 修订 "+state.revision);
  note(p,(state.storage==="durable"?"持久存储":"内存存储")+" · "+state.entity_count+" 个对象 · "+state.clients+" 个连接");
  if (state.clock_error) note(p,state.clock_error);
  if (has("set_world_execution")) {
    const panel=fold(p,"管理运行状态");
    const options=Object.entries({active:"装载并运行",suspended:"装载并暂停演化",unloaded:"卸载运行时",archived:"归档实例"})
      .filter(([id])=>id!==state.stage);
    const stage=field(panel,"目标状态",options[0][0],options);
    const checkbox=el(panel,"label","断开当前客户端连接");
    const disconnect=el(checkbox,"input");
    disconnect.type="checkbox";
    stage.onchange=()=>{checkbox.hidden=!state.clients || !["archived","unloaded"].includes(stage.value);};
    stage.onchange();
    button(panel,"改变执行状态",async()=>{
      const target=stage.value;
      const parking=target==="unloaded"||target==="archived";
      if (parking && state.clients && !disconnect.checked) throw Error("请等待在线客户端离开或选择断开连接。");
      if ((parking || state.stage==="archived") && !window.confirm("确定将「"+scope.title+"」切换到"+
        labels[target]+"？"+(parking&&state.clients?"将断开 "+state.clients+" 个客户端。":""))) return;
      const request={world,instance_id:scope.world_key,stage:target,expected_stage:state.stage,
        confirm:true,disconnect:parking&&disconnect.checked};
      const result=await call("set_world_execution",request);
      await refresh();
      return "已切换到"+labels[result.stage]+"。";
    });
  }
  checkpointDesk(p,service,state);
  const library=await objectives(p,service,state);
  if (!has("request_world_advancement") || !state.resident || paused || state.advancing) return;
  if (!state.tick_interval) return note(p,"这个世界通过事件演化，没有独立的步进法则。");
  const box=fold(p,"推进到目标时刻");
  const interval=BigInt(state.tick_interval),from=BigInt(state.world_time);
  note(box,"世界每一步前进 "+interval+" 个时间单位，满足停止条件时提前结束。");
  const end=field(box,"目标时刻",String(from+interval));
  const limit=field(box,"本次最多推进步数","1000");
  const available=records.filter(r=>!r.closed&&r.active&&["simulation_steps","compute_units"].includes(r.unit));
  const budget=field(box,"使用预算","",[["","不指定预算"],...available.map(r=>[r.budget_ref.id,
    r.budget_ref.id+" · 可用 "+r.available])]);
  const goal=library.entries?.length?field(box,"停止目标","",[["","临时条件"],...library.entries]):null;
  const mode=field(box,"停止条件","all",[["all","同时满足"],["any","任一满足"]]);
  const conditions=stack(box);
  const checks=new Set();
  const saved=querySet(service.context,scope);
  const apps=service.bindings.filter(app=>app.open && app.can_trigger_advance);
  const binding=apps.length?field(box,"应用","",[["","使用当前身份"],...apps.map(a=>[a.binding_id,a.app_id+" · "+a.binding_id])]):null;
  const observe=has("query_world")?field(box,"推进结束时观察","",[["","只返回推进回执"],
    ["status","可见世界状态"],["pending","持续行动"],...(scope.author?[["agents","自主角色的决定"]]:[]),
    ...(saved.length?[["group","组合查询 · "+saved.map(i=>i.id).join("、")]]:[])]):null;
  let catalog;
  const read=async(op,options={})=>{
    const view={schema:schemas.identifier,value:scope.author?"author":"actor"};
    const query={schema:schemas.value,value:{op,...options}};
    const result=await call("query_world",{world:{resource:world,revision:"0"},view,query});
    return result.answer.value;
  };
  const add=has("query_world")?button(box,"＋ 停止条件",async()=>{
    if (checks.size>=256) throw Error("停止条件已达到上限。");
    if (!catalog) {
      const batch=await read("group",{items:[{id:"schema",query:{op:"fields"}},{id:"people",query:{op:"entities",limit:512}}]});
      const status=batch.items.schema.answer;
      const {entities}=batch.items.people.answer;
      catalog={fields:status.fields,entities:entities.filter(e=>Object.keys(e.fields).length)};
      if (Number(status.entity_count)>entities.length) note(conditions,"显示前 512 个对象，其他对象可通过 MCP 指定编号。");
    }
    if (!catalog.entities.length) throw Error("当前视角没有可比较的对象属性。");
    checks.add(condition(conditions,catalog.fields,catalog.entities,item=>checks.delete(item)));
  }):null;
  if (goal) goal.onchange=()=>{
    const saved=!!goal.value;
    if (add) add.hidden=saved;
    mode.parentElement.hidden=conditions.hidden=saved;
  };
  button(box,"按法则推进",async()=>{
    const target_time=integer(end,"目标时刻",true);
    const delta=BigInt(target_time)-from;
    if (delta<0n || delta%interval) throw Error("目标需要在未来的完整时刻边界。");
    const max_steps=Number(integer(limit,"步数上限"));
    if (max_steps<1 || max_steps>100000) throw Error("步数上限应在 1 至 100000 之间。");
    const request={world,target_time,max_steps};
    if (binding?.value) request.app_binding_id=binding.value;
    if (observe?.value) {
      const mode=apps.find(app=>app.binding_id===binding?.value)?.observation_policy?.view;
      request.observation={view:mode || (scope.author?"author":"actor"),
        query:observe.value==="group"?{op:"group",items:structuredClone(saved)}:{op:observe.value}};
    }
    if (goal?.value.startsWith("follow/")) request.active_id=goal.value.slice(7);
    else if (goal?.value) request.objective=library.records.find(record=>record.objective.content_id===goal.value).objective;
    else if (checks.size) request.until={mode:mode.value,conditions:Array.from(checks,take=>take())};
    if (budget.value) request.budget_ref=available.find(r=>r.budget_ref.id===budget.value).budget_ref;
    if (!window.confirm("推进运行中的「"+scope.title+"」到时刻 "+target_time+" 或满足停止条件？")) return;
    const cancel=new AbortController();
    service.stop.hidden=false;
    service.stop.onclick=()=>{cancel.abort();service.stop.disabled=true;};
    let result;
    try {result=await call("request_world_advancement",request,{cancelSignal:cancel.signal});}
    finally {service.stop.hidden=true;service.stop.disabled=false;}
    const receipt=service.receipt;
    receipt.replaceChildren();
    el(receipt,"strong",stops[result.stopped]||result.stopped);
    note(receipt,"已推进 "+result.advanced_steps+" 步 · "+result.started_at+" → "+result.world_time+
      " · 修订 "+result.started_revision+" → "+result.revision);
    if (result.reason) note(receipt,result.reason);
    if (result.objective) note(receipt,"停止目标 "+result.objective.resource.id+" · "+result.objective.version);
    if (result.observation_error) note(receipt,"观察未完成 · "+result.observation_error);
    if (result.observation) {
      const answer=result.observation.answer.value;
      combinedResults(receipt,answer.items?answer:{...answer,items:{"推进后观察":{answer,query:request.observation.query}}});
    }
    if (result.reservation_id) note(receipt,result.reservation_id+" · "+(result.unsettled_steps!=null?
      "待结算 "+result.unsettled_steps:"计量 "+result.charged_steps));
    for (const [i,met] of (result.conditions||[]).entries()) note(receipt,"条件 "+(i+1)+(met?" 已达到":" 未达到"));
    await refresh();
  },true);
}

export async function executionDesk(parent,context,signal) {
  const tools=await openWorkbench(signal);
  if (signal.aborted) return;
  const root=el(parent,"section",null,"tool-block mcp-console extension-workshop");
  const scopes=tools.scopes.concat(tools.stored);
  const choose=field(root,"作用范围",context.session.key||"",scopes.map(s=>[s.world_key||"",s.title+(s.world_key?" · "+s.world_key:"")+(s.stage==="archived"?" · 已归档":s.stage==="unloaded"?" · 已卸载":"")]));
  const notice=note(root,"");
  notice.setAttribute("role","status");
  const stop=el(root,"button","停止本次推进","btn");
  stop.type="button";
  stop.hidden=true;
  const receipt=stack(root);
  const content=stack(root);
  let busy=false;
  const run=async fn=>{
    if (busy||signal.aborted) return;
    busy=choose.disabled=content.inert=true;
    notice.textContent="正在处理…";
    try {
      const value=await fn();
      notice.className="wl-hint";
      notice.textContent=typeof value==="string"?value:"";
    } catch (error) {notice.className="input-error";notice.textContent=error.message;}
    finally {busy=choose.disabled=content.inert=false;}
  };
  const service={stop,receipt,context,bindings:[],has:tools.has,schemas:tools.schemas,
    listObjectives:()=>tools.entries("list_objectives",service.scope),
    call:(name,input,options)=>tools.call(name,input,service.scope,undefined,name==="request_world_advancement"?
      {...options,progress:p=>{notice.textContent=p.message;}}:options),
    button(p,text,fn,accent=false) {
      const b=el(p,"button",text,accent?"btn btn-primary":"btn");
      b.type="button";
      b.onclick=()=>run(fn);
      return b;
    },
    async refresh(){
      service.scope=scopes.find(s=>(s.world_key||"")===choose.value)||tools.project;
      service.bindings=service.scope.world_key && service.scope.revision && tools.has("list_application_bindings",service.scope)?
        await tools.entries("list_application_bindings",service.scope):[];
      const records=tools.has("list_resource_budgets")?await tools.entries("list_resource_budgets",service.scope):[];
      content.replaceChildren();
      service.button(content,"刷新运行状态和额度",service.refresh);
      await clock(content,records,service);
      budgets(content,records,service);
    }
  };
  choose.onchange=()=>{receipt.replaceChildren();run(service.refresh);};
  await run(service.refresh);
}
