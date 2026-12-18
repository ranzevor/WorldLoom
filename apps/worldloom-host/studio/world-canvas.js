import {cameraCommand,cameraKey,inspectorControls,surfaceLayers} from "/play/application.js";
import {canvasNavigation,canvasPoint} from "/play/canvas-navigation.js";
import {RelationCanvas} from "./graph.js";

const clamp = (n, a, b) => Math.max(a, Math.min(b, n));

function drawTrend(ctx,frame,trend,x,y,width,height) {
  const px = i => x + frame.positions[i]*width;
  const py = i => y + trend[i]*height;
  ctx.save();
  ctx.lineWidth = 1.4;
  ctx.lineJoin = "round";
  ctx.lineCap = "round";
  const segment = (end,color) => {
    ctx.beginPath();
    ctx.moveTo(px(0),py(0));
    for (let i=1; i<=end; ++i) ctx.lineTo(px(i),py(i));
    ctx.strokeStyle = color;
    ctx.stroke();
  };
  segment(trend.length-1,"#638088");
  segment(frame.index,"#73e6bb");
  ctx.beginPath();
  ctx.arc(px(frame.index),py(frame.index),2.8,0,Math.PI*2);
  ctx.fillStyle = "#ffe4a0";
  ctx.fill();
  ctx.strokeStyle = "#11232a";
  ctx.stroke();
  ctx.restore();
}

