import {cameraCommand,cameraKey,controlsFor,zoomPolicy} from "./application.js";
import {colorProgram,surfaceQuery} from "./field-color.js";
import {cameraMovement,canvasNavigation} from "./canvas-navigation.js";

const create = (tag,text) => {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  return el;
};
const clamp = (n,low,high) => Math.max(low,Math.min(high,n));
const modulo = (n,m) => {
  const r=n%m;
  return r<0?r+m:r;
};
const canonical = n=>n<0 || n>1?modulo(n,1):n;
const numbers=new Intl.NumberFormat("zh-CN",{maximumSignificantDigits:8});
const magnifications=new Intl.NumberFormat("zh-CN",{maximumSignificantDigits:6,useGrouping:false});
const number=n=>numbers.format(n);
const vector=(tag,attributes)=>{
  const el=document.createElementNS("http://www.w3.org/2000/svg",tag);
  for(const [name,value] of Object.entries(attributes)) el.setAttribute(name,value);
  return el;
};
function action(text,run,title=text) {
  const node=create("button",text);node.type="button";node.onclick=run;
  node.title=title;node.setAttribute("aria-label",title);
  return node;
}
function numeric(name,current,min,max,step="any") {
  const input=create("input");
  input.type="number";input.required=true;
  Object.assign(input,{value:current,min,max,step,title:name});
  input.setAttribute("aria-label",name);
  return input;
}
function pair(label,el) {
  const row=create("label");row.append(create("span",label),el);return row;
}

