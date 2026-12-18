import {colorProgram,surfaceQuery} from "./field-color.js";
import {sphereMap,isGeographic} from "./field-presentation.js";

const pi=Math.PI,tau=2*pi;
const limit=(x,a,b)=>Math.max(a,Math.min(b,x));
const format=new Intl.NumberFormat("zh-CN",{maximumSignificantDigits:7});
const number=x=>format.format(x);

// Align samples to geographic coordinates so that adjacent requests use the
// same lattice while the viewport moves at a given level of detail.
function sampleRange(start,end,count,wrap) {
  if (count<3) return [start,end,count];
  const capacity=(count-2)/(end-start);
  const divisions=Math.max(1,Math.floor(2**(Math.floor(8*Math.log2(capacity))/8)));
  const first=Math.floor(start*divisions),last=Math.ceil(end*divisions);
  if (wrap && last-first>=divisions) return [0,1,divisions+1];
  return [first/divisions,last/divisions,last-first+1];
}

function extent(map,field,w,h) {
  const area=map.footprint();
  if (!area) return;
  const du=area.right-area.left,dv=area.bottom-area.top;
  if (du<=0 || dv<=0) return;
  const total=Math.min(field.max_pixels||65536,Math.max(1024,Math.ceil(w*h/5)));
  const ratio=limit(2*du/dv,.2,5);
  const nx=limit(Math.floor(Math.sqrt(total*ratio)),2,Math.min(1024,Math.floor(total/2)));
  const ny=limit(Math.floor(total/nx),2,1024);
  const [left,right,columns]=sampleRange(area.left,area.right,nx,true);
  const [top,bottom,rows]=sampleRange(area.top,area.bottom,ny,false);
  return {left,right,top,bottom,columns,rows};
}

// Only colours use interpolation. Selecting a point sends its actual
// coordinate to the world and uses the value returned by that request.
function lookup(grid,sampling) {
  const {left,top,bottom,right,columns,rows}=grid.region;
  const a=(columns-1)/(right-left),b=(rows-1)/(bottom-top);
  const mid=(left+right)/2,values=grid.values;
  return (longitude,latitude)=>{
    const u=longitude/tau+.5,v=.5-latitude/pi;
    const i=(u+Math.round(mid-u)-left)*a,j=(v-top)*b;
    if (i< -1e-7 || j< -1e-7 || i>columns-1+1e-7 || j>rows-1+1e-7) return null;
    if (sampling==="nearest") return values[limit(Math.round(j),0,rows-1)*columns+limit(Math.round(i),0,columns-1)];
    const x=limit(Math.floor(i),0,columns-2),y=limit(Math.floor(j),0,rows-2);
    const dx=limit(i-x,0,1),dy=limit(j-y,0,1);
    const offset=y*columns+x;
    const p=values[offset],q=values[offset+1],r=values[offset+columns],s=values[offset+columns+1];
    if (p==null||q==null||r==null||s==null) return null;
    return (1-dy)*((1-dx)*p+dx*q)+dy*((1-dx)*r+dx*s);
  };
}

