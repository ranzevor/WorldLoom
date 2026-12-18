import {creatorTool} from "./api.js";
import {showPool} from "./population.js";
const relationStages={active:"有效",scheduled:"尚未生效",open:"已生效与待生效",expired:"到期",closed:"已结束",cancelled:"已撤销",all:"全部阶段"};
const relationSpan=rel=>rel.begin==null?"":[relationStages[rel.stage],rel.begin+" 至 "+(rel.until??"无固定期限"),
  rel.ended==null?"":"实际结束 "+rel.ended].filter(Boolean).join(" · ");
import {neighborhoodForm} from "./neighborhood.js";
import {showPath} from "/play/relation-path.js";
import {openWorkbench} from "./mcp-console.js";

const put=(p,tag,text,css)=>{
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (css) el.className=css;
  p.append(el);
  return el;
};
const stack=p=>put(p,"div",null,"tool-stack");
const row=p=>put(p,"div",null,"read-row");
function select(p,title,items,initial) {
  const el=put(put(p,"label",title),"select");
  el.addEventListener("wheel",ev=>{if (el!==document.activeElement) ev.stopPropagation();});
  for (const [id,text] of items) el.add(new Option(text,String(id)));
  if (initial!=null && items.some(([id])=>String(id)===String(initial))) el.value=String(initial);
  return el;
}
function act(p,text,fn,primary=false) {
  const el=put(p,"button",text,primary?"btn btn-primary":"btn");
  el.type="button";el.onclick=fn;
  return el;
}
function field(p,title,initial="") {
  const el=put(put(p,"label",title),"input");
  el.value=initial;el.autocomplete="off";
  return el;
}
function group(p,title) {
  const details=put(p,"details",null,"tool-record");
  put(details,"summary",title);
  return stack(details);
}

const fmt=value=>value==null?"—":typeof value==="boolean"?value?"是":"否":
  typeof value==="number"?new Intl.NumberFormat("zh-CN",{maximumSignificantDigits:14}).format(value):String(value);

function conditions(root,fields,lookup) {
  const block=group(root,"属性条件");
  const list=stack(block);
  const readers=new Map();
  const button=act(block,"＋ 添加条件",()=>{
    const box=stack(list);
    const line=row(box);
    const source=select(line,"属性",fields);
    const comparison=stack(line);
    const form=stack(box);
    let read;
    source.onchange=()=>{
      comparison.replaceChildren();
      const fieldInfo=lookup.get(source.value);
      const simple=fieldInfo.kind==="text" || fieldInfo.kind==="bool";
      const op=select(comparison,"比较方式",[
        ["present","有此属性"],["absent","缺少此属性"],["eq","等于"],["ne","不等于"],
        ...simple?[]:[["lt","小于"],["lte","至多"],["gt","高于"],["gte","至少"]]
      ]);
      op.onchange=()=>{
        form.replaceChildren();
        const record={field_id:source.value,op:op.value};
        if (["present","absent"].includes(op.value)) {read=()=>record;return;}
        const input=fieldInfo.kind==="bool"?select(form,"值",[["true","是"],["false","否"]]):field(form,"值");
        if (!simple) {
          input.type="number";input.required=true;
          input.step=fieldInfo.kind==="int"?"1":"any";
        }
        read=()=>{
          if (!input.reportValidity()) throw Error("请补充属性条件。");
          return {...record,value:fieldInfo.kind==="bool"?input.value==="true":simple?input.value:input.valueAsNumber};
        };
      };
      op.onchange();
    };
    source.onchange();
    readers.set(box,()=>read());
    button.disabled=readers.size>=16;
    act(box,"移除",()=>{box.remove();readers.delete(box);button.disabled=false;});
  });
  button.disabled=!fields.length;
  return ()=>[...readers.values()].map(f=>f());
}