// A measurement always belongs to a single world revision. Navigation can
// cross tile boundaries while editing the path, including at the date line.
class FieldSurvey {
  constructor(browser) {
    this.browser=browser;
    this.mode=create("select");this.mode.setAttribute("aria-label","图层读数方式");
    for(const [v,label] of [["point","点读"],["path","沿路线"],["area","量区域"]])
      this.mode.add(new Option(label,v));
    this.mode.onchange=()=>{this.clear();this.browser.status.textContent=this.active?"点击图层添加坐标，拖动视角":"点击图层查看读数";};
    browser.controls.insertBefore(this.mode,browser.title);
    this.overlay=vector("svg",{viewBox:"0 0 1000 1000",preserveAspectRatio:"none","aria-hidden":"true"});
    browser.surface.append(this.overlay);
    this.root=create("div");this.root.className="field-survey";this.root.hidden=true;
    browser.root.append(this.root);
    this.points=[];
  }
  get active() {return this.mode.value!=="point";}
  get path() {return this.mode.value==="path";}
  get globe() {return this.browser.field?.projection==="sphere";}
  get limit() {return this.path?64:2;}
  invalidate() {
    this.job?.abort();this.job=null;
    this.data=null;this.cursor=null;this.lastDrawing=null;
    this.results?.replaceChildren();
    if (this.run) {this.run.textContent="计算";this.run.disabled=this.points.length<2;}
    if (this.notice) this.notice.textContent="";
  }
  clear() {
    this.invalidate();
    this.overlay.replaceChildren();this.root.replaceChildren();
    this.browser.pointJob?.abort();this.browser.pointJob=null;
    this.browser.pin.hidden=true;this.browser.position=null;
    this.points=[];this.root.hidden=!this.active;
    if (!this.active || !this.browser.field) return;
    const field=this.browser.field;
    const panel=create("div");panel.className="field-nav";
    const options=create("div");options.className="field-survey-options";
    this.coords=create("details");
    this.coords.ontoggle=()=>{if (this.coords.open) this.updateCoordinates();};
    this.index=create("summary");
    this.rows=create("div");this.rows.className="field-survey-coordinates";
    this.coords.append(this.index,this.rows);
    if (this.path) {
      this.samples=numeric("沿线等距采样数",Math.min(256,field.max_samples),2,field.max_samples,1);
      this.samples.onchange=()=>this.invalidate();
      options.append(pair("等距采样数",this.samples));
    } else {
      this.tolerance=numeric("细分容差",Number(((field.high-field.low)/200).toPrecision(5)),0,Number.MAX_SAFE_INTEGER);
      this.budget=numeric("最多采样数",field.max_budget,5,field.max_budget,1);
      this.tolerance.onchange=this.budget.onchange=()=>this.invalidate();
      options.append(pair("细分容差",this.tolerance),pair("最多采样数",this.budget));
      panel.append(action("当前全幅",()=>{
        const {x,y,width,spanX,spanY}=this.browser.visibleArea();
        this.points=[{u:x/width,v:y/width},{u:(x+spanX)/width,v:(y+spanY)/width}];this.edit();
      },"取当前显示区域的两个对角点"));
    }
    this.undo=action("撤销点",()=>{this.points.pop();this.edit();});
    this.run=action("计算",()=>this.job?this.cancel():this.measure());
    panel.append(this.undo,action("清空",()=>this.clear()),this.run);
    this.notice=create("output");this.notice.setAttribute("aria-live","polite");
    this.results=create("div");this.results.className="field-survey-results";
    this.root.append(this.coords,options,panel,this.notice,this.results);
    this.edit();
  }
  pick(u,v) {
    if (this.points.length>=this.limit) {
      if (this.path) {this.notice.textContent="路线至多包含 64 个途经点";return;}
      this.points=[];
    }
    if (!this.path && this.points.length) {
      const start=this.points[0],p=this.browser.screen(start),q=this.browser.screen({u,v});
      if (this.browser.wrapX && p[0]>=0 && p[0]<=1) u=start.u+(q[0]-p[0])/this.browser.width;
      if (this.browser.wrapY && p[1]>=0 && p[1]<=1) v=start.v+(q[1]-p[1])/this.browser.width;
    }
    this.points.push({u,v});this.edit();
  }
  edit() {
    this.invalidate();
    this.index.textContent=this.path?"在图层上依次选点 · "+this.points.length+" / 64 · 编辑坐标":
      "在图层上选矩形对角点 · "+this.points.length+" / 2 · 编辑坐标";
    this.undo.disabled=!this.points.length;
    this.updateCoordinates();this.draw();
  }
  updateCoordinates() {
    if (!this.coords.open || !this.browser.field) return;
    this.rows.replaceChildren();
    const {radius}=this.browser.field;
    const rx=this.globe?180:radius,ry=this.globe?90:radius;
    const column=create("div");
    column.append(create("span","#"),create("span",this.globe?"经度 °":"X"),create("span",this.globe?"纬度 °":"Y"));
    this.rows.append(column);
    this.points.forEach(({u,v},i)=>{
      const du=this.browser.wrapX?u-canonical(u):0,dv=this.browser.wrapY?v-canonical(v):0;
      u-=du;v-=dv;
      const cell=create("div");
      const x=numeric("点 "+(i+1)+(this.globe?" 经度":" X"),Number(((2*u-1)*rx).toPrecision(15)),-rx,rx);
      const y=numeric("点 "+(i+1)+(this.globe?" 纬度":" Y"),Number(((1-2*v)*ry).toPrecision(15)),-ry,ry);
      x.oninput=y.oninput=()=>{
        this.invalidate();
        if (!x.checkValidity() || !y.checkValidity()) return;
        this.points[i]={u:du+(1+Number(x.value)/rx)/2,v:dv+(1-Number(y.value)/ry)/2};this.draw();
      };
      cell.append(create("span",i+1),x,y,action("×",()=>{this.points.splice(i,1);this.edit();},"删除第 "+(i+1)+" 个点"));
      if (this.path && this.points.length<this.limit) cell.append(action("＋",()=>{
        const a=this.points[i],b=this.points[i+1]||a;
        this.points.splice(i+1,0,{u:(a.u+b.u)/2,v:(a.v+b.v)/2});this.edit();
      },"在此点之后插入一个途经点"));
      this.rows.append(cell);
    });
    if (this.points.length<this.limit) this.rows.append(action("添加坐标",()=>{
      const {u,v}=this.browser.visibleCenter();
      this.pick(u,v);
      this.rows.lastElementChild?.previousElementSibling?.querySelector("input")?.focus();
    }));
  }
  cancel() {this.invalidate();this.notice.textContent="已取消量测";}
  async measureArea(layer,query,signal) {
    // Wrapped viewports can straddle a boundary. Each measurement rectangle
    // has to stay inside the canonical chart and use the same world revision.
    const split=(a,b,wrap)=>{
      if (!wrap || a>=0 && b<=1) return [[a,b]];
      const length=b-a;
      if (length>=1-Number.EPSILON) return [[0,1]];
      const low=modulo(a,1),high=low+length;
      return high<=1 ? [[low,high]] : [[low,1],[0,high-1]];
    };
    const box=query.area,parts=[];
    for (const [left,right] of split(box.left,box.right,this.browser.wrapX))
      for (const [top,bottom] of split(box.top,box.bottom,this.browser.wrapY))
        parts.push({left,right,top,bottom});
    if (query.budget<5*parts.length) throw Error("这个区域跨越图层边界，采样数至少需要 "+5*parts.length);
    const results=[];
    let remaining=query.budget;
    for (const area of parts) {
      const budget=Math.floor(remaining/(parts.length-results.length));
      const data=await this.browser.request({layer,...query,area,budget},signal);
      if (signal.aborted) return;
      if (data?.layer?.id!==layer || !(data.area>0)) throw Error(data?.error||"未取得区域读数");
      if (results.length && (results[0].revision!==data.revision || results[0].world_time!==data.world_time))
        throw Error("量测期间图层已变化，请在同一时刻重新计算。");
      remaining-=data.evaluations;
      results.push(data);
    }
    const first=results[0];
    if (results.length===1) return first;
    const sum=fn=>results.reduce((total,r)=>total+fn(r),0);
    const area=sum(r=>r.area),integral=sum(r=>r.integral),mean=integral/area;
    const weighted=fn=>sum(r=>r.area*fn(r))/area;
    return {...first,coverage:box,area,integral,mean,budget:query.budget,
      deviation:Math.sqrt(weighted(r=>r.deviation**2+(r.mean-mean)**2)),
      variation:weighted(r=>r.variation),sampled_min:Math.min(...results.map(r=>r.sampled_min)),
      sampled_max:Math.max(...results.map(r=>r.sampled_max)),depth:Math.max(...results.map(r=>r.depth)),
      cells:sum(r=>r.cells),evaluations:sum(r=>r.evaluations),unresolved_groups:sum(r=>r.unresolved_groups),
      unresolved_area:sum(r=>r.unresolved_area),
      resolution:results.some(r=>r.resolution==="budget")?"budget":results.some(r=>r.resolution==="depth")?"depth":"tolerance"};
  }
  async measure() {
    for(const el of this.root.querySelectorAll("input[type=number]")) if (!el.reportValidity()) return;
    this.invalidate();this.draw();
    const [a,b]=this.points,field=this.browser.field;
    if (!b || !field) return;
    const query=this.path ? {path:this.points.map(p=>({...p})),samples:Number(this.samples.value)} :
      {area:{left:Math.min(a.u,b.u),right:Math.max(a.u,b.u),top:Math.min(a.v,b.v),bottom:Math.max(a.v,b.v)},
        tolerance:Number(this.tolerance.value),budget:Number(this.budget.value)};
    const job=this.job=new AbortController();
    this.run.textContent="取消";this.notice.textContent="正在读取同一世界修订中的采样值…";
    try {
      const data=this.path ? await this.browser.request({layer:field.id,...query},job.signal) :
        await this.measureArea(field.id,query,job.signal);
      if (this.job!==job) return;
      if (data?.layer?.id!==field.id || (this.path?data.series?.length!==query.samples:!(data.area>0)))
        throw Error(data?.error||"这次量测未返回完整数据");
      this.data=data;
      this.results.replaceChildren();
      if (this.path) this.graph(data);
      this.summary(data);
      this.draw();this.updateStamp();
    } catch(error) {
      if (this.job===job) this.notice.textContent=error.message;
    } finally {
      if(this.job===job) {this.job=null;this.run.textContent="重新计算";}
    }
  }
  updateStamp() {
    if (!this.data) return;
    const {revision,world_time}=this.data;
    this.notice.textContent="量测时刻 "+world_time+" · 修订 "+revision+
      (this.browser.tile && String(this.browser.tile.revision)!==String(revision)?" · 图层时刻已变化，可重新计算":"");
  }
  summary(data) {
    const dl=create("dl");
    const put=(name,value)=>dl.append(create("dt",name),create("dd",value));
    const unit=data.layer.unit?" "+data.layer.unit:"";
    put(this.path?"全程长度":"区域面积",number(this.path?data.length:data.area));
    put("加权平均",number(data.mean)+unit);
    put("标准差",number(data.deviation)+unit);
    put("采样范围",number(data.sampled_min)+" 至 "+number(data.sampled_max)+unit);
    put(this.path?"沿线积分":"区域积分",number(data.integral));
    put("采样点数",number(data.evaluations));
    if (!this.path) {
      put("实际细分",data.depth+" 层 · "+number(data.cells)+" 格");
      put("相邻层平均差",number(data.variation)+unit);
      put("停止条件",({tolerance:"各组达到容差",budget:"剩余采样数不足一次细分",depth:"到达最大深度"})[data.resolution]);
      if (data.unresolved_groups) put("未达容差面积",number(data.unresolved_area)+"（"+number(data.unresolved_area*100/data.area)+"%）");
    }
    this.results.append(dl);
  }
  graph(data) {
    const svg=vector("svg",{viewBox:"0 0 800 200",preserveAspectRatio:"none","aria-label":"路线数值剖面"});
    const n=data.series.length-1,range=data.sampled_max-data.sampled_min;
    const y=v=>range>0?185-170*(v-data.sampled_min)/range:100;
    const line=vector("polyline",{points:data.series.map(({value},i)=>[800*i/n,y(value)].join(",")).join(" "),fill:"none",stroke:"#9aefdc","stroke-width":2});
    for (const distance of data.stations.slice(1,-1)) {
      const x=800*distance/data.length;
      svg.append(vector("line",{x1:x,y1:0,x2:x,y2:200,stroke:"#547787","stroke-dasharray":"4 6"}));
    }
    const mark=vector("line",{y1:0,y2:200,stroke:"#ffcf74","stroke-width":2});
    svg.append(line,mark);
    const pointer=create("output");
    const slider=create("input");slider.type="range";slider.min=0;slider.max=n;slider.value=0;
    slider.setAttribute("aria-label","沿线读数");
    const position=i=>{
      slider.value=i;
      const p=data.series[i];this.cursor=p;
      mark.setAttribute("x1",800*i/n);mark.setAttribute("x2",800*i/n);
      pointer.textContent="距起点 "+number(p.distance)+" · "+number(p.value)+" "+data.layer.unit+" · "+this.browser.coordinate(p.u,p.v,data.layer);
      this.draw();
    };
    svg.onpointermove=svg.onpointerdown=e=>{
      const rect=svg.getBoundingClientRect();
      position(clamp(Math.round((e.clientX-rect.left)*n/rect.width),0,n));
    };
    slider.oninput=()=>position(Number(slider.value));
    this.results.append(svg,slider,pointer);
    position(0);
  }
  draw() {
    if (!this.active || !this.browser.field) return;
    const {x,y,width,field}=this.browser;
    const px=u=>1000*(u*width-x),py=v=>1000*(v*width-y);
    const signature=[x,y,width,this.points.map(p=>p.u+","+p.v).join(" "),this.data?.revision,this.data?.series?.length].join("|");
    if (signature!==this.lastDrawing) {
      this.lastDrawing=signature;
      this.overlay.replaceChildren();
      const [a,b]=this.points;
      const stroke={fill:"none","vector-effect":"non-scaling-stroke",stroke:"#fff","stroke-width":2};
      if (!this.path && b) {
        const left=Math.min(a.u,b.u),right=Math.max(a.u,b.u);
        const top=Math.min(a.v,b.v),bottom=Math.max(a.v,b.v);
        this.browser.copies(left,right,top,bottom,(du,dv)=>{
          const x=Math.max(-3,px(left+du)),y=Math.max(-3,py(top+dv));
          const w=Math.min(1003,px(right+du))-x,h=Math.min(1003,py(bottom+dv))-y;
          if (w>0 && h>0) this.overlay.append(vector("rect",{...stroke,x,y,width:w,height:h,fill:"#f5fff82a"}));
        });
      }
      if (this.path && this.data?.series) {
        const series=this.data.series,wrapX=this.globe || field.projection==="torus",wrapY=field.projection==="torus";
        const segments=[];
        const add=(u,v,endU,endV)=>{
          const startX=px(u),startY=py(v),dx=px(endU)-startX,dy=py(endV)-startY;
          let first=0,last=1;
          for (const [start,d] of [[startX,dx],[startY,dy]]) {
            if (!d) {if (start<0 || start>1000) return;continue;}
            const m=-start/d,n=(1000-start)/d;
            first=Math.max(first,Math.min(m,n));last=Math.min(last,Math.max(m,n));
          }
          if(last>=first) segments.push("M"+(startX+first*dx)+" "+(startY+first*dy)+"L"+(startX+last*dx)+" "+(startY+last*dy));
        };
        for (let i=1;i<series.length;++i) {
          const p=series[i-1],q=series[i];
          const shiftU=wrapX?Math.round(p.u-q.u):0,shiftV=wrapY?Math.round(p.v-q.v):0;
          const endU=q.u+shiftU,endV=q.v+shiftV;
          this.browser.copies(Math.min(p.u,endU),Math.max(p.u,endU),Math.min(p.v,endV),Math.max(p.v,endV),
            (du,dv)=>add(p.u+du,p.v+dv,endU+du,endV+dv));
        }
        this.overlay.append(vector("path",{...stroke,d:segments.join(""),"stroke-linecap":"round"}));
      }
      this.points.forEach(({u,v},i)=>{
        const [x,y]=this.browser.screen({u,v}),cx=x*1000,cy=y*1000;
        if (cx<-20 || cx>1020 || cy<-20 || cy>1020) return;
        this.overlay.append(vector("ellipse",{...stroke,cx,cy,rx:this.globe?12:18,ry:this.globe?24:18,fill:"#132e3b"}));
        const text=vector("text",{x:cx,y:cy,"text-anchor":"middle",dy:".35em",fill:"white","font-size":this.globe?26:23});
        text.textContent=i+1;this.overlay.append(text);
      });
      this.crosshair=vector("ellipse",{...stroke,rx:this.globe?10:15,ry:this.globe?20:15,fill:"#fed180",stroke:"#183c42"});
      this.overlay.append(this.crosshair);
    }
    const [u,v]=this.cursor?this.browser.screen(this.cursor):[-1,-1];
    const active=u>=0 && u<=1 && v>=0 && v<=1;
    this.crosshair.style.display=active?"":"none";
    if (active) {
      this.crosshair.setAttribute("cx",1000*u);
      this.crosshair.setAttribute("cy",1000*v);
    }
  }
  dispose() {this.job?.abort();this.job=null;}
}

