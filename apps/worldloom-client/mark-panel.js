const svgNamespace="http://www.w3.org/2000/svg";

function svg(tag,attributes={}) {
  const item=document.createElementNS(svgNamespace,tag);
  for (const [key,value] of Object.entries(attributes)) item.setAttribute(key,String(value));
  return item;
}
function html(tag,title) {
  const element=document.createElement(tag);
  if (title!=null) element.textContent=title;
  return element;
}

const clamp=(value,min,max)=>Math.min(max,Math.max(min,value));
const numeric=value=>typeof value==="number" && Number.isFinite(value);
function tint(a,b,f) {
  const parts=[];
  for (const i of [1,3,5]) {
    const low=parseInt(a.slice(i,i+2),16),high=parseInt(b.slice(i,i+2),16);
    parts.push(Math.round(low+(high-low)*f));
  }
  return "rgb("+parts.join(" ")+")";
}

function collect(display,g) {
  const channels=new Map([...display.fields.values()].map(field=>[field.name,String(field.field_id)]));
  const records=new Map(),bounds=new Map(),count=display.objects.size;
  const columns=Math.max(1,Math.ceil(Math.sqrt(count*g.width/g.height)));
  const height=Math.ceil(count/columns)||1;
  for (const object of display.objects.values()) {
    const values=new Map();
    for (const item of object.metrics) {
      const id=channels.get(item.key);
      if (id==null) continue;
      values.set(id,item);
      if (!numeric(item.value)) continue;
      if (!bounds.has(id)) bounds.set(id,[item.value,item.value]);
      const extent=bounds.get(id);
      extent[0]=Math.min(extent[0],item.value);
      extent[1]=Math.max(extent[1],item.value);
    }
    records.set(object.id,{object,values,index:records.size});
  }
  const scale=(source,model,otherwise)=>{
    if (model==null) return otherwise;
    if (typeof model!=="object") return model;
    const id=String(model.field);
    const raw=source.values.get(id)?.value;
    if (!numeric(raw)) return null;
    const [min,max]=model.domain||bounds.get(id);
    const t=max===min ? .5 : clamp((raw-min)/(max-min),0,1);
    if (model.range) return model.range[0]+t*(model.range[1]-model.range[0]);
    return tint(model.low,model.high,t);
  };
  for (const row of records.values()) {
    row.x=scale(row,g.x,(row.index%columns+.5)*g.width/columns);
    row.y=scale(row,g.y,(Math.floor(row.index/columns)+.5)*g.height/height);
    if (!numeric(row.x) || !numeric(row.y)) records.delete(row.object.id);
  }
  return {records,scale};
}

function parameters(owner,spec,scale) {
  const line=spec.shape==="line"||spec.shape==="link"||spec.shape==="arc";
  const defaults={dx:0,dy:0,width:32,height:spec.shape==="text"?16:32,angle:0,sweep:270,opacity:1,
    weight:line?2:0,fill:line?"none":spec.shape==="text"?"#f0f5f1":"#66d6bf",stroke:line?"#83a8bc":"none",bend:0};
  const values={};
  for (const key of Object.keys(defaults)) {
    const value=scale(owner,spec[key],defaults[key]);
    if (value==null) return null;
    values[key]=value;
  }
  values.opacity=clamp(values.opacity,0,1);
  values.weight=Math.max(values.weight,0);
  return values;
}

function localShape(mark,values,owner) {
  const a=values.width/2,b=values.height/2;
  if (a<=0 || b<=0) return null;
  if (mark.shape==="ellipse") return svg("ellipse",{rx:a,ry:b});
  if (mark.shape==="rect") return svg("rect",{x:-a,y:-b,width:2*a,height:2*b});
  if (mark.shape==="text") {
    const text=svg("text",{"text-anchor":"middle","dominant-baseline":"central","font-size":2*b,"font-weight":550});
    const source=mark.reading==null?null:owner.values.get(String(mark.reading));
    if (mark.reading!=null && !source) return null;
    text.textContent=source?(mark.text||"")+(source.reading??source.value):(mark.text||owner.object.name);
    return text;
  }
  if (mark.shape==="line" || mark.shape==="polygon")
    return svg(mark.shape==="line"?"polyline":"polygon",{points:mark.points.map(([x,y])=>a*x+","+b*y).join(" ")});
  if (mark.shape==="arc") {
    const sweep=clamp(values.sweep,-360,360);
    if (Math.abs(sweep)>=360) return svg("ellipse",{rx:a,ry:b});
    if (!sweep) return null;
    const end=sweep*Math.PI/180;
    const closed=values.fill!=="none";
    const d=[closed?"M 0 0 L":"M",a,0,"A",a,b,0,Math.abs(sweep)>180?1:0,sweep>0?1:0,a*Math.cos(end),b*Math.sin(end),closed?"Z":""];
    return svg("path",{d:d.join(" ")});
  }
  return null;
}

