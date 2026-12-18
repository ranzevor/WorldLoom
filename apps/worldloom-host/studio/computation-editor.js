import {modelsForWork} from "./native-extensions.js";
import {ModelParticipants,collaborationSummary} from "./model-participants.js";
import {PortSheet} from "./port-contract.js";
import {DistributionEditor,drawCaption} from "./distribution.js";
import {AdaptationEditor,showAdaptation} from "./adaptation.js";
import {neighborhoodForm,neighborhoodSource,operators} from "./neighborhood.js";
import {clockName,clockPorts,timeWindow} from "./chronology.js";
import {ResponseEditor,responseCaption} from "./response.js";
import {Composition} from "./composition.js";
import {actionNames,actionFor} from "./blueprint-actions.js";
import {creatorTool} from "./api.js";
import {edgeMetrics,usableMeasure,relationMetrics,termSource,modelVersion,nextVersion,inputName,scopeFor,targetName,updateGraph,updateLayer,uses,writesTo} from "./computation-graph.js";

const $ = id => document.getElementById(id);
const keyOf = model => model.id+" · v"+model.version+(model.profile === "conversion" ? " · 单位换算" : model.profile === "registered_i64" ? " · 已登记整数制品" : model.profile === "distribution" ? " · 概率分布" : model.profile === "composition" ? " · 模型组合" : model.profile === "response" ? " · 数值响应" : model.profile === "typed" ? " · 混合类型" : model.profile === "wasm_c_subset" ? " · C / Wasm" : "");
const split = text => text.trim().split(/[ ,，\t\n]+/).filter(Boolean);

function node(tag,text,cls) {
  const el = document.createElement(tag);
  if (text != null) el.textContent = text;
  if (cls) el.className = cls;
  return el;
}
function button(title,click,cls = "wl-text-btn") {
  const el = node("button",title,cls);
  el.type = "button";
  el.onclick = click;
  return el;
}
function row(...items) {
  const el = node("div",null,"calc-row");
  el.append(...items);
  return el;
}
function input(parent,title,value = "",items,tag = "input") {
  const label = node("label",title);
  const el = node(items ? "select" : tag);
  el.setAttribute("aria-label",title);
  el.autocomplete = "off";
  if (items) for (const [id,text] of items) el.add(new Option(text,String(id)));
  if (value != null) el.value = String(value);
  label.append(el);
  parent.append(label);
  return el;
}

function number(text,title) {
  const value = Number(text);
  if (!/^-?\d+$/.test(text.trim()) || !Number.isInteger(value) || value < -2147483648 || value > 2147483647)
    throw Error(title+"需要 −2147483648 至 2147483647 的整数。");
  return value;
}

function identifier(el,title) {
  const value = el.value.trim();
  if (!/^[A-Za-z0-9_.-]{1,96}$/.test(value))
    throw Error(title+"可用英文字母、数字、点、下划线和短横线，最长 96 位。");
  return value;
}

function readJSON(text,title,list=false) {
  const scalar = value => typeof value === "string" || typeof value === "boolean" ||
    Number.isFinite(value) && (!Number.isInteger(value) || Number.isSafeInteger(value));
  let data;
  try { data = JSON.parse(text); }
  catch { throw Error(title+"的 JSON 格式不正确，文字请用双引号。"); }
  if (!(list ? Array.isArray(data) && data.every(scalar) : scalar(data)))
    throw Error(title+"需要"+(list ? "由数字、文字或开关组成的数组" : "数字、文字或开关")+"，整数须在可精确表示的范围内。");
  return data;
}

function restrictFields(select,scope,typed,aggregate=false) {
  for (const option of select.options) {
    const kind = scope.kinds.get(Number(option.value));
    option.disabled = !typed && !["bool","int"].includes(kind) || aggregate && kind === "text";
  }
  if (!select.selectedOptions.length || select.selectedOptions[0].disabled)
    select.value = [...select.options].find(option => !option.disabled)?.value || "";
}