export class WorldCanvas {
  constructor(canvas, onSelect, onMove, onZoom) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.onSelect = onSelect;
    this.onMove = onMove;
    this.onZoom = onZoom;
    this.quarter = 0;
    this.scale = 1;
    this.pan = [0,0];
    this.columns = 1;
    this.hits = [];
    this.help=document.getElementById("world-canvas-help");
    this.defaultHelp=this.help.textContent;
    this.fieldPanel=document.getElementById("world-fields");
    this.spaceControls=document.getElementById("world-space");
    this.mode=document.getElementById("world-coordinate-view");
    this.layer=document.getElementById("world-layer");
    this.network=new RelationCanvas(this);
    this.mode.onchange=()=>{
      this.choice=this.mode.value;
      this.useFrame();
      if (!this.space) this.fit();
      this.invalidate();
    };
    this.layer.onchange=()=>{
      this.endDrag();
      this.view.layer=this.layer.value==="" ? null : this.layers[Number(this.layer.value)];
      this.invalidate();
    };
    this.bindNavigation();
    this.resize = new ResizeObserver(() => this.invalidate());
    this.resize.observe(canvas);
  }

  setWorld(doc, recenter = false, projection = null) {
    if (!doc) return this.clear();
    const reset = !this.doc || this.doc.world_key !== doc.world_key ||
      this.doc.spatial?.dimensions !== doc.spatial?.dimensions;
    const activeSpace=doc.application?.defaultSpace;
    if (reset || activeSpace!==this.doc?.application?.defaultSpace) this.resetView();
    if (recenter && activeSpace) {
      this.choice=activeSpace;
      this.view=this.viewID=null;
      this.endDrag();
      this.texture?.hide(true);
    }
    if (doc.application) doc={...doc,layers:surfaceLayers(doc.layers,doc.application)};
    this.doc = doc;
    this.projection = projection;
    this.prepareSpace(doc);
    this.hover = null;
    this.hits.length = 0;
    this.canvas.dataset.dimensions = String(doc.spatial?.dimensions || 0);
    if ((reset || recenter) && !activeSpace) this.fit();
    if (this.projection) this.select(this.projection.selection(recenter ? null : this.selected));
    else this.select(doc.entities.find(e => e.id === this.selected?.id) || doc.entities[0], recenter && !activeSpace);
  }

  async prepareSpace(doc) {
    this.spaceControls.hidden=true;
    this.space=null;
    this.cameraControls(false);
    if (doc.spatial || !doc.entities.length && !doc.frame?.intervals?.length && !doc.application?.spaces?.length && !doc.layers?.length) {
      this.network.show(false);
      this.texture?.hide(true);
      this.hideFields();
      return;
    }
    if (!this.presenter) {
      try {
        const [presenter,{SurfaceTexture}]=await Promise.all([import("/play/field-presentation.js"),import("/play/field-texture.js")]);
        if (this.doc!==doc) return;
        this.presenter=presenter;
        this.texture=new SurfaceTexture(this.spaceControls,()=>this.invalidate());
      }
      catch {
        if (this.doc===doc) {
          const notice=document.getElementById("world-notice");
          notice.textContent="无法载入坐标表现组件。请检查玩家资源目录。";
          notice.hidden=false;
        }
        return;
      }
    }
    if (this.doc!==doc) return;
    this.views=this.presenter.spatialViews(doc.fields,doc.layers,doc.application);
    if (doc.layers?.length) this.views.push({id:"fields",label:"连续场",mode:"fields"});
    if (doc.entities.length || doc.frame?.intervals?.length) {
      const network={id:"network",label:"关系图",mode:"network"};
      if (doc.frame?.intervals?.length || doc.links?.length || !doc.fields.length) this.views.push(network);
      else {
        this.views.push(network);
        if (!this.choice && this.views.length===1 && this.choice==null) this.choice="";
      }
    }
    if (!this.views.length) {this.texture.hide();this.hideFields();return;}
    this.mode.replaceChildren(new Option("属性卡",""),...this.views.map(view=>new Option(view.label,view.id)));
    this.spaceControls.hidden=false;
    if (this.choice==null || this.choice && !this.views.some(v=>v.id===this.choice)) this.choice=this.views[0].id;
    this.mode.value=this.choice;
    this.useFrame();
    this.invalidate();
  }

  hideFields() {
    this.fieldEvents?.abort();
    this.fieldEvents=this.browser=null;
    this.fieldPanel.hidden=true;
    this.canvas.style.visibility="";
  }

  async focusLayer(id) {
    const doc=this.doc;
    if (!doc?.layers?.some(layer=>layer.id===id)) return;
    if (!this.views?.some(item=>item.id==="fields")) await this.prepareSpace(doc);
    if (doc!==this.doc || !this.views?.some(item=>item.id==="fields")) return;
    this.network.show(false);
    this.texture?.hide();
    this.endDrag();
    this.cameraControls(false);
    this.choice=this.mode.value="fields";
    this.layer.hidden=true;
    this.space=null;
    await this.openFields();
    if (this.browser && this.doc===doc && this.choice==="fields") {
      this.browser.layer.value=id;
      this.browser.home();
    }
  }

  async openFields() {
    const doc=this.doc;
    if (!this.browser) {
      try {
        const {FieldBrowser}=await import("/play/field-browser.js");
        if (this.doc!==doc || this.choice!=="fields") return;
        this.fieldEvents=new AbortController();
        this.browser=new FieldBrowser(this.fieldPanel,this.fieldEvents.signal);
        this.editRegions?.(this.browser,this.fieldEvents.signal);
      } catch (error) {
        const notice=document.getElementById("world-notice");
        notice.hidden=false;notice.textContent="无法加载连续场视图。"+error.message;
        return;
      }
    }
    this.fieldPanel.hidden=false;
    this.canvas.style.visibility="hidden";
    this.browser.update(doc.layers,doc,this.sample,doc.application);
  }

  cameraControls(active,controls=inspectorControls) {
    this.canvas.toggleAttribute("data-camera",active);
    const show=controls.showControls!==false;
    const zoomButtons=active && (controls.buttons==="none" || !show);
    const fit=document.getElementById("world-fit");
    fit.hidden=document.getElementById("world-zoom-level").hidden=active && !show;
    const key=Object.entries(controls.keys||{}).find(([,command])=>command==="fit")?.[0];
    fit.title=key?"查看全貌（"+key+"）":"查看全貌";
    if (this.doc && !this.projection)
      document.getElementById("world-entity").hidden=!this.doc.entities.length || active && controls.showPicker===false;
    for (const name of ["world-zoom-in","world-zoom-out"]) document.getElementById(name).hidden=zoomButtons;
    const hints=[];
    if (controls.mouse==="surface") hints.push("左键拖动表面");
    if (controls.mouse==="view") hints.push("左键拖动视角");
    if (controls.wheel==="selection") hints.push("围绕所选位置缩放");
    if (controls.showControls!==false) hints.push("全貌恢复完整视野");
    this.help.textContent=active?hints.join(" · "):this.defaultHelp;
  }

  useFrame() {
    const frame=this.views.find(v=>v.id===this.choice);
    this.cameraControls(!!frame && frame.mode!=="network" && frame.mode!=="fields",frame?.controls);
    this.texture?.configure(frame,this.doc.layers,this.doc,this.sample);
    this.network.show(this.choice==="network");
    if (this.network.active) {
      this.hideFields();
      this.space=null;
      this.layer.hidden=true;
      this.columns=1;
      return;
    }
    if (this.choice==="fields") {
      this.layer.hidden=true;
      this.space=null;
      this.openFields();
      return;
    }
    this.hideFields();
    const previous=this.view;
    const mode=this.viewID;
    this.space=frame;
    this.viewID=this.choice;
    this.layer.hidden=true;
    if (!this.space) return;
    this.columns=1;
    const origin=JSON.stringify([this.space.mode,this.space.spec?.origin]);
    this.view=mode===this.choice && previous && origin===this.origin ? previous : this.presenter.camera(this.space);
    this.origin=origin;
    this.scale=clamp(this.view.scale,this.controls.min,this.controls.max);
    this.view.scale=this.scale;
    this.onZoom(Math.round(this.scale*100));
    this.layers=this.presenter.layers(this.space,this.doc.entities);
    this.layer.hidden=!this.layers.length || this.controls.showLayers===false;
    this.layer.replaceChildren(new Option("所有层",""),...this.layers.map((layer,i)=>new Option(String(layer),String(i))));
    if (!this.layers.includes(this.view.layer)) this.view.layer=null;
    this.layer.value=this.view.layer===null ? "" : String(this.layers.indexOf(this.view.layer));
  }

  clear() {
    this.resetView();
    this.doc = null;
    this.projection = null;
    delete this.canvas.dataset.dimensions;
    this.fit();
  }

  resetView() {
    this.network.reset();
    this.texture?.hide(true);
    this.endDrag();
    this.hideFields();
    this.choice=this.view=this.viewID=this.space=null;
    this.cameraControls(false);
    this.spaceControls.hidden=true;
    if (this.frame != null) cancelAnimationFrame(this.frame);
    this.frame = null;
    this.quarter = 0;
    this.columns = 1;
    this.selected = this.hover = null;
    this.revealSelection = false;
    this.hits.length = 0;
    this.ctx.clearRect(0,0,this.canvas.width,this.canvas.height);
  }

  select(item, reveal = false) {
    if (!this.doc) return;
    if (item && !(this.projection ? this.projection.contains(item) : this.doc.entities.includes(item))) return;
    if (reveal || this.selected?.id!==item?.id) this.texture?.clearSelection();
    this.selected = item;
    this.network.selected(item);
    this.revealSelection = reveal;
    if (reveal && this.space && item) {
      this.endDrag();
      this.presenter.lookAt(this.space,this.view,item);
      this.layer.value=this.view.layer===null ? "" : String(this.layers.indexOf(this.view.layer));
    }
    this.onSelect(item);
    this.invalidate();
  }

  fit() {
    this.endDrag();
    if (!this.fieldPanel.hidden) this.browser?.home();
    if (this.network.active) this.network.moved.clear();
    if (this.space) this.view=this.presenter.fittedCamera(this.space,this.view);
    this.pan = [0,0];
    this.scale = 1;
    this.onZoom(100);
    this.invalidate();
  }

  flushFrame() {
    if (this.frame==null) return;
    cancelAnimationFrame(this.frame);
    this.frame=null;
    this.render();
  }

  get controls() {return this.space?.controls||(!this.fieldPanel.hidden && this.browser?.profile)||inspectorControls;}

  cameraAction(command) {
    if (!this.space) return false;
    return cameraCommand(command,this.controls,{
      fit:()=>this.fit(),
      clear:()=>{this.texture?.clearSelection();this.invalidate();},
      focus:()=>{
        this.presenter.lookAt(this.space,this.view,this.selected,this.texture?.location);
        this.invalidate();
      },
      zoom:factor=>this.zoom(factor),
      pan:(dx,dy)=>{
        this.presenter.dragCamera(this.space,this.view,{...this.view},dx,dy,this.canvas.clientWidth,this.canvas.clientHeight);
        this.invalidate();
      }
    });
  }

  navigationState(event) {
    if (event || this.revealSelection && !this.space) this.flushFrame();
    const state={scale:this.space?this.view.scale:this.scale,pan:[...this.pan],view:{...this.view}};
    if (event) this.network.start(state,event);
    return state;
  }

  zoom(factor,from,to=from,state=this.navigationState()) {
    if (!from) this.endDrag();
    const w=this.canvas.clientWidth,h=this.canvas.clientHeight;
    if (!this.fieldPanel.hidden) {
      this.browser?.zoom(Math.log2(factor));
      return;
    }
    let next=clamp(state.scale*factor,this.space?this.controls.min:.5,this.space?this.controls.max:this.network.active?30:5);
    if (this.space) {
      const selection={item:this.selected,location:this.texture?.location,entities:this.doc.entities};
      this.presenter.zoomCamera(this.space,this.view,state.view,next,w,h,selection,from,to);
      next=this.view.scale;
    } else {
      const ratio=next/state.scale;
      from??={x:w/2,y:h/2};
      to??=from;
      this.pan=[
        to.x-w/2+(state.pan[0]+w/2-from.x)*ratio,
        to.y-h/2+(state.pan[1]+h/2-from.y)*ratio
      ];
    }
    this.scale=next;
    this.onZoom(Math.round(next*100));
    this.invalidate();
  }

  rotate() {
    this.quarter = (this.quarter + 1) % 4;
    this.fit();
  }

  hit(e) {
    const {x,y}=canvasPoint(this.canvas,e);
    for (let i = this.hits.length - 1; i >= 0; i--) {
      const {path, item, bounds} = this.hits[i];
      if (bounds && (x < bounds[0] || y < bounds[1] || x > bounds[2] || y > bounds[3])) continue;
      if (this.ctx.isPointInPath(path, x, y)) return item;
    }
    return null;
  }

  bindNavigation() {
    const el=this.canvas;
    this.endDrag=canvasNavigation(el,{
      zoomControls:document.getElementById("world-camera"),
      controls:()=>this.space?.controls,
      command:command=>this.cameraAction(command),
      fit:()=>this.fit(),
      enabled:()=>!!this.doc && this.fieldPanel.hidden,
      wheel:()=>this.space || getComputedStyle(el).touchAction!=="pan-y",
      capture:event=>this.navigationState(event),
      pan:(state,from,to,pointerType)=>{
        const dx=to.x-from.x,dy=to.y-from.y;
        if (this.space) {
          this.presenter.dragPointer(this.space,this.view,state.view,from,to,pointerType,el.clientWidth,el.clientHeight);
        } else if (!this.network.move(state,dx,dy)) {
          this.pan=[state.pan[0]+dx,state.pan[1]+dy];
        }
        this.invalidate();
      },
      zoom:(state,factor,from,to)=>this.zoom(factor,from,to,state),
      hover:event=>{
        const item=event && this.hit(event);
        if (item===this.hover) return;
        this.hover=item;
        this.invalidate();
      },
      tap:(event,{x,y})=>{
        this.flushFrame();
        const tap=this.space?this.controls.tap:"select";
        if (tap==="none") return;
        const item=tap==="probe"?null:this.hit(event);
        if (item) {
          this.texture?.clearSelection();
          if (!this.network.select(item)) this.select(item);
        } else if (this.space && tap!=="select") {
          this.texture?.pick(x,y,this.space,this.view,el.clientWidth,el.clientHeight);
        }
      }
    });
    el.addEventListener("keydown", e => {
      if (!this.doc || e.ctrlKey || e.metaKey || e.altKey) return;
      if (this.space) {
        if (this.cameraAction(cameraKey(this.controls,e))) e.preventDefault();
        return;
      }
      if (this.network.active && e.key==="Escape" && this.network.connecting) {
        this.network.cancel();this.invalidate();e.preventDefault();e.stopPropagation();return;
      }
      if (this.network.active && e.key==="Enter" && this.selected && this.network.select(this.selected)) {
        e.preventDefault();return;
      }
      const direction = {ArrowLeft:[-1,0], ArrowRight:[1,0], ArrowUp:[0,-1], ArrowDown:[0,1]}[e.key];
      if (direction && this.selected) {
        if (this.network.active) {
          const next=this.network.neighbor(...direction);
          if (next) this.select(next,true);
        } else if (this.projection) {
          const {item,x,row} = this.projection.step(this.selected,direction,this.quarter);
          if (item && !this.network.select(item)) this.select(item);
          else this.onMove(x,row);
        } else {
          const [dx,dy] = direction;
          const items = this.doc.entities;
          const next = items.indexOf(this.selected) + dx + dy * this.columns;
          if (items[next]) this.select(items[next],true);
        }
      } else if (e.key === "+" || e.key === "=") this.zoom(1.25);
      else if (e.key === "-") this.zoom(0.8);
      else if (e.key === "Home") this.fit();
      else return;
      e.preventDefault();
    });
  }

  invalidate() {
    if (!this.doc || this.frame != null) return;
    this.frame = requestAnimationFrame(() => {
      this.frame = null;
      this.render();
    });
  }

  render() {
    const {canvas,ctx,doc} = this;
    const w = canvas.clientWidth, h = canvas.clientHeight;
    if (!doc || !w || !h || !this.fieldPanel.hidden) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    if (canvas.width !== Math.round(w*dpr) || canvas.height !== Math.round(h*dpr)) {
      canvas.width = Math.round(w*dpr);
      canvas.height = Math.round(h*dpr);
    }
    ctx.save();
    try {
      ctx.setTransform(canvas.width/w,0,0,canvas.height/h,0,0);
      ctx.clearRect(0,0,w,h);
      this.hits.length = 0;
      const cx = w/2 + this.pan[0], cy = h/2 + this.pan[1];
      if (this.projection) this.projection.render(ctx,{
        w,h,cx,cy,scale:this.scale,quarter:this.quarter,
        selected:this.selected,hover:this.hover,hits:this.hits,
      });
      else if (this.space) {
        this.presenter.drawSpace(ctx,{frame:this.space,view:this.view,w,h,entities:doc.entities,links:doc.links,
          selected:this.selected?.id,hover:this.hover?.id,hits:this.hits,texture:this.texture});
      } else if (this.network.active) this.network.draw(ctx,w,h,cx,cy);
      else this.drawEntities(ctx,w,h,cx,cy);
    } finally {
      ctx.restore();
    }
  }

  drawEntities(ctx,w,h,cx,cy) {
    const {entities,fields,frame} = this.doc;
    ctx.textAlign = "center";
    if (!entities.length) {
      ctx.font = "14px system-ui";
      ctx.fillStyle = "#acc1c6";
      ctx.fillText("这个世界还没有可显示的对象。", w/2, h/2);
      return;
    }
    // Leave room for the clock and camera. Short views use a single-line
    // heading instead of shrinking both the type and the picking surface.
    const roomy = entities.length <= 4;
    let cols = Math.min(entities.length, Math.max(1, Math.floor((w-28)/234)));
    if (roomy && w >= 260 && entities.length > 1) cols = Math.max(cols,2);
    if (entities.length === 4 && cols === 3) cols = 2;
    this.columns = cols;
    const rows = Math.ceil(entities.length/cols);
    const available = Math.max(64,h-82);
    const cardWidth = Math.min((w-20)/cols, cols === 1 ? 425 : 330);
    const count = Math.min(roomy ? 4 : 3,Math.max(1,fields.length));
    const compact = roomy && (cardWidth < 200 || rows*(95+count*38) > available);
    const slots = compact ? clamp(Math.floor((available/rows-42)/22),1,count) : count;
    const line = compact ? clamp((available/rows-42)/slots,22,38) : roomy ? 38 : 26;
    const rowHeight = (compact ? 42 : 95)+slots*line;
    const step = rowHeight*this.scale;
    const unit = cardWidth*this.scale, gap = (compact ? 8 : 16)*this.scale;
    let originY = cy-Math.min(available,rows*rowHeight)*this.scale/2;
    if (this.revealSelection) {
      this.revealSelection = false;
      const index = entities.indexOf(this.selected);
      const centerX = cx+(index%cols-(cols-1)/2)*unit;
      const centerY = originY+(Math.floor(index/cols)+.5)*step;
      if (centerX-unit/2 < 0 || centerX+unit/2 > w) {
        this.pan[0] += w/2-centerX;
        cx += w/2-centerX;
      }
      if (centerY-step/2 < 30 || centerY+step/2 > h-36) {
        this.pan[1] += h/2-centerY;
        originY += h/2-centerY;
      }
    }
    entities.forEach((entity,i) => {
      const x = cx+(i%cols-cols/2)*unit+gap/2, y = originY+Math.floor(i/cols)*step+gap/2;
      const width = unit-gap;
      if (y > h || y+step < 0) return;
      const path = new Path2D();
      path.roundRect(x,y,width,step-gap,12*this.scale);
      const selected = entity === this.selected;
      ctx.fillStyle = selected ? "#143337" : "#142832";
      ctx.fill(path);
      ctx.lineWidth = selected ? 1.8 : 1;
      ctx.strokeStyle = selected ? "#72e5c0" : entity === this.hover ? "#d3ecf0" : "#456269";
      ctx.stroke(path);
      this.hits.push({item:entity,path});
      ctx.save();
      const pad = compact ? 11 : 18;
      ctx.translate(x+pad*this.scale,y+(compact ? 18 : 20)*this.scale);
      ctx.scale(this.scale,this.scale);
      const limit = width/this.scale-2*pad;
      ctx.fillStyle = "#8bced033";
      ctx.fillRect(0,compact ? 8 : 37,limit,1);
      ctx.textAlign = compact ? "right" : "left";
      ctx.fillStyle = "#91d9c4";
      ctx.font = "12px system-ui";
      const category = !entity.category || entity.category==="entity" ? "对象" : entity.category;
      if (compact) ctx.fillText("#"+entity.id,limit,0,limit*.25);
      else ctx.fillText(category+"  #"+entity.id,0,0,limit);
      ctx.fillStyle = "#effaf6";
      ctx.font = compact ? "bold 15px system-ui" : "bold 17px system-ui";
      ctx.textAlign = "left";
      ctx.fillText(entity.name || "未命名对象",0,compact ? 0 : 24,compact ? limit*.72 : limit);
      const tracks = frame?.series?.get(String(entity.id));
      const entries = Object.entries(entity.fields || {});
      if (tracks) {
        const varying = key => Number(Boolean(tracks.get(key)?.trend));
        entries.sort(([a],[b]) => varying(b)-varying(a));
      }
      entries.slice(0,slots).forEach(([key,value],j) => {
        const field = fields.find(f => f.name === key);
        const label = field?.label || key;
        const trend = limit >= 124 && tracks?.get(key)?.trend;
        const baseline = (compact ? 12 : 46)+line*(j+.55);
        ctx.font = "13px system-ui";
        ctx.textAlign = "left";
        ctx.fillStyle = "#b6d1d4";
        ctx.fillText(label,0,baseline,limit*(trend ? .24 : .55));
        if (trend) drawTrend(ctx,frame,trend,limit*.28,baseline-(line>=30?15:10),limit*.37,line>=30?19:11);
        ctx.textAlign = "right";
        ctx.font = roomy ? "600 16px system-ui" : "600 13px system-ui";
        ctx.fillStyle = "#e3f0f5";
        ctx.fillText(String(value)+(field?.unit ? " "+field.unit : ""),limit,baseline,limit*(trend?.length ? .31 : .42));
      });
      ctx.restore();
    });
  }
}
