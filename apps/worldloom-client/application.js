// Application expressions are bounded arithmetic data. They have no access to
// DOM objects, the global scope or world commands.
const operators=new Map([
  ["abs",Math.abs],["neg",x=>-x],["sqrt",Math.sqrt],["sin",Math.sin],["cos",Math.cos],
  ["tan",Math.tan],["asin",Math.asin],["acos",Math.acos],["atan",Math.atan],
  ["log",Math.log],["exp",Math.exp],["tanh",Math.tanh],["floor",Math.floor],["ceil",Math.ceil],
  ["round",Math.round],["fract",x=>x-Math.floor(x)],["+",(x,y)=>x+y],["-",(x,y)=>x-y],
  ["*",(x,y)=>x*y],["/",(x,y)=>x/y],["%",(x,y)=>x%y],["min",(x,y)=>Math.min(x,y)],
  ["max",(x,y)=>Math.max(x,y)],["pow",Math.pow],["hypot",(x,y)=>Math.hypot(x,y)],
  ["atan2",Math.atan2],["lt",(x,y)=>Number(x<y)],["le",(x,y)=>Number(x<=y)],
  ["eq",(x,y)=>Number(x===y)],["and",(x,y)=>Number(!!x && !!y)],["or",(x,y)=>Number(!!x || !!y)],
  ["if",(x,a,b)=>x?a:b],["clamp",(x,lo,hi)=>Math.min(hi,Math.max(lo,x))],
  ["mix",(a,b,t)=>a+(b-a)*t],["smooth",(a,b,x)=>{
    const t=Math.max(0,Math.min(1,(x-a)/(b-a)));
    return t*t*(3-2*t);
  }]
]);

export function numericProgram(spec,inputs) {
  const slots=new Map(inputs.map((name,i)=>[name,i])),pool=inputs.map(()=>0),ops=[];
  const constant=n=>pool.push(n)-1;
  slots.set("pi",constant(Math.PI));slots.set("tau",constant(2*Math.PI));
  let budget=768;
  const build=(expr,depth=0)=>{
    if (--budget<0 || depth>24) throw Error("表现表达式超过计算容量");
    if (Number.isFinite(expr)) return constant(expr);
    if (typeof expr==="string" && slots.has(expr)) return slots.get(expr);
    if (!Array.isArray(expr) || !operators.has(expr[0])) throw Error("未定义的表现运算或输入");
    const op=operators.get(expr[0]);
    if (expr.length!==op.length+1) throw Error("运算输入数量不符 "+expr[0]);
    const [a,b=0,c=0]=expr.slice(1).map(x=>build(x,depth+1)),dest=constant(0);
    ops.push({op,a,b,c,dest});
    return dest;
  };
  for (const row of spec.steps||[]) {
    if (slots.has(row.id)) throw Error("重复的表现输入 "+row.id);
    slots.set(row.id,build(row.value));
  }
  const outputs=spec.out.map(expr=>build(expr)),registers=Float64Array.from(pool);
  const result=new Float64Array(outputs.length);
  return {
    inputs:registers.subarray(0,inputs.length),
    run() {
      for (let index=0;index<ops.length;index++) {
        const {op,a,b,c,dest}=ops[index];
        registers[dest]=op(registers[a],registers[b],registers[c]);
      }
      for (let i=0;i<outputs.length;i++) {
        const n=registers[outputs[i]];
        if (!Number.isFinite(n)) return null;
        result[i]=n;
      }
      return result;
    }
  };
}

export const inspectorControls=Object.freeze({
  mouse:"view",pen:"surface",touch:"surface",wheel:"pointer",pinch:"pointer",buttons:"center",
  min:.5,max:30,factor:1.25,speed:1.15,pan:32,sensitivity:1,constrain:true,tap:"select-or-probe",
  keys:{Home:"fit","=":"zoomIn","+":"zoomIn","-":"zoomOut",ArrowLeft:"left",ArrowRight:"right",ArrowUp:"up",ArrowDown:"down"}
});
const passive=Object.freeze({...inspectorControls,mouse:"none",touch:"none",pen:"none",
  wheel:"none",pinch:"none",buttons:"none",tap:"none",keys:{},constrain:false});
const lookup=(table,key)=>table && key && Object.hasOwn(table,key)?table[key]:undefined;

