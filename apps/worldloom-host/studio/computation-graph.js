export const relationMetrics=new Map([
  ["degree","有效邻居数"],["pending","预约邻居数"],["age","最早关系已持续的时长"],
  ["wait","下次生效还需等待的时长"],["remaining","最近到期的剩余时长"],
  ["active","存在有效关系"],["booked","已有预约"],["expiring","存在有限期限"]
]);
export const edgeMetrics=new Map([
  ["latest","最近建立的记录"],["count","有此值的关系数"],["sum","合计"],["mean","均值"],
  ["min","最小值"],["max","最大值"],["any","任一成立"],["all","全部成立"]
]);
export function usableMeasure(kind,method) {
  return ["count","latest"].includes(method) || (["any","all"].includes(method)?kind==="bool":["int","real"].includes(kind));
}
export function termSource(kind) {
  const [direction,name]=kind.split(".");
  return ["in","out"].includes(direction) && relationMetrics.has(name);
}

import {clockName} from "./chronology.js";
export function modelVersion(value) {
  const name=String(value ?? "").trim();
  if (/^[0-9]+$/.test(name)) {
    const number=Number(name);
    if (number>0 && number<=2147483647 && String(number)===name) return number;
    throw Error("数字版本应填写 1 至 2147483647 的整数，不带前导零。");
  }
  if (!/^[a-zA-Z0-9._+-]{1,64}$/.test(name))
    throw Error("版本标签最多 64 个字符，可以使用英文字母、数字、点、加号、下划线和连字符。");
  return name;
}

