import {cameraMovement} from "./canvas-navigation.js";
import {applicationProjection,boundSpaces,inspectorControls,zoomPolicy} from "./application.js";
// Pure projection over already visible fields. The author and player supply
// different object sets, but share units, projections and selection geometry.
const pi = Math.PI, tau = 2*pi;
const clamp = (x,lo,hi) => Math.min(hi,Math.max(lo,x));
const wrap = x => x-tau*Math.floor((x+pi)/tau);
const gap = (x,y) => Math.hypot(x,y);
const value = (item,field) => field && Object.hasOwn(item.fields,field.name) ? item.fields[field.name] : undefined;
const number = (item,field) => {
  const n = value(item,field);
  return typeof n === "number" && Number.isFinite(n) ? n : NaN;
};

function angular(field) {
  switch ((field?.unit || "").trim().toLowerCase()) {
    case "mdeg": case "毫度": return pi/180000;
    case "弧度": case "rad": return 1;
    case "": case "度": case "°": case "deg": return pi/180;
    default: return NaN;
  }
}

// The work binds fields to channels explicitly. Type and unit metadata
// describe values and have no effect on which views exist.
export function spatialViews(fields,surfaces=[],application) {
  return boundSpaces(application,fields,surfaces)??[];
}

export function camera(frame) {
  const origin=frame?.spec?.origin||{};
  const controls=frame?.controls||inspectorControls;
  return {yaw:(origin.yaw||0)*pi/180,pitch:clamp((origin.pitch||0)*pi/180,-pi/2,pi/2),axes:null,
    x:origin.x||0,y:origin.y||0,scale:clamp(origin.scale||1,controls.min,controls.max),layer:null};
}

export function layers(frame,entities) {
  if (!frame.data.layer) return [];
  return [...new Set(entities.map(item => value(item,frame.data.layer)).filter(x => x !== undefined))]
    .sort((a,b) => String(a).localeCompare(String(b),"zh-CN",{numeric:true}));
}

function point(frame,item) {
  const a = frame.data;
  if (isGeographic(frame)) {
    if (!a.latitude || !a.longitude) return;
    const lat = number(item,a.latitude)*angular(a.latitude), lon = number(item,a.longitude)*angular(a.longitude);
    if (Math.abs(lat) > pi/2+1e-10 || !Number.isFinite(lat) || !Number.isFinite(lon)) return;
    return [wrap(lon),clamp(lat,-pi/2,pi/2),0];
  }
  const x = number(item,a.x), y = number(item,a.y), z = frame.mode === "volume" ? number(item,a.z) : 0;
  if (Number.isFinite(x) && Number.isFinite(y) && Number.isFinite(z)) return [x,y,z];
}

export function lookAt(frame,view,item,location) {
  const coords=location || (item && point(frame,item));
  if (!coords) return;
  if (isGeographic(frame)) {
    [view.yaw,view.pitch]=coords;
    if (frame.mode==="atlas") {
      const limit=atlasPitchLimit(view.scale);
      view.pitch=clamp(view.pitch,-limit,limit);
    }
    view.axes=null;
    view.x=view.y=0;
  }
  if (!location && item && view.layer!==null) view.layer=value(item,frame.data.layer)??null;
}

const radiusAt=(w,h,scale)=>Math.max(1,Math.min(w,h)/2-16)*scale;
const atlasUnit=(w,h,scale)=>Math.max(1,Math.min(w-36,h*2-60)/tau)*scale;
const dot=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
const cross=(a,b)=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]];
function unitVector(a) {
  const length=Math.hypot(...a);
  return a.map(v=>v/length);
}
function vector([lon,lat]) {
  const c=Math.cos(lat);
  return [c*Math.sin(lon),Math.sin(lat),c*Math.cos(lon)];
}
function axesFor(view) {
  if (view.axes) return view.axes;
  const a=Math.cos(view.yaw),b=Math.sin(view.yaw),c=Math.cos(view.pitch),s=Math.sin(view.pitch);
  return [[a,0,-b],[-s*b,c,-s*a],[c*b,s,c*a]];
}
function surfaceVector([right,up,front],x,y,z) {
  return [x*right[0]+y*up[0]+z*front[0],
          x*right[1]+y*up[1]+z*front[1],
          x*right[2]+y*up[2]+z*front[2]];
}