export class SurfaceTexture {
  constructor(controls,refresh,signal) {
    this.refresh=refresh;
    this.canvas=document.createElement("canvas");
    this.menu=document.createElement("select");
    this.menu.title="在球面和经纬图上叠加连续场";
    this.menu.setAttribute("aria-label","球面底图");
    this.status=document.createElement("output");
    this.status.className="sphere-layer";
    this.status.addEventListener("worldloom-coordinate",event=>{
      const layer=this.field?.id;
      if (!this.dead && layer && this.pin && event.detail.layers?.includes(layer))
        event.detail.positions.push({...this.pin,layer});
    });
    this.menu.onchange=()=>{
      this.preference=this.menu.value;
      this.activate(this.menu.value);
      this.refresh();
    };
    controls.append(this.menu,this.status);
    this.hide();
    signal?.addEventListener("abort",()=>{this.dead=true;this.hide();},{once:true});
  }
  clear() {
    clearTimeout(this.timer);
    this.pointRead?.abort();this.work?.abort();
    this.work=this.pointRead=this.grid=this.queued=this.stamp=this.drawn=null;
    if (this.canvas.width!==1 || this.canvas.height!==1) this.canvas.width=this.canvas.height=1;
    this.exact=this.message="";
  }
  hide(reset=false) {
    this.clear();
    this.status.hidden=this.menu.hidden=true;
    this.field=null;
    this.pin=null;
    if (reset) this.preference=undefined;
  }
  configure(frame,layers,revision,request,preferred) {
    const fields=(layers||[]).filter(item=>item.projection==="sphere" &&
      (!frame?.spec?.layers || frame.spec.layers.includes(item.id)));
    const controls=frame?.controls;
    if (!isGeographic(frame)) {this.hide();return;}
    if (this.family!==frame.name) {
      this.clearSelection();
      this.preference=undefined;
      this.family=frame.name;
    }
    this.controls=controls;
    if (!fields.length || !request) {
      this.clear();
      this.status.hidden=this.menu.hidden=true;
      this.field=null;
      return;
    }
    this.fields=fields;this.request=request;
    const signature=JSON.stringify(fields);
    const changed=this.signature!==signature;
    if (changed) {
      this.signature=signature;
      this.menu.replaceChildren(new Option("无底图",""),...fields.map(item=>new Option("底图 · "+item.title,item.id)));
    }
    let choice=this.preference??preferred??frame.spec?.layer;
    if (choice===undefined || choice && !fields.some(f=>f.id===choice))
      choice="";
    this.menu.hidden=controls?.showLayers===false;
    this.menu.value=choice;
    if (changed || this.revision!==revision || this.field?.id!==choice) {
      this.revision=revision;
      this.activate(choice);
    }
    this.status.hidden=!this.field || controls?.showReadout===false;
  }
  activate(choice) {
    this.clear();
    this.field=this.fields.find(f=>f.id===choice);
    this.status.hidden=!this.field || this.controls?.showReadout===false;
    this.status.title=this.field?.raster?.source||"";
    if (this.pin && this.field) this.contact();
    this.report();
  }
  report() {
    if (!this.field) {this.status.textContent="";return;}
    const field=this.field,scale=number(field.low)+" – "+number(field.high)+" "+(field.unit||"");
    const stamp=this.grid?"t = "+this.grid.world_time:"";
    const label=this.pin?("经度 "+number(this.pin.u*360-180)+"° · 纬度 "+number(90-this.pin.v*180)+"°"):"";
    this.status.textContent=[this.message,this.exact||label||scale,this.exact?"":stamp].filter(Boolean).join(" · ");
  }
  async contact() {
    this.pointRead?.abort();
    this.exact="";
    const work=this.pointRead=new AbortController();
    const query={layer:this.field.id,...this.pin};
    try {
      const point=await this.request(query,work.signal);
      if (work!==this.pointRead) return;
      this.exact="经度 "+number(query.u*360-180)+"° · 纬度 "+number(90-query.v*180)+"° · "+
        number(point.value)+" "+(point.layer.unit||"")+"（t = "+point.world_time+"）";
      this.report();
    } catch(error) {
      if (work===this.pointRead) {this.exact=error.message;this.report();}
    }
  }
  get location() {
    return this.pin && [(this.pin.u-.5)*tau,(.5-this.pin.v)*pi];
  }
  clearSelection() {
    if (!this.pin && !this.pointRead) return;
    this.pointRead?.abort();
    this.pointRead=this.pin=null;
    this.exact="";
    this.report();
  }
  pick(x,y,frame,view,w,h) {
    if (!isGeographic(frame)) return;
    const coordinate=sphereMap(frame,view,w,h).unproject(x,y);
    this.clearSelection();
    if (coordinate) {
      const u=coordinate[0]/tau+.5;
      this.pin={u:u-Math.floor(u),v:limit(.5-coordinate[1]/pi,0,1)};
      if (this.field) this.contact();
    }
    this.report();
    this.refresh();
  }
  marker(ctx,project,color) {
    if (!this.pin) return;
    const [x,y,depth]=project(this.location);
    if (depth<0) return;
    ctx.save();
    try {
      ctx.translate(x,y);ctx.beginPath();
      ctx.arc(0,0,6,0,tau);
      for (let i=0;i<4;i++) {
        ctx.moveTo(0,3);ctx.lineTo(0,11);ctx.rotate(pi/2);
      }
      ctx.lineWidth=3.5;ctx.strokeStyle="#111e2f";ctx.stroke();
      ctx.lineWidth=1.5;ctx.strokeStyle=color||"#fff";ctx.stroke();
    } finally {
      ctx.restore();
    }
  }
  async load(region,stamp) {
    const work=this.work=new AbortController();
    this.message=this.grid?"":"读取底图…";
    this.report();
    try {
      const grid=await this.request(surfaceQuery(this.field,region),work.signal);
      if (this.work!==work || this.queued!==stamp) return;
      if (!grid?.region || grid.layer?.id!==this.field.id || grid.values?.length!==region.columns*region.rows)
        throw Error("返回的网格与请求不一致");
      this.grid=grid;this.stamp=stamp;
      this.message="";this.drawn=null;
      this.refresh();
    } catch(error) {
      if (this.work!==work || this.queued!==stamp) return;
      this.message=error.message;
    } finally {
      if (this.work===work) {
        this.work=null;
        this.report();
      }
    }
  }
  paint(ctx,map,frame,view,w,h) {
    if (!this.field || this.dead) return;
    const region=extent(map,this.field,w,h);
    if (!region) return;
    const stamp=JSON.stringify(region);
    if (this.queued!==stamp) {
      clearTimeout(this.timer);
      this.work?.abort();this.work=null;
      this.queued=stamp;
      if (this.stamp!==stamp) this.timer=setTimeout(()=>this.load(region,stamp),this.grid?110:35);
      else {this.message="";this.report();}
    }
    if (!this.grid) return;
    const pose=[w,h,frame.id,frame.mode,view.yaw,view.pitch,view.axes,view.x,view.y,view.scale,this.stamp===stamp].join(",");
    if (this.drawn!==pose) {
      const factor=Math.min(1,Math.sqrt((this.stamp===stamp?550000:120000)/(w*h)));
      const width=this.canvas.width=Math.max(1,Math.round(w*factor));
      const height=this.canvas.height=Math.max(1,Math.round(h*factor));
      const context=this.canvas.getContext("2d"),image=context.createImageData(width,height);
      const interpolate=lookup(this.grid,this.field.style?.sampling);
      const style=this.field.style||{};
      const paint=colorProgram(this.field,this.grid,(source,sampling)=>lookup(
        {region:{...this.grid.region,columns:source.columns??this.grid.region.columns,
          rows:source.rows??this.grid.region.rows},values:source.values},sampling));
      const dx=tau*(this.grid.region.right-this.grid.region.left)/(this.grid.region.columns-1);
      const dy=pi*(this.grid.region.bottom-this.grid.region.top)/(this.grid.region.rows-1);
      const data=image.data;
      for (let j=0;j<height;j++) {
        const y=(j+.5)*h/height;
        for (let i=0;i<width;i++) {
          const x=(i+.5)*w/width;
          const pixel=map.unproject(x,y);
          if (!pixel) continue;
          const [lon,lat]=pixel;
          const value=interpolate(lon,lat);
          if (value==null) continue;
          const at=4*(width*j+i);
          const u=lon/tau+.5;
          paint(data,at,value,u-Math.floor(u),.5-lat/pi,lon,lat,
            map.atlas?0:limit(((x-map.cx)**2+(y-map.cy)**2)/(map.r*map.r),0,1),
            style.shader?(interpolate(lon+dx,lat)??value)-(interpolate(lon-dx,lat)??value):0,
            style.shader?(interpolate(lon,lat+dy)??value)-(interpolate(lon,lat-dy)??value):0);
        }
      }
      context.putImageData(image,0,0);
      this.drawn=pose;
    }
    ctx.drawImage(this.canvas,0,0,w,h);
  }
}