function measures(root,fields,lookup) {
  const area=stack(root);
  const key=select(area,"分组依据",[["","全部匹配对象"],["category","对象类别"],...fields]);
  const rows=stack(area),readers=new Map();
  const add=()=>{
    const pair=row(rows);
    const spec=select(pair,"统计属性",[["","对象"],...fields]);
    const target=stack(pair);
    let method;
    spec.onchange=()=>{
      target.replaceChildren();
      const kind=lookup.get(spec.value)?.kind;
      const items=!spec.value?[["count","数量"]]:[
        ["present","有值的对象数"],
        ...(kind==="bool"?[["true_count","开启数"]]:["int","real","uint"].includes(kind)?
          [["sum","总和"],["mean","均值"],["min","最低"],["max","最高"],["deviation","标准差"]]:[])
      ];
      method=select(target,"统计方法",items,items.length>2?"mean":items[0][0]);
    };
    spec.onchange();
    readers.set(pair,()=>({op:method.value,...(spec.value?{field_id:spec.value}:{}),
      id:[spec.selectedOptions[0].text,method.selectedOptions[0].text].join(" · ")}));
    act(pair,"移除",()=>{readers.delete(pair);pair.remove();button.disabled=false;});
    button.disabled=readers.size>=32;
  };
  const button=act(area,"＋ 统计项",add);
  add();
  return [area,()=>{
    const definitions=[...readers.values()].map(read=>read());
    if (!definitions.length) throw Error("请选择统计属性和方法。");
    if (definitions.some(v=>v.id.length>96) || new Set(definitions.map(v=>v.id)).size!==definitions.length)
      definitions.forEach((item,index)=>item.id="M"+(index+1)+" · "+item.id.slice(0,85));
    return {measures:definitions,...(key.value?{group_by:key.value}:{})};
  }];
}


const collections=new WeakMap();
export function querySet(context,session) {
  const user=context.session.user;
  if (!user || typeof user!=="object") return [];
  if (!collections.has(user)) collections.set(user,new Map());
  const current=collections.get(user);
  const key=JSON.stringify([session.world_key,session.author,session.trialId??""]);
  if (!current.has(key)) current.set(key,[]);
  return current.get(key);
}

function modelReading(parent,item) {
  const label={known:"已知",unknown:"未知",unsupported:"不支持"}[item.knowledge]||item.knowledge;
  const value=item.knowledge==="known"?fmt(item.value)+(item.unit?" "+item.unit:""):label;
  put(parent,"h3",item.meaning||item.capability_id||item.query_id);
  put(parent,"strong",value,"model-reading");
  put(parent,"p",item.model_id+" · "+item.version+" · #"+item.entity_id+" · t "+item.world_time+" · r"+item.revision);
  if (item.reason) put(parent,"p",item.reason,"wl-hint");
  const details=group(parent,"模型与能力来源");
  for (const text of [item.source,item.authority,item.content_id,item.query_id,item.capability_id,item.check_id]) if (text) put(details,"code",text);
  if (item.binding) put(details,"pre",JSON.stringify(item.binding,null,2));
}

export function combinedResults(parent,answer,inspect) {
  const groupName=entry=>entry.name||entry.entity_id||entry.title||entry.id;
  put(parent,"strong","t "+answer.world_time+" · 修订 "+answer.revision+(answer.complete===false?" · 有后续页":""));
  for (const [title,result] of Object.entries(answer.items||{})) {
    const body=group(parent,title);
    body.parentElement.open=true;
    const record=result.answer;
    const fields=(p,props)=>{
      for (const [key,value] of Object.entries(props)) {
        const pair=put(p,"div",null,"read-pair");
        put(pair,"span",key);put(pair,"strong",fmt(value));
      }
    };
    if (record.model_reading) modelReading(body,record.model_reading);
    else if (record.route) showPath(body,record.route);
    else if (record.groups) {
      for (const item of record.groups) {
        const bin=group(body,result.query.group_by?fmt(item.key):"全部匹配对象");
        bin.parentElement.open=true;
        fields(bin,item.values);
      }
    } else if (record.entities) {
      for (const entry of record.entities) fields(group(body,[groupName(entry),entry.category,entry.entity_id].filter(Boolean).join(" · ")),entry.fields);
    } else if (record.relations) {
      for (const rel of record.relations) {
        const values=rel.endpoints.map(e=>"#"+e.entity_id);
        put(body,"p",values.join(" → ")+" · "+rel.label+" · "+relationSpan(rel));
        fields(body,rel.properties||rel.attributes||{});
      }
    } else if (record.agents && result.query.op==="agents") {
      for (const agent of record.agents) {
        const turn=agent.last;
        put(body,"p",[agent.title,turn?.considered?.find(a=>a.action_id)?.action_title||"本轮未行动",
          turn?"评估 "+turn.evaluated+" 项":"",turn?.position?"第 "+turn.round+" 轮第 "+turn.position+" 位":"",
          turn?.state==="preempted"?"结算时条件已变化":""].filter(Boolean).join(" · "));
        if (turn?.position) put(body,"small","观察 r"+turn.from_revision+" · 结算 r"+turn.settled_from+" → "+turn.revision);
        for (const action of turn?.considered||[]) if (action.message) put(body,"small",action.title+" · "+action.message);
      }
    } else if (record.entity_count!=null) put(body,"p",record.entity_count+" 个可见对象");
    else if (record.fields && !Array.isArray(record.fields)) fields(body,record.fields);
    else put(body,"pre",JSON.stringify(record,null,2));
    if (result.next_cursor) put(body,"small","本次返回 "+record.delivered+" / "+(record.group_count??record.matched)+" 项。");
    if (inspect) act(body,"单独查看",()=>inspect(result));
  }
}