// Select a point using exactly the projection and layer used by the renderer.
// The surface probe takes precedence until the next explicit object selection.
function selectedPixel(frame,view,w,h,{item,location,entities}) {
  const geographic=isGeographic(frame);
  const visible=item && (view.layer===null || value(item,frame.data.layer)===view.layer);
  const coords=(geographic && location) || (visible && point(frame,item));
  if (!coords) return;
  const project=geographic ? sphereMap(frame,view,w,h).project :
    cartesianProjection(frame,view,w,h,coordinates(frame,view,entities)).project;
  const [x,y,depth]=project(coords);
  if ((frame.mode==="globe" || frame.custom) && depth<0) return;
  if (x>=0 && x<=w && y>=0 && y<=h) return {x,y};
}

export const isGeographic=frame=>frame?.mode==="globe" || frame?.mode==="atlas" || frame?.custom?.domain==="angular";
const atlasPitchLimit=scale=>Math.max(0,1-1/scale)*pi/2;

// A full view retains the hemisphere and the active layer. On the flat
// chart, the equator has to be centred to include both poles.
export function fittedCamera(frame,view) {
  if (!isGeographic(frame) || frame.controls?.resetOrientation) return {...camera(frame),scale:1,x:0,y:0,layer:view.layer};
  return {...view,x:0,y:0,scale:1,pitch:frame.mode==="atlas"?0:view.pitch};
}

function constrainGeography(frame,view,w,h) {
  const extra=Math.max(0,view.scale-1);
  if (frame.mode==="globe") {
    // The zoomed disc must contain the entire fitted disc. After changing
    // the selection this bound brings the centre back as the view widens.
    const distance=gap(view.x,view.y),travel=radiusAt(w,h,1)*extra;
    if (distance>travel) {
      view.x*=travel/distance;
      view.y*=travel/distance;
    }
  } else if (frame.mode==="atlas") {
    const unit=atlasUnit(w,h,view.scale),limit=atlasPitchLimit(view.scale);
    const travel=atlasUnit(w,h,1)*pi*extra;
    view.x=clamp(view.x,-travel,travel);
    view.pitch=clamp(view.pitch+view.y/unit,-limit,limit);
    view.y=0;
  }
}

function discCoordinates(point,view,w,h,outer=false) {
  const r=radiusAt(w,h,view.scale);
  const x=(point.x-w/2-view.x)/r,y=(h/2+view.y-point.y)/r;
  const d=gap(x,y);
  if (d>1+1e-9 && !outer) return;
  if (d>=1) return [x/d,y/d,0];
  return [x,y,Math.sqrt(1-d*d)];
}

// The basis maps camera coordinates to model coordinates. Rotating the
// destination ray onto the original one keeps the grabbed point attached.
function alignRays(view,source,original,destination) {
  const basis=axesFor(source);
  const axis=cross(destination,original),cosine=clamp(dot(destination,original),-1,1);
  const rotate=v=>{
    if (cosine< -1+1e-10) {
      const normal=unitVector(cross(destination,Math.abs(destination[1])<.9?[0,1,0]:[1,0,0]));
      return normal.map((n,i)=>2*n*dot(normal,v)-v[i]);
    }
    const first=cross(axis,v),second=cross(axis,first);
    return v.map((n,i)=>n+first[i]+second[i]/(1+cosine));
  };
  const forward=unitVector(surfaceVector(basis,...rotate([0,0,1])));
  const right=unitVector(surfaceVector(basis,...rotate([1,0,0])));
  const up=unitVector(cross(forward,right));
  view.axes=[cross(up,forward),up,forward];
  view.yaw=Math.atan2(forward[0],forward[2]);
  view.pitch=Math.atan2(forward[1],gap(forward[0],forward[2]));
}

function anchorAfterBounds(frame,view,source,pivot,w,h) {
  if (!pivot || frame.controls?.resetOrientation && view.scale<=1) return;
  if (frame.mode==="globe") {
    const before=discCoordinates(pivot,source,w,h);
    const after=discCoordinates(pivot,view,w,h);
    if (before && after && dot(before,after)<1-1e-14) alignRays(view,source,before,after);
  } else if (frame.mode==="atlas") {
    const before=(pivot.x-w/2-source.x)/atlasUnit(w,h,source.scale);
    const after=(pivot.x-w/2-view.x)/atlasUnit(w,h,view.scale);
    if (Math.abs(after)<=pi) view.yaw=wrap(source.yaw+before-after);
  }
}