function connection(a,b,style,spec,link) {
  const dist=Math.hypot(b.x-a.x,b.y-a.y);
  const from=[a.x+style.dx,a.y+style.dy],to=[b.x+style.dx,b.y+style.dy];
  const curve=[(from[0]+to[0])/2-style.bend*(b.y-a.y)/(dist||1),
               (from[1]+to[1])/2+style.bend*(b.x-a.x)/(dist||1)];
  const d=dist?["M",...from,"Q",...curve,...to]:
    ["M",...from,"c",-style.width,-style.height,style.width,-style.height,0,0];
  const group=svg("g",{fill:"none",stroke:style.stroke,"stroke-width":style.weight,opacity:style.opacity});
  const path=svg("path",{d:d.join(" ")});
  if (link.stage==="scheduled") path.setAttribute("stroke-dasharray","5 6");
  const description=svg("title");
  description.textContent=a.object.name+" → "+b.object.name+" · "+link.label;
  group.append(description,path);
  if (spec.arrow && dist>0) {
    const at=.67,t=1-at;
    const point=from.map((v,i)=>v*t*t+2*at*t*curve[i]+to[i]*at*at);
    const angle=Math.atan2(t*(curve[1]-from[1])+at*(to[1]-curve[1]),t*(curve[0]-from[0])+at*(to[0]-curve[0]));
    const size=Math.max(1,style.weight*.85);
    group.append(svg("path",{d:"M 2 0 L -4 -3 M 2 0 L -4 3",transform:"translate("+point.join(" ")+
      ") rotate("+angle*180/Math.PI+") scale("+size+")","stroke-width":1.6}));
  }
  return group;
}