// Each parameter is bound independently, preserving labels containing colons.
function parameter(parent,scope,previous,name,source,typed = false) {
  const box = node("div",null,"calc-parameter");
  const [kind,id,...other] = (source || "").split(":");
  const results = scope.graph.bindings.filter(b => b !== previous);
  const choices = [["self","自身属性"],["entity","其他对象"],["const","整数常量"],["literal","JSON 常量"],["time","步初时间"],["revision","步初修订"],["self_id","写入对象编号"]];
  if (scope.action) choices.push(["actor","行动者的属性"],["target","行动目标的属性"],
    ...(scope.ports?.length?scope.ports.map(port=>["argument:"+port.id,"输入 · "+(port.label||port.id)]):[["argument","行动参数"]]),
    ["actor_id","行动者编号"],["target_id","目标编号"]);
  if (scope.relations.length || /^(in|out)(\.|$)/.test(kind)) {
    for (const [direction,title] of [["in","入向"],["out","出向"]]) {
      if (scope.attributes?.length) for (const [method,caption] of edgeMetrics)
        for (const [prefix,section] of [["edge","有效关系"],["scheduled","预约关系"]])
          if (scope.attributes.some(field=>usableMeasure(field.kind,method)))
            choices.push([direction+"."+prefix+"."+method,title+section+"属性 · "+caption]);
      for (const [metric,description] of relationMetrics) choices.push([direction+"."+metric,title+" · "+description]);
      choices.push([direction+".count",title+" · 持有属性的邻居数"]);
      for (const [suffix,label] of [["","邻居之和"],[".mean","属性均值"],[".min","属性最小值"],
          [".max","属性最大值"],[".any","任一成立"],[".all","全部成立"]])
        choices.push([direction+suffix,title+label]);
    }
  }
  if ([...scope.kinds.values()].filter(k=>["int","real"].includes(k)).length>=2)
    for (const [op,title] of operators) choices.push(["near."+op,"空间邻域 · "+title]);
  if (results.length) choices.push(["result","本步计算结果"]);
  if (scope.graph.layers?.length) choices.push(["sample","按坐标读取连续场"]);
  choices.push(["state","求解组内状态"],["instant","连续时间"]);
  choices.push(...clockPorts(scope.domains));
  const mode = input(box,name,kind==="clock" || kind==="argument"?source:kind || "self",choices);
  const details = node("div",null,"calc-row");
  box.append(details);
  let read, attribute;
  function configure(isTyped) {
    typed = isTyped;
    for (const name of ["literal","state","instant"]) mode.querySelector('[value="'+name+'"]').disabled = !typed;
    for (const option of mode.options)
      if (option.value.endsWith(".mean") || option.value==="near.distance" || /^clock:.*:(ratio|phase_ratio|phase)$/.test(option.value)) option.disabled=!typed;
    if (attribute) {
      if (!mode.value.endsWith(".count")) restrictFields(attribute,scope,typed,/^(in|out|near)(\.|$)/.test(mode.value) && mode.value!=="near.nearest");
      if (/\.(any|all)$/.test(mode.value)) {
        for (const option of attribute.options) option.disabled=scope.kinds.get(Number(option.value))!=="bool";
        if (!attribute.value || attribute.selectedOptions[0]?.disabled)
          attribute.value=[...attribute.options].find(option=>!option.disabled)?.value||"";
      }
    }
  }
  function render() {
    details.replaceChildren();
    attribute = null;
    const selected = mode.value;
    const same = kind === selected;
    if (selected.startsWith("clock:") || selected.startsWith("argument:") || ["time","revision","self_id","instant","actor_id","target_id","argument"].includes(selected)) read = () => selected;
    else if (/^(in|out)\.(edge|scheduled)\./.test(selected)) {
      const method=selected.split(".")[2];
      const fields=scope.attributes.filter(field=>usableMeasure(field.kind,method));
      const attributeName=input(details,"关系属性",same?id:null,fields.map(f=>[f.name,[f.name,f.unit].filter(Boolean).join(" · ")]));
      const relation=input(details,"关系",same?other.join(":"):null,scope.relations.map(text=>[text,text]));
      read=()=>{
        if (!attributeName.value || !relation.value) throw Error("请为「"+name+"」选择关系和属性。");
        const selectedField=fields.find(f=>f.name===attributeName.value);
        if (!typed && method!=="count" && ["real","text"].includes(selectedField.kind)) throw Error("该关系读数需要混合类型模型。");
        return [selected,attributeName.value,relation.value].join(":");
      };
    }
    else if (termSource(selected)) {
      const relation=input(details,"关系",same?[id,...other].join(":"):null,scope.relations.map(text=>[text,text]));
      const guard={wait:"已有预约",age:"存在有效关系",remaining:"存在有限期限"}[selected.split(".")[1]];
      if (guard) details.append(node("small","取值前可使用「"+guard+"」作为执行条件。"));
      read=()=>{
        if (!relation.value) throw Error("请为「"+name+"」选择关系。");
        return selected+":"+relation.value;
      };
    }
    else if (selected.startsWith("near.")) {
      const readSpace=neighborhoodSource(details,[...scope.fields],key=>scope.kinds.get(Number(key)),
        scope.graph.neighborhoods||[],same ? other.join(":") : null);
      const count=selected==="near.distance";
      if (!count) attribute=input(details,"被读属性",same?id:null,scope.fields);
      read=()=>{
        const area=readSpace();
        const key=typeof area==="string"?area:area.id;
        const existing=scope.graph.neighborhoods?.find(v=>v.id===key) || scope.newSpaces.get(key);
        if (typeof area!=="string") {
          if (existing && JSON.stringify(existing)!==JSON.stringify(area)) throw Error("同名邻域已有不同定义 "+key);
          if (!existing) scope.newSpaces.set(key,area);
        }
        const property=count?(existing||area).x_field:attribute.value;
        if (!property) throw Error("请选择邻域统计属性。");
        return [selected,property,key].join(":");
      };
    }
    else if (selected === "sample") {
      const layer = input(details,"图层",same ? id : null,scope.graph.layers.map(l=>[l.id,l.title]));
      const coordinates = [...scope.fields].filter(([key])=>["int","real"].includes(scope.kinds.get(key)));
      const first = input(details,"横坐标",same ? other[0] : null,coordinates);
      const second = input(details,"纵坐标",same ? other[1] : null,coordinates);
      const note=node("p",null,"wl-hint");
      details.append(note);
      layer.onchange=()=>{
        note.textContent=scope.graph.layers.find(l=>l.id===layer.value)?.projection==="sphere" ?
          "使用本对象的经度、纬度，单位均为毫度。" : "依次使用本对象的 X 与 Y 坐标。";
      };
      layer.onchange();
      read=()=>{
        if (!first.value || !second.value) throw Error("请选择两个坐标属性。");
        return ["sample",layer.value,first.value,second.value].join(":");
      };
    }
    else if (selected === "state") {
      const value = input(details,"数值变量",same && id !== previous?.id ? id : "",[
        ["","自身"],...results.filter(b => b.evolution).map(b => [b.id,b.id+" · "+targetName(scope,b)])]);
      read = () => "state:"+value.value;
    } else if (selected === "literal") {
      const value = input(details,"常量 JSON 值",same ? source.slice(8) : "");
      read = () => {
        if (!typed) throw Error("请为「"+name+"」选择整数模型支持的输入。");
        return "literal:"+JSON.stringify(readJSON(value.value,"参数「"+name+"」"));
      };
    }
    else if (selected === "const") {
      const value = input(details,"常量值",same ? id : "");
      value.inputMode = "numeric";
      read = () => "const:"+number(value.value,"参数「"+name+"」");
    } else if (selected === "result") {
      const value = input(details,"取自",same ? id : null,results.map(b => [b.id,b.id+" · "+targetName(scope,b)]));
      read = () => "result:"+value.value;
    } else {
      const entity = selected === "entity" && input(details,"对象",same ? id : null,scope.entities);
      const relation = /^(in|out)(\.|$)/.test(selected) &&
        input(details,"关系",same ? other.join(":") : null,scope.relations.map(text => [text,text]));
      const field = attribute = input(details,"属性",same ? (entity ? other[0] : id) : null,scope.fields);
      read = () => {
        if (!field.value) throw Error("请为「"+name+"」选择可读取的属性。");
        if (relation && !relation.value) throw Error("请为「"+name+"」选择现有关系。");
        return [selected,entity && entity.value,field.value,relation && relation.value].filter(Boolean).join(":");
      };
    }
    details.hidden = !details.childElementCount;
    configure(typed);
  }
  mode.onchange = render;
  render();
  parent.append(box);
  return {box,configure,read:() => read()};
}

function surfaceOptions(body,scope,previous) {
  const options=node("details",null,"calc-card");
  options.append(node("summary","栅格采样"));
  body.append(options);
  const data=previous?.raster;
  const method=input(options,"输入栅格",data?"use":"none",[["none","无"],["use","读取无符号 8 位数据"]]);
  const region=node("div",null,"tool-stack");
  options.append(region);
  method.onchange=()=>{region.hidden=method.value==="none";};
  method.onchange();
  region.append(node("small","从上到下逐行排列，每格 1 字节。多帧按时间先后连续存放。输入端口请选择「栅格采样」。","wl-hint"));
  const file=input(region,data?"替换数据文件（留空沿用）":"数据文件");
  file.type="file";
  const dims=row();region.append(dims);
  const width=input(dims,"列数",data?.width),height=input(dims,"行数",data?.height);
  const count=input(dims,"帧数",data?.frames??1);
  const timer=row();region.append(timer);
  const period=input(timer,"循环周期",data?.period),epoch=input(timer,"首帧时刻",data?.epoch??0);
  const interp=input(region,"插值",data?.interpolation||"linear",[["linear","线性"],["nearest","最近邻"]]);
  const scale=input(region,"比例",data?.scale??1),bias=input(region,"偏移",data?.bias??0);
  const levels=input(region,"索引值表（留空使用比例与偏移）",data?.levels?JSON.stringify(data.levels):"",null,"textarea");
  const citation=input(region,"数据来源",data?.source);
  const read=field=>{
    if (!field.value.trim() || !Number.isFinite(+field.value)) throw Error("请填写"+field.getAttribute("aria-label"));
    return Number(field.value);
  };
  return async layer=>{
    const used=layer.inputs.includes("raster");
    if (used!==(method.value==="use")) throw Error("请同时选择输入栅格和相应的栅格采样端口。");
    if (!used) return;
    const grid={width:read(width),height:read(height),frames:read(count),interpolation:interp.value};
    if (grid.frames>1) {grid.epoch=read(epoch);grid.period=read(period);}
    if (levels.value.trim()) grid.levels=readJSON(levels.value,"索引值表");
    else {grid.scale=read(scale);grid.bias=read(bias);}
    if (citation.value.trim()) grid.source=citation.value.trim();
    const fileData=file.files?.[0];
    if (fileData) {
      if (fileData.size!==grid.width*grid.height*grid.frames || fileData.size>786432)
        throw Error("文件大小须与列数、行数、帧数的乘积一致，且不超过 786432 字节。");
      const raw=new Uint8Array(await fileData.arrayBuffer());
      grid.blocks=[];
      for (let i=0;i<raw.length;i+=12288) grid.blocks.push(btoa(String.fromCharCode(...raw.subarray(i,i+12288))));
    } else if (data) grid.blocks=data.blocks;
    else throw Error("请选择栅格数据文件。");
    layer.raster=grid;
  };
}

