import {inspectorControls,numericProgram} from "/play/application.js";

const own=(object,key)=>Object.hasOwn(object,key);
const choices=(...items)=>items.map(item=>typeof item==="string"?[item,item]:item);
function node(tag,text,kind) {
  const element=document.createElement(tag);
  if (text!=null) element.textContent=text;
  if (kind) element.className=kind;
  return element;
}
const names=table=>Object.keys(table||{}).map(id=>[id,id]);
const optional=items=>[["","不指定"],...items];
function fold(parent,key,title) {
  const group=node("details",null,"compose-group app-section");
  group.dataset.appSection=key;
  group.append(node("summary",title));
  parent.append(group);
  return group;
}
function button(parent,label,handler) {
  const el=node("button",label,"btn");
  el.type="button";
  el.onclick=handler;
  parent.append(el);
  return el;
}
function field(parent,label,record,key,options={}) {
  const row=node("label",label);
  const input=node(options.values?"select":options.json?"textarea":"input");
  const initial=record[key]??options.initial;
  input.setAttribute("aria-label",label);
  if (options.values) {
    input.replaceChildren(...options.values.map(([value,title])=>new Option(title,String(value))));
    if (initial!=null) input.value=String(initial);
  } else if (options.json) {
    input.rows=options.rows||4;
    input.spellcheck=false;
    input.value=initial==null?"":JSON.stringify(initial,null,2);
  } else {
    input.type=options.numeric?"number":options.color?"color":"text";
    if (options.numeric) input.step=options.integer?"1":"any";
    input.value=initial??"";
  }
  if (options.required) input.required=true;
  input.oninput=()=>{
    try {
      const raw=input.value.trim();
      if (!raw && !options.required) delete record[key];
      else {
        const value=options.json?JSON.parse(raw):options.boolean?raw==="true":options.numeric?Number(raw):raw;
        if (options.numeric && !Number.isFinite(value)) throw Error("请输入数值");
        options.check?.(value);
        record[key]=value;
      }
      input.setCustomValidity("");
    } catch (err) {input.setCustomValidity(label+" · "+err.message);}
  };
  if (options.refresh) input.onchange=options.refresh;
  row.append(input);
  parent.append(row);
  return input;
}
function flag(parent,label,record,key) {
  return field(parent,label,record,key,{values:[["","使用组件设置"],["true","开启"],["false","关闭"]],boolean:true});
}
function uniqueKey(group,base) {
  let index=1;
  while (own(group,base+index)) index++;
  return base+index;
}
const angular=[["longitude","经度"],["latitude","纬度"]];
const axes=[["x","横轴"],["y","纵轴"],["z","深度"]];
const other=[["color","颜色"],["layer","图层"],["magnitude","大小"],["priority","注记优先级"],["minScale","可见倍率"]];
const actionValues=choices(["surface","拖动内容"],["view","移动视角"],["none","禁用"]);
const pivotValues=choices(["selection","选中地点"],["pointer","指针或双指中心"],["center","画布中心"],["none","禁用"]);
const actions=choices(["none","不绑定"],["fit","显示全貌"],["focus","定位选点"],["clear","清除标记"],
  ["zoomIn","放大"],["zoomOut","缩小"],["left","向左"],["right","向右"],["up","向上"],["down","向下"]);
const projectionKinds=choices(["globe","正射球面"],["atlas","等距经纬"],["plane","平面"],["volume","立体"]);

