import {modelVersion} from "./computation-graph.js";
import {node,line,stack,note,control,int,scalar,typedFilter} from "./property-controls.js";
import {neighborhoodForm} from "./neighborhood.js";
import {timeWindow} from "./chronology.js";
import {actionNames,actionFor,updateAction} from "./blueprint-actions.js";
import {removeStep} from "./world-laws.js";
import {parseProposal} from "./authoring-tools.js";

const operation={spawn:"产生对象",materialize:"按需展开群体",match:"分配关系",evolve:"逐对象计算",retire:"对象退出"};
function number(p,title,value,min=1) {
  const field=control(p,title,value);
  field.type="number";field.min=min;field.step=1;
  return field;
}
function check(p,title,value) {
  const label=node(p,"label",null,"gp-toggle");
  const el=node(label,"input");
  el.type="checkbox";el.checked=value;
  label.append(title);
  return el;
}
function btn(p,title,fn,primary=false) {
  const el=node(p,"button",title,primary?"btn btn-primary":"wl-text-btn");
  el.type="button";el.onclick=fn;
  return el;
}
function fold(p,title,open=false) {
  const box=node(p,"details",null,"compose-group");
  node(box,"summary",title);
  box.open=open;
  return box;
}
function name(el,length=96) {
  const value=el.value.trim();
  if (!value || [...value].length>length) throw Error("名称和类别需填写 1 至 "+length+" 个字符。");
  return value;
}
function assignments(p,change,env) {
  if (!env.fields.length) return ()=>[];
  const rows=stack(p),items=new Set();
  const add=data=>{
    const box=stack(rows);
    const field=control(box,"设置属性",data?.field,env.fields);
    const source=stack(box);
    let read;
    field.onchange=()=>{
      source.replaceChildren();
      const kind=env.kind(field.value);
      const choices=[["value","常量"]];
      if (!env.world) choices.push(["from","来自匹配对象"]);
      if (kind==="int") choices.push(["identity","新对象编号"],...(env.world?[]:[["source","来源对象编号"]]),["time","世界时刻"],
        ["index","本次序号"],...(env.action?[["argument","行动参数"]]:[]));
      const method=control(source,"初值来源",data?.context||(data?.from?"from":"value"),choices);
      const settings=stack(source);
      method.onchange=()=>{
        settings.replaceChildren();
        if (method.value==="from") {
          const from=control(settings,"来源属性",data?.from,env.fields.filter(([id])=>env.kind(id)===kind));
          read=()=>({from:Number(from.value)});
        } else if (method.value==="value") {
          const value=scalar(settings,"初值",kind,data?.value);
          read=()=>({value:value()});
        } else read=()=>({context:method.value});
      };
      method.onchange();
    };
    field.onchange();
    const take=()=>({field:Number(field.value),...read()});
    items.add(take);
    btn(box,"移除初值",()=>{items.delete(take);box.remove();env.dirty();});
  };
  for (const data of change.assign||[]) add(data);
  btn(p,"＋ 添加属性初值",()=>{add();env.dirty();});
  return ()=>Array.from(items,take=>take());
}

function poolEditor(parent,env,original,labels) {
  const prior=original.pool||{};
  const integers=env.fields.filter(([idx])=>env.kind(idx)==="int");
  const flags=env.fields.filter(([idx])=>env.kind(idx)==="bool");
  const id=control(parent,"群体标识",prior.id);
  const titles=line(parent);
  const label=control(titles,"个体名称",original.name);
  const kind=control(titles,"个体类别",original.kind);
  kind.setAttribute("list",labels.id);
  const sizes=line(parent);
  const remaining=control(sizes,"群体剩余数量",prior.remaining,integers);
  const demand=control(sizes,"希望在场的个体数",prior.demand??integers[1]?.[0],integers);
  const limit=number(sizes,"单次展开或收回上限",prior.limit??64);
  limit.max=1024;
  const preserve=control(parent,"保留在场的个体",prior.preserve||"",[["","按行动、控制权和关系保留"],
    ...flags.map(([key,text])=>[key,text+" 开启时也保留"])]);
  note(parent,"每次先按需求收回或展开。正在履约、受人控制、仍有关联或被标记保留的个体继续在场。再次展开优先启用原个体。");
  const initial=fold(parent,"首次展开的初值",!!original.assign?.length);
  const readInitial=assignments(initial,original,{...env,world:false});
  const actions=fold(parent,"共同资源",true);
  note(actions,"数量使用非负整数。均分时多出的单位会逐个发放。每次收回都归还个体的当前持有量。");
  const list=stack(actions),resources=new Set();
  const add=(old={})=>{
    const row=stack(list);
    const pair=line(row);
    const stock=control(pair,"群体库存",old.aggregate,integers);
    const own=control(pair,"个体持有",old.individual,integers);
    const mode=control(row,"展开时分配",old.amount==null?"even":"fixed",[["even","按剩余人数均分"],["fixed","每个个体分配固定数量"]]);
    const amount=number(row,"每人份额",old.amount??1,0);
    mode.onchange=()=>amount.parentElement.hidden=mode.value!=="fixed";
    mode.onchange();
    const take=()=>({aggregate:int(stock),individual:int(own),...(mode.value==="fixed"?{amount:int(amount)}:{})});
    resources.add(take);
    btn(row,"移除共同资源",()=>{resources.delete(take);row.remove();env.dirty();});
  };
  for (const entry of prior.resources||[]) add(entry);
  btn(actions,"＋ 共同资源",()=>{add();env.dirty();});
  return ()=>{
    const pool={id:name(id),remaining:int(remaining),demand:int(demand),limit:int(limit)};
    if (pool.limit>1024 || pool.remaining===pool.demand) throw Error("请选择不同的剩余数和需求数属性，单次上限为 1024。");
    if (preserve.value) pool.preserve=int(preserve);
    const assign=readInitial();
    if (resources.size) {
      pool.resources=Array.from(resources,read=>read());
      const reserved=new Set([pool.remaining,pool.demand]),distributed=new Set(assign.map(slot=>slot.field));
      for (const entry of pool.resources) {
        if (reserved.has(entry.aggregate) || distributed.has(entry.individual))
          throw Error("群体各项库存必须独立，个体资源不能重复或另设初值。");
        reserved.add(entry.aggregate);
        distributed.add(entry.individual);
      }
    }
    return {pool,name:name(label),kind:name(kind),...(assign.length?{assign}:{})};
  };
}