function collectionEditor(parent,set,read,save,trial) {
  const content=group(parent,"组合查询");
  const list=stack(content);
  const title=field(content,"查询名称");
  const add=act(content,"将当前条件加入组合",()=>{
    try {
      const id=title.value.trim();
      if (!id || id.length>96 || set.some(i=>i.id===id)) throw Error("请填写不重复的查询名称。");
      const query=save();
      if (query.consistency==="live") query.consistency="pinned";
      set.push({id,query});
      title.value="";
      message.textContent="";
      draw();
    } catch (error) {message.textContent=error.message;}
  });
  const use=act(content,"按同一时刻读取",read,true);
  const message=put(content,"output");
  put(content,"small",trial?"组合只用于这份试运行，所有条件读取同一个演化时刻。":"组合在当前登录期间保留，可以在运行工具中选择推进结束时读取。","wl-hint");
  const draw=()=>{
    list.replaceChildren();
    for (const [index,entry] of set.entries()) {
      const block=group(list,entry.id);
      put(block,"pre",JSON.stringify(entry.query,null,2));
      act(block,"从组合中移除",()=>{set.splice(index,1);draw();});
    }
    add.disabled=set.length>=32;
    use.disabled=!set.length;
  };
  draw();
}

export async function browseWorld(parent,context,signal) {
  const api=await openWorkbench(signal);
  const worlds=api.scopesFor("query_world").filter(s=>s.world_key && s.revision);
  if (!worlds.length) return put(parent,"p","当前身份没有可读取的运行实例。","wl-hint");
  const form=put(parent,"fieldset",null,"tool-block tool-stack mcp-console read-browser");
  const source=select(form,"实例和分支",worlds.map(w=>[w.world_key,w.title+" · "+w.world_key]),context.session.key);
  const boundary=select(form,"读取范围",[["live","原世界"],["trial","独立试运行"]],
    context.editor?.doc?.mode==="trial"?"trial":"live");
  const setup=stack(form),status=put(form,"output"),view=stack(form),pages=row(form);
  status.setAttribute("aria-live","polite");
  let generation=0;
  const run=async fn=>{
    const id=++generation;
    form.disabled=true;
    status.textContent="正在读取…";
    try {
      await fn();
    } catch(error) {
      if(!signal.aborted && generation===id)status.textContent=error.message;
    } finally {if(generation===id)form.disabled=false;}
  };
  const open=async()=>{
    setup.replaceChildren();pages.replaceChildren();view.replaceChildren();
    const session=worlds.find(w=>w.world_key===source.value);
    boundary.parentElement.hidden=!session.author;
    if (!session.author) boundary.value="live";
    const trial=boundary.value==="trial";
    let selected;
    if (trial) {
      selected=await creatorTool("trial",{op:"open",detail:"summary",world_key:session.world_key},{signal});
      if (selected.mode!=="trial") throw Error("此世界尚未打开试运行。可先在画布添加编辑或推进试运行。");
      put(setup,"strong","独立试运行 · 草稿 r"+selected.revision+" · 原世界 r"+selected.source_revision);
      act(setup,"切换到最新试运行修订",()=>run(open));
    }
    const ask=async(query,revision="0")=>{
      if (selected) {
        const answer=await creatorTool("trial",{op:"observe",world_key:session.world_key,query,
          draft_id:selected.draft_id,expected_revision:selected.revision},
          {signal,progress:e=>{if(!signal.aborted)status.textContent=e.message;}});
        if (revision!=="0" && String(revision)!==String(answer.revision)) throw Error("试运行边界已变化，请重新读取。");
        return answer;
      }
      const {answer,next_cursor}=await api.call("query_world",{world:{resource:session.scope.world,revision:String(revision)},
        view:{schema:api.schemas.identifier,value:session.author?"author":"actor"},
        query:{schema:api.schemas.value,value:query}},session,undefined,
        {progress:e=>{if(!signal.aborted)status.textContent=e.message;}});
      return {...answer.value,next_cursor};
    };
    const metadata=await ask({op:"fields"});
    if (signal.aborted) return;
    const lookup=new Map(metadata.fields.map(f=>[String(f.field_id),f]));
    const fields=metadata.fields.map(f=>[f.field_id,f.label||f.name]);
    const header=row(setup);
    const mode=select(header,"查询对象",[["entities","对象"],["relations","关系"],["neighbors","空间邻居"],["route","关系寻路"],["aggregate","分组统计"],
      ...(metadata.model_queries?.length?[["model","模型读数"]]:[]),
      ...(session.author && !session.package?[["types","类型与成员"],["resolution","群体与分层演化"]]:[])]);
    const consistency=select(header,"连续读取",[["pinned","固定首次修订"],...(trial?[]:[["live","跟随最新状态"]])]);
    const scope=stack(setup);
    const attrs=row(scope);
    const name=field(attrs,"对象名称或编号"),category=field(attrs,"类别");
    const born=select(attrs,"来源",[["","不限"],["false","初始对象"],["true","演化后出现"]]);
    const readConditions=conditions(scope,fields,lookup);
    const adjacency=group(setup,"按关系筛选");
    const endpoints=row(adjacency);
    const anchor=field(endpoints,"关联对象编号");
    const direction=select(endpoints,"方向",[["both","双向"],["in","指向该对象"],["out","从该对象发出"]]);
    const label=field(adjacency,"关系名 · 可留空");
    const stage=select(adjacency,"关系阶段",Object.entries(relationStages));
    const route=stack(adjacency);
    const span=row(route);
    const destination=field(span,"终点对象编号"),depth=field(span,"最多跳数","64");
    depth.type="number";depth.min=1;depth.max=512;depth.step=1;
    const pathOptions=row(route),maximum=field(pathOptions,"总成本上限"),exclude=field(pathOptions,"绕行对象编号");
    maximum.type="number";maximum.min=0;maximum.step=1;
    const timing=select(route,"通行规则",[["snapshot","按当前连接查询最低成本"],["earliest","考虑等待与到期时间，查询最早到达"]]);
    const delay=field(route,"出发延迟","0");
    delay.type="number";delay.min=0;delay.step=1;
    const explain=put(route,"small","每段成本同时作为时长。总成本包括等待时间。");
    timing.onchange=()=>explain.hidden=delay.parentElement.hidden=timing.value!=="earliest";
    timing.onchange();
    const weights=stack(route);
    const costList=new Map();
    act(route,"＋ 允许经过的关系及成本",()=>{
      const box=row(weights);
      const name=field(box,"关系名"),cost=field(box,"该关系的成本","1");
      cost.type="number";cost.min=0;cost.step=1;cost.required=true;
      costList.set(box,()=>[name.value.trim(),cost.value]);
      label.disabled=true;
      act(box,"移除",()=>{costList.delete(box);box.remove();label.disabled=costList.size>0;});
    });
    put(route,"p","不设置时，每段关系成本为一。添加成本后，只经过列出的关系。","wl-hint");
    const active=()=>session.world_key===context.session.key && context.editor?.doc && !context.editor.doc.spatial &&
      (trial?context.editor.doc.mode==="trial" && selected.revision===context.editor.doc.revision:context.editor.doc.mode!=="trial");
    if (active()) act(adjacency,"使用画布选中的对象",()=>anchor.value=context.editor.canvas?.selected?.id||"");
    if (active()) act(route,"将画布选中对象设为终点",()=>destination.value=context.editor.canvas?.selected?.id||"");
    const space=group(setup,"空间邻域");
    const center=field(space,"中心对象编号");
    if (active()) act(space,"使用画布选中的对象",()=>center.value=context.editor.canvas?.selected?.id||"");
    const shape=neighborhoodForm(space,fields,id=>lookup.get(String(id))?.kind,{}, {anonymous:true});
    const restrict=put(space,"label",null,"gp-toggle");
    const local=put(restrict,"input");local.type="checkbox";put(restrict,"span","仅统计邻域内的对象");
    const [aggregate,readMetrics]=measures(setup,fields,lookup);
    const columns=group(setup,"返回的属性 · 不选时返回可见属性");
    const checks=fields.map(([id,title])=>{
      const tag=put(columns,"label",null,"gp-toggle");
      const check=put(tag,"input");check.type="checkbox";check.value=String(id);
      put(tag,"span",title);return check;
    });
    const perPage=select(setup,"每页最多",[16,32,64,128,256,512].map(n=>[n,n+" 项"]),32);
    const meter=stack(setup);
    const options=metadata.model_queries||[];
    const choice=select(meter,"模型查询",options.map((item,i)=>[i,(item.capability_id||item.query_id)+" · "+item.model_id+" v"+item.version]));
    const meaning=put(meter,"p",null,"wl-hint");
    const entity=field(meter,"对象编号 · 留空读取世界主体");
    choice.onchange=()=>{
      const item=options[Number(choice.value)];
      meaning.textContent=item?[item.meaning,item.kind,item.unit].filter(Boolean).join(" · "):"";
    };
    choice.onchange();
    const pacing=stack(setup);
    const subject=field(pacing,"对象编号 · 留空统计全部");
    if (active()) act(pacing,"使用画布选中的对象",()=>subject.value=context.editor.canvas?.selected?.id||"");
    const rule=field(pacing,"演化项序号 · 留空包括全部分层设置");
    rule.type="number";rule.step=1;rule.min=1;
    mode.onchange=()=>{
      const typed=mode.value==="types";
      const schedule=mode.value==="resolution"||typed,reading=mode.value==="model";
      rule.parentElement.hidden=typed;
      meter.hidden=!reading;
      pacing.hidden=!schedule;
      adjacency.parentElement.hidden=schedule||reading;
      const routing=mode.value==="route";
      const nearby=mode.value==="neighbors";
      space.parentElement.hidden=!nearby && mode.value!=="aggregate";
      restrict.hidden=nearby;
      if (nearby) space.parentElement.open=true;
      stage.parentElement.hidden=mode.value!=="relations" || !session.author;
      scope.hidden=mode.value==="relations" || routing || schedule || reading;
      route.hidden=!routing;
      if (routing) adjacency.parentElement.open=true;
      label.disabled=routing && costList.size>0;
      perPage.parentElement.hidden=routing || (schedule && !typed) || reading;
      aggregate.hidden=mode.value!=="aggregate";
      columns.parentElement.hidden=mode.value!=="entities" && !nearby;
      consistency.disabled=mode.value==="aggregate" || nearby || routing || schedule || reading;
      if (consistency.disabled)consistency.value="pinned";
    };
    mode.onchange();
    let pageTrail=[],request,pinned;
    const render=async cursor=>{
      const data=await ask({...request,...(cursor?{cursor}:{})},request.consistency==="live"?"0":pinned||"0");
      if(signal.aborted)return;
      if (!cursor) pinned=data.revision;
      pages.replaceChildren();view.replaceChildren();
      status.textContent=["t "+data.world_time,"修订 "+data.revision,data.consistency==="live"?"实时":"固定",
        "可见 "+data.visible,"命中 "+data.matched,data.groups?"共 "+data.group_count+" 组":null,
        "本页 "+data.delivered,data.remaining_seconds!=null?"续读剩余 "+data.remaining_seconds+" 秒":null].filter(Boolean).join(" · ");
      const fact=(parent,name,value)=>{
        const pair=put(parent,"div",null,"read-pair");
        put(pair,"span",name);put(pair,"strong",fmt(value));
      };
      if (data.model_reading) {
        status.textContent="t "+data.world_time+" · 修订 "+data.revision;
        modelReading(view,data.model_reading);
        return;
      }
      if (data.types) {
        status.textContent="t "+data.world_time+" · 修订 "+data.revision+" · "+data.types.length+" 个类型版本";
        const jump=id=>{
          const askFor={op:"types",limit:Number(perPage.value)};
          if (id) askFor.entity_id=String(id);
          request=askFor;
          subject.value=id||"";
          pageTrail=[];
          return render().catch(error=>{if (!signal.aborted) status.textContent=error.message;});
        };
        if (request.entity_id) act(pages,"全部类型",()=>jump(""));
        if (!data.types.length) put(view,"p",request.entity_id?"该对象当前不属于已绑定的类型。":"这份定义没有采用类型映射。","wl-hint");
        for (const version of data.types) {
          const section=group(view,version.class_name+" @"+version.class_ref.version);
          section.open=data.types.length===1;
          put(section,"code",version.class_ref.content_id);
          for (const binding of version.bindings) {
            const area=stack(section);
            const scope=binding.entity?"对象 #"+binding.entity:binding.category+" · "+
              ({generated:"生成成员",initial:"手工开局对象",all:"全部来源"})[binding.origin];
            put(area,"strong",scope);
            if (!request.entity_id) put(area,"p","在场 "+binding.count+" · 其中生成 "+binding.generated);
            const options=row(area);
            for (const member of binding.members) act(options,"#"+member,()=>jump(member));
            if (binding.more) put(area,"small","已列出前 "+binding.members.length+" 名成员。可在查询栏指定其他对象编号。");
            const table=put(area,"table");
            const head=put(table,"tr");
            for (const name of ["类型属性","世界属性","默认值",...(request.entity_id?["当前值"]:[])]) put(head,"th",name);
            for (const item of binding.fields) {
              const line=put(table,"tr"),definition=lookup.get(String(item.field_id));
              put(line,"td",item.component+"."+item.key);
              put(line,"td",(definition?.label||definition?.name||"#"+item.field_id)+(item.unit?" · "+item.unit:""));
              put(line,"td",JSON.stringify(item.default));
              if (request.entity_id) put(line,"td",JSON.stringify(item.actual)??"—");
            }
          }
        }
        return;
      }
      if (data.resolutions) {
        status.textContent="t "+data.world_time+" · 修订 "+data.revision+" · "+data.resolutions.length+" 项群体与分层设置";
        if (!data.resolutions.length) put(view,"p","当前世界没有群体或分层演化规则。","wl-hint");
        for(const spec of data.resolutions) {
          if (spec.materialization) {showPool(view,spec);continue;}
          const graph=spec.resolution;
          const box=group(view,"演化项 "+spec.population+" · "+(spec.category || "#"+spec.object));
          box.parentElement.open=true;
          fact(box,"本轮排程",spec.scheduled+" / "+spec.matched);
          fact(box,"基础时钟",spec.base_due?"已到刻度":"等待下一刻度");
          if (spec.choice) {
            const choice=spec.choice;
            fact(box,"对象 #"+spec.entity_id,"第 "+choice.level+" 档 · "+(choice.scheduled?"本轮更新":"等待"));
            fact(box,"实际周期",choice.every+" · 偏移 "+choice.offset+(choice.reserved?" · 履约中":""));
            if (choice.measure!=null) fact(box,graph.network?"跳数":graph.space?"最近距离":"属性值",choice.measure);
            if (choice.anchor) fact(box,"锚点对象","#"+choice.anchor);
            if (choice.relation_ids) fact(box,"关系路径",choice.relation_ids.join(" → "));
            if (spec.last_update!=null) fact(box,"上次更新时刻",spec.last_update);
          } else if (request.entity_id) put(box,"p","所选对象未匹配此项演化。","wl-hint");
          for(const level of spec.levels) {
            const band=graph.bands[level.level-1];
            fact(box,band?"≤ "+band.through:"区间外",level.scheduled+" / "+level.matched+
              " · 周期 "+(band||graph).every+(level.reserved?" · 履约 "+level.reserved:""));
          }
        }
      }
      if (data.route) {
        status.textContent="t "+data.world_time+" · 修订 "+data.revision+" · 考察 "+data.route.examined+" 个路径状态";
        const inspect=stack(view);
        showPath(view,data.route,step=>run(async()=>{
          const end=await ask({op:"entity",entity_id:step.to},pinned);
          inspect.replaceChildren();
          put(inspect,"h4",(end.name||"对象")+" · "+step.to+" · 关系 #"+step.relation_id);
          for (const [id,value] of Object.entries(end.fields)) fact(inspect,lookup.get(id)?.label||lookup.get(id)?.name||id,value);
          const object=active()?context.editor.doc?.entities.find(e=>String(e.id)===step.to):null;
          if (object) act(inspect,"在画布定位",()=>context.editor.canvas.select(object,true));
        }));
        view.append(inspect);
        act(pages,"重新寻路",()=>run(async()=>{pinned=null;await render();}));
        return;
      }
      if (data.groups) {
        const scale=new Map();
        for (const row of data.groups) for (const [id,value] of Object.entries(row.values)) {
          if (typeof value!=="number" || !Number.isFinite(value)) continue;
          scale.set(id,Math.max(scale.get(id)||0,Math.abs(value)));
        }
        if (data.groups.length>1) put(view,"small","各项条形长度按本页同一指标的最大绝对值计算。","wl-hint");
        for (const bin of data.groups) {
          const card=put(view,"div",null,"read-group");
          put(card,"h4",request.group_by==null?"全部匹配对象":bin.present?fmt(bin.key):"未设置");
          for(const [id,value] of Object.entries(bin.values)) {
            fact(card,id,value);
            if(scale.get(id)>0 && data.groups.length>1 && typeof value==="number") {
              const bar=put(card,"div",null,"read-bar");
              const fill=put(bar,"i");
              fill.style.width=Math.abs(value)*100/scale.get(id)+"%";
              fill.dataset.sign=value<0?"negative":"positive";
            }
          }
          if (request.group_by!=null && (bin.present || request.group_by!=="category"))
            act(card,"查阅这组对象",()=>run(async()=>{
              const filter=structuredClone(request.filter||{});
              if(request.group_by==="category") filter.category=String(bin.key);
              else (filter.where??=[]).push({field_id:request.group_by,
                ...bin.present?{op:"eq",value:bin.key}:{op:"absent"}});
              const query={op:"entities",consistency:"pinned",limit:request.limit,filter};
              const prior=request;
              request=query;
              try {await render();pageTrail=[];}
              catch (error) {request=prior;throw error;}
            }));
        }
      }
      for (const item of data.entities||[]) {
        const card=group(view,[item.distance!=null?"距离 "+fmt(item.distance):"",item.name||"对象",item.entity_id,item.category,item.retired?"已离场":""].filter(Boolean).join(" · "));
        for(const [id,value] of Object.entries(item.fields)) {
          const f=lookup.get(id);
          fact(card,f?.label||f?.name||id,fmt(value)+(f?.unit?" "+f.unit:""));
        }
        const controls=row(card);
        const object=active()?context.editor.doc?.entities.find(e=>String(e.id)===item.entity_id):null;
        if(object)act(controls,"在画布定位",()=>context.editor.canvas.select(object,true));
        else if (active() && context.editor.doc.canvas_window && !item.retired) {
          act(controls,"固定到画布",()=>context.editor.objects.pin(item.entity_id));
          act(controls,"展开到画布",()=>context.editor.objects.center(item.entity_id));
        }
        act(controls,"附近对象",()=>{
          mode.value="neighbors";mode.onchange();center.value=item.entity_id;center.focus();
        });
        act(controls,"从此处寻路",()=>{
          mode.value="route";mode.onchange();anchor.value=item.entity_id;
          direction.value="out";destination.focus();
        });
        act(controls,"查询关联",()=>{
          mode.value="relations";mode.onchange();
          anchor.value=item.entity_id;direction.value="both";label.value="";
          adjacency.parentElement.open=true;
          submit.click();
        });
      }
      for(const item of data.relations||[]) {
        const card=group(view,(item.label||"关系")+" · "+item.relation_id);
        put(card,"small",relationSpan(item));
        if (item.created_revision!=null) fact(card,"建立于修订",item.created_revision);
        if (item.closed_revision!=null) fact(card,"结束于修订",item.closed_revision);
        for(const ep of item.endpoints) {
          const title=ep.role_id===1?"起点":ep.role_id===2?"终点":"端点 "+ep.role_id;
          fact(card,title,ep.entity_id);
        }
        for(const [key,value] of Object.entries(item.attributes)) fact(card,"属性 "+key,value);
      }
      if(!data.delivered)put(view,"p","没有匹配项。","wl-hint");
      if (cursor) act(pages,"上一页",()=>run(async()=>{
        const previous=pageTrail.at(-1);
        await render(previous);pageTrail.pop();
      }));
      if (data.next_cursor) act(pages,"下一页",()=>run(async()=>{
        await render(data.next_cursor);pageTrail.push(cursor);
      }),true);
      act(pages,"从最新修订重读",()=>run(async()=>{pageTrail=[];pinned=null;await render();}));
    };
    const conditionsForRead=()=>{
      const body={op:mode.value,limit:Number(perPage.value),consistency:consistency.value};
      const adjacent=anchor.value.trim()?{entity_id:anchor.value.trim(),direction:direction.value}:null;
      if (body.op==="model") {
        const item=options[Number(choice.value)];
        if (!item) throw Error("请选择一项模型查询。");
        const {model_id,authority,version,content_id,query_id,capability_id}=item;
        return {op:"model",query:{model_id,authority,version,content_id,query_id,capability_id},
          ...(entity.value.trim()?{entity_id:entity.value.trim()}:{})};
      }
      if (body.op==="types") {
        const id=subject.value.trim();
        if (id && !/^[1-9][0-9]*$/.test(id)) throw Error("请输入正整数对象编号。");
        return {op:"types",limit:Number(perPage.value),...(id?{entity_id:id}:{})};
      }
      if (body.op==="resolution") {
        const query={op:body.op};
        if(subject.value.trim()) query.entity_id=subject.value.trim();
        if(rule.value) {
          if(!rule.reportValidity()) throw Error("演化项序号从 1 开始。");
          query.population=rule.valueAsNumber;
        }
        return query;
      }
      if (body.op==="route") {
        if (!adjacent || !destination.value.trim()) throw Error("请填写起点和终点对象编号。");
        if (!depth.value || !depth.reportValidity() || !maximum.reportValidity()) throw Error("请填写有效的步数与成本。");
        if (timing.value==="earliest") {
          if (!delay.reportValidity() || !Number.isSafeInteger(delay.valueAsNumber)) throw Error("请填写非负的出发延迟。");
          Object.assign(body,{timing:"earliest",depart_after:delay.valueAsNumber});
        }
        Object.assign(body,{from:adjacent.entity_id,to:destination.value.trim(),direction:direction.value,depth:depth.valueAsNumber});
        if (maximum.value!=="") body.max_cost=maximum.value;
        if (exclude.value.trim()) body.exclude=exclude.value.trim().split(/[,，\s]+/).filter(Boolean);
        if (costList.size) {
          const entries=[...costList.values()].map(read=>read());
          if (new Set(entries.map(([label])=>label)).size!==entries.length || entries.some(([key,value])=>!key || !/^\d+$/.test(value)))
            throw Error("请给每个允许经过的关系指定非负整数成本，关系名不能重复。");
          body.costs=Object.fromEntries(entries);
        } else if (label.value.trim())body.label=label.value.trim();
      } else if (body.op==="relations") {
        if (session.author) body.stage=stage.value;
        if (adjacent) Object.assign(body,adjacent);
        if (label.value.trim())body.label=label.value.trim();
      } else {
        const filter={};
        if (name.value.trim())filter.name=name.value.trim();
        if (category.value.trim())filter.category=category.value.trim();
        if (born.value)filter.generated=born.value==="true";
        if (adjacent)filter.adjacent={...adjacent,...(label.value.trim()?{label:label.value.trim()}:{})};
        else if (label.value.trim()) throw Error("按关系筛选对象时，请指定其中一个端点。");
        const where=readConditions();
        if(where.length)filter.where=where;
        const selected=checks.filter(c=>c.checked).map(c=>c.value);
        if((body.op==="entities" || body.op==="neighbors") && selected.length)filter.fields=selected;
        if(body.op==="neighbors" || (body.op==="aggregate" && local.checked)) {
          body.entity_id=center.value.trim();
          if(!body.entity_id)throw Error("请为邻域指定中心对象。");
          body.space=shape.read();
        }
        if(body.op==="aggregate")Object.assign(body,readMetrics());
        body.filter=filter;
      }
      return body;
    };
    const submit=act(setup,"读取",()=>run(async()=>{
      request=conditionsForRead();pageTrail=[];pinned=null;
      pages.replaceChildren();view.replaceChildren();
      await render();
    }),true);
    const set=querySet(context,selected?{...session,trialId:selected.draft_id}:session);
    collectionEditor(setup,set,()=>run(async()=>{
      const data=await ask({op:"group",items:structuredClone(set)});
      if (signal.aborted) return;
      status.textContent=set.length+" 项查询共用同一修订";
      pages.replaceChildren();view.replaceChildren();
      combinedResults(view,data,result=>run(async()=>{
        request=result.query;pageTrail=[];pinned=data.revision;
        await render();
      }));
    }),conditionsForRead,trial);
    status.textContent=metadata.entity_count+" 个可见对象 · "+fields.length+" 种属性 · t "+metadata.world_time;
  };
  source.onchange=boundary.onchange=()=>run(open);
  await run(open);
}