export function zoomCamera(frame,view,source,scale,w,h,selection={},from,to) {
  const controls=frame.controls||inspectorControls;
  const policy=zoomPolicy(controls,from,to);
  if (policy==="none") return;
  const pinch=from?.distance!=null && to?.distance!=null;
  const pivot=policy==="selection"?selectedPixel(frame,source,w,h,selection):null;
  scale=clamp(scale,controls.min,controls.max);
  if (isGeographic(frame) && controls.constrain) {
    if (Math.abs(scale-1)<1e-10 || (!pinch && (source.scale-1)*(scale-1)<0)) scale=1;
    if (scale<=1) {
      Object.assign(view,fittedCamera(frame,source),{scale});
      anchorAfterBounds(frame,view,source,pivot,w,h);
      return;
    }
  }
  const start=pivot ?? (policy==="pointer" && from ? from : {x:w/2,y:h/2});
  const end=pivot ?? (policy==="pointer" && pinch ? to : start);
  const ratio=scale/source.scale;
  const x=source.x+(end.x-start.x)+(1-ratio)*(start.x-w/2-source.x);
  const y=source.y+(end.y-start.y)+(1-ratio)*(start.y-h/2-source.y);
  Object.assign(view,source,{scale,x,y});
  if (controls.constrain) {
    constrainGeography(frame,view,w,h);
    if (view.x!==x || view.y!==y) anchorAfterBounds(frame,view,source,pivot,w,h);
  }
}

// Rotate about the camera's up and right axes. Drag deltas represent the
// direction of the viewer's gaze, independent of where the drag began.
function turnGlobe(view,source,dx,dy,radius) {
  const [right,up,front]=axesFor(source);
  const azimuth=dx/radius,descent=dy/radius;
  const ca=Math.cos(azimuth),sa=Math.sin(azimuth);
  const cd=Math.cos(descent),sd=Math.sin(descent);
  const heading=front.map((f,i)=>ca*f+sa*right[i]);
  const forward=unitVector(heading.map((f,i)=>cd*f-sd*up[i]));
  const horizontal=unitVector(right.map((r,i)=>ca*r-sa*front[i]));
  const vertical=unitVector(cross(forward,horizontal));
  view.axes=[cross(vertical,forward),vertical,forward];
  view.yaw=Math.atan2(forward[0],forward[2]);
  view.pitch=Math.atan2(forward[1],gap(forward[0],forward[2]));
}

export function dragPointer(frame,view,source,from,to,device,w,h) {
  const profile=frame.controls||inspectorControls;
  const mode=profile[device]??profile.mouse;
  if (mode==="none") return;
  const [dx,dy]=cameraMovement(from,to,device,profile);
  if (mode==="surface" && frame.mode==="globe") {
    const point=discCoordinates(from,source,w,h);
    if (point) {
      const target={x:from.x-dx*profile.sensitivity,y:from.y-dy*profile.sensitivity};
      const next=discCoordinates(target,source,w,h,true);
      alignRays(view,source,point,next);
      return;
    }
  }
  dragCamera(frame,view,source,dx,dy,w,h);
}

export function dragCamera(frame,view,source,dx,dy,w,h) {
  const sensitivity=frame.controls?.sensitivity??1;
  dx*=sensitivity;dy*=sensitivity;
  if (frame.custom?.domain==="angular") {
    const unit=applicationProjection(frame,source,w,h).unit;
    view.yaw=wrap(source.yaw+dx/unit);
    view.pitch=clamp(source.pitch-dy/unit,-pi/2,pi/2);
  } else if (frame.mode==="globe") {
    turnGlobe(view,source,dx,dy,radiusAt(w,h,source.scale));
  } else if (frame.mode==="atlas") {
    const unit=atlasUnit(w,h,source.scale);
    view.yaw=wrap(source.yaw+dx/unit);
    const limit=atlasPitchLimit(source.scale);
    view.pitch=clamp(source.pitch-dy/unit,-limit,limit);
    view.y=0;
  } else if (frame.mode==="volume") {
    const radius=Math.max(16,Math.min(w,h)*.4*source.scale);
    view.yaw=wrap(source.yaw+dx/radius);
    view.pitch=clamp(source.pitch-dy/radius,-pi/2,pi/2);
  } else {
    view.x=source.x-dx;
    view.y=source.y-dy;
  }
}