export function showPool(parent,entry,source) {
  const label=id=>source?.fields?.[Number(id)-1]?.label||source?.fields?.[Number(id)-1]?.name||"#"+id;
  const region=fold(parent,"群体 · "+entry.materialization+" · "+entry.category,true);
  const title=source?.entities?.[Number(entry.source)-1]?.name||"#"+entry.source;
  note(region,title+" · 在场 "+entry.active+" / 需求 "+entry.demand+" · 其中保留 "+entry.held+
    " · 群体剩余 "+entry.remaining+" · 可恢复身份 "+entry.dormant+" · 单次上限 "+entry.limit);
  if (entry.limited_by_resources) note(region,"固定份额不足，未继续展开。");
  for (const slot of entry.resources||[]) node(region,"div",label(slot.aggregate)+" 余 "+slot.stock+" → "+
    label(slot.individual)+(slot.amount==null?" · 均分":" · 每人 "+slot.amount));
  for (const [key,titleText] of [["created","首次展开"],["resumed","再次展开"],["suspended","收回"]])
    if (entry[key]?.length) node(fold(region,titleText+" · "+entry[key].length),"pre",entry[key].map(id=>"#"+id).join("  "));
}

function resolutionPanel(parent,env,prior,labels) {
  const open=check(parent,"为不同对象安排更新频率",!!prior);
  const panel=stack(parent);
  open.onchange=()=>panel.hidden=!open.checked;
  open.onchange();
  const scope=control(panel,"按什么分层",prior?.network?"network":prior?.space?"space":"field",
    [["field","属性值"],["space","空间中的最近距离"],["network","关系传播层数"]]);
  const numbers=env.fields.filter(([id])=>["int","real"].includes(env.kind(id)));
  const property=control(panel,"度量属性",prior?.field,numbers);
  const graph=stack(panel);
  const root=control(graph,"起点类别",prior?.network?.category);
  root.setAttribute("list",labels.id);
  const direction=control(graph,"从起点传播",prior?.network?.direction||"out",
    [["out","沿关系方向"],["in","逆关系方向"],["both","双向"]]);
  const link=control(graph,"关系名 · 留空不限",prior?.network?.label);
  const space=neighborhoodForm(panel,env.fields,env.kind,prior?.space||{}, {anonymous:true,nearest:true});
  scope.onchange=()=>{
    property.parentElement.hidden=scope.value!=="field";
    graph.hidden=scope.value!=="network";
    space.box.hidden=scope.value!=="space";
  };
  scope.onchange();
  note(panel,"按上界从小到大选择第一档。更新周期按上层时钟间隔计，未结行动与预约涉及的对象保持上层频率。");
  const intervals=stack(panel), readers=new Set();
  function frequency(box,settings) {
    const cells=line(box);
    const every=number(cells,"每隔几次更新",settings?.every??1);
    const offset=number(cells,"偏移",settings?.offset??0,0);
    return ()=>{
      const count=int(every),start=int(offset);
      if (count>4294967295 || start>=count) throw Error("偏移应小于周期，周期最大为 4294967295。");
      return {every:count,...(start?{offset:start}:{})};
    };
  }
  function add(band) {
    if (readers.size>=32) return;
    const card=stack(intervals);
    const boundary=control(card,"本档上界 · 含边界",band?.through);
    boundary.type="number";
    boundary.step="any";
    const period=frequency(card,band);
    const read=()=>{
      const through=boundary.valueAsNumber;
      if (!Number.isFinite(through) || (scope.value!=="field" && through<0) ||
          (scope.value==="network" && (!Number.isInteger(through) || through>4096)))
        throw Error("请填写有效的上界。关系层数为 0 至 4096 的整数。");
      return {through,...period()};
    };
    readers.add(read);
    btn(card,"移除这一档",()=>{readers.delete(read);card.remove();});
  }
  for (const band of prior?.bands||[{}]) add(band);
  btn(panel,"＋ 添加频率区间",()=>add());
  node(panel,"strong","超出区间或没有匹配起点");
  const beyond=frequency(panel,prior);
  const spread=check(panel,"按对象编号错峰更新",prior?.spread);
  const stamp=control(panel,"将实际更新时间写入整数属性",prior?.stamp||"",
    [["","不记录"],...numbers.filter(([id])=>env.kind(id)==="int")]);
  note(panel,"模型可用世界时间减去上次更新时刻，取得实际经过的时间。");
  return ()=>{
    if (!open.checked) return null;
    const bands=Array.from(readers,fn=>fn());
    if (!bands.length || bands.some((b,i)=>i && b.through<=bands[i-1].through))
      throw Error("至少保留一档，各档上界需要递增。");
    const result={bands,...beyond()};
    if (scope.value==="network") {
      result.network={category:name(root),direction:direction.value};
      if (link.value.trim()) result.network.label=name(link);
    } else if (scope.value==="space") {
      result.space=space.read();
      if(result.space.distance<bands.at(-1).through) throw Error("空间距离上限需要覆盖最大区间。");
    } else {
      if (!property.value) throw Error("请提供数值属性作为分层依据。");
      result.field=Number(property.value);
    }
    if (spread.checked) result.spread=true;
    if (stamp.value) result.stamp=Number(stamp.value);
    return result;
  };
}

