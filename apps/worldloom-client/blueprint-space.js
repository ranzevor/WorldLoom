import {cameraCommand,cameraKey,inspectorControls} from "./application.js";
import {canvasNavigation} from "./canvas-navigation.js";
import {SurfaceTexture} from "./field-texture.js";
import {FieldBrowser} from "./field-browser.js";
import {objectViews} from "./presentations.js";
import {camera,dragCamera,dragPointer,zoomCamera,fittedCamera,lookAt,spatialViews,layers,drawSpace} from "./field-presentation.js";

function el(tag,title) {
  const node=document.createElement(tag);
  if (title!=null) node.textContent=title;
  return node;
}
function control(title) {
  const input=el("select");
  input.setAttribute("aria-label",title);
  input.title=title;
  return input;
}
function menu(field,entries,selection) {
  const signature=JSON.stringify(entries);
  if (field.dataset.choices!==signature) {
    field.replaceChildren(...entries.map(([value,label])=>new Option(label,value)));
    field.dataset.choices=signature;
  }
  field.value=String(selection);
  field.hidden=field.options.length<2;
}

class SpaceView {
  constructor({root,signal,select,sample,spec,trigger}) {
    this.trigger=trigger;
    this.sample=sample;
    this.preferred=spec?.layer;
    this.choose=select;
    this.view=camera();
    this.hits=[];
    this.controls=el("div");
    this.controls.className="bp-space-controls";
    this.mode=control("坐标系与投影");
    this.layer=control("显示层");
    this.object=control("定位可见对象");
    this.mode.onchange=()=>{this.endDrag();this.update(this.projection,this.selected);};
    this.layer.onchange=()=>{
      this.endDrag();
      this.view.layer=this.layer.value==="" ? null : this.layers[Number(this.layer.value)];
      this.draw();
    };
    this.object.onchange=()=>{
      this.choose(this.object.value);
      this.focus();
    };
    this.controls.append(this.mode,this.layer,this.object);
    this.texture=new SurfaceTexture(this.controls,()=>this.draw(),signal);
    const navigation=this.navigation=el("div");
    navigation.className="bp-camera";
    const button=(label,action,description=label)=>{
      const btn=el("button",label);
      btn.type="button";btn.onclick=action;
      btn.setAttribute("aria-label",description);
      btn.title=description;
      navigation.append(btn);
      return btn;
    };
    this.down=button("−",()=>this.command("zoomOut"),"缩小");
    this.magnification=el("output","100%");
    this.magnification.setAttribute("aria-label","缩放倍率");
    navigation.append(this.magnification);
    this.up=button("＋",()=>this.command("zoomIn"),"放大");
    button("全貌",()=>this.fit(),"查看全貌");
    button("居中",()=>this.focus(),"居中到选中地点");
    this.controls.append(navigation);
    const canvas=this.canvas=el("canvas");
    canvas.className="bp-space";
    canvas.tabIndex=0;
    canvas.setAttribute("aria-label","空间视图");
    root.append(this.controls,canvas);
    this.ctx=canvas.getContext("2d");
    const size=new ResizeObserver(()=>this.draw());
    size.observe(canvas);
    signal.addEventListener("abort",()=>{
      size.disconnect();
      if (this.redraw!=null) cancelAnimationFrame(this.redraw);
    },{once:true});
    this.endDrag=canvasNavigation(canvas,{
      zoomControls:navigation,
      controls:()=>this.profile,
      command:action=>this.command(action),
      fit:()=>this.fit(),
      enabled:()=>!!this.frame,
      capture:()=>({...this.view}),
      pan:(state,from,to,pointerType)=>{
        dragPointer(this.frame,this.view,state,from,to,pointerType,canvas.clientWidth,canvas.clientHeight);
        this.scheduleDraw();
      },
      zoom:(state,factor,from,to)=>this.zoom(factor,from,to,state),
      tap:(_event,{x,y})=>{
        if (this.redraw!=null) this.draw();
        const tap=this.profile.tap;
        if (tap==="none") return;
        if (tap!=="probe") for (let i=this.hits.length-1;i>=0;--i) {
          const hit=this.hits[i];
          if (this.ctx.isPointInPath(hit.path,x,y)) {
            this.choose(hit.item.id);
            return;
          }
        }
        if (tap==="select") return;
        this.texture.pick(x,y,this.frame,this.view,canvas.clientWidth,canvas.clientHeight);
        if (this.texture.pin) this.trigger?.("probe");
      }
    },signal);
    canvas.onkeydown=e=>{
      if (e.defaultPrevented) return;
      if (this.command(cameraKey(this.profile,e))) e.preventDefault();
    };
    canvas.addEventListener("dblclick",()=>this.trigger?.("activate"),{signal});
  }