export function sphereMap(frame,view,w,h) {
  if (frame.custom) return applicationProjection(frame,view,w,h);
  const cx=w/2+view.x,cy=h/2+view.y;
  const r=radiusAt(w,h,view.scale);
  const atlas=frame.mode==="atlas",unit=atlasUnit(w,h,view.scale);
  const equator=cy+view.pitch*unit;
  const axes=axesFor(view);
  const project=([lon,lat])=>{
    if (atlas) return [cx+unit*wrap(lon-view.yaw),equator-unit*lat,1];
    const v=vector([lon,lat]);
    return [cx+r*dot(axes[0],v),cy-r*dot(axes[1],v),dot(axes[2],v)];
  };
  const unproject=(x,y)=>{
    if (atlas) {
      const lon=(x-cx)/unit,lat=(equator-y)/unit;
      if (Math.abs(lon)>pi || Math.abs(lat)>pi/2) return;
      return [view.yaw+lon,lat];
    }
    const a=(x-cx)/r,b=(cy-y)/r,depth=1-a*a-b*b;
    if (depth< -1e-12) return;
    const [east,north,front]=surfaceVector(axes,a,b,Math.sqrt(Math.max(0,depth)));
    return [Math.atan2(east,front),Math.asin(clamp(north,-1,1))];
  };
  const footprint=()=>{
    const pad=2;
    if (atlas) {
      const meridian=.5+wrap(view.yaw)/tau;
      const left=meridian+clamp((-pad-cx)/(tau*unit),-.5,.5);
      const right=meridian+clamp((w+pad-cx)/(tau*unit),-.5,.5);
      const top=clamp(.5-(equator+pad)/(pi*unit),0,1);
      const bottom=clamp(.5+(h-equator+pad)/(pi*unit),0,1);
      return {left,right,top,bottom};
    }

    // Enclose the visible part of the orthographic disc, even when zooming
    // about a selection has moved the centre beyond the viewport.
    const x0=(-pad-cx)/r,x1=(w+pad-cx)/r;
    const y0=(cy-h-pad)/r,y1=(cy+pad)/r;
    const nearX=clamp(0,x0,x1),nearY=clamp(0,y0,y1);
    const nearSquared=nearX*nearX+nearY*nearY;
    if (nearSquared>=1) return;
    const maxX=Math.sqrt(1-nearY*nearY),maxY=Math.sqrt(1-nearX*nearX);
    const left=Math.max(-maxX,x0),right=Math.min(maxX,x1);
    const low=Math.max(-maxY,y0),high=Math.min(maxY,y1);
    const farSquared=Math.max(left*left,right*right)+Math.max(low*low,high*high);
    const back=Math.sqrt(Math.max(0,1-farSquared)),front=Math.sqrt(1-nearSquared);

    // All visible unit vectors lie in this box. Its bounding sphere gives
    // an angular cap around the visible patch, independent of camera roll.
    const mx=(left+right)/2,my=(low+high)/2,mz=(back+front)/2;
    const length=Math.hypot(mx,my,mz);
    const diameterSquared=(right-left)**2+(high-low)**2+(front-back)**2;
    const distance=Math.acos(clamp((1+length*length-diameterSquared/4)/(2*length),-1,1));
    const [east,north,forward]=surfaceVector(axes,mx,my,mz);
    const latitude=Math.atan2(north,gap(east,forward));
    const half=distance+Math.abs(latitude)>=pi/2 ? .5 :
      Math.asin(clamp(Math.sin(distance)/Math.cos(latitude),0,1))/tau;
    const mid=half===.5 ? .5 : .5+Math.atan2(east,forward)/tau;
    return {left:mid-half,right:mid+half,
      top:clamp(.5-(latitude+distance)/pi,0,1),bottom:clamp(.5-(latitude-distance)/pi,0,1)};
  };
  return {project,unproject,footprint,cx,cy,equator,r,atlas,unit};
}