function calculations(p,data,env) {
  const keys=new Map(),library=[];
  for (const model of [...data?.models||[],...env.models]) {
    if (!model?.id || !Array.isArray(model.inputs)) continue;
    const key=model.id+" @"+model.version;
    if (keys.has(key)) continue;
    keys.set(key,library.length);library.push(model);
  }
  const types=Array.from(keys,([key,index])=>[index,key]);
  const rows=stack(p),items=new Set();
  function add(record) {
    const box=stack(rows);
    const id=control(box,"计算标识",record?.id||"binding_"+(items.size+1));
    const model=control(box,"使用模型",record?keys.get(record.model+" @"+record.version):0,types);
    const output=control(box,"匹配对象的输出属性",record?.field,env.fields);
    const candidate=check(box,"只产生供下游使用的候选",record?.candidate);
    const connections=stack(box);
    let read=[];
    model.onchange=()=>{
      connections.replaceChildren();
      const selected=library[model.value];
      if (!selected) return;
      note(connections,selected.description||selected.id);
      read=selected.inputs.map((port,i)=>{
        const name=String(port);
        const prior=record?.inputs?.[i];
        const matched=env.fields.find(([field])=>env.source.fields[field-1].name===name);
        const options=[...env.fields.map(([n,label])=>["actor:"+n,"当前对象 · "+label]),["time","世界时间"],
          ["actor_id","当前对象编号"],...(env.action?[["target_id","行动目标编号"],
            ...(env.ports?.length?env.ports.map(port=>["argument:"+port.id,"输入 · "+(port.label||port.id)]):[["argument","行动参数"]]),
            ...env.fields.map(([n,label])=>["target:"+n,"行动目标 · "+label])]:[]),["raw","其他输入引用"]];
        const initial=prior || (matched?"actor:"+matched[0]:options[0][0]);
        const source=control(connections,name,options.some(([key])=>key===initial)?initial:"raw",options);
        const raw=control(connections,"引用",initial);
        source.onchange=()=>raw.parentElement.hidden=source.value!=="raw";
        source.onchange();
        return ()=>source.value==="raw"?raw.value.trim():source.value;
      });
    };
    model.onchange();
    const take=()=>{
      const selected=library[model.value];
      if (!selected) throw Error("请先选择可以逐对象执行的模型。");
      return {model:selected,binding:{...record,id:name(id),model:selected.id,version:selected.version,
        entity:"actor",field:Number(output.value),candidate:candidate.checked,inputs:read.map(fn=>fn())}};
    };
    items.add(take);
    btn(box,"移除计算",()=>{items.delete(take);box.remove();env.dirty();});
  }
  for (const binding of data?.bindings||[]) add(binding);
  if (library.length) btn(p,"＋ 连接模型",()=>{add();env.dirty();});
  else note(p,"可以先在模型工具中定义计算，或使用下方完整计算图。");
  const useRaw=check(p,"编辑完整计算图",!library.length||Boolean(data?.layers?.length));
  const raw=node(p,"textarea",null,"mono");
  raw.rows=10;raw.spellcheck=false;
  raw.value=data?JSON.stringify(data,null,2):"";
  const value=()=>{
    const models=new Map(),bindings=[];
    for (const take of items) {
      const {model,binding}=take();
      models.set(model.id+" @"+model.version,model);
      bindings.push(binding);
    }
    if (!bindings.length) throw Error("请添加一项逐对象计算。");
    return {...data,models:Array.from(models.values()),bindings};
  };
  useRaw.onchange=()=>{
    rows.hidden=useRaw.checked;
    raw.hidden=!useRaw.checked;
    if (!raw.hidden && !raw.value && items.size) {
      try {raw.value=JSON.stringify(value(),null,2);} catch {raw.focus();}
    }
  };
  useRaw.onchange();
  return ()=>useRaw.checked?parseProposal(raw.value):value();
}