function layerParameter(parent,scope,previous,name,source) {
  const box=node("div",null,"calc-parameter");
  const args=[["u","横向比例 u"],["v","纵向比例 v"],["x","位置 X"],["y","位置 Y"],["z","位置 Z"],
    ["latitude","纬度 · 毫度"],["longitude","经度 · 毫度"],["radius","空间半径"],["time","当前时间"],
    ["raster","栅格采样"],["literal","JSON 常量"]];
  if (scope.entities.size && scope.fields.size) args.push(["entity","对象属性"]);
  for (const layer of scope.graph.layers || []) if (layer !== previous) args.push(["layer:"+layer.id,"图层 · "+layer.title]);
  const parts=(source || "").split(":");
  args.push(...clockPorts(scope.domains));
  const kind = ["clock","layer"].includes(parts[0]) ? source : parts[0] === "const" ? "literal" : parts[0];
  const control=input(box,name,kind || (args.some(([id])=>id===name) ? name : "u"),args);
  const other=row();box.append(other);
  let read;
  const update=()=>{
    other.replaceChildren();
    if (control.value==="entity") {
      const item=input(other,"对象",kind==="entity"?parts[1]:null,scope.entities);
      const field=input(other,"属性",kind==="entity"?parts[2]:null,scope.fields);
      read=()=>"entity:"+item.value+":"+field.value;
    } else if (control.value==="literal") {
      const constant=input(other,"常量",kind==="literal" ? parts.slice(1).join(":") : "");
      read=()=>"literal:"+JSON.stringify(readJSON(constant.value,"参数「"+name+"」"));
    } else read=()=>control.value;
    other.hidden=!other.childElementCount;
  };
  control.onchange=update;
  update();
  parent.append(box);
  return {box,configure:()=>{},read:()=>read()};
}

function modelFields(parent,scope,binding,model,onProfile,layer=false) {
  const info = node("details",null,"compose-group");
  if (model?.provider || model?.profile==="registered_i64") {
    const installed=model.profile==="registered_i64";
    onProfile(installed || model.profile==="typed");
    info.append(node("summary",installed?"固定版本的整数计算":"原生扩展 · "+model.provider),
      node("p","模型参数按 "+model.inputs.join("、")+" 的顺序排列。","wl-hint"));
    if (installed) info.append(node("p","修改源程序或端口请在扩展开发中登记新版本。","wl-hint"),
      node("code","制品 "+model.artifact),node("code","绑定 "+model.binding));
    for (const test of model.tests) info.append(node("div",test.args.join(", ")+" → "+test.expected,"mono"));
    parent.append(info,node("strong","输入来源"));
    const ports = model.inputs.map((name,i) => parameter(parent,scope,binding,name,
      binding && uses(binding,model) ? binding.inputs[i] : undefined,installed || model.profile==="typed"));
    return {info,names:()=>model.inputs,read:() => model,inputs:() => ports.map(port => port.read())};
  }
  info.open = !model;
  info.append(node("summary",model ? "调整模型和测试" : "定义计算模型"));
  const type = input(info,"计算类型",model?.profile || (model || [...scope.kinds.values()].some(k =>
    k === "int" || k === "bool") ? "i32" : "typed"),[["typed","混合类型"],["response","数值响应"],["conversion","单位换算"],["distribution","概率分布"],["composition","组合已有模型"],["i32","32 位整数"],["wasm_c_subset","C 函数 · WebAssembly"]]);
  if (!model) type.value="typed";
  if (layer) for (const option of type.options) option.disabled=!["typed","response","distribution","composition","conversion"].includes(option.value);
  const composed=()=>type.value==="composition";
  const response=()=>type.value==="response";
  const distribution=()=>type.value==="distribution";
  const conversion=()=>type.value==="conversion";
  const typed=()=>type.value==="typed" || conversion() || composed() || response() || distribution();
  const wasm = () => type.value === "wasm_c_subset";
  const identity = row();
  info.append(identity);
  const id = input(identity,"模型标识",model?.id);
  const version = input(identity,"版本号",model?.version ?? 1);
  version.placeholder = "版本号或标签";
  if (model) info.append(button("派生下一版",() => {
    version.value = nextVersion(model.version,scope.graph.models.filter(m => m.id === id.value).map(m => m.version));
    if (!version.value) version.focus();
    version.dispatchEvent(new Event("input",{bubbles:true}));
  }));
  const description = input(info,"用途",model?.description,undefined,"textarea");
  const names = input(info,"参数名 · 依次用逗号分开",model?.inputs.join(", ") || "");
  names.placeholder = "英文字母、数字或下划线";
  const expression = input(info,"结果表达式",model?.expression,undefined,"textarea");
  expression.className = "mono";
  expression.spellcheck = false;
  const entry = input(info,"导出函数名",model?.entry);
  const source = input(info,"C 函数源码",model?.source,undefined,"textarea");
  source.rows = 10;
  source.className = "mono";
  source.spellcheck = false;
  const help = node("p",null,"wl-hint");
  info.append(help);
  const contract=new PortSheet(info,()=>split(names.value),model);
  let composition,surface,random;
  const tests = node("div");
  const add = button("＋ 测试用例",() => {
    addCase();
    info.dispatchEvent(new Event("input",{bubbles:true}));
    tests.lastChild.querySelector("input").focus();
  });
  function addCase(test) {
    const line = row();
    input(line,"输入值 · 按参数顺序",!test ? "" : typed() ? JSON.stringify(test.args) : test.args.join(", "));
    input(line,"预期结果",!test ? "" : typed() ? JSON.stringify(test.expected) : test.expected);
    const remove = button("移除",() => {
      if (!typed() && tests.childElementCount === 1) return;
      line.remove();
      refresh();
      info.dispatchEvent(new Event("input",{bubbles:true}));
    },"wl-text-btn gp-remove");
    line.append(remove);
    tests.append(line);
    refresh();
  }
  function refresh() {
    add.disabled = tests.childElementCount >= (wasm() ? 256 : 32);
    for (const el of tests.querySelectorAll("button")) el.disabled = !typed() && tests.childElementCount === 1;
    for (const line of tests.children) {
      const [args,value] = line.querySelectorAll("input");
      args.placeholder = typed() ? "JSON 数组" : "逗号分隔";
      value.inputMode = typed() ? "text" : "numeric";
      value.placeholder = typed() ? "JSON 值" : "整数";
    }
  }
  for (const test of model?.tests || []) addCase(test);
  info.append(tests,add);
  const inputs = node("div");
  parent.append(info,node("strong","输入来源"),inputs);
  let ports = new Map();
  function sync() {
    const fields = split(names.value);
    if (fields.length > 16 || new Set(fields).size !== fields.length) return;
    const next = new Map();
    fields.forEach((name,i) => {
      const port = ports.get(name) || (layer ? layerParameter : parameter)(inputs,scope,binding,name,
        model?.inputs[i] === name ? binding?.inputs[i] : undefined,typed());
      next.set(name,port);
    });
    ports = next;
    if (fields.length) inputs.replaceChildren(...[...ports.values()].map(port => port.box));
    else inputs.replaceChildren(node("p",typed() ? "无参数时直接计算表达式。" :
      "填写参数名后，逐一选择取值对象、关系或其他计算结果。","wl-hint"));
  }
  names.onchange = ()=>{sync();contract.refresh(type.value);composition?.refresh();surface?.refresh();random?.refresh();};
  type.onchange = () => {
    contract.refresh(type.value);
    expression.parentNode.hidden = wasm() || composed() || response() || distribution() || conversion();
    if (distribution() && !random) {
      random=new DistributionEditor(model,()=>split(names.value));
      info.insertBefore(random.box,tests);
    }
    if (random) random.box.hidden=!distribution();
    if (response() && !surface) {
      surface=new ResponseEditor(model,()=>split(names.value));
      info.insertBefore(surface.box,tests);
    }
    if (surface) surface.box.hidden=!response();
    if (composed() && !composition) {
      composition=new Composition(info,scope,model,()=>split(names.value));
      info.insertBefore(composition.box,tests);
    }
    if (composition) composition.box.hidden=!composed();
    source.parentNode.hidden = entry.parentNode.hidden = !wasm();
    help.textContent = conversion() ? "为一个输入指定源单位，选择目标单位和换算比例。整数结果使用精确换算。" : distribution() ? "种子、流名和抽取键决定读数。可把对象编号、时间、坐标或其他状态接入抽取键。" : response() ? "可直接编辑系数和节点，也可以在创作 Agent 中用观测生成响应模型。" : composed() ? "添加已有模型，按端口连接组合输入、其他节点或常量，再选择最终输出。" : wasm() ?
      "填写一个独立的 C 子集函数。参数按列表顺序传入，参数与返回值均为 int。可使用局部变量、分支和循环。不能读写宿主或调用外部函数。" : typed() ?
      "支持整数、小数、开关和文字。/ 做实数除法，% 取余，+ 可拼接文字。可用比较、逻辑、三元条件、pi、abs、sign、sqrt、min、max、clamp、mix、pow、hypot、exp、log、floor、round、ceil、三角函数（弧度）及其反函数。测试输入填 JSON 数组，预期填 JSON 值。" :
      "可用 + - * / %、比较、! 和三元条件。加减乘按 32 位整数回绕，除法向零取整。开关用 1 或 0。";
    if (!typed() && !tests.childElementCount) addCase();
    refresh();
    sync();
    for (const port of ports.values()) port.configure(typed());
    onProfile(typed());
  };
  type.onchange();
  function read() {
    const params = split(names.value);
    if ((!typed() && !params.length) || params.length > 16 || new Set(params).size !== params.length ||
        params.some(name => !/^[A-Za-z_][A-Za-z0-9_]{0,47}$/.test(name)))
      throw Error("请填写 "+(typed() ? "0" : "1")+" 至 16 个不同的参数名，每个用字母或下划线开头，最多 48 位。");
    const spec = {id:identifier(id,"模型标识"),version:modelVersion(version.value),
      description:description.value,inputs:params,
      tests:[...tests.children].map((line,i) => {
        const [args,result] = line.querySelectorAll("input");
        const label = "第 "+(i+1)+" 个测试";
        const values = typed() ? readJSON(args.value,label+"的输入",true) : split(args.value);
        if (values.length !== params.length) throw Error(label+"需要 "+params.length+" 个输入值。");
        if (typed()) return {args:values,expected:readJSON(result.value,label+"的预期结果")};
        return {args:values.map(s => number(s,label)),expected:number(result.value,label+"的预期结果")};
      })};
    Object.assign(spec,contract.read());
    if (conversion()) return spec;
    if (distribution()) Object.assign(spec,random.read());
    else if (response()) Object.assign(spec,surface.read());
    else if (composed()) Object.assign(spec,composition.read());
    else if (wasm()) {
      spec.profile = type.value;
      spec.entry = identifier(entry,"导出函数名");
      spec.source = source.value;
      if (!spec.source.trim()) throw Error("请填写 C 函数源码。");
    } else {
      if (typed()) spec.profile = "typed";
      spec.expression = expression.value;
      if (!spec.expression.trim()) throw Error("请填写结果表达式。");
    }
    if (!spec.description.trim()) throw Error("请填写模型用途。");
    return spec;
  }
  return {info,names:()=>split(names.value),read,inputs:() => {
    sync();
    return [...ports.values()].map(port => port.read());
  }};
}