function globe(ctx,frame,view,w,h,texture) {
  const map=sphereMap(frame,view,w,h);
  const {project,cx,cy,r,atlas,unit}=map;
  const style=frame.appearance||{};
  const surface=new Path2D();
  if (map.rectangle) surface.rect(...map.rectangle);
  else if (atlas) surface.rect(cx-unit*pi,map.equator-unit*pi/2,unit*tau,unit*pi);
  else surface.arc(cx,cy,r,0,tau);
  const wash=ctx.createRadialGradient(cx-r*.25,cy-r*.2,0,cx,cy,Math.max(r,1));
  wash.addColorStop(0,style.center||"#243b49");
  wash.addColorStop(.76,style.middle||"#1b2b37");
  wash.addColorStop(1,style.rim||"#142632");
  if (style.halo) {
    ctx.save();
    try {
      ctx.shadowColor=style.halo;
      ctx.shadowBlur=Math.min(26,r*.08);
      ctx.fillStyle=wash;ctx.fill(surface);
    } finally {
      ctx.restore();
    }
  }
  ctx.fillStyle=wash;
  ctx.fill(surface);
  ctx.strokeStyle=style.edge||"#6aaeb7";
  ctx.lineWidth=1;
  ctx.stroke(surface);
  const path=(steps,coords) => {
    let last=null;
    for(let j=0;j<=steps;j++) {
      const p=project(coords(j/steps));
      if(p[2]>=-1e-8) {
        if(!last || last[2]<0 || atlas && Math.abs(last[0]-p[0])>(map.rectangle?map.rectangle[2]/2:pi*unit)) ctx.moveTo(p[0],p[1]);
        else ctx.lineTo(p[0],p[1]);
      }
      last=p;
    }
  };
  ctx.save();
  try {
    ctx.clip(surface);
    texture?.paint(ctx,map,frame,view,w,h);
    for (let layer=0;style.grid!==false && layer<2;layer++) {
      ctx.beginPath();
      const lat=(style.latitudeStep??15)*pi/180,lon=(style.longitudeStep??30)*pi/180;
      for(let i=1-Math.ceil(pi/2/lat);i<pi/2/lat;i++) if ((i===0) === Boolean(layer))
        path(120,f=>[(f-.5)*tau,i*lat]);
      for(let i=-Math.floor(pi/lon);i<pi/lon;i++) if ((i===0) === Boolean(layer))
        path(60,f=>[i*lon,(f-.5)*pi]);
      ctx.strokeStyle=layer ? style.major||"#77bcc077" : style.minor||"#74a7ae46";
      ctx.lineWidth=layer ? 1.2 : .7;
      ctx.stroke();
    }
  } finally {
    ctx.restore();
  }
  // Interpolate along the minor arc. Antipodal points have no unique arc.
  const edge=(a,b) => {
    const u=vector(a), v=vector(b);
    const distance=Math.acos(clamp(u[0]*v[0]+u[1]*v[1]+u[2]*v[2],-1,1));
    if (distance<1e-8 || pi-distance<1e-8) return;
    path(Math.max(2,Math.ceil(distance*24)),f=>{
      const l=Math.sin((1-f)*distance), m=Math.sin(f*distance);
      const x=l*u[0]+m*v[0], y=l*u[1]+m*v[1], z=l*u[2]+m*v[2];
      return [Math.atan2(x,z),Math.atan2(y,gap(x,z))];
    });
  };
  return {project,edge};
}

function coordinates(frame,view,entities) {
  const result=new Map();
  for (const entity of entities) {
    if (view.layer!==null && value(entity,frame.data.layer)!==view.layer) continue;
    const coords=point(frame,entity);
    if (coords) result.set(entity.id,coords);
  }
  return result;
}