function marketSide(root,title,prior,env,types) {
  const box=fold(root,title,true);
  const by=control(box,"选择方式",prior?.objects?(prior.category?"both":"objects"):"category",[["category","按类别"],["objects","指定对象"],["both","指定对象中的某一类"]]);
  const category=control(box,"对象类别",prior?.category||types[0]);
  const menu=node(box,"datalist");
  menu.id="pair-types-"+(crypto.randomUUID?.()||String(Math.random()).slice(2));
  menu.append(...types.map(s=>new Option(s,s)));
  category.setAttribute("list",menu.id);
  const objects=control(box,"参与对象 · 可多选",null,env.source.entities.map((e,i)=>[i+1,e.name]));
  objects.multiple=true;
  objects.size=Math.max(2,Math.min(6,objects.options.length));
  for (const opt of objects.options) opt.selected=prior?.objects?.includes(Number(opt.value))||false;
  const generated=check(box,"只选世界演化产生的对象",prior?.generated_only||false);
  if (!env.source.entities.length) by.options[1].disabled=by.options[2].disabled=true;
  by.onchange=()=>{
    category.parentElement.hidden=by.value==="objects";
    generated.parentElement.hidden=by.value!=="category";
    objects.parentElement.hidden=by.value==="category";
  };
  by.onchange();
  const limits=line(box);
  const field=control(limits,"每个对象的容量",prior?.capacity_field||"",[["","固定数量"],...env.fields.filter(([id])=>env.kind(id)==="int")]);
  const capacity=number(limits,"最多连接数",prior?.capacity??1,0);
  capacity.max=4096;
  field.onchange=()=>capacity.parentElement.hidden=!!field.value;
  field.onchange();
  const key=control(box,"分组属性",prior?.key||"",[["","不分组"],...env.fields]);
  const filter=env.fields.length?typedFilter(box,prior?.where,env):()=>null;
  return ()=>{
    const side={};
    if (by.value!=="category") {
      side.objects=[...objects.selectedOptions].map(opt=>Number(opt.value));
      if (!side.objects.length) throw Error("请在"+title+"选择参与对象。");
      if (by.value==="both") side.category=name(category);
    } else {
      side.category=name(category);
      if (generated.checked) side.generated_only=true;
    }
    if (field.value) side.capacity_field=Number(field.value);
    else {
      side.capacity=int(capacity);
      if (side.capacity>4096) throw Error("对象容量不能超过 4096。");
    }
    if (key.value) side.key=Number(key.value);
    const predicate=filter();
    if (predicate) side.where=predicate;
    return side;
  };
}

function pairPrice(root,prior,env) {
  const models=[],identities=new Set();
  for (const model of [...prior?.models||[],...env.models]) {
    if (!model?.id || !Array.isArray(model.inputs)) continue;
    const key=JSON.stringify(model);
    if (!identities.has(key)) {identities.add(key);models.push(model);}
  }
  const group=fold(root,"选择成本模型",!!prior);
  const choice=control(group,"连接成本",prior?"0":"none",[["none","所有候选成本相等"],["new","新建计算公式"],
    ...models.map((model,i)=>[i,model.id+" @"+model.version+" · "+model.description])]);
  const settings=stack(group);
  const manual=stack(settings);
  const modelName=control(manual,"模型标识"),version=control(manual,"版本","1");
  const description=control(manual,"模型用途"),params=control(manual,"端口名 · 依次用逗号分开");
  const expression=control(manual,"计算公式");
  const assigned=stack(settings);
  note(settings,"开关值决定能否连接。负数排除连接，其余整数为成本，数值越小越优先。");
  const values=new Map();
  let ports=[];
  const compose=()=>{
    assigned.replaceChildren();
    manual.hidden=choice.value!=="new";
    settings.hidden=choice.value==="none";
    const model=models[choice.value];
    if (model) note(assigned,model.description);
    const names=model?.inputs||params.value.split(/[,，\s]+/).filter(Boolean);
    ports=names.map((param,i)=>{
      const tag=choice.value+"/"+param;
      const old=choice.value==="0"?prior?.inputs?.[i]:null;
      const item=line(assigned);
      const initial=old?.from?"from:"+old.from:old?.to?"to:"+old.to:old?.context||(old?"literal":null);
      const source=control(item,param,values.get(tag)?.type||initial,[
        ...env.fields.flatMap(([id,title])=>[["from:"+id,"起点 · "+title],["to:"+id,"终点 · "+title]]),
        ["time","世界时间"],["linked","曾建立且仍有效或待生效"],["from_id","起点编号"],["to_id","终点编号"],
        ["from_category","起点类别"],["to_category","终点类别"],["literal","常量"]]);
      const raw=control(item,"常量 · JSON",values.get(tag)?.raw??(old&&"literal" in old?JSON.stringify(old.literal):""));
      source.onchange=raw.oninput=()=>{
        raw.parentElement.hidden=source.value!=="literal";
        values.set(tag,{type:source.value,raw:raw.value});
      };
      source.onchange();
      return ()=>{
        const [type,field]=source.value.split(":");
        if (type==="literal") return {literal:parseProposal(raw.value)};
        if (type==="from" || type==="to") return {[type]:Number(field)};
        return {context:type};
      };
    });
  };
  choice.onchange=params.onchange=compose;
  compose();
  return ()=>{
    if (choice.value==="none") return;
    const model=choice.value!=="new"?models[choice.value]:{id:name(modelName),version:modelVersion(version.value),
      description:name(description,512),profile:"typed",inputs:params.value.split(/[,，\s]+/).filter(Boolean),
      expression:name(expression,1024),tests:[]};
    if (!model || model.inputs.length!==ports.length) throw Error("请为成本模型指定端口来源。");
    return {models:[structuredClone(model)],inputs:ports.map(read=>read())};
  };
}