// The caller supplies the same participant-scoped data as the other object views.
export function mountMarks({root,select,spec,signal}) {
  const g=spec.graphics;
  const tools=html("div"),caption=html("output");
  root.classList.add("mark-scene");
  tools.className="mark-tools";
  const canvas=svg("svg",{viewBox:[0,0,g.width,g.height].join(" "),role:"group",
    "aria-label":spec.title||"自绘场景",tabindex:0,"stroke-linecap":"round","stroke-linejoin":"round"});
  canvas.style.cssText="display:block;width:100%;max-height:70vh;touch-action:none;user-select:none;overflow:hidden";
  canvas.style.backgroundColor=g.background||"#14242d";
  const mount=svg("g"),focus=svg("g",{"pointer-events":"none"});
  canvas.append(mount,focus);
  let chosen,targets,scene,start,zoom=1,pan=[0,0],picked;
  const markers=new Map();
  function toolbar(text,fn) {
    const button=html("button",text);
    button.type="button";
    button.onclick=fn;
    tools.append(button);
  }
  function view() {
    canvas.setAttribute("viewBox",[...pan,g.width/zoom,g.height/zoom].join(" "));
    fit.textContent=Math.round(100*zoom)+"%";
  }
  function center() {return [pan[0]+g.width/zoom/2,pan[1]+g.height/zoom/2];}
  function adjust(factor,anchor=center()) {
    const next=clamp(zoom*factor,.125,32);
    pan=anchor.map((value,i)=>value-(value-pan[i])*zoom/next);
    zoom=next;view();
  }
  function reset() {zoom=1;pan=[0,0];view();}
  const fit=html("button","100%");
  fit.type="button";fit.title="恢复整个画面";fit.onclick=reset;
  toolbar("−",()=>adjust(.8));tools.append(fit);toolbar("+",()=>adjust(1.25));
  function point(event) {
    const matrix=canvas.getScreenCTM();
    if (!matrix) return center();
    const p=new DOMPoint(event.clientX,event.clientY).matrixTransform(matrix.inverse());
    return [p.x,p.y];
  }
  canvas.addEventListener("pointerdown",event=>{
    if (event.button!==0 || !event.isPrimary || start) return;
    start={x:event.clientX,y:event.clientY,at:point(event),pointer:event.pointerId,
      id:event.target.closest("[data-object]")?.dataset.object};
    canvas.setPointerCapture(event.pointerId);
  },{signal});
  canvas.addEventListener("pointermove",event=>{
    if (!start || start.pointer!==event.pointerId) return;
    if (!start.moved && Math.hypot(event.clientX-start.x,event.clientY-start.y)<4) return;
    start.moved=true;
    const to=point(event);
    pan=pan.map((v,i)=>v+start.at[i]-to[i]);
    view();
  },{signal});
  canvas.addEventListener("pointerup",event=>{
    if (!start || start.pointer!==event.pointerId) return;
    const drag=start;start=null;
    if (drag.id && !drag.moved && markers.has(drag.id)) select(drag.id);
  },{signal});
  canvas.addEventListener("lostpointercapture",()=>{start=null;},{signal});
  canvas.addEventListener("wheel",event=>{
    if (!event.ctrlKey && !event.shiftKey) return;
    event.preventDefault();
    adjust(Math.exp(-event.deltaY/600),point(event));
  },{passive:false,signal});
  canvas.addEventListener("keydown",event=>{
    const step={ArrowLeft:[-1,0],ArrowRight:[1,0],ArrowUp:[0,-1],ArrowDown:[0,1]}[event.key];
    const current=markers.get(picked||chosen)||markers.values().next().value;
    if (!current) return;
    if (event.key==="Enter" || event.key===" ") select(current.object.id);
    else if (event.key==="+" || event.key==="=") adjust(1.25);
    else if (event.key==="-") adjust(.8);
    else if (event.key==="0") reset();
    else if (step) {
      let best,score=Infinity;
      for (const target of markers.values()) {
        const x=target.x-current.x,y=target.y-current.y;
        const along=x*step[0]+y*step[1];
        if (along<=0) continue;
        const dist=(x*x+y*y)/along;
        if (dist<score) {best=target;score=dist;}
      }
      if (best) {
        picked=best.object.id;
        announce(picked);
        highlight(true);
      }
    } else return;
    event.stopPropagation();event.preventDefault();
  },{signal});
  canvas.addEventListener("blur",()=>{picked=undefined;announce(chosen);highlight();},{signal});
  caption.setAttribute("aria-live","polite");
  tools.append(caption);
  root.replaceChildren(tools,canvas);
  function announce(id) {
    const item=markers.get(id)?.object;
    caption.textContent=item?.name || (markers.size?markers.size+" 个对象":"没有符合显示条件的对象");
  }
  function highlight(reveal=false) {
    const marks=[],key=picked||chosen;
    for (const [id,entry] of markers) {
      const target=targets?.ids?.has(id);
      if (id!==key && !target) continue;
      if (id===key && reveal && (entry.x<pan[0] || entry.y<pan[1] ||
          entry.x>pan[0]+g.width/zoom || entry.y>pan[1]+g.height/zoom)) {
        pan=[entry.x-g.width/zoom/2,entry.y-g.height/zoom/2];view();
      }
      marks.push(svg("circle",{cx:entry.x,cy:entry.y,r:entry.radius+4,fill:"none",
        stroke:id===key?"#ffda79":"#67daf7","stroke-width":id===key?2.5:1.5,
        "stroke-dasharray":id===key?"none":"4 3","vector-effect":"non-scaling-stroke"}));
    }
    focus.replaceChildren(...marks);
  }
  const matches=(row,mark)=>(!mark.category||row.object.category===mark.category) &&
    (!mark.when || row.values.get(String(mark.when.field))?.value===mark.when.equals);
  function draw() {
    const {records,scale}=collect(scene,g);
    const layers=document.createDocumentFragment();
    markers.clear();
    for (const mark of g.marks) {
      const layer=svg("g");
      if (mark.shape==="link") {
        for (const link of mark.scheduled?[...scene.relations,...(scene.scheduled||[])]:scene.relations) {
          if (mark.relation && mark.relation!==link.label) continue;
          const a=records.get(link.from_entity),b=records.get(link.to_entity);
          if (!a || !b || !matches(a,mark)) continue;
          const params=parameters(a,mark,scale);
          if (!params || params.opacity<=0) continue;
          const element=connection(a,b,params,mark,link);
          element.dataset.object=b.object.id;
          element.style.cursor="pointer";layer.append(element);
        }
      } else for (const [id,owner] of records) {
        if (!matches(owner,mark)) continue;
        const style=parameters(owner,mark,scale);
        if (!style || style.opacity<=0) continue;
        const element=localShape(mark,style,owner);
        if (!element) continue;
        const point=svg("g",{"data-object":id,cursor:"pointer",transform:"translate("+(owner.x+style.dx)+" "+
          (owner.y+style.dy)+") rotate("+style.angle+")",fill:style.fill,stroke:style.stroke,
          "stroke-width":style.weight,opacity:style.opacity});
        const hint=svg("title");hint.textContent=owner.object.name;
        point.append(hint,element);layer.append(point);
        const radius=mark.shape==="text"?style.height*.65:Math.max(style.width,style.height)*.5;
        if (!markers.has(id)) markers.set(id,{...owner,element:point,radius});
        else markers.get(id).radius=Math.max(markers.get(id).radius,radius);
      }
      layers.append(layer);
    }
    mount.replaceChildren(layers);
    if (!markers.has(picked)) picked=undefined;
    highlight();announce(picked||chosen);
  }
  return {
    update(display,id){
      scene=display;chosen=id;
      canvas.style.backgroundColor=g.background||"#14242d";
      if (g.width>0 && g.height>0) view();
      draw();
    },
    select(id,reveal){chosen=id;picked=undefined;highlight(reveal);announce(chosen);},
    targeting(value){targets=value;highlight();},
    marker(id){return markers.get(id)?.element;},
    dispose(){root.classList.remove("mark-scene");root.replaceChildren();}
  };
}