  get profile() {return this.frame?.controls??inspectorControls;}

  command(command) {
    if (!this.frame) return false;
    return cameraCommand(command,this.profile,{
      fit:()=>this.fit(),focus:()=>this.focus(),
      clear:()=>{this.texture.clearSelection();this.draw();},
      zoom:factor=>this.zoom(factor),
      pan:(x,y)=>this.pan({...this.view},x,y)
    });
  }

  update(projection,selected) {
    this.projection=projection;
    if (this.selected!==selected) this.texture.clearSelection();
    this.selected=selected;
    const choices=projection.frames??spatialViews(projection.fields.values(),projection.layers,projection.application);
    this.entities=[...projection.objects.values()].map(item=>({id:item.id,name:item.name,
      fields:Object.fromEntries(item.metrics.map(m=>[m.key,m.value]))}));
    const next=choices.find(row=>row.id===this.mode.value) || choices[0];
    if (!next) throw Error("没有绑定当前视角可见的空间");
    const origin=JSON.stringify([next.id,next.mode,next.spec?.origin]);
    const first=!this.frame || this.origin!==origin;
    this.origin=origin;
    this.frame=next;
    if (first) this.view=camera(next);
    this.canvas.setAttribute("aria-label",this.frame.label);
    menu(this.mode,choices.map(row=>[row.id,row.label]),this.frame.id);
    this.texture.configure(this.frame,projection.layers,projection.revision,this.sample,this.preferred);
    this.layers=layers(this.frame,this.entities);
    if (!this.layers.includes(this.view.layer)) this.view.layer=null;
    menu(this.layer,[["","所有层"],...this.layers.map((layer,i)=>[String(i),String(layer)])],
      this.view.layer===null ? "" : this.layers.indexOf(this.view.layer));
    menu(this.object,this.entities.map(item=>[item.id,item.name]),this.selected);
    this.navigation.hidden=this.profile.showControls===false;
    this.up.hidden=this.down.hidden=this.profile.buttons==="none";
    this.object.hidden=this.object.hidden || this.profile.showPicker===false;
    this.layer.hidden=this.layer.hidden || this.profile.showLayers===false;
    this.draw();
  }

  select(id,reveal) {
    this.texture.clearSelection();
    this.selected=this.object.value=id;
    if (reveal) this.focus();
    else this.draw();
  }

  fit() {
    if (!this.frame) return;
    this.endDrag();
    this.view=fittedCamera(this.frame,this.view);
    this.draw();
    this.canvas.focus({preventScroll:true});
  }

  focus() {
    this.endDrag();
    const item=this.entities.find(e=>e.id===this.selected);
    this.view.x=this.view.y=0;
    lookAt(this.frame,this.view,item,this.texture.location);
    if (this.view.layer!==null) this.layer.value=String(this.layers.indexOf(this.view.layer));
    this.draw();
    if (item && this.frame.mode==="plane") {
      const marker=this.hits.find(hit=>hit.item.id===item.id);
      if (marker) {
        const [x,y,right,bottom]=marker.bounds;
        this.view.x+=(this.canvas.clientWidth-x-right)/2;
        this.view.y+=(this.canvas.clientHeight-y-bottom)/2;
        this.draw();
      }
    }
  }

  zoom(factor,from,to=from,state={...this.view}) {
    if (!this.frame) return;
    if (!from) this.endDrag();
    const next=state.scale*factor;
    const selection={item:this.entities.find(item=>item.id===this.selected),
      location:this.texture.location,entities:this.entities};
    zoomCamera(this.frame,this.view,state,next,this.canvas.clientWidth,this.canvas.clientHeight,selection,from,to);
    this.scheduleDraw();
  }

  pan(state,x,y) {
    if (!this.frame) return;
    dragCamera(this.frame,this.view,state,x,y,this.canvas.clientWidth,this.canvas.clientHeight);
    this.scheduleDraw();
  }

  scheduleDraw() {
    if (this.redraw!=null) return;
    this.redraw=requestAnimationFrame(()=>{
      this.redraw=null;
      this.draw();
    });
  }

  targeting(target) {
    this.target=target;
    this.draw();
  }