// Keep the coordinate range independent of labels and objects that only
// become visible at a particular magnification.
function cartesianProjection(frame,view,w,h,points) {
  const volume=frame.mode==="volume";
  const min=[Infinity,Infinity,Infinity], max=[-Infinity,-Infinity,-Infinity];
  for (const v of points.values()) for(let k=0;k<3;k++) {
    min[k]=Math.min(min[k],v[k]); max[k]=Math.max(max[k],v[k]);
  }
  const middle=min.map((a,i)=>a/2+max[i]/2);
  const length=min.map((a,i)=>max[i]-a);
  const d=volume ? Math.hypot(...length) : 0;
  const factor=Math.min((w-90)/(d||length[0]||1),(h-88)/(d||length[1]||1));
  const size=Math.max(.000001,factor)*view.scale;
  const yaw=view.yaw+.54, tilt=view.pitch+.32;
  const cy=Math.cos(yaw),sy=Math.sin(yaw),ct=Math.cos(tilt),st=Math.sin(tilt);
  const project=([a,b,c])=>{
    const x=a-middle[0], y=b-middle[1], z=c-middle[2];
    const horiz=volume ? cy*x-sy*z : x, depth=sy*x+cy*z;
    const vert=volume ? ct*y-st*depth : y;
    return [w/2+view.x+size*horiz,h/2+view.y-size*vert,volume ? st*y+ct*depth : 0];
  };
  return {project:frame.custom?applicationProjection(frame,view,w,h).project:project,volume,min,max,length};
}

function cartesian(ctx,frame,view,w,h,points) {
  const {project,volume,min,max,length}=cartesianProjection(frame,view,w,h,points);
  const edge=(a,b)=>{
    const u=project(a), v=project(b);
    if (frame.custom && (u[2]<0 || v[2]<0)) return;
    ctx.moveTo(u[0],u[1]);ctx.lineTo(v[0],v[1]);
  };
  ctx.lineWidth=1;
  ctx.strokeStyle="#73afb43d";
  ctx.beginPath();
  for(let i=0;frame.appearance?.grid!==false && i<=10;i++) {
    const x=min[0]+length[0]*i/10, y=min[1]+length[1]*i/10;
    edge([x,min[1],min[2]],[x,max[1],min[2]]);
    edge([min[0],y,min[2]],[max[0],y,min[2]]);
    if(volume) {
      const z=min[2]+length[2]*i/10;
      edge([x,min[1],min[2]],[x,min[1],max[2]]);
      edge([min[0],min[1],z],[max[0],min[1],z]);
      edge([min[0],min[1],z],[min[0],max[1],z]);
    }
  }
  ctx.stroke();
  return {project,edge};
}

export function drawSpace(ctx,scene) {
  ctx.save();
  try {
    paintSpace(ctx,scene);
  } finally {
    ctx.restore();
  }
}