// The draft and trial own all mutations. This panel keeps an unsubmitted
// form and reads explanations only from the host's last successful step.
export class ComputationEditor {
  constructor(surface) {
    this.surface = surface;
    this.panel = $("model-editor");
    this.jump = $("model-inspect");
    this.jump.onclick = () => {
      this.owner.openTask("models");
      const target = this.scope?.graph.bindings.find(b => b.entity === this.selected);
      if (!this.dirty && target) this.show(target.id);
      this.panel.querySelector("select,button")?.focus();
    };
    this.reset();
  }

  get owner() { return this.surface.document; }
  get project() { return this.owner?.sourceKind === "project"; }
  get definition() { return this.project ? this.owner.form.source : this.owner?.doc; }
  get available() {
    const source = this.definition;
    if (this.project) return source?.kind === "blueprint";
    if (!source || source.spatial) return false;
    const reserved = source.rules?.find(r => r.activation==="advance");
    return reserved ? source.can_bind_computation !== false :
      Boolean(source.can_bind_computation);
  }

  reset() {
    this.request?.abort();
    this.action="";
    this.request = this.source = this.scope = this.result = this.selected = this.current = this.library = null;
    this.jump.hidden = this.panel.hidden = true;
    this.dirty = false;
    this.panel.replaceChildren();
  }

  select(item) {
    const changed = item?.id !== this.selected;
    this.selected = item?.id;
    const source = this.definition;
    const graph = this.project ? (this.action ? source?.actions?.find(a=>a.name===this.action)?.computation : source?.computation)
      : source?.rules?.find(r => r.activation==="advance")?.computation;
    const binding = item && graph?.bindings.find(b => b.entity === item.id);
    this.jump.hidden = !binding;
    if (!binding) return;
    this.jump.textContent = "查看计算";
    if (changed && !this.dirty && !this.panel.hidden && source === this.source &&
        !graph.bindings.some(b => b.id === this.current && b.entity === item.id)) this.show(binding.id);
  }

  sync() {
    const owner = this.owner;
    const blocked = this.project ? owner.form.editingForm :
      owner.clockDirty || this.surface.properties.dirty || $("world-amount").dataset.dirty;
    this.panel.disabled = Boolean(owner.busy || blocked);
    this.jump.disabled = this.panel.disabled;
    if (this.panel.hidden || !this.available || this.dirty) return;
    const result = this.project ? owner.result : owner.doc;
    const library = owner.catalog.behaviors;
    if (this.source === this.definition && result === this.result && this.unfiltered === library && this.stale === owner.stale) return;
    this.source = this.definition;
    this.result = result;
    this.unfiltered=library;
    this.library=modelsForWork(library,this.project?result.proposal:this.definition,owner.catalog.nativeExtensions);
    this.stale = owner.stale;
    if (!this.project || this.action && !actionNames(this.source).includes(this.action)) this.action="";
    this.scope = scopeFor(this.source,this.action);
    this.scope.library=this.library;
    this.show(this.current);
  }

  stateChanged() {
    if (this.project) this.owner.schedulePreview();
    else {
      this.owner.enabled();
      this.owner.sync();
    }
  }

  locate(id) {
    const canvas = this.surface.canvas;
    const entity = canvas.doc?.entities.find(e => e.id === id);
    if (entity) canvas.select(entity,true);
  }