export class FieldBrowser {
  constructor(root,signal) {
    if (!document.getElementById("field-browser-style")) {
      const style=create("link");
      style.id="field-browser-style";
      style.rel="stylesheet";
      style.href=new URL("./field-browser.css",import.meta.url).href;
      document.head.append(style);
    }
    this.root=create("section");
    this.root.className="field-browser";
    this.controls=create("div");
    this.controls.className="field-nav";
    this.status=create("output");
    this.status.setAttribute("aria-live","polite");
    const select=title=>{
      const el=create("select");
      el.setAttribute("aria-label",title);
      el.title=title;
      this.controls.append(el);
      return el;
    };
    const button=(text,action,title=text)=>{
      const el=create("button",text);
      el.type="button";el.title=title;el.setAttribute("aria-label",title);
      el.onclick=action;
      this.controls.append(el);
      return el;
    };
    this.layer=select("图层");
    this.layer.onchange=()=>{this.survey.clear();this.home();};
    this.size=select("每边采样数");
    for(const n of [16,32,64,128]) this.size.add(new Option(n+" × "+n,String(n)));
    this.size.value="64";
    this.size.onchange=()=>this.load(true);
    this.down=button("−",()=>this.command("zoomOut"),"缩小一级");
    this.homeButton=button("全域",()=>this.home());
    this.up=button("＋",()=>this.command("zoomIn"),"放大一级");
    this.title=create("span");this.title.className="field-magnification";this.controls.append(this.title);
    this.surface=create("div");this.surface.className="field-map";
    this.canvas=create("canvas");
    this.canvas.tabIndex=0;this.canvas.setAttribute("aria-label","连续场");
    this.pin=create("span");this.pin.hidden=true;
    this.surface.append(this.canvas,this.pin);
    this.legend=create("div");this.legend.className="field-scale";
    this.root.append(this.controls,this.surface,this.legend,this.status);
    this.survey=new FieldSurvey(this);
    this.bitmap=create("canvas");
    this.root.addEventListener("worldloom-coordinate",event=>{
      if (this.dead || !this.position || this.pin.hidden || this.survey.active ||
          !event.detail.layers?.includes(this.field?.id) || !this.root.getClientRects().length) return;
      const {u,v}=this.position;
      event.detail.positions.push({layer:this.field.id,u,v});
    },{signal});
    root.append(this.root);
    const relative=point=>[point.x/this.canvas.clientWidth,point.y/this.canvas.clientHeight];
    this.profile=controlsFor();
    this.endDrag=canvasNavigation(this.canvas,{
      controls:()=>this.profile,
      enabled:()=>!this.dead && !!this.field,
      capture:()=>({level:this.level,x:this.x,y:this.y,pivot:this.selectionPixel()}),
      pan:(state,from,to,pointerType)=>{
        const [dx,dy]=cameraMovement(from,to,pointerType,this.profile);
        const gain=this.profile.sensitivity;
        if (dx || dy) this.navigate(state,0,relative({x:dx*gain,y:dy*gain}),[0,0]);
      },
      zoom:(state,factor,from,to)=>{
        const policy=zoomPolicy(this.profile,from,to);
        const lock=policy==="selection" && state.pivot;
        const pivot=lock || (policy==="center"?[.5,.5]:null);
        if (policy!=="none") this.navigate(state,Math.log2(factor),pivot??relative(from),pivot??relative(to),!!lock);
      },
      command:cmd=>this.command(cmd),
      tap:(_event,point)=>{
        if (this.survey.active || this.profile.tap!=="none") this.pick(...relative(point));
      }
    },signal);
    this.canvas.addEventListener("dblclick",()=>this.trigger?.("activate"),{signal});
    this.canvas.onkeydown=e=>{
      if (this.command(cameraKey(this.profile,e))) e.preventDefault();
    };
    this.x=this.y=this.level=0;
    signal.addEventListener("abort",()=>this.dispose(),{once:true});
  }