export function nextVersion(current,others=[]) {
  const version=modelVersion(current);
  const used=new Set(others.map(item=>String(item)));
  if (typeof version==="number") {
    const latest=Math.max(version,...others.map(Number).filter(n=>Number.isInteger(n) && n<=2147483647));
    return latest<2147483647 ? String(latest+1) : "";
  }
  const match=/^((?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.)(0|[1-9]\d*)([-+].+)?$/.exec(version);
  if (!match) return "";
  let patch=BigInt(match[2]);
  if (!match[3]?.startsWith("-")) ++patch;
  while (used.has(match[1]+patch)) ++patch;
  const candidate=match[1]+patch;
  return candidate.length<=64 ? candidate : "";
}

// Drafts refer to one-based positions. A trial keeps the world's actual IDs.
export function scopeFor(source,action="") {
  const proposal = source.kind === "blueprint";
  const step = source.rules?.find(r => r.activation==="advance");
  if (!proposal && !step && !source.can_bind_computation) return null;
  const entities = new Map(source.entities.map((e,i) => [proposal ? i+1 : e.id,e.name]));
  const fields = new Map(), kinds = new Map();
  const titles = {int:"整数",real:"小数",bool:"开关",text:"文字"};
  source.fields.forEach((f,i) => {
    const id = proposal ? i+1 : f.field_id;
    const kind = f.kind || "int";
    kinds.set(id,kind);
    fields.set(id,(f.label || f.name)+"（"+[titles[kind],f.unit].filter(Boolean).join(" · ")+"）");
  });
  const writes=proposal ? source.laws.filter(l=>action ? l.trigger==="action" && l.name===action : l.trigger==="step")
    .map(l=>[l.selector && l.selector!=="fixed" ? l.selector : l.entity,l.field]) :
    (step?.ops || []).map(op=>[Number(op.selector.split(":")[1]),op.field_id]);
  const overrides=source.actions || [];
  const labels=[...(source.links||[]),...(source.step_links||[]),...overrides.flatMap(a=>a.links||[]),
    ...[source,...overrides].flatMap(owner=>(owner.population||[]).map(c=>c.op==="match"?c:c.link).filter(Boolean))].map(l=>l.label);
  const ports=action?overrides.find(a=>a.name===action)?.arguments||[]:[];
  for (const port of ports) if (port.write) writes.push([port.write.to,port.write.field]);
  const graph=action ? overrides.find(a=>a.name===action)?.computation : proposal ? source.computation : step?.computation;
  const destinations=action ? new Map([["actor","行动者"],["target","行动目标"],...entities]) : entities;
  for (const binding of graph?.bindings || []) for (const port of [...binding.inputs,binding.guard])
    if (/^(in|out)(\.[a-z]+){0,2}:/.test(port)) labels.push(port.split(":").slice(termSource(port.split(":")[0])?1:2).join(":"));
  return {entities,destinations,action,ports,fields,kinds,writes,attributes:source.relation_fields||[],domains:source.clock?.domains||source.time_domains||step?.time_domains||[],relations:[...new Set(labels)],
    graph:graph || {models:[],bindings:[]}};
}

export function targetName(scope,binding) {
  return (binding.candidate?"候选 · ":"")+scope.destinations.get(binding.entity)+" · "+scope.fields.get(binding.field);
}

export function inputName(scope,source) {
  const [kind,id,...rest] = source.split(":");
  const field = scope.fields.get(Number(id));
  if (kind==="near" || kind.startsWith("near.")) {
    const metric={count:"数量",nearest:"最近对象",distance:"最近距离",min:"最小值",max:"最大值",mean:"均值",any:"任一成立",all:"全部成立",sum:"总和"};
    const op=kind.split(".")[1]||"sum";
    return [rest.join(":"),metric[op],["count","distance"].includes(op)?"":field].filter(Boolean).join(" · ");
  }
  if (/^(in|out)\./.test(kind)) {
    const [direction,method]=kind.split(".");
    if (method==="edge" || method==="scheduled") return [direction==="in"?"入向":"出向",rest.join(":"),
      method==="scheduled"?"预约":"有效",id,edgeMetrics.get(kind.split(".")[2])].join(" · ");
    if (relationMetrics.has(method)) return (direction==="in"?"入向":"出向")+"「"+[id,...rest].join(":")+"」 · "+relationMetrics.get(method);
    const metric={count:"数量",min:"最小值",max:"最大值",mean:"均值",any:"任一成立",all:"全部成立",sum:"合计"};
    return (direction==="in"?"入向":"出向")+"「"+rest.join(":")+"」 · "+field+" · "+metric[method];
  }
  switch (kind) {
    case "actor": return "行动者 · "+field;
    case "target": return "行动目标 · "+field;
    case "argument": return id?"行动参数 · "+(scope.ports?.find(port=>port.id===id)?.label||id):"行动参数";
    case "actor_id": return "行动者编号";
    case "target_id": return "行动目标编号";
    case "sample": return "连续场「"+id+"」 · "+scope.fields.get(Number(rest[0]))+" / "+scope.fields.get(Number(rest[1]));
    case "time": return "步初时间";
    case "self_id": return "写入对象编号";
    case "revision": return "步初修订";
    case "clock": return clockName(scope.domains,source);
    case "instant": return "积分时刻";
    case "state": return "求解状态 · "+id;
    case "literal": case "const": return "常量";
    case "result": return "本步计算 · "+id;
    case "self": return "自身 · "+field;
    case "entity": return scope.entities.get(Number(id))+" · "+scope.fields.get(Number(rest[0]));
    case "in": case "out": return (kind === "in" ? "入向" : "出向")+"「"+rest.join(":")+"」的"+field+"之和";
    default: return source;
  }
}

export function uses(binding,model) {
  return binding.model === model.id && modelVersion(binding.version) === modelVersion(model.version);
}

const employs=(binding,model)=>uses(binding,model)||binding.participants?.some(entry=>uses(entry,model));

function definition(model) {
  return JSON.stringify([model.profile,model.inputs,model.expression,model.source,model.entry,model.provider,model.description,model.contract,model.conversion,model.distribution,model.response,model.nodes,model.output,
    (model.tests||[]).map(t => [t.args,t.expected])]);
}

export function writesTo(law,target) {
  return law.trigger === "step" && law.entity === target.entity && law.field === target.field;
}

export function updateGraph(scope,previous,binding,model,replaceAutomatic = false,additional=[]) {
  const {bindings,models} = scope.graph;
  if (!binding) {
    const consumer = bindings.find(b => b !== previous && (b.inputs.includes("result:"+previous.id) || b.inputs.includes("state:"+previous.id) || b.guard==="result:"+previous.id));
    if (consumer) throw Error("计算「"+consumer.id+"」正在使用这个结果，请先调整它的输入。");
  }
  if (binding) {
    if (!scope.destinations.has(binding.entity) || !scope.fields.has(binding.field)) throw Error("请选择接收结果的对象和属性。");
    if (!["typed","response","distribution","composition","conversion"].includes(model.profile) && !["int","bool"].includes(scope.kinds.get(binding.field)))
      throw Error("整数模型只可写入整数或开关属性。");
    if (!binding.candidate && !replaceAutomatic && scope.writes.some(([e,f]) => e === binding.entity && f === binding.field))
      throw Error("「"+targetName(scope,binding)+"」已有法则写入，请调整法则或选择其他属性。");
    if (bindings.some(b => b !== previous && b.id === binding.id)) throw Error("已有同名计算，请修改计算标识。");
    if (!binding.candidate && bindings.some(b => b !== previous && !b.candidate && b.field === binding.field && b.entity === binding.entity))
      throw Error("这个属性已有计算写入，请改用其他属性或编辑已有计算。");
  }
  const next = bindings.filter(b => b !== previous);
  if (binding) next.splice(previous ? bindings.indexOf(previous) : next.length,0,binding);
  const writers=new Map();
  for (const output of next) {
    if (output.candidate) {
      if (output.adaptation || output.evolution) throw Error("候选计算不能保存持续状态。");
      continue;
    }
    const learn=output.adaptation;
    const cells=[output.field,...(learn?[learn.revision,learn.consumed,...learn.terms.map(w=>w.field)].filter(Boolean):[])];
    for (const column of cells) {
      const key=output.entity+":"+column;
      if (writers.has(key)) throw Error("「"+output.id+"」和「"+writers.get(key)+"」同时写入 "+scope.fields.get(column)+"。");
      writers.set(key,output.id);
      if (column!==output.field && scope.writes.some(([id,f])=>id===output.entity && f===column))
        throw Error("校准属性 "+scope.fields.get(column)+" 已有法则写入。");
    }
  }
  if (!next.length && !scope.graph.layers?.length) return null;
  if (next.length > 256) throw Error("最多可以使用 256 项计算。");
  if (previous && binding && previous.id !== binding.id) {
    for (const [i,b] of next.entries()) {
      const renamed = b.inputs.map(src => {
        if (src === "result:"+previous.id) return "result:"+binding.id;
        if (src === "state:"+previous.id) return "state:"+binding.id;
        return src;
      });
      next[i] = {...b,inputs:renamed};
      if (b.guard==="result:"+previous.id) next[i].guard="result:"+binding.id;
    }
  }
  if (previous) {
    const refs=b=>[...b.inputs,b.guard].filter(v=>v?.startsWith("result:")).map(v=>v.slice(7));
    const disconnected=new Set(refs(previous));
    let smaller;
    do {
      smaller=false;
      const used=new Set(next.flatMap(refs));
      for (let i=next.length-1;i>=0;--i) {
        const b=next[i];
        if (b.candidate && disconnected.has(b.id) && !used.has(b.id)) {
          next.splice(i,1);
          for (const key of refs(b)) disconnected.add(key);
          smaller=true;
        }
      }
    } while (smaller);
  }
  if (!next.length && !scope.graph.layers?.length) return null;
  const retained = models.filter(m => next.some(b => employs(b,m)) || scope.graph.layers?.some(layer => uses(layer,m)));
  if (binding) {
    for (const participant of additional) {
      const reference={model:participant.id,version:participant.version};
      const fixed=retained.find(item=>uses(reference,item));
      if (!fixed) retained.push(participant);
      else if (definition(fixed)!==definition(participant)) throw Error("协作模型 "+participant.id+" 的同一版本已有不同实现。");
    }
    const current = retained.find(m => uses(binding,m));
    if (!current) retained.push(model);
    else if (definition(current) !== definition(model))
      throw Error("同一版本已有不同定义。请提高版本号或更换模型标识，其他计算会继续使用原版本。");
    if (retained.length > 64) throw Error("每个作品最多可以使用 64 个模型版本。");
  }
  const nodes = new Map(next.map(b => [b.id,b]));
  const key = b => b.evolution ? "group:"+b.evolution.group : "node:"+b.id;
  const dependencies = new Map(next.map(b => [key(b),new Set()]));
  for (const b of next) {
    for (const src of b.guard ? [...b.inputs,b.guard] : b.inputs) {
      if (src === "instant" && !["rk4","dopri5"].includes(b.evolution?.method)) throw Error("连续时间只适用于积分组。");
      if (src.startsWith("state:")) {
        const peer = nodes.get(src.slice(6));
        if (!b.evolution || !peer || key(peer) !== key(b)) throw Error("求解状态需要同组的计算变量。");
      } else if (src.startsWith("result:")) {
        const upstream = nodes.get(src.slice(7));
        if (!upstream) throw Error("找不到计算「"+src.slice(7)+"」。");
        dependencies.get(key(b)).add(key(upstream));
      }
    }
  }
  const seen = new Set(), path = new Set();
  function visit(id) {
    if (seen.has(id)) return;
    if (path.has(id)) throw Error("本步计算存在循环依赖。跨步反馈可读对象属性，联立变量可读求解组内状态。");
    path.add(id);
    for (const other of dependencies.get(id)) visit(other);
    path.delete(id);
    seen.add(id);
  }
  for (const id of dependencies.keys()) visit(id);
  return {...scope.graph,models:retained,bindings:next};
}

export function updateLayer(scope,previous,layer,model) {
  const {bindings,models,layers=[]} = scope.graph;
  const next=layers.filter(item=>item!==previous);
  if (layer) {
    if (next.some(item=>item.id===layer.id)) throw Error("图层标识已被占用。");
    if (next.length>=64) throw Error("一个作品至多可以绑定 64 个连续场图层。");
    if (!["typed","response","distribution","composition","conversion"].includes(model.profile)) throw Error("图层需要混合类型模型。");
    next.splice(previous ? layers.indexOf(previous) : next.length,0,layer);
  }
  if (previous && !layer) {
    const reader=bindings.find(b=>b.inputs.some(v=>v.startsWith("sample:"+previous.id+":")) || b.guard?.startsWith("sample:"+previous.id+":")) ||
      next.find(b=>b.inputs.includes("layer:"+previous.id));
    if (reader) throw Error("「"+reader.id+"」仍依赖这个图层，请先修改输入。");
  }
  if (!next.length && !bindings.length) return null;
  const renamed = previous && layer && previous.id!==layer.id;
  const mapSource = v=>{
    if (v==="layer:"+previous.id) return "layer:"+layer.id;
    if (v.startsWith("sample:"+previous.id+":")) return "sample:"+layer.id+v.substring(7+previous.id.length);
    return v;
  };
  const rename = b => !renamed ? b : {...b,inputs:b.inputs.map(mapSource),
    ...(b.guard ? {guard:mapSource(b.guard)} : {})};
  const retained=models.filter(m=>bindings.some(b=>employs(b,m)) || next.some(b=>uses(b,m)));
  if (layer) {
    const present=retained.find(m=>uses(layer,m));
    if (!present) retained.push(model);
    else if (definition(model)!==definition(present))
      throw Error("同一版本已经有不同的模型定义，请派生新版本。");
  }
  const result={...scope.graph,models:retained,bindings:bindings.map(rename)};
  if (next.length) result.layers=next.map(rename);
  else delete result.layers;
  return result;
}