  switchAction(title) {
    if (!this.project || this.dirty || !this.source) return;
    this.action=title;
    this.scope=scopeFor(this.source,title);
    this.scope.library=this.library;
    this.show();
  }

  show(preferred) {
    const panel = this.panel, scope = this.scope;
    const {bindings,models} = scope.graph;
    const binding = bindings.find(b => b.id === preferred) ||
      bindings.find(b => b.entity === this.selected) || bindings[0];
    this.current = binding?.id;
    const add = button("＋ 添加计算",() => this.edit());
    add.disabled = !scope.fields.size || !scope.destinations.size || bindings.length >= 256;
    panel.replaceChildren();
    if (this.project) {
      const choices=actionNames(this.source);
      if (scope.action && !choices.includes(scope.action)) choices.push(scope.action);
      const event=input(panel,"触发方式",scope.action,[["","每步自动推进"],...choices.map(name=>[name,"行动 · "+name])]);
      event.onchange=()=>this.switchAction(event.value);
      const extra=node("details",null,"compose-group");
      extra.append(node("summary","创建计算行动"));
      const title=input(extra,"行动名称");
      title.maxLength=48;
      const issue=node("p",null,"gp-issue");
      extra.append(button("为新行动添加计算",()=>{
        const name=title.value.trim();
        if (!name || this.source.laws.some(l=>l.name===name) || choices.includes(name)) {
          issue.textContent="请输入尚未使用的行动名称。";
          return;
        }
        this.switchAction(name);
        this.edit();
      }),issue);
      if (scope.fields.size && scope.entities.size) panel.append(extra);
    }
    panel.append(row(node("strong",(scope.action?"行动计算":"每步计算")+" · "+bindings.length),add));
    const spaces=scope.graph.neighborhoods||[];
    if (spaces.length) {
      panel.append(row(node("strong","空间邻域 · "+spaces.length)));
      for (const area of spaces) {
        const card=node("section",null,"calc-card"),issue=node("p",null,"gp-issue");
        const remove=button("移除",async()=>{
          try {
            if (bindings.some(binding=>[...binding.inputs,binding.guard].some(input=>input?.startsWith("near") &&
                input.split(":").slice(2).join(":")===area.id))) throw Error("请先调整使用此邻域的计算和执行条件。");
            const graph=structuredClone(scope.graph);
            graph.neighborhoods=spaces.filter(x=>x!==area);
            if (!graph.neighborhoods.length) delete graph.neighborhoods;
            await this.owner.setComputation(graph,null,scope.action);
          } catch (error) {issue.textContent=error.message;}
        },"wl-text-btn gp-remove");
        card.append(row(button(area.id,()=>this.editNeighborhood(area)),remove),node("p",
          [area.metric,"距离 "+area.distance,area.limit?"最近 "+area.limit+" 个":""].filter(Boolean).join(" · ")),issue);
        panel.append(card);
      }
    }
    const layers=scope.graph.layers || [];
    const addLayer=button("＋ 新图层",()=>this.editLayer());
    addLayer.disabled=layers.length>=64 || scope.action && !bindings.length;
    panel.append(row(node("strong","连续场 · "+layers.length),addLayer));
    if (!layers.length) panel.append(node("p",scope.action ? "行动的图层仅供本行动的计算读取。请先接入一项计算。" :
      "按需计算空间上的分布。可在画布上观察，或由法则按对象位置取值。","wl-hint"));
    for (const layer of layers) {
      const card=node("section",null,"calc-card");
      const warning=node("p",null,"gp-issue");
      const remove=button("移除",async ()=>{
        try {await this.owner.setComputation(updateLayer(scope,layer),null,scope.action,null,{from:layer.id});}
        catch (error) {warning.textContent=error.message;}
      },"wl-text-btn gp-remove");
      card.append(row(button(layer.title,()=>this.editLayer(layer)),remove),
        node("div",layer.model+" · v"+layer.version+" · "+layer.projection),warning);
      panel.append(card);
    }
    if (!scope.fields.size || !scope.destinations.size)
      panel.append(node("p","连续场可以独立运行。要将计算结果写回对象，请先定义对象和属性。","wl-hint"));
    if (binding) {
      const picker = input(panel,"选择计算",binding.id,bindings.map(b => [b.id,targetName(scope,b)+" · "+b.id]));
      picker.onchange = () => {
        this.show(picker.value);
        this.panel.querySelector("select").focus({preventScroll:true});
      };
      const model = models.find(m => uses(binding,m));
      const card = node("section",null,"calc-card");
      card.append(node("strong",keyOf(model)),node("p",model.description),
        node("code",model.provider ? "扩展 · "+model.provider : model.entry || model.expression || responseCaption(model) || drawCaption(model) || model.nodes?.map(n=>n.id+" ← "+n.model.id+" @"+n.model.version).join(" · ")));
      const trace = this.stale || scope.action ? null : (this.result.preview || this.result)?.model_trace?.find(t =>
        t.id === binding.id && uses(t,model) &&
        t.entity === binding.entity && t.field === binding.field);
      if (!model.tests.length) card.append(node("p",(trace ? "本次已试运行。" : "")+
        "此模型还没有测试用例。添加用例并保存作品后可跨作品复用。","wl-hint"));
      if (binding.adaptation) {
        const spec=binding.adaptation;
        card.append(node("p","运行校准 · 观测 "+scope.fields.get(spec.observation)+" · "+spec.terms.length+
          " 个权重 · 最多更新 "+spec.max_updates+" 次"));
        showAdaptation(card,trace?.adaptation);
      }
      if (binding.candidate) card.append(node("p","仅供下游使用 · "+bindings.filter(b=>
        b.guard==="result:"+binding.id || b.inputs.includes("result:"+binding.id)).map(b=>b.id).join("、"),"wl-hint"));
      if (binding.guard) card.append(node("p","执行条件 · "+inputName(scope,binding.guard)));
      if (binding.schedule) {
        const t=binding.schedule;
        const time=t.domain?clockName(scope.domains,"clock:"+t.domain+":tick"):"世界时间";
        card.append(node("p",time+" · 每 "+t.every+" 刻度 · 偏移 "+t.offset+(t.phase?" · "+t.phase:"")));
      }
      collaborationSummary(card,binding,trace);
      if (binding.evolution) {
        const e = binding.evolution;
        const precision="绝对容差 "+e.tolerance+" · 相对容差 "+(e.relative||0);
        const solving=e.method==="rk4"?"积分时长 "+e.duration+" · "+e.substeps+" 子步":
          e.method==="dopri5"?"自适应积分 "+e.duration+" · 最大步长 "+e.max_step+" · "+precision+" · 最多 "+e.attempts+" 次尝试":
          "不动点 · "+precision+" · 松弛因子 "+(e.relaxation??1)+" · 最多 "+e.iterations+" 轮";
        card.append(node("p","求解组 "+e.group+" · "+solving));
        if (trace?.executed) {
          card.append(node("p","实际 "+trace.rounds+(e.method==="fixed_point"?" 轮":" 步")+
            (trace.evaluations!=null?" · 求值 "+trace.evaluations+" 次":"")+
            (trace.residual!=null?" · 残差 "+trace.residual:"")));
          if (trace.refinements!=null) card.append(node("p","缩步 "+trace.refinements+" 次 · 采用步长 "+
            trace.min_step+" 至 "+trace.max_step+" · 最大局部误差估计 "+trace.max_local_error));
          if (trace.tolerance_ratio!=null) card.append(node("small","组内最大误差与容差之比 "+trace.tolerance_ratio));
        }
      }
      if (trace && !trace.executed) card.append(node("p","末步未到执行时刻，沿用该属性的状态。","wl-hint"));
      card.append(node("p",trace?.executed ? (binding.evolution ? "求解起点输入与末步结果" : "末步输入与结果") : "输入来源","wl-hint"));
      binding.inputs.forEach((src,i) => {
        const value = trace?.executed ? " = "+JSON.stringify(trace.args[i]) :
          src.startsWith("const:") || src.startsWith("literal:") ? " = "+src.slice(src.indexOf(":")+1) : "";
        const label = model.inputs[i]+" · "+inputName(scope,src)+value;
        const [kind,id,...rest] = src.split(":");
        const item = kind === "result" ? button(label,() => {
          this.show(src.slice(7));
          this.panel.querySelector("select").focus();
        }) : kind === "entity" ? button(label,() => this.locate(Number(id))) : node("div",label);
        card.append(item);
        if (/^(in|out)(\.|$)/.test(kind)) {
          const [here,there] = kind.startsWith("in") ? ["to","from"] : ["from","to"];
          const peers = (this.source.links || []).filter(link =>
            link[here] === binding.entity && link.label === rest.join(":"));
          if (peers.length) {
            const controls = row();
            const peer = input(controls,"相邻对象 · "+peers.length,null,peers.map(l => [l[there],scope.entities.get(l[there])]));
            controls.append(button("在画布定位",() => this.locate(Number(peer.value))));
            card.append(controls);
          }
        }
      });
      const locate = button("→ "+targetName(scope,binding)+(trace ? " = "+JSON.stringify(trace.value) : ""),() => this.locate(binding.entity));
      locate.disabled=typeof binding.entity!=="number";
      card.append(locate);
      const issue = node("p",null,"gp-issue");
      issue.setAttribute("role","status");
      if (!binding.candidate && !binding.evolution && !binding.adaptation) {
        for (const candidate of bindings.filter(b=>b.candidate && b.entity===binding.entity && b.field===binding.field &&
            binding.inputs.includes("result:"+b.id))) {
          const keep=button("单独采用候选 "+candidate.id,async()=>{
            try {
              const result={...candidate,id:binding.id};
              delete result.candidate;
              const source=models.find(m=>uses(candidate,m));
              const graph=updateGraph(scope,binding,result,source);
              await this.owner.setComputation(graph,null,scope.action);
            } catch (err) {issue.textContent=err.message;}
          });
          card.append(keep);
        }
      }
      const drop = button("删除计算",async () => {
        try {
          const graph = updateGraph(scope,binding);
          await this.owner.setComputation(graph,null,scope.action);
        } catch (err) { issue.textContent = err.message; }
      },"wl-text-btn gp-remove");
      card.append(row(button("编辑计算",() => this.edit(binding)),button("复用此模型",() => this.edit(null,model)),drop),issue);
      panel.append(card);
    }
    const count = this.library?.length || 0;
    panel.append(node("p",count ? "模型库有 "+count+" 个版本。添加计算时可选用库中的模型。" :
      "添加计算后，为每个参数指定来源。保存作品后，其他作品可复用它的模型。","wl-hint"));
    panel.append(node("p","属性取步初值。选择本步计算结果，可让多个模型依次求值。每个目标属性只接收一个计算结果。","wl-hint"));
  }