function edgeValues(parent,source,prior={},allowCost=false) {
  const fields=source.relation_fields||[];
  if (!fields.length) return ()=>({});
  const settings=fold(parent,"为新关系赋值",!!prior.properties||!!prior.cost_property);
  const values=[];
  for (const field of fields) {
    const held=Object.hasOwn(prior.properties||{},field.name);
    const choices=[["","不设置"],["set","指定初值"]];
    if (allowCost && field.kind==="int") choices.push(["cost","记录分配时的成本"]);
    const mode=control(settings,[field.name,field.unit].filter(Boolean).join(" · "),
      prior.cost_property===field.name?"cost":held?"set":"",choices);
    const literal=stack(settings);
    const read=scalar(literal,"初值",field.kind,held?prior.properties[field.name]:undefined);
    mode.onchange=()=>literal.hidden=mode.value!=="set";
    mode.onchange();
    values.push({field,mode,read});
  }
  return ()=>{
    const properties=Object.create(null);
    let cost_property;
    for (const {field,mode,read} of values) {
      if (mode.value==="set") properties[field.name]=read();
      if (mode.value==="cost") {
        if (cost_property) throw Error("请选择一个记录成本的关系属性。");
        cost_property=field.name;
      }
    }
    return {...(Object.keys(properties).length?{properties}:{}),...(cost_property?{cost_property}:{})};
  };
}

export function pairingEditor(parent,source,library,prior={}) {
  const env={source,fields:source.fields.map((field,i)=>[i+1,field.label||field.name]),
    kind:id=>source.fields[Number(id)-1]?.kind||"int",
    models:[...[source,...source.actions||[]].flatMap(a=>[...a.computation?.models||[],
      ...(a.population||[]).flatMap(r=>r.computation?.models||[])]),
      ...library.filter(item=>item.level!=="L4_CORE_SEMANTICS").map(item=>item.model)]};
  const types=[...new Set([...source.entities.map(e=>e.category||"entity"),...[source,...source.actions||[]]
    .flatMap(a=>(a.population||[]).map(x=>x.kind).filter(Boolean))])];
  const label=control(parent,"分配关系名",prior.label);
  const policy=control(parent,"已有连接",prior.policy||"extend",[["extend","保留并补充"],["rebalance","在选定范围重新分配"]]);
  const loops=check(parent,"同一对象可以连接自己",!!prior.allow_self);
  const left=marketSide(parent,"起点",prior.from,env,types),right=marketSide(parent,"终点",prior.to,env,types);
  note(parent,"选择分组属性后，只连接两端属性相同的对象。已有的范围外连接仍占用相应名额。");
  const bounds=line(parent),interval=line(parent);
  const minimum=number(bounds,"最低总数",prior.minimum??0,0),limit=number(bounds,"最高总数",prior.limit??4096);
  const delay=number(interval,"新关系延迟生效",prior.delay??0,0),span=number(interval,"有效时长 · 可不填",prior.duration??"");
  const score=pairPrice(parent,prior.computation,env);
  const properties=edgeValues(parent,source,prior,true);
  return ()=>{
    const from=left(),to=right();
    if (!!from.key!==!!to.key || from.key && env.kind(from.key)!==env.kind(to.key)) throw Error("请为两端选择同类型的分组属性。");
    const spec={label:name(label),from,to,policy:policy.value,minimum:int(minimum),limit:int(limit)};
    if (spec.limit>4096 || spec.minimum>spec.limit) throw Error("总数上限为 4096，不能低于最低要求。");
    if (loops.checked) spec.allow_self=true;
    if (int(delay)) spec.delay=int(delay);
    if (span.value) spec.duration=int(span);
    const calculation=score();
    if (calculation) spec.computation=calculation;
    Object.assign(spec,properties());
    if (spec.cost_property && !calculation) throw Error("请指定提供分配成本的模型。");
    return spec;
  };
}

export function showPairing(parent,entry,source) {
  const box=fold(parent,"关系分配 · "+entry.pairing+" · 时刻 "+entry.time,true);
  const display=id=>source?.entities?.[Number(id)-1]?.name||"#"+id;
  note(box,"比较 "+entry.examined+" 对，允许 "+entry.eligible+" 对。保留 "+entry.retained+"，新增 "+entry.added+
    "，结束 "+entry.removed+"。"+(entry.policy==="extend"?"新增":"入选")+"成本 "+entry.cost+"。");
  if (entry.content_id) node(box,"small",entry.content_id);
  const pairs=fold(box,"入选连接 · "+entry.pairs.length);
  node(pairs,"pre",entry.pairs.map(row=>display(row.from)+" → "+display(row.to)+(row.retained?" · 保留":" · 新增")+
    (row.cost==null?"":" · 成本 "+row.cost)).join("\n"));
}