export function controlsFor(application,space) {
  if (!application) return inspectorControls;
  const profile=lookup(application.controls,space?.controls||application.defaultControls);
  return profile?{...passive,...profile}:{...passive,showControls:false,showPicker:false};
}
export function appearanceFor(application,space) {
  return lookup(application?.appearances,space?.appearance||application?.defaultAppearance)||{};
}
export function surfaceLayers(layers,application) {
  return (layers||[]).map(layer=>{
    const style=lookup(application?.surfaces,layer.id);
    return style?{...layer,style}:layer;
  });
}
export function pointLayers(application,panel,layers=[]) {
  if (panel.point_layers) return panel.point_layers;
  const candidates=layers.filter(item=>!panel.layer || panel.layer===item.id);
  if (panel.type==="layers") return candidates.map(item=>item.id);
  if (panel.type!=="space") return [];
  const frames=panel.projection?[panel]:(application?.spaces||[]).filter(frame=>!panel.space || frame.id===panel.space);
  const angular=frames.filter(frame=>{
    const custom=lookup(application?.projections,frame.projection);
    return custom?custom.domain==="angular" && custom.inverse:["atlas","globe"].includes(frame.projection);
  });
  return candidates.filter(item=>item.projection==="sphere" &&
    angular.some(frame=>!frame.layers || frame.layers.includes(item.id))).map(item=>item.id);
}
export function boundSpaces(application,fields,layers=[]) {
  if (!application) return;
  const byId=new Map([...fields].map(f=>[String(f.field_id),f]));
  const visible=new Set(layers.map(l=>l.id));
  const result=[];
  for (const spec of application.spaces||[]) {
    const data=Object.create(null);
    for (const [key,id] of Object.entries(spec.channels||{})) data[key]=byId.get(String(id));
    if (Object.values(data).some(f=>!f)) continue;
    if (!spec.channels && !visible.has(spec.layer) && !spec.layers?.some(id=>visible.has(id))) continue;
    const projection=lookup(application.projections,spec.projection);
    const custom=projection && {...projection,
      forward:numericProgram(projection.forward,["lon","lat","yaw","pitch","x","y","z"]),
      inverse:projection.inverse && numericProgram(projection.inverse,["x","y","yaw","pitch"])};
    result.push({id:spec.id,name:spec.id,label:spec.title,mode:spec.projection,data,custom,spec,
      controls:controlsFor(application,spec),appearance:appearanceFor(application,spec)});
  }
  const index=result.findIndex(f=>f.id===application.defaultSpace);
  if (index>0) result.unshift(...result.splice(index,1));
  return result;
}
export function cameraKey(controls,event) {
  if (event.altKey || event.metaKey || event.ctrlKey) return;
  return lookup(controls?.keys,event.key)??lookup(controls?.keys,event.code);
}
export function cameraCommand(command,controls,actions) {
  const unit=controls.pan;
  switch (command) {
    case "fit": actions.fit();break;
    case "focus": actions.focus();break;
    case "clear": actions.clear();break;
    case "zoomIn": if (controls.buttons==="none") return false;actions.zoom(controls.factor);break;
    case "zoomOut": if (controls.buttons==="none") return false;actions.zoom(1/controls.factor);break;
    case "left": actions.pan(-unit,0);break;
    case "right": actions.pan(unit,0);break;
    case "up": actions.pan(0,-unit);break;
    case "down": actions.pan(0,unit);break;
    default:return false;
  }
  return true;
}
export function zoomPolicy(controls,from,to) {
  if (!from) return controls.buttons;
  return from.distance!=null && to?.distance!=null?controls.pinch:controls.wheel;
}

export function applicationProjection(frame,view,w,h) {
  const {width,height,forward,inverse}=frame.custom;
  const cx=w/2+view.x,cy=h/2+view.y;
  const unit=Math.max(1e-6,Math.min((w-32)/width,(h-32)/height))*view.scale;
  const angular=frame.custom.domain==="angular";
  const project=([a,b,c=0])=>{
    const input=forward.inputs;
    input[0]=angular?a:0;input[1]=angular?b:0;
    input[2]=view.yaw;input[3]=view.pitch;
    input[4]=a;input[5]=b;input[6]=c;
    const output=forward.run();
    if (!output) return [NaN,NaN,-1];
    return [cx+output[0]*unit,cy-output[1]*unit,output[2]??1];
  };
  const unproject=(x,y)=>{
    if (!inverse) return;
    const input=inverse.inputs;
    input[0]=(x-cx)/unit;input[1]=(cy-y)/unit;
    if (Math.abs(input[0])>width/2 || Math.abs(input[1])>height/2) return;
    input[2]=view.yaw;input[3]=view.pitch;
    const output=inverse.run();
    if (!output || output[2]<0 || (angular && Math.abs(output[1])>Math.PI/2)) return;
    return [output[0],output[1]];
  };
  return {cx,cy,unit,atlas:true,equator:cy,r:unit*Math.min(width,height)/2,project,unproject,
    rectangle:[cx-unit*width/2,cy-unit*height/2,unit*width,unit*height],
    footprint:()=>({left:0,top:0,right:1,bottom:1})};
}