export function applicationEditor(parent,proposal,readers) {
  const app=structuredClone(proposal.application||{});
  const container=fold(parent,"application","应用 · 表现与交互");
  const controls=node("div",null,"app-controls");
  const warning=node("p","","form-error");
  const layers=proposal.computation?.layers||[];
  const fields=proposal.fields.flatMap((f,i)=>f.visibility==="author_only"?[]:[[i+1,f.label||f.name]]);
  let edited=false;
  container.append(controls,warning);
  const change=()=>{edited=true;warning.textContent="";};
  container.addEventListener("input",change,true);
  const rebuild=(focus,notify=true)=>{
    const open=new Set([...controls.querySelectorAll("details[open]")].map(el=>el.dataset.appSection));
    if (focus) open.add(focus);
    controls.replaceChildren();
    build();
    for (const el of controls.querySelectorAll("details")) el.open=open.has(el.dataset.appSection);
    if (notify) {
      change();
      container.dispatchEvent(new Event("input",{bubbles:true}));
    }
  };
  const remove=(block,group,id)=>button(block,"移除",()=>{
    if (Array.isArray(group)) group.splice(id,1);
    else delete group[id];
    rebuild();
  });
  function buildControls() {
    const group=fold(controls,"controls","输入与镜头");
    field(group,"队友面板按键",app.shortcuts??={},"agent");
    button(group,"添加交互方案",()=>{
      const table=app.controls??={};
      const key=uniqueKey(table,"input");
      table[key]=structuredClone(inspectorControls);
      app.defaultControls??=key;
      rebuild("control-"+key);
    });
    field(group,"通用交互方案",app,"defaultControls",{values:optional(names(app.controls))});
    for (const [key,profile] of Object.entries(app.controls||{})) {
      const block=fold(group,"control-"+key,key);
      for (const [code,label] of [["mouse","鼠标"],["touch","单指"],["pen","笔"]])
        field(block,label,profile,code,{values:actionValues});
      field(block,"单击",profile,"tap",{values:choices(["select-or-probe","选对象或取样"],["select","只选对象"],["probe","只取样"],["none","禁用"])});
      field(block,"双击",profile,"doubleTap",{values:actions});
      for (const [code,label] of [["wheel","滚轮"],["pinch","双指"],["buttons","按钮和按键"]])
        field(block,label,profile,code,{values:pivotValues});
      for (const [code,label] of [["min","最小倍率"],["max","最大倍率"],["factor","缩放步长"],["speed","滚轮速度"],
          ["pan","每次移动像素"],["sensitivity","拖动灵敏度"]]) field(block,label,profile,code,{numeric:true});
      for (const [code,label] of [["constrain","缩至全貌时归位"],["resetOrientation","全貌重置朝向"],
          ["showControls","镜头工具"],["showPicker","对象定位"],["showLayers","图层切换"],["showReadout","显示读数"]])
        flag(block,label,profile,code);
      const keys=fold(block,"keys-"+key,"按键");
      for (const [name] of names(profile.keys)) {
        field(keys,name,profile.keys,name,{values:actions});
        remove(keys,profile.keys,name);
      }
      const bind=node("input");
      bind.placeholder="按下要绑定的键";
      bind.setAttribute("aria-label","新增按键");
      bind.onkeydown=event=>{
        if (event.key==="Tab") return;
        event.preventDefault();event.stopPropagation();
        const entries=profile.keys??={};
        if (!own(entries,event.key)) Object.defineProperty(entries,event.key,{value:"none",writable:true,configurable:true,enumerable:true});
        rebuild("keys-"+key);
      };
      keys.append(bind);
      remove(block,app.controls,key);
    }
  }
  function buildSpaces() {
    const group=fold(controls,"spaces","空间与坐标");
    const modes=[...projectionKinds,...names(app.projections)];
    field(group,"打开时的空间",app,"defaultSpace",{values:optional((app.spaces||[]).map(s=>[s.id,s.title]))});
    button(group,"添加空间",()=>{
      const spaces=app.spaces??=[];
      const id=uniqueKey(Object.fromEntries(spaces.map(s=>[s.id,true])),"space");
      spaces.push({id,title:id,projection:"plane",channels:{}});
      app.defaultSpace??=id;
      rebuild("space-"+id);
    });
    for (const [i,space] of (app.spaces||[]).entries()) {
      const block=fold(group,"space-"+space.id,space.title+" · "+space.id);
      field(block,"名称",space,"title",{required:true});
      field(block,"投影",space,"projection",{values:modes,refresh:()=>{delete space.channels;rebuild();}});
      field(block,"交互",space,"controls",{values:optional(names(app.controls))});
      field(block,"外观",space,"appearance",{values:optional(names(app.appearances))});
      const chart=["globe","atlas"].includes(space.projection) || app.projections?.[space.projection]?.domain==="angular";
      const mapping=space.channels??={};
      for (const [key,title] of [...(chart?angular:axes),...other])
        field(block,title,mapping,key,{values:optional(fields),numeric:true});
      field(block,"初始图层",space,"layer",{values:optional(layers.map(layer=>[layer.id,layer.title]))});
      field(block,"可切换的图层标识列表",space,"layers",{json:true});
      field(block,"初始镜头 · 经度 yaw、纬度 pitch 用度，偏移 x、y 用像素，倍率 scale",space,"origin",{json:true});
      button(block,"移除空间",()=>{app.spaces.splice(i,1);if (app.defaultSpace===space.id) delete app.defaultSpace;rebuild();});
    }
  }
  function buildPaint() {
    const group=fold(controls,"appearances","符号和标注");
    field(group,"默认外观",app,"defaultAppearance",{values:optional(names(app.appearances))});
    button(group,"添加外观",()=>{
      const table=app.appearances??={};
      const id=uniqueKey(table,"appearance");
      table[id]={};
      app.defaultAppearance??=id;
      rebuild("paint-"+id);
    });
    for (const [id,style] of Object.entries(app.appearances||{})) {
      const block=fold(group,"paint-"+id,id);
      field(block,"形状",style,"symbol",{values:optional(choices(["point","圆形"],["square","方形"],["diamond","菱形"],["triangle","三角形"],["ring","环形"]))});
      for (const [name,title] of [["grid","网格"],["labels","标注"],["links","连接线"],["markers","标记"],["counts","对象数量"]])
        flag(block,title,style,name);
      const colors=fold(block,"paint-colors-"+id,"颜色 · #RRGGBB 或 #RRGGBBAA");
      for (const [name,title] of [["background","背景"],["center","中心"],["middle","中段"],["rim","轮廓渐变"],["edge","边缘"],["halo","光晕"],
        ["minor","网格"],["major","主轴"],["point","对象"],["focus","选中"],["candidate","候选"],["outline","描边"],["label","标注"],
        ["focusLabel","选中标注"],["labelFill","标注背景"],["text","读数"],["crosshair","取样标记"],["link","连线"],["focusLink","选中连线"]])
        field(colors,title,style,name,{check:color=>{if (!/^#[\da-f]{6}([\da-f]{2})?$/i.test(color)) throw Error("颜色格式不正确");}});
      for (const [name,title] of [["labelSize","字号"],["radius","默认半径"],["minRadius","最小半径"],["maxRadius","最大半径"],
        ["radiusPower","半径指数"],["labelRank","显示优先级下限"],["labelGain","每倍放大时的优先级增量"],["latitudeStep","纬线间隔（度）"],["longitudeStep","经线间隔（度）"]])
        field(block,title,style,name,{numeric:true});
      remove(block,app.appearances,id);
    }
  }
  function buildSurfaces() {
    const group=fold(controls,"surfaces","图层着色");
    if (!layers.length) group.append(node("small","添加连续场后，可将数据绑定到颜色与合成程序。"));
    for (const layer of layers) {
      const id=layer.id;
      const box=fold(group,"surface-"+id,layer.title+" · "+id);
      const style=app.surfaces?.[id];
      if (!style) {
        button(box,"设置着色",()=>{(app.surfaces??={})[id]={};rebuild();});
        continue;
      }
      field(box,"取样",style,"sampling",{values:choices(["linear","双线性"],["nearest","最近邻"])});
      field(box,"透明度",style,"opacity",{numeric:true,initial:1});
      const stops=style.palette??=[];
      for (const [index,stop] of stops.entries()) {
        const line=node("div",null,"app-color-stop");box.append(line);
        field(line,"值",stop,"value",{numeric:true,required:true});
        field(line,"颜色",stop,"color",{color:stop.color?.length===7,required:true});
        remove(line,stops,index);
      }
      button(box,"添加色标",()=>{stops.push({value:stops.length?stops.at(-1).value+1:layer.low,color:"#ffffff"});rebuild();});
      const available=layers.filter(row=>row.id!==id && row.projection===layer.projection && row.radius===layer.radius);
      const ports=style.inputs??={};
      for (const [key] of names(ports)) {
        field(box,key,ports,key,{values:available.map(item=>[item.id,item.title])});
        remove(box,ports,key);
      }
      if (available.length) {
        const name=node("input");name.placeholder="输入变量名";name.setAttribute("aria-label","附加图层输入名");box.append(name);
        button(box,"绑定输入",()=>{
          const key=name.value.trim();
          if (!/^[a-z][a-zA-Z\d_]*$/.test(key) || key in ports) {warning.textContent="请输入不重复的字母或数字标识，以小写字母开头。";return;}
          ports[key]=available[0].id;rebuild();
        });
      }
      box.append(node("small","着色输入含 u、v、value、low、high、r、g、b、a、dx、dy、edge、time 与附加图层。out 输出 0 至 255 的 RGB 或 RGBA。"));
      field(box,"着色程序",style,"shader",{json:true,rows:7,check:spec=>numericProgram(spec,
        ["u","v","value","low","high","r","g","b","a","dx","dy","edge","time",...Object.keys(ports)])});
      remove(box,app.surfaces,id);
    }
  }
  function build() {
    const entry=fold(controls,"entry","游玩入口");
    field(entry,"首个面板组",app,"entry",{values:optional((proposal.views||[]).map(item=>[item.id,item.title]))});
    field(entry,"额外开放的组件标识列表",app,"tools",{json:true});
    buildSpaces();
    buildControls();
    buildPaint();
    buildSurfaces();
    const projections=fold(controls,"projections","自定义投影");
    button(projections,"添加投影",()=>{
      const table=app.projections??={};
      const key=uniqueKey(table,"map");
      table[key]={domain:"cartesian",width:2,height:2,forward:{out:["x","y"]}};
      rebuild("projection-"+key);
    });
    for (const [key,profile] of Object.entries(app.projections||{})) {
      const box=fold(projections,"projection-"+key,key);
      field(box,"空间",profile,"domain",{values:choices(["angular","经纬坐标"],["cartesian","直角坐标"])});
      field(box,"投影宽度",profile,"width",{numeric:true,required:true});
      field(box,"投影高度",profile,"height",{numeric:true,required:true});
      box.append(node("small","正向输入 lon、lat、yaw、pitch（弧度）及 x、y、z，输出平面坐标和可选深度。角坐标投影还需用 x、y、yaw、pitch 逆算经纬度。负深度表示不可见。"));
      field(box,"正变换",profile,"forward",{json:true,required:true,rows:6,check:spec=>numericProgram(spec,["lon","lat","yaw","pitch","x","y","z"])});
      field(box,"逆变换",profile,"inverse",{json:true,rows:6,check:spec=>numericProgram(spec,["x","y","yaw","pitch"])});
      remove(box,app.projections,key);
    }
    const syntax=fold(controls,"equations","表现运算");
    syntax.append(node("p","程序由按顺序求值的 steps 和结果数组 out 组成。每项具有 id 和 value。表达式可以是数字、变量名或运算数组，数组第一项为运算符，其余项为输入。常量有 pi、tau。"));
    syntax.append(node("code","+ −(-) * / % min max pow hypot atan2 abs neg sqrt sin cos tan asin acos atan log exp tanh floor ceil round fract lt le eq and or clamp mix smooth if"));
  }
  build();
  readers.push(next=>{
    if (!edited) return;
    const invalid=container.querySelector(":invalid");
    if (invalid) {
      for (let el=invalid;el;el=el.parentElement) if (el.tagName==="DETAILS") el.open=true;
      invalid.reportValidity();
      throw Error(invalid.validationMessage);
    }
    const definition=structuredClone(app);
    for (const item of definition.spaces||[])
      if (item.channels && !Object.keys(item.channels).length) delete item.channels;
    for (const style of Object.values(definition.surfaces||{})) {
      if (!style.palette?.length) delete style.palette;
      else style.palette.sort((a,b)=>a.value-b.value);
      if (style.inputs && !Object.keys(style.inputs).length) delete style.inputs;
    }
    next.application=definition;
  });
}