function openingRoster(parent,source,original,copies) {
  const named=fold(parent,"点名开局成员",!!original.roster?.length);
  note(named,"可以从本批次中指定成员，给它们独立名称和固定身份。确认后可直接为这些对象分配角色和法则。");
  const pool=stack(named),people=new Set();
  const taken=new Set((source.population||[]).flatMap(item=>(item.roster||[]).map(e=>Number(e.id))));
  let first=2**31;
  const add=prior=>{
    const n=copies.valueAsNumber;
    if (!prior && people.size>=n) throw Error("本批次没有尚未指定的成员。");
    if (!prior && (!Number.isInteger(n) || n<1 || n>1024)) throw Error("请先设置本批次产生的数量。");
    let index=1;
    while ([...people].some(entry=>entry.position.valueAsNumber===index)) index++;
    while (taken.has(first)) first++;
    const id=prior?.id??first;
    taken.add(id);
    const row=stack(pool);
    const controls=line(row);
    const position=number(controls,"批次序号",prior?.index??index);
    const title=control(controls,"成员名称",prior?.name||"");
    if (prior) position.readOnly=true;
    const entry={position,title,id};
    people.add(entry);
    note(row,"身份 #"+id);
    btn(row,"移除点名",()=>{
      people.delete(entry);row.remove();
    });
  };
  const status=node(named,"p","","gp-issue");
  for (const person of original.roster||[]) add(person);
  btn(named,"＋ 指定成员",()=>{
    try {add();status.textContent="";}
    catch(error) {status.textContent=error.message;}
  });
  return ()=>{
    const roster=[],seen=new Set();
    for (const {position,title,id} of people) {
      const index=int(position);
      if (index<1 || index>int(copies) || seen.has(index)) throw Error("请使用本批次内不重复的成员序号。");
      seen.add(index);
      roster.push({id,index,name:name(title)});
    }
    return roster;
  };
}