  get field() {return this.layers?.find(l=>l.id===this.layer.value);}
  get width() {return 2**this.level;}

  command(name) {
    if (!this.field || this.dead) return false;
    return cameraCommand(name,this.profile,{
      fit:()=>this.home(),
      focus:()=>{
        if (this.position) this.navigate(this,0,this.screen(this.position),[.5,.5]);
      },
      clear:()=>{
        this.pointJob?.abort();this.pointJob=null;
        this.position=null;this.placePin();this.status.textContent="";
        this.survey.clear();
      },
      zoom:factor=>this.zoom(Math.log2(factor)),
      pan:(x,y)=>this.move(x/(this.canvas.clientWidth||1),y/(this.canvas.clientHeight||1))
    });
  }
  get ceiling() {return Math.log2(Math.max(1,Math.min(2**30,this.profile.max)));}
  update(layers,stamp,request,application,space) {
    if (this.dead) return;
    this.profile=application?controlsFor(application,space):{...controlsFor(),wheel:"selection",pinch:"selection",
      buttons:"selection",doubleTap:"zoomIn",max:2**30,factor:2};
    const profile=this.profile;
    this.layer.hidden=profile.showLayers===false;
    this.status.hidden=profile.showReadout===false;
    this.size.hidden=this.title.hidden=this.homeButton.hidden=profile.showControls===false;
    this.up.hidden=this.down.hidden=this.size.hidden || profile.buttons==="none";
    const signature=JSON.stringify([layers,profile]);
    this.request=request;
    if (this.signature!==signature) {
      this.endDrag();
      this.stopLoading();
      const id=this.layer.value;
      this.layers=layers;this.signature=signature;
      this.layer.replaceChildren(...layers.map(l=>new Option(l.title,l.id)));
      if (layers.some(l=>l.id===id)) this.layer.value=id;
      else this.x=this.y=this.level=0;
      this.stamp=stamp;
      this.survey.clear();
      if (!this.field) {
        this.tile=null;this.canvas.width=1;
        this.legend.replaceChildren();this.status.textContent="当前视角没有可见的图层";
        return;
      }
      this.load();
    } else if (this.stamp!==stamp) {
      this.stamp=stamp;
      if (this.job) this.refresh=true;
      else if (!this.timer) this.load(true);
    }
  }