  draw() {
    if (this.redraw!=null) {
      cancelAnimationFrame(this.redraw);
      this.redraw=null;
    }
    if (!this.frame) return;
    this.magnification.textContent=Math.round(this.view.scale*100)+"%";
    const {canvas,ctx}=this,w=canvas.clientWidth,h=canvas.clientHeight;
    if (w<20 || h<20) return;
    const ratio=Math.min(2,window.devicePixelRatio || 1);
    if (canvas.width!==Math.round(w*ratio)) canvas.width=Math.round(w*ratio);
    if (canvas.height!==Math.round(h*ratio)) canvas.height=Math.round(h*ratio);
    this.hits.length=0;
    ctx.save();
    try {
      ctx.setTransform(canvas.width/w,0,0,canvas.height/h,0,0);
      ctx.clearRect(0,0,w,h);
      drawSpace(ctx,{frame:this.frame,view:this.view,w,h,entities:this.entities,
        links:this.projection.relations,selected:this.selected,target:this.target,hits:this.hits,texture:this.texture});
    } finally {ctx.restore();}
  }
}

objectViews.register({
  id:"space",label:"空间",priority:2,
  supports:projection=>(projection.frames??spatialViews(projection.fields.values(),projection.layers,projection.application)).length>0,
  mount:context=>new SpaceView(context),
});

// Compare values at a single world revision. Different units never share an axis.
class FieldChart {
  constructor({root,select}) {
    this.selectObject=select;
    this.field=control("对比属性");
    this.order=control("排序方式");
    this.order.add(new Option("按数值降序","desc"));
    this.order.add(new Option("按数值升序","asc"));
    this.order.add(new Option("按对象顺序","world"));
    this.field.onchange=this.order.onchange=()=>this.render();
    this.bars=el("div");this.bars.className="bp-bars";
    const controls=el("div");controls.className="bp-space-controls";
    controls.append(this.field,this.order);
    root.append(controls,this.bars);
  }
  update(projection,selected) {
    this.projection=projection;
    this.selected=selected;
    const rows=[...projection.fields.values()].filter(numericField).map(f=>[f.name,(f.label || f.name)+(f.unit?" · "+f.unit:"")]);
    menu(this.field,rows,rows.some(([id])=>id===this.field.value)?this.field.value:rows[0][0]);
    this.render();
  }
  render() {
    const data=[];
    for(const item of this.projection.objects.values()) {
      const m=item.metrics.find(m=>m.key===this.field.value);
      if(m && typeof m.value==="number" && Number.isFinite(m.value)) data.push({item,m});
    }
    if(this.order.value!=="world") data.sort((a,b)=>(a.m.value-b.m.value)*(this.order.value==="asc"?1:-1));
    let low=0,high=0;
    for(const {m} of data) {low=Math.min(low,m.value);high=Math.max(high,m.value);}
    const pct=v=>100*(v-low)/(high-low||1);
    this.buttons=new Map();
    const contents=document.createDocumentFragment();
    for(const {item,m} of data) {
      const button=el("button");button.className="bp-bar";button.type="button";
      const track=el("span"), mark=el("span");
      track.className="bp-measure";
      track.style.setProperty("--zero",pct(0)+"%");
      mark.style.left=Math.min(pct(0),pct(m.value))+"%";
      mark.style.width=Math.abs(pct(m.value)-pct(0))+"%";
      mark.className=m.value<0?"negative":"positive";
      track.append(mark);
      button.append(el("span",item.name),track,el("strong",m.reading));
      button.onclick=()=>this.selectObject(item.id);
      contents.append(button);
      this.buttons.set(item.id,button);
    }
    if (!data.length) contents.append(el("p","当前视角没有可以在数轴上精确表示的值。"));
    this.bars.replaceChildren(contents);
    this.select(this.selected,false);
  }
  select(id,reveal) {
    this.selected=id;
    for (const [key,b] of this.buttons) b.setAttribute("aria-pressed",String(key===id));
    if(reveal) this.marker(id)?.scrollIntoView({block:"nearest"});
  }
  targeting(target) {
    for (const [key,b] of this.buttons) b.classList.toggle("target",Boolean(target?.ids.has(key)));
  }
  marker(id) {return this.buttons.get(id);}
}
const numericField = field=>field.kind==="int" || field.kind==="real";
objectViews.register({
  id:"chart",label:"数值对比",priority:-1,
  supports:projection=>[...projection.fields.values()].some(numericField) && projection.objects.size>0,
  mount:context=>new FieldChart(context),
});

objectViews.register({
  id:"layers",label:"连续场",priority:1,
  supports:projection=>Boolean(projection.layers?.length),
  mount({root,signal,sample,trigger}) {
    const browser=new FieldBrowser(root,signal);
    browser.trigger=trigger;
    return {
      update(projection) {browser.update(projection.layers,projection.revision,sample,projection.application);},
      select() {},
      dispose() {browser.dispose();}
    };
  }
});