  editNeighborhood(previous) {
    const {scope,panel,owner}=this;
    this.dirty=true;
    owner.pause();
    const body=node("fieldset",null,"calc-form");
    const cancel=button("取消",()=>{this.dirty=false;this.source=null;this.stateChanged();});
    panel.replaceChildren(row(node("strong","修改空间邻域"),cancel),body);
    const config=neighborhoodForm(body,[...scope.fields],key=>scope.kinds.get(Number(key)),previous);
    const issue=node("p",null,"gp-issue");
    const save=button("接入并试运行",async()=>{
      try {
        const edited=config.read();
        const graph={...scope.graph,neighborhoods:scope.graph.neighborhoods.map(s=>s===previous?edited:s)};
        body.disabled=cancel.disabled=save.disabled=true;
        if (await owner.setComputation(graph,null,scope.action)===false) throw Error("请核对试运行提示。");
        this.dirty=false;this.source=null;this.stateChanged();
      } catch (error) {issue.textContent=error.message;}
      finally {body.disabled=cancel.disabled=save.disabled=false;}
    },"btn btn-primary");
    panel.append(issue,save);
    this.stateChanged();
  }

  editLayer(previous) {
    const scope=this.scope, owner=this.owner, panel=this.panel;
    this.dirty=true;
    owner.pause();
    const cancel=button("取消",()=>{
      this.dirty=false;this.source=null;
      this.stateChanged();
    });
    const body=node("fieldset",null,"calc-form");
    panel.replaceChildren(row(node("strong",previous?"编辑连续场":"添加连续场"),cancel),body);
    const models=scope.graph.models.filter(m=>["typed","response","distribution","composition","conversion"].includes(m.profile));
    const options=[null,...models,...(this.library || []).filter(m=>["typed","response","distribution","composition","conversion"].includes(m.model.profile)).map(m=>m.model)];
    const picker=input(body,"计算模型",previous ? options.findIndex(m=>m && uses(previous,m)) : 0,
      options.map((m,i)=>[i,m ? keyOf(m)+" · "+m.description : "新建混合类型模型"]));
    const title=input(body,"图层名称",previous?.title);
    const id=input(body,"图层标识",previous?.id);
    const projection=input(body,"空间",previous?.projection || "sphere",[
      ["sphere","球面"],["plane","平面"],["torus","环面"],["poincare","庞加莱圆盘"]]);
    const radius=input(body,"半径或半边长",previous?.radius);
    const range=row();
    body.append(range);
    const low=input(range,"色标下限",previous?.low ?? 0),high=input(range,"色标上限",previous?.high ?? 1);
    const unit=input(body,"结果单位",previous?.unit);
    body.append(node("p","X、Y、Z 表示空间位置。球面经纬使用毫度，u 与 v 从左上到右下取 0 至 1。依赖非公开属性的图层仅在创作时显示。","wl-hint"));
    const form=node("div",null,"calc-card"),status=node("p",null,"gp-issue");
    body.append(form);
    const readSurface=surfaceOptions(body,scope,previous);
    const save=button("接入并试运行",async ()=>{
      try {
        const model=fields.read();
        const finite=(el,label)=>{
          if (!el.value.trim() || !Number.isFinite(Number(el.value))) throw Error("请填写"+label+"。");
          return Number(el.value);
        };
        const layer={id:identifier(id,"图层标识"),title:title.value.trim(),projection:projection.value,
          radius:finite(radius,"半径或半边长"),unit:unit.value.trim(),low:finite(low,"色标下限"),
          high:finite(high,"色标上限"),model:model.id,version:model.version,inputs:fields.inputs()};
        if (previous?.regions?.length) layer.regions=structuredClone(previous.regions);
        body.disabled=cancel.disabled=save.disabled=true;
        await readSurface(layer);
        if (!layer.title || layer.radius<=0 || layer.low>=layer.high) throw Error("请填写名称、正半径和从低到高的色标范围。");
        const graph=updateLayer(scope,previous,layer,model);
        body.disabled=cancel.disabled=save.disabled=true;
        if (await owner.setComputation(graph,null,scope.action,null,{from:previous?.id,to:layer.id})===false) throw Error("未接入连续场，请核对试运行提示。");
        if (this.owner===owner) { this.dirty=false;this.source=null;this.stateChanged(); }
      } catch(error) {status.textContent=error.message;}
      finally {body.disabled=cancel.disabled=save.disabled=false;}
    },"btn btn-primary");
    panel.append(status,save);
    let fields;
    picker.onchange=()=>{
      form.replaceChildren();
      fields=modelFields(form,scope,previous,options[picker.selectedIndex],()=>{},true);
    };
    picker.onchange();
    form.oninput=()=>{picker.disabled=true;};
    this.stateChanged();
    title.focus();
  }