  get wrapX() {return this.field?.projection==="sphere" || this.wrapY;}
  get wrapY() {return this.field?.projection==="torus";}

  // The origin is measured in viewport widths. The fractions are part of
  // the camera position, independent of the grid requested for display.
  world(u,v) {
    const a=(this.x+u)/this.width,b=(this.y+v)/this.width;
    return {u:this.wrapX?canonical(a):a,v:this.wrapY?canonical(b):b};
  }
  visibleArea() {
    const width=this.width;
    const x=this.wrapX?this.x:Math.max(this.x,0);
    const y=this.wrapY?this.y:Math.max(this.y,0);
    const spanX=this.wrapX?1:Math.min(this.x+1,width)-x;
    const spanY=this.wrapY?1:Math.min(this.y+1,width)-y;
    return {x,y,width,spanX,spanY};
  }
  visibleCenter() {
    const {x,y,spanX,spanY}=this.visibleArea();
    return this.world(x-this.x+spanX/2,y-this.y+spanY/2);
  }
  screen({u,v}) {
    const axis=(d,periodic)=>periodic && (d<0 || d>1) ? d+Math.round((.5-d)/this.width)*this.width : d;
    return [axis(u*this.width-this.x,this.wrapX),axis(v*this.width-this.y,this.wrapY)];
  }
  // Draw every copy intersecting the viewport, including both sides of a seam.
  copies(left,right,top,bottom,draw) {
    const u0=this.wrapX?Math.ceil(this.x/this.width-right):0;
    const u1=this.wrapX?Math.floor((this.x+1)/this.width-left):0;
    const v0=this.wrapY?Math.ceil(this.y/this.width-bottom):0;
    const v1=this.wrapY?Math.floor((this.y+1)/this.width-top):0;
    for (let u=u0;u<=u1;u++) for (let v=v0;v<=v1;v++) draw(u,v);
  }
  stopLoading() {
    clearTimeout(this.timer);
    this.timer=null;
    this.job?.abort();
    this.job=null;
    this.refresh=false;
  }
  home() {
    this.endDrag();
    this.x=this.y=this.level=0;
    this.load();
  }
  move(dx,dy) {
    this.navigate(this,0,[0,0],[-dx,-dy]);
  }
  selectionPixel() {
    const point=this.survey.active ? this.survey.cursor??this.survey.points.at(-1) : this.position;
    if (!point) return;
    const [u,v]=this.screen(point);
    if (u>=0 && u<=1 && v>=0 && v<=1) return [u,v];
  }
  zoom(d,u=.5,v=.5) {
    const selected=this.profile.buttons==="selection"?this.selectionPixel():null,pivot=selected??[u,v];
    this.navigate(this,d,pivot,pivot,!!selected);
  }
  navigate(state,d,[fromU,fromV],[toU,toV],locked=false) {
    if (!this.field || this.dead) return;
    const target=clamp(state.level+d,0,this.ceiling);
    const level=Math.abs(target-Math.round(target))<1e-12 ? Math.round(target) : target;
    const ratio=2**(level-state.level),width=2**level;
    // A zoom-out near a finite boundary can expose a margin. Clip the
    // samples instead of shifting the camera away from the selected point.
    const bound=(value,periodic,previous)=>{
      if (!level && d<0) return 0;
      if (periodic) return modulo(value,width);
      if (locked) return value;
      if (!d) return clamp(value,Math.min(previous,0),Math.max(previous,width-1));
      return clamp(value,0,width-1);
    };
    const x=bound((state.x+fromU)*ratio-toU,this.wrapX,state.x);
    const y=bound((state.y+fromV)*ratio-toV,this.wrapY,state.y);
    if (x===this.x && y===this.y && level===this.level) return;
    this.stopLoading();
    this.x=x;this.y=y;this.level=level;
    this.updateScale();
    this.paint();
    this.survey.draw();
    this.placePin();
    this.timer=setTimeout(()=>this.load(true),75);
  }
  updateScale() {
    this.down.disabled=this.level===0;
    this.up.disabled=this.level>=this.ceiling-1e-12;
    this.title.textContent=magnifications.format(this.width)+"×";
    const {u,v}=this.visibleCenter();
    this.title.title=this.coordinate(u,v,this.field);
  }
  paint() {
    const tile=this.tile;
    if (!tile) return;
    const {x,y,width,spanX,spanY}=tile.viewport,ratio=this.width/width;
    const left=x/width,top=y/width,right=(x+spanX)/width,bottom=(y+spanY)/width;
    const sw=ratio*spanX,sh=ratio*spanY;
    const n=this.bitmap.width;
    const w=Math.min(2048,Math.max(n,this.canvas.clientWidth));
    const h=Math.min(2048,Math.max(n,this.canvas.clientHeight));
    if (this.canvas.width!==w) this.canvas.width=w;
    if (this.canvas.height!==h) this.canvas.height=h;
    const ctx=this.canvas.getContext("2d");
    ctx.clearRect(0,0,w,h);
    ctx.imageSmoothingEnabled=this.field?.style?.sampling!=="nearest";
    this.copies(left,right,top,bottom,(du,dv)=>{
      const dx=x*ratio+du*this.width-this.x,dy=y*ratio+dv*this.width-this.y;
      const l=Math.max(0,dx),t=Math.max(0,dy),r=Math.min(1,dx+sw),b=Math.min(1,dy+sh);
      if (l>=r || t>=b) return;
      ctx.drawImage(this.bitmap,(l-dx)*n/sw,(t-dy)*n/sh,(r-l)*n/sw,(b-t)*n/sh,
        l*w,t*h,(r-l)*w,(b-t)*h);
    });
  }
  coordinate(u,v,layer) {
    return layer.projection==="sphere"?"经度 "+number(u*360-180)+"° · 纬度 "+number(90-v*180)+"°":
      "X "+number((u*2-1)*layer.radius)+" · Y "+number((1-v*2)*layer.radius);
  }
  placePin() {
    if (!this.position || this.survey.active) {this.pin.hidden=true;return;}
    const [x,y]=this.screen(this.position);
    this.pin.hidden=x<0 || x>1 || y<0 || y>1;
    this.pin.style.left=x*100+"%";
    this.pin.style.top=y*100+"%";
  }
  pick(x,y) {
    if (!this.field || x<0 || y<0 || x>1 || y>1) return;
    const {u,v}=this.world(x,y);
    if (u<0 || u>1 || v<0 || v>1) return;
    if (this.survey.active) {
      this.survey.pick(u,v);
      this.status.textContent=this.coordinate(u,v,this.field);
      return;
    }
    this.position={u,v};
    this.placePin();
    this.status.textContent=this.coordinate(u,v,this.field);
    this.readPoint(false);
  }
  async readPoint(refresh) {
    this.pointJob?.abort();
    const job=this.pointJob=new AbortController();
    const position=this.position,field=this.field;
    const {u,v}=position;
    try {
      const result=await this.request({layer:field.id,u,v},job.signal);
      if (this.dead || this.pointJob!==job || position!==this.position) return;
      if (result.layer?.id!==field.id || result.value==null) throw Error("此位置在定义的空间之外。");
      const {layer,value,revision,world_time}=result;
      Object.assign(position,{revision,world_time,value});
      const extent=(layer.projection==="sphere"?Math.PI:2)*layer.radius*4/(this.width*Number(this.size.value));
      if (!refresh) this.trigger?.(this.profile.tap==="select"?"select":"probe");
      this.locationPicked?.({layer,u,v,value,level:this.level,extent:Number(extent.toPrecision(8))},refresh);
      this.showPoint();
    } catch (error) {
      if (this.dead || this.pointJob!==job || position!==this.position) return;
      this.position=null;this.pin.hidden=true;
      this.status.textContent=error.message;
    } finally {
      if (this.pointJob===job) this.pointJob=null;
    }
  }
  showPoint() {
    const {u,v,value,world_time}=this.position;
    const label=this.coordinate(u,v,this.field);
    this.status.textContent=value==null?label:label+" · "+this.field.title+" "+number(value)+" "+this.field.unit+" · t = "+world_time;
  }
  async load(refresh=false) {
    if (!this.field || this.dead) return;
    this.stopLoading();
    if (!refresh) {
      this.pointJob?.abort();this.pointJob=null;
      this.position=this.tile=null;
      this.pin.hidden=true;
      this.canvas.width=1;
      this.survey.draw();
      this.status.textContent="正在读取当前区域…";
    }
    const field=this.field;
    const limit=Math.min(field.max_size||128,Math.floor(Math.sqrt(field.max_pixels||65536)));
    const options=[...this.size.options];
    for (const option of options) option.disabled=Number(option.value)>limit;
    if (!options.some(option=>!option.disabled)) {
      this.size.add(new Option(limit+" × "+limit,String(limit)));
      this.size.value=String(limit);
    } else if (!this.size.value || Number(this.size.value)>limit) {
      this.size.value=options.filter(option=>!option.disabled).at(-1).value;
    }
    const n=Number(this.size.value);
    const viewport=this.visibleArea(),{x,y,width,spanX,spanY}=viewport;
    const halfX=spanX/(2*n),halfY=spanY/(2*n);
    const region={left:(x+halfX)/width,top:(y+halfY)/width,
      right:(x+spanX-halfX)/width,bottom:(y+spanY-halfY)/width,columns:n,rows:n};
    this.updateScale();
    this.surface.style.aspectRatio=field.projection==="sphere"?"2 / 1":"1 / 1";
    const bar=create("i");
    if (field.style?.palette) {
      const {low,high}=field;
      const stops=field.style.palette.map(({color,value})=>color+" "+clamp((value-low)*100/(high-low),0,100)+"%");
      bar.style.background="linear-gradient(90deg,"+stops.join(",")+")";
    }
    this.legend.replaceChildren(create("span",number(field.low)),bar,create("span",number(field.high)+" "+field.unit));
    this.legend.title=field.raster?.source||"";
    const job=this.job=new AbortController();
    try {
      const tile=await this.request(surfaceQuery(field,region),job.signal);
      if (this.dead || this.job!==job) return;
      if (tile?.layer?.id!==field.id || !tile.region || tile.values?.length!==n*n)
        throw Error("图层与请求不匹配。");
      this.bitmap.width=this.bitmap.height=n;
      const ctx=this.bitmap.getContext("2d"),image=ctx.createImageData(n,n);
      const paint=colorProgram(field,tile,source=>{
        const w=source.columns??n,h=source.rows??n;
        return (x,y)=>source.values[Math.round(y*(h-1)/(n-1))*w+Math.round(x*(w-1)/(n-1))];
      });
      const at=(i,j)=>tile.values[clamp(j,0,n-1)*n+clamp(i,0,n-1)];
      for (let j=0;j<n;j++) for (let i=0;i<n;i++) {
        const value=at(i,j),u=(x+spanX*(i+.5)/n)/width,v=(y+spanY*(j+.5)/n)/width;
        paint(image.data,4*(n*j+i),value,this.wrapX?canonical(u):u,this.wrapY?canonical(v):v,i,j,0,
          (at(i+1,j)??value)-(at(i-1,j)??value),(at(i,j-1)??value)-(at(i,j+1)??value));
      }
      ctx.putImageData(image,0,0);
      this.tile={...tile,viewport};
      this.paint();
      this.layerLoaded?.(tile.layer);
      this.survey.draw();this.survey.updateStamp();
      this.placePin();
      if (this.survey.active) this.status.textContent="t = "+tile.world_time+" · 点击图层添加坐标，拖动视角";
      else if (this.position && !this.pin.hidden) {
        const point=this.position;
        if (!this.pointJob && (point.revision!==tile.revision || point.world_time!==tile.world_time)) this.readPoint(true);
        this.showPoint();
      } else this.status.textContent="t = "+tile.world_time+(this.profile.tap==="none"?"":" · 点选查看数值");
    } catch (error) {
      if (this.dead || this.job!==job) return;
      this.tile=null;
      this.canvas.width=1;this.pin.hidden=true;
      this.status.textContent=error.message;
    } finally {
      if (this.job===job) {
        this.job=null;
        if (!this.dead && this.refresh) this.load(true);
      }
    }
  }
  dispose() {
    this.dead=true;
    this.stopLoading();
    this.pointJob?.abort();
    this.endDrag();
    this.survey.dispose();
    this.root.remove();
  }
}