function paintSpace(ctx,{frame,view,w,h,entities,links,selected,hover,target,hits,texture}) {
  const style=frame.appearance||{};
  if (style.background) {ctx.fillStyle=style.background;ctx.fillRect(0,0,w,h);}
  if (texture?.pin) selected=null;
  const all=coordinates(frame,view,entities);
  const points=new Map(), visible=[];
  let invalid=0;
  for(const item of entities) {
    if (view.layer!==null && value(item,frame.data.layer)!==view.layer) continue;
    if (number(item,frame.data.minScale)>view.scale && item.id!==selected && !target?.ids.has(item.id)) continue;
    const v=all.get(item.id);
    if(v) points.set(item.id,v);
    else if (frame.data.latitude || frame.data.x) invalid++;
  }
  ctx.font=(style.labelSize??12)+"px system-ui,sans-serif";
  ctx.textAlign="center";
  ctx.textBaseline="middle";
  if(!points.size && !texture?.field && !texture?.pin) {
    ctx.fillStyle="#a7c0c7";
    ctx.fillText("当前层没有坐标完整、可见的对象",w/2,h/2);
    return;
  }
  const spherical=isGeographic(frame);
  const projection=spherical ? globe(ctx,frame,view,w,h,texture) : cartesian(ctx,frame,view,w,h,all);
  for(const item of entities) {
    const pos=points.get(item.id);
    if(!pos) continue;
    const [x,y,z]=projection.project(pos);
    if((frame.mode==="globe" || frame.custom) && z<0 || !Number.isFinite(x+y) || x < -20 || x>w+20 || y < -20 || y>h+20) continue;
    visible.push({item,x,y,z});
  }
  const priority=item=>number(item,frame.data.priority)||0;
  visible.sort((a,b)=>Number(a.item.id===selected)-Number(b.item.id===selected) ||
    Number(a.item.id===hover)-Number(b.item.id===hover) || priority(a.item)-priority(b.item) || a.z-b.z);
  if (style.links!==false) for(const focus of [false,true]) {
    ctx.beginPath();
    for(const link of links || []) {
      const start=link.from ?? link.from_entity,end=link.to ?? link.to_entity;
      if((start===selected || end===selected)!==focus || !points.has(start) || !points.has(end)) continue;
      projection.edge(points.get(start),points.get(end));
    }
    ctx.strokeStyle=focus ? style.focusLink||"#9be6ca" : style.link||"#9cd6e05c";
    ctx.lineWidth=focus ? 1.8 : 1;
    ctx.stroke();
  }
  const occupied=[];
  if (style.markers!==false) for(const {item,x,y} of visible) {
    const focus=item.id===selected, candidate=target?.ids.has(item.id);
    const amount=number(item,frame.data.magnitude);
    const color=value(item,frame.data.color);
    const r=Number.isFinite(amount) ? clamp(Math.max(0,amount)**(style.radiusPower??.5),style.minRadius??3,style.maxRadius??20) : style.radius??5;
    const path=new Path2D();
    path.arc(x,y,Math.max(r+4,10),0,tau);
    hits.push({path,item,bounds:[x-r-6,y-r-6,x+r+6,y+r+6]});
    if(focus || candidate || item.id===hover) {
      ctx.strokeStyle=candidate ? style.candidate||"#f6c26f" : style.focus||"#ecfffa";
      ctx.lineWidth=focus ? 2 : 1.3;
      ctx.stroke(path);
    }
    ctx.beginPath();
    if (style.symbol==="square") ctx.rect(x-r,y-r,2*r,2*r);
    else if (style.symbol==="triangle" || style.symbol==="diamond") {
      const corners=style.symbol==="diamond"?4:3;
      for (let j=0;j<corners;j++) ctx.lineTo(x+r*Math.sin(tau*j/corners),y-r*Math.cos(tau*j/corners));
      ctx.closePath();
    } else {
      ctx.arc(x,y,r,0,tau);
      if (style.symbol==="ring") {ctx.moveTo(x+r*.6,y);ctx.arc(x,y,r*.6,0,tau,true);}
    }
    ctx.fillStyle=typeof color==="string" && /^#[0-9a-f]{6}$/i.test(color) ? color :
      focus ? style.focus||"#ffcf8d" : candidate ? style.candidate||"#ffde9f" : style.point||"#68dcc5";
    ctx.fill();
    ctx.strokeStyle=style.outline||"#07262d";ctx.lineWidth=1.4;ctx.stroke();
  }
  // Prioritize selected and near-side labels. A collision only hides a label.
  if (style.labels!==false) for(const {item,x,y} of visible.reverse()) {
    const rank=number(item,frame.data.priority);
    if (Number.isFinite(rank) && item.id!==selected && item.id!==hover && !target?.ids.has(item.id) &&
        rank+Math.log2(Math.max(1,view.scale))*(style.labelGain??2)<(style.labelRank??0)) continue;
    const label=item.name;
    const width=Math.min(w-10,ctx.measureText(label).width+14,186);
    const left=clamp(x-width/2,5,w-width-5), top=y<38 ? y+15 : y-35;
    if(item.id!==selected && occupied.some(([a,b,c])=>Math.abs(top-b)<22 && left<a+c+3 && left+width>a-3)) continue;
    occupied.push([left,top,width]);
    ctx.fillStyle=style.labelFill||"#0a1d28dc";
    const labelPath=new Path2D();
    labelPath.roundRect(left,top,width,20,5);
    ctx.fill(labelPath);
    hits.push({item,path:labelPath,bounds:[left,top,left+width,top+20]});
    ctx.fillStyle=item.id===selected ? style.focusLabel||"#ffde9f" : style.label||"#dff3f3";
    ctx.fillText(label,left+width/2,top+10,width-8);
  }
  if (spherical) texture?.marker(ctx,projection.project,style.crosshair);
  if (style.counts===false) return;
  ctx.fillStyle=style.text||"#9bbbc3";
  ctx.textAlign="left";
  ctx.fillText("视野内 "+visible.length+" / "+points.size+(invalid ? " · 未定位 "+invalid : ""),12,h-14);
}
