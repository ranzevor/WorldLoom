import {inspectorControls} from "./application.js";
// Use the same logical pixels as the drawing code, including at fractional
// display scales. Pointer capture keeps client coordinates valid off canvas.
export function canvasPoint(canvas,event) {
  const rect=canvas.getBoundingClientRect();
  return {
    x:(event.clientX-rect.left)*canvas.clientWidth/(rect.width||1),
    y:(event.clientY-rect.top)*canvas.clientHeight/(rect.height||1)
  };
}

// The renderer turns the camera. To rotate the visible surface with the
// pointer, the camera must turn the same amount in the opposite direction.
export function cameraMovement(from,to,pointerType,controls=inspectorControls) {
  const policy=controls[pointerType]??controls.mouse;
  const sign=policy==="none"?0:policy==="surface"?-1:1;
  return [sign*(to.x-from.x),sign*(to.y-from.y)];
}

function pair(a,b) {
  return {x:(a.x+b.x)/2,y:(a.y+b.y)/2,distance:Math.hypot(a.x-b.x,a.y-b.y)};
}

export function canvasNavigation(canvas,actions,signal) {
  const contacts=new Map();
  const profile=()=>actions.controls?.()||inspectorControls;
  let start,dragged=false;
  const on=(name,fn,options={})=>canvas.addEventListener(name,fn,{signal,...options});
  const enabled=()=>canvas.clientWidth && canvas.clientHeight && (actions.enabled?.()??true);
  const position=()=>{
    const [a,b]=contacts.values();
    return b?pair(a,b):a;
  };
  const begin=(event,continued=false)=>{
    start={position:position(),state:actions.capture(event),width:canvas.clientWidth,height:canvas.clientHeight};
    dragged=continued;
    canvas.classList.toggle("dragging",continued);
  };
  const reset=()=>{
    const ids=[...contacts.keys()];
    contacts.clear();
    start=null;
    dragged=false;
    canvas.classList.remove("dragging");
    for (const id of ids) if (canvas.hasPointerCapture(id)) canvas.releasePointerCapture(id);
  };
  on("pointerdown",event=>{
    if (!enabled() || event.button!==0 || contacts.size>=2) return;
    if (contacts.size && event.pointerType!=="touch") return;
    if (!contacts.size && !event.isPrimary) return;
    canvas.focus({preventScroll:true});
    canvas.setPointerCapture(event.pointerId);
    contacts.set(event.pointerId,canvasPoint(canvas,event));
    begin(contacts.size===1?event:null,contacts.size>1);
  });
  on("pointermove",event=>{
    if (!contacts.has(event.pointerId)) {
      if (!contacts.size && event.isPrimary && enabled()) actions.hover?.(event);
      return;
    }
    if (!enabled()) {reset();return;}
    contacts.set(event.pointerId,canvasPoint(canvas,event));
    if (canvas.clientWidth!==start.width || canvas.clientHeight!==start.height) {begin(null,true);return;}
    const here=position(),from=start.position;
    if (contacts.size===2) {
      if (from.distance<2) {begin(null,true);return;}
      if (profile().pinch!=="none") actions.zoom(start.state,Math.max(2,here.distance)/from.distance,from,here);
      return;
    }
    if (!dragged && Math.hypot(here.x-from.x,here.y-from.y)<4) return;
    dragged=true;
    canvas.classList.add("dragging");
    actions.pan(start.state,from,here,event.pointerType);
  });
  const release=event=>{
    if (!contacts.delete(event.pointerId)) return;
    if (contacts.size) {begin(null,true);return;}
    const tap=event.type==="pointerup" && !dragged && enabled();
    const from=start.position;
    reset();
    if (tap) {
      const here=canvasPoint(canvas,event);
      if (Math.hypot(here.x-from.x,here.y-from.y)<4) actions.tap?.(event,here);
    }
  };
  for (const event of ["pointerup","pointercancel","lostpointercapture"]) on(event,release);
  on("pointerleave",()=>actions.hover?.(null));
  const wheel=event=>{
    if (!enabled() || profile().wheel==="none" || !event.deltaY || event.metaKey || (actions.wheel && !actions.wheel(event))) return;
    event.preventDefault();
    const here=event.currentTarget===canvas ? canvasPoint(canvas,event) :
      {x:canvas.clientWidth/2,y:canvas.clientHeight/2};
    const unit=event.deltaMode===1?32:event.deltaMode===2?canvas.clientHeight:1;
    const speed=Math.log(profile().speed)/(event.ctrlKey ? 14 : 100);
    const factor=Math.exp(Math.max(-.7,Math.min(.7,-event.deltaY*unit*speed)));
    actions.zoom(actions.capture(null),factor,here,here);
    if (contacts.size) begin(null,true);
  };
  on("wheel",wheel,{passive:false});
  if (actions.command) on("dblclick",event=>{
    const cmd=profile().doubleTap;
    if (!enabled() || !cmd || cmd==="none") return;
    event.preventDefault();actions.command(cmd);
  });
  if (actions.zoomControls) {
    actions.zoomControls.addEventListener("wheel",wheel,{passive:false,signal});
    actions.zoomControls.addEventListener("keydown",event=>{
      if (!enabled() || event.ctrlKey || event.altKey || event.metaKey) return;
      if (profile().keys?.[event.key]==="fit" && actions.fit) {
        event.preventDefault();
        actions.fit();
      }
    },{signal});
  }
  signal?.addEventListener("abort",reset,{once:true});
  return reset;
}