export function populationEditor(parent,source,commit,library) {
  const group=fold(parent,"对象演化与关系分配");
  note(group,"自动法则或行动可以逐个处理同类对象。对象计算从这一步开始时的状态取值，按需展开使用计算后的数量和库存。");
  note(group,"开局批次按列表顺序执行，不推进时间。后面的批次能读取前面产生的对象。已有世界只执行新增的批次，同名修改只影响以后创建的世界。");
  const actions=actionNames(source);
  if (!source.entities.length) note(group,"用「世界直接产生」创建第一批对象。后续法则可以按类别选择它们。");
  const types=[...new Set([...source.entities.map(e=>e.category||"entity"),...(source.population||[]).map(r=>r.kind),
    ...(source.actions||[]).flatMap(a=>(a.population||[]).map(r=>r.kind))].filter(Boolean))];
  const labels=node(group,"datalist");
  labels.id="population-categories";
  for (const kind of types) labels.append(new Option(kind,kind));
  const fields=source.fields.map((f,i)=>[i+1,f.label||f.name]);
  const models=[...[source,...source.actions||[]].flatMap(a=>[...a.computation?.models||[],
    ...(a.population||[]).flatMap(r=>r.computation?.models||[])]),
    ...library.filter(item=>item.level!=="L4_CORE_SEMANTICS").map(item=>item.model)];
  const list=stack(group);
  const editor=stack(group);
  const newRule=btn(group,"＋ 添加对象变化",()=>edit("",null));
  let editing=false;
  const dirty=()=>{
    if (editing) return;
    editing=true;
    group.dataset.dirty="true";
    group.dispatchEvent(new CustomEvent("proposal-dirty",{bubbles:true}));
  };
  const reset=()=>{
    editing=false;
    editor.replaceChildren();delete group.dataset.dirty;
    newRule.disabled=false;
    list.inert=false;
    group.dispatchEvent(new CustomEvent("proposal-dirty",{bubbles:true}));
  };
  function edit(action,index) {
    if (editing) return;
    dirty();
    list.inert=true;
    newRule.disabled=true;
    const old=index==null?{}:(action?source.actions.find(a=>a.name===action):source).population[index];
    const trigger=control(editor,"何时执行",old.opening?"opening":action?String(actions.indexOf(action)):"step",[
      ["step","自动推进"],["opening","开局执行一次"],...actions.map((value,i)=>[String(i),value]),["new","新建行动"]]);
    trigger.disabled=index!=null;
    const title=control(editor,"新行动名称");
    const opening=control(editor,"开局批次名称",old.opening??"");
    if (old.opening) opening.readOnly=true;
    const op=control(editor,"变化类型",old.op||"spawn",Object.entries(operation).filter(([id])=>
      id==="materialize" ? source.entities.length && source.fields.filter(field=>field.kind==="int").length>=2 :
        fields.length || id!=="evolve"));
    const layout=line(editor);
    const times=stack(editor);
    const calendar=timeWindow(times,source.clock?.domains,old);
    const frequency=number(layout,"刻度间隔",old.every??1);
    const offset=number(layout,"开始偏移",old.offset??0,0);
    const content=stack(editor);
    const issue=node(editor,"p",null,"gp-issue");
    const toolbar=line(editor);
    let read;
    function build() {
      content.replaceChildren();
      const first=trigger.value==="opening";
      opening.parentElement.hidden=!first;
      times.hidden=layout.hidden=first;
      const custom=!first && trigger.value!=="step",spawn=op.value==="spawn",retire=op.value==="retire";
      title.parentElement.hidden=trigger.value!=="new";
      const env={fields,models,source,kind:id=>source.fields[Number(id)-1]?.kind||"int",action:custom,dirty,
        ports:custom?source.actions?.find(item=>item.name===actions[Number(trigger.value)])?.arguments:[]};
      if (op.value==="match") {
        const collect=pairingEditor(content,source,library,old.op==="match"?old:{});
        read=()=>{
          const change={op:"match",...collect()};
          if (first) return {...change,opening:name(opening)};
          Object.assign(change,calendar.read());
          const every=int(frequency),start=int(offset);
          if (start>=every) throw Error("偏移必须小于执行周期。");
          if (every>1) {change.every=every;change.offset=start;}
          return change;
        };
        return;
      }
      const targets=[["category","按类别匹配"]];
      if (!custom && spawn) targets.unshift(["world","世界直接产生"]);
      if (!retire && source.entities.length) targets.push(["entity","指定对象"]);
      if (custom) targets.push(["target","行动目标"],...retire?[]:[["actor","行动主体"]]);
      const pooled=op.value==="materialize";
      if (pooled) targets.splice(0,targets.length,["entity","承载群体的对象"]);
      const selected=pooled?"entity":old.role||(old.entity?"entity":!custom && spawn && !old.category && !source.entities.length?"world":"category");
      const by=control(content,"处理对象",targets.some(([key])=>key===selected)?selected:"category",targets);
      const category=control(content,"匹配类别",old.category||types[0]);
      category.setAttribute("list",labels.id);
      const entity=control(content,"来源对象",old.entity??1,source.entities.map((e,i)=>[i+1,e.name]));
      const generated=check(content,"仅处理运行中产生的对象",retire||old.generated_only);
      generated.disabled=retire;
      const conditions=stack(content);
      const refs=[];
      by.onchange=()=>{
        category.parentElement.hidden=by.value!=="category";
        entity.parentElement.hidden=by.value!=="entity";
        env.world=by.value==="world";
        generated.parentElement.hidden=env.world||by.value==="entity";
        conditions.hidden=env.world;
        for (const el of refs) el.hidden=env.world;
      };
      by.onchange();
      const when=fields.length?typedFilter(conditions,old.when,env):()=>null;
      let specific;
      if (pooled) {
        specific=poolEditor(content,env,old.op==="materialize"?old:{},labels);
      } else if (spawn) {
        const type=control(content,"新对象类别",old.kind);
        type.setAttribute("list",labels.id);
        const label=control(content,"对象名称 · 自动追加序号",old.name);
        const range=line(content);
        const copies=number(range,"每次产生",old.copies??1);
        const cap=number(range,"同类容量 · 可留空",old.capacity??"");
        const roster=first?openingRoster(content,source,old,copies):null;
        const inherit=check(content,"继承来源对象的当前属性",old.inherit??true);
        const direct=stack(content),fromSource=stack(content);
        const directValues=assignments(direct,old.role==="world"?old:{},{...env,world:true});
        const copiedValues=assignments(fromSource,old.role==="world"?{}:old,{...env,world:false});
        const links=stack(content);
        const direction=control(links,"与来源的关联",old.link?.direction||"",[
          ["","不建立"],["out","由来源指向新对象"],["in","由新对象指向来源"]]);
        const labelOf=control(links,"关系名",old.link?.label);
        const delay=number(links,"关联延迟",old.link?.delay??0,0);
        const span=number(links,"关联时长 · 可留空",old.link?.duration??"");
        const values=stack(links);
        const readLink=edgeValues(values,source,old.link);
        direction.onchange=()=>values.hidden=labelOf.parentElement.hidden=delay.parentElement.hidden=span.parentElement.hidden=!direction.value;
        direction.onchange();
        refs.push(inherit.parentElement,links,fromSource);
        const switchOrigin=by.onchange;
        by.onchange=()=>{
          switchOrigin();
          direct.hidden=!env.world;
          direct.inert=!env.world;
          fromSource.inert=env.world;
          links.inert=env.world;
          if (!fields.length) inherit.parentElement.hidden=true;
        };
        by.onchange();
        specific=()=>{
          const record={name:name(label),kind:name(type),copies:int(copies),inherit:!env.world && inherit.checked};
          if (cap.value) record.capacity=int(cap);
          if (roster) {
            const people=roster();
            if (people.length) {
              if (by.value==="category" || record.capacity) throw Error("点名的开局批次应由世界或一个指定对象产生，不设同类容量。");
              record.roster=people;
            }
          }
          const assign=env.world?directValues():copiedValues();
          if (assign.length) record.assign=assign;
          if (!env.world && direction.value) {
            record.link={direction:direction.value,label:name(labelOf),...readLink()};
            if (int(delay)>0) record.link.delay=int(delay);
            if (span.value) record.link.duration=int(span);
          }
          return record;
        };
      } else if (retire) {
        const policy=control(content,"仍有关系时",old.on_links||"block",[["block","阻止退出"],["close","结束关联"]]);
        note(content,"退出保留历史身份。仍有进行中的行动和预约时不能退出。");
        specific=()=>({on_links:policy.value});
      } else {
        const resolution=custom||first?null:resolutionPanel(content,env,old.resolution,labels);
        const readGraph=calculations(content,old.computation,env);
        specific=()=>{
          const plan=resolution?.();
          return {computation:readGraph(),...(plan?{resolution:plan}:{})};
        };
      }
      let initial;
      if ((spawn || pooled) && fields.length) {
        const prior=old.op===op.value?old.computation:undefined;
        const enabled=check(content,"从模型计算新对象的初始属性",!!prior);
        const inputs=stack(content);
        note(inputs,pooled?"恢复原个体时保留原有属性。新个体可以读取分配的份额，不能再写入这些份额。":
          "当前对象指新对象。可读取继承或指定的初值，写入尚无初值的属性请使用直接赋值。");
        let graph;
        enabled.onchange=()=>{
          inputs.hidden=!enabled.checked;
          inputs.inert=!enabled.checked;
          if (enabled.checked) graph??=calculations(inputs,prior,env);
        };
        enabled.onchange();
        initial=()=>enabled.checked?graph():null;
      }
      read=()=>{
        const change={op:op.value,...specific()};
        const constructor=initial?.();
        if (constructor) change.computation=constructor;
        if (by.value==="category") change.category=name(category);
        else if (by.value==="entity") change.entity=Number(entity.value);
        else change.role=by.value;
        if (!env.world && generated.checked && !retire && by.value!=="entity") change.generated_only=true;
        const filter=env.world?null:when();
        if (filter) change.when=filter;
        if (first) return {...change,opening:name(opening)};
        const every=int(frequency),start=int(offset);
        if (start>=every) throw Error("偏移必须小于执行周期。");
        Object.assign(change,calendar.read());
        if (every>1) {change.every=every;change.offset=start;}
        return change;
      };
    }
    trigger.onchange=op.onchange=build;
    build();
    const parameter=fold(editor,"使用行动参数时的输入范围");
    const oldParameter=actionFor(source,action)?.parameter;
    const paramName=control(parameter,"参数名",oldParameter?.label);
    const lo=control(parameter,"下限",oldParameter?.min),hi=control(parameter,"上限",oldParameter?.max);
    function apply(remove,approval) {
      try {
        const key=trigger.value==="new"?name(title,48):["step","opening"].includes(trigger.value)?"":actions[Number(trigger.value)];
        if (trigger.value==="new" && actions.includes(key)) throw Error("存在同名行动，请直接选择它。");
        const change=remove?null:read();
        delete group.dataset.dirty;
        commit(next=>{
          const owner=key?next.actions?.find(a=>a.name===key):next;
          const rows=owner?.population||[];
          if (change?.opening && rows.some((r,i)=>i!==index && r.opening===change.opening))
            throw Error("开局批次名称已经使用，请换一个名称。");
          if (index!=null && JSON.stringify(rows[index])!==JSON.stringify(old)) throw Error("对象变化已被其他编辑更新。");
          if (remove) rows.splice(index,1);
          else if (index==null) rows.push(change);
          else rows[index]=change;
          if (key) {
            const input=paramName.value.trim()?{label:name(paramName),min:int(lo),max:int(hi)}:null;
            updateAction(next,key,{population:rows},input);
          } else if (rows.length) next.population=rows;
          else {
            delete next.population;
            if (!next.computation && !next.laws.some(l=>l.trigger==="step"))
              removeStep(next,approval,"最后一项自动对象变化");
          }
          return "population";
        });
      } catch (error) {
        group.dataset.dirty="true";
        issue.textContent=error.message;
        if (error.references && window.confirm(error.message)) apply(remove,error.references);
      }
    }
    btn(toolbar,"确认编辑",()=>apply(false),true);
    btn(toolbar,"取消",reset);
    if (index!=null) btn(toolbar,"删除",()=>apply(true));
    trigger.scrollIntoView({block:"nearest"});
  }
  for (const owner of [source,...source.actions||[]]) (owner.population||[]).forEach((change,i)=>{
    const name=owner===source?"":owner.name;
    const scope=change.op==="match"?change.label:change.category||source.entities[change.entity-1]?.name||(change.role==="world"?"世界":change.role==="actor"?"行动主体":"行动目标");
    const place=change.opening?line(list):list;
    btn(place,(change.opening?"开局 · "+change.opening:name||"每步")+" · "+scope+" · "+operation[change.op]+(change.kind?" → "+change.kind:""),()=>edit(name,i));
    if (change.opening) for (const direction of [-1,1]) {
      let target=i+direction;
      const rows=owner.population;
      while (rows[target] && !rows[target].opening) target+=direction;
      if (!rows[target]) continue;
      const move=btn(place,direction<0?"↑":"↓",()=>commit(next=>{
        if (next.population?.[i]?.opening!==change.opening || next.population?.[target]?.opening!==rows[target].opening)
          throw Error("开局批次已变化，请重新打开。");
        [next.population[i],next.population[target]]=[next.population[target],next.population[i]];
        return "population";
      }));
      move.title=direction<0?"提前这个批次":"推迟这个批次";
      move.setAttribute("aria-label",move.title+" · "+change.opening);
    }
  });
  return ()=>{group.open=true;group.scrollIntoView({block:"nearest"});};
}