  edit(previous,reuse) {
    const scope = this.scope, owner = this.owner, panel = this.panel;
    const {bindings,models} = scope.graph;
    const options = [{label:"创建新模型"},
      ...models.map(model => ({model,label:"本作品 · "+keyOf(model)})),
      ...(this.library || []).map(({model,project,content_id}) => ({model,
        label:[model.provider ? "原生扩展" : "模型库",project,keyOf(model),model.description,content_id.slice(-8)].filter(Boolean).join(" · ")}))];
    const selected = reuse || previous && models.find(m => uses(previous,m));
    const body = node("fieldset",null,"calc-form");
    const cancel = button("取消",() => {
      this.request?.abort();
      this.request = null;
      this.dirty = false;
      this.source = null;
      this.stateChanged();
      panel.querySelector("button")?.focus();
    });
    const heading = previous ? "调整计算" : "添加计算";
    panel.replaceChildren(row(node("strong",heading),cancel),body);
    const picker = input(body,"选用模型",selected ? options.findIndex(entry => entry.model === selected) : 0,
      options.map((entry,i) => [i,entry.label]));
    const output = row();
    const defaultEntity = previous?.entity || this.selected;
    const entity = input(output,"写入对象",scope.destinations.has(defaultEntity) ? defaultEntity : null,scope.destinations);
    const subject=()=>["actor","target"].includes(entity.value)?entity.value:Number(entity.value);
    const free = [...scope.fields.keys()].find(id => !bindings.some(b => b.entity === subject() && b.field === id) &&
      !scope.writes.some(([e,f]) => e === subject() && f === id));
    const field = input(output,"写入属性",previous?.field ?? free ?? null,scope.fields);
    let n = 1;
    while (bindings.some(b => b.id === "calc_"+n)) ++n;
    const id = input(body,"计算标识",previous?.id || "calc_"+n);
    body.append(output);
    const cadence = node("details",null,"compose-group");
    cadence.append(node("summary","节律与数值求解"));
    cadence.open = !!(previous?.schedule || previous?.evolution || previous?.guard);
    const timing = row();
    const guards=[["","无条件"],...clockPorts(scope.domains,true,true)];
    for (const text of scope.relations) for (const direction of ["in","out"]) for (const op of ["active","booked","expiring"]) {
      const key=direction+"."+op+":"+text;
      guards.push([key,inputName(scope,key)]);
    }
    for (const [field,name] of scope.fields) if (scope.kinds.get(field)==="bool") guards.push(["self:"+field,"自身 · "+name]);
    if (scope.action) for (const [field,name] of scope.fields) if (scope.kinds.get(field)==="bool")
      guards.push(["actor:"+field,"行动者 · "+name],["target:"+field,"行动目标 · "+name]);
    for (const item of scope.graph.bindings) if (item!==previous && scope.kinds.get(item.field)==="bool")
      guards.push(["result:"+item.id,"本步结果 · "+item.id]);
    for (const neighborhood of scope.graph.neighborhoods||[]) for (const [field,title] of scope.fields)
      if (scope.kinds.get(field)==="bool") for (const method of ["any","all"])
        guards.push(["near."+method+":"+field+":"+neighborhood.id,neighborhood.id+" · "+title+(method==="any"?" 任一成立":" 全部成立")]);
    if (previous?.guard && !guards.some(([id])=>id===previous.guard))
      guards.push([previous.guard,inputName(scope,previous.guard)]);
    const predicate=input(timing,"执行条件",previous?.guard||"",guards);
    const every = input(timing,"每隔几步执行",previous?.schedule?.every ?? 1);
    const offset = input(timing,"首次执行时刻",previous?.schedule?.offset ?? 0);
    cadence.append(timing,node("p","未到执行时刻会保留当前值。周期和偏移按基准时间的刻度计算。","wl-hint"));
    const calendar=timeWindow(cadence,scope.domains,previous?.schedule);
    const solving = previous?.evolution;
    const method = input(cadence,"输出含义",solving?.method || "assign",[
      ["assign","直接写入结果"],["rk4","变化率 · 四阶龙格库塔积分"],["dopri5","变化率 · 自适应积分"],["fixed_point","联立更新 · 不动点迭代"]]);
    const formGroup = node("div");
    const group = input(formGroup,"求解组标识",solving?.group);
    const groupNames = [...new Set(bindings.filter(b => b !== previous && b.evolution).map(b => b.evolution.group))];
    const known = input(formGroup,"采用同组算法和节律","",[["","自定义"],...groupNames.map(name => [name,name])]);
    const integration = row(), iteration = row();
    const duration = input(integration,"每次积分时长",solving?.duration ?? 1);
    const substeps = input(integration,"子步数",solving?.substeps ?? 1);
    const accuracy=row(),adaptive=row();
    const tolerance=input(accuracy,"本变量绝对容差",solving?.tolerance??.000001);
    const relative=input(accuracy,"本变量相对容差",solving?.relative??0);
    const maximum=input(adaptive,"最大步长",solving?.max_step??solving?.duration??1);
    const attempts=input(adaptive,"最多尝试次数",solving?.attempts??128);
    const relaxation=input(iteration,"松弛因子",solving?.relaxation??1);
    const iterations = input(iteration,"最大轮次",solving?.iterations ?? 64);
    formGroup.append(integration,adaptive,iteration,accuracy,node("p","用混合类型模型写入小数属性。输入选「求解组内状态」可读取同组变量，属性输入始终读取步初值。每组统一求解，全部成功后才写入。","wl-hint"));
    cadence.append(formGroup);
    body.append(cadence);
    let mixed = false;
    const methodChanged = () => {
      formGroup.hidden = method.value === "assign";
      integration.hidden=!["rk4","dopri5"].includes(method.value);
      substeps.parentElement.hidden=method.value!=="rk4";
      adaptive.hidden=method.value!=="dopri5";
      accuracy.hidden=!["dopri5","fixed_point"].includes(method.value);
      iteration.hidden = method.value !== "fixed_point";
      known.parentElement.hidden = !groupNames.length;
      if (formGroup.hidden) restrictFields(field,scope,mixed);
      else {
        for (const option of field.options) option.disabled = scope.kinds.get(Number(option.value)) !== "real";
        if (!field.selectedOptions.length || field.selectedOptions[0].disabled)
          field.value = [...field.options].find(option => !option.disabled)?.value || "";
      }
      showConflict();
    };
    method.onchange = methodChanged;
    known.onchange = () => {
      const binding = bindings.find(b => b.evolution?.group === known.value);
      if (!binding) return;
      group.value = known.value;
      const e = binding.evolution;
      method.value = e.method;
      if (e.method === "rk4") { duration.value = e.duration; substeps.value = e.substeps; }
      else if (e.method==="dopri5") {
        duration.value=e.duration;maximum.value=e.max_step;attempts.value=e.attempts;
      } else {iterations.value=e.iterations;relaxation.value=e.relaxation??1;}
      every.value = binding.schedule?.every ?? 1;
      offset.value = binding.schedule?.offset ?? 0;
      calendar.set(binding.schedule);
      methodChanged();
    };
    function configureBinding(binding) {
      const positive = (el,limit) => {
        const value = Number(el.value);
        if (!Number.isFinite(value) || value <= 0 || limit && (!Number.isInteger(value) || value > limit)) {
          cadence.open = true;
          el.focus();
          throw Error(el.getAttribute("aria-label")+(limit ? "需要 1 至 "+limit+" 的整数。" : "需要正数。"));
        }
        return value;
      };
      const period = positive(every,4294967295), phase = Number(offset.value);
      if (offset.value.trim() === "" || !Number.isInteger(phase) || phase < 0 || phase >= period)
        throw Error("首次执行时刻应在 0 和 "+(period-1)+" 之间。");
      if (predicate.value) binding.guard=predicate.value;
      const clock=calendar.read();
      if (period !== 1 || clock.domain) binding.schedule = {every:period,offset:phase,...clock};
      else delete binding.schedule;
      if (method.value !== "assign") {
        const e = binding.evolution = {method:method.value,group:identifier(group,"求解组标识")};
        if (method.value === "rk4") Object.assign(e,{duration:positive(duration),substeps:positive(substeps,256)});
        else {
          e.tolerance=positive(tolerance);
          e.relative=Number(relative.value);
          if (!relative.value.trim() || !(e.relative>=0 && e.relative<1)) throw Error("请使用 0 到 1 之间的相对容差，不能等于 1。");
          if (method.value==="dopri5") {
            Object.assign(e,{duration:positive(duration),max_step:positive(maximum),attempts:positive(attempts,1024)});
            if (e.max_step*e.attempts<e.duration) throw Error("最大步长与尝试次数不足以覆盖积分区间。");
          } else {
            e.iterations=positive(iterations,1024);
            e.relaxation=positive(relaxation);
            if (e.relaxation>1) throw Error("松弛因子不能大于 1。");
          }
        }
      }
      binding.inputs = binding.inputs.map(source => source === "state:" ? "state:"+binding.id : source);
    }
    const replace = node("input");
    replace.type = "checkbox";
    const affected = node("span");
    const choice = node("label",null,"calc-replace");
    choice.append(replace,affected);
    body.append(choice);
    const destination = () => ({entity:subject(),field:Number(field.value)});
    let readParameter;
    if (scope.action) {
      const original=actionFor(this.source,scope.action)?.parameter;
      const config=node("details",null,"compose-group");
      config.append(node("summary","行动参数范围"));
      const label=input(config,"参数名称",original?.label);
      const range=row();
      const min=input(range,"最小整数",original?.min);
      const max=input(range,"最大整数",original?.max);
      config.append(range,node("p","选择「行动参数」作为模型输入时，需要设置整数范围。","wl-hint"));
      body.append(config);
      readParameter=()=>{
        const valid=el=>/^-?\d+$/.test(el.value.trim()) && Number.isSafeInteger(Number(el.value));
        if (!label.value.trim() || !valid(min) || !valid(max) || Number(min.value)>Number(max.value)) {
          config.open=true;
          label.focus();
          throw Error("行动参数需要名称和有效的整数范围。");
        }
        return {label:label.value.trim(),min:Number(min.value),max:Number(max.value)};
      };
    }
    const showConflict = () => {
      const targets = this.source.laws?.filter(l => writesTo(l,destination())) || [];
      choice.hidden = !!scope.action || !this.project || !targets.length;
      replace.checked = false;
      affected.textContent = "改用模型计算，移除自动法则「"+targets.map(l => l.name).join("」「")+"」";
    };
    entity.onchange = field.onchange = showConflict;
    showConflict();
    const form = node("div",null,"calc-card");
    const status = node("p",null,"gp-issue");
    status.setAttribute("role","status");
    const check = button("验证模型",() => run(false),"btn");
    const save = button("接入并试运行",() => run(true),"btn btn-primary");
    body.append(form);
    panel.append(status,row(check,save));
    let fields;
    const learning=new AdaptationEditor([...scope.fields],n=>scope.kinds.get(n),previous?.adaptation);
    const collaboration=new ModelParticipants(previous?.participants);
    body.append(collaboration.box,learning.box);
    const populate = () => {
      const model = options[picker.selectedIndex].model;
      form.replaceChildren();
      if (model) form.append(node("p",model.description),node("code",model.provider || model.artifact || model.entry || model.expression || responseCaption(model) || drawCaption(model) || model.nodes?.map(n=>n.id+" ← "+n.model.id+" @"+n.model.version).join(" · ")));
      fields = modelFields(form,scope,previous,model,typed => {
        mixed = typed;
        method.disabled = !typed;
        if (!typed) method.value = "assign";
        methodChanged();
      });
      const refreshPorts=()=>{
        learning.features(fields.names());
        collaboration.refresh(options,fields.names());
      };
      refreshPorts();
      fields.info.onchange=refreshPorts;
    };
    picker.onchange = populate;
    body.oninput = event => {
      status.textContent = "";
      if (event.target.closest(".calc-card")) picker.disabled = true;
    };
    populate();
    this.dirty = true;
    owner.pause();
    this.stateChanged();
    picker.focus();

    const run = async commit => {
      if (this.request) return;
      const request = this.request = new AbortController();
      const timer = setTimeout(() => request.abort(),15000);
      status.textContent = "正在编译模型…";
      try {
        const model = fields.read();
        let graph, replaced;
        if (commit) {
          scope.newSpaces=new Map();
          const binding = {id:identifier(id,"计算标识"),model:model.id,version:model.version,
            ...destination(),inputs:fields.inputs()};
          configureBinding(binding);
          if (previous?.candidate) binding.candidate=true;
          const spec=learning.read(binding.field,model.inputs);
          if (spec) {
            if (binding.evolution || !mixed || scope.kinds.get(binding.field)!=="real")
              throw Error("运行校准需要独立的混合类型、响应或组合模型和小数输出。");
            binding.adaptation=spec;
          }
          if (!binding.candidate && !choice.hidden && replace.checked) replaced = destination();
          graph = updateGraph(scope,previous,binding,model,Boolean(replaced),collaboration.apply(binding));
          if (scope.newSpaces.size) graph.neighborhoods=[...(scope.graph.neighborhoods||[]),...scope.newSpaces.values()];
          this.current = binding.id;
        }
        check.disabled = save.disabled = body.disabled = true;
        const result = await creatorTool("compose",{op:"check_model",model_spec:model,native_extensions:this.definition?.native_extensions},{signal:request.signal});
        if (request !== this.request) return;
        if (!result.content_id || result.tests_passed !== model.tests.length) throw Error("模型版本或测试数量不符，请重新验证。");
        status.textContent = result.tests_passed ? "已通过 "+result.tests_passed+" 个测试 · "+result.content_id.slice(-8) :
          "模型已编译，未提供测试用例。";
        if (commit) {
          cancel.disabled = true;
          const parameter=readParameter && graph?.bindings.some(b=>b.inputs.includes("argument")) ? readParameter() : undefined;
          if (await owner.setComputation(graph,replaced,scope.action,parameter) === false) throw Error("未接入计算，请核对试运行提示。");
          if (request !== this.request) return;
          this.dirty = false;
          this.source = null;
          this.stateChanged();
          panel.querySelector("select")?.focus({preventScroll:true});
        }
      } catch (err) {
        if (request !== this.request) return;
        fields.info.open = true;
        status.textContent = request.signal.aborted ? "模型验证超时，请重试。" : err.message;
      } finally {
        clearTimeout(timer);
        if (request === this.request) {
          this.request = null;
          check.disabled = save.disabled = body.disabled = cancel.disabled = false;
          if (status.isConnected) status.scrollIntoView({block:"nearest"});
        }
      }
    };
  }
}
