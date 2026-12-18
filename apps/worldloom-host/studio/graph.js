import {relationLayout,relationPath,relationArrow} from "/play/relation-layout.js";
function svg(tag,attrs={}) {
  const el=document.createElementNS("http://www.w3.org/2000/svg",tag);
  for(const [key,value] of Object.entries(attrs))el.setAttribute(key,value);
  return el;
}

function showRelations(parent,doc,selected,onSelect) {
  const entities=new Map(doc.entities.filter(e=>!e.retired).map(e=>[String(e.id),e]));
  const name=id=>entities.get(id)?.fields?.name || entities.get(id)?.name || "#"+id;
  const links=(doc.relations||[]).filter(r=>!r.closed);
  const types=new Map((doc.relation_types||[]).map(t=>[String(t.type_id),t.label||t.name]));
  const canvas=svg("svg",{viewBox:"0 0 330 232",class:"relation-map","aria-label":"对象关系图"});
  const select=document.createElement("select");
  select.setAttribute("aria-label","查看对象关系");
  const list=document.createElement("div");
  list.className="tool-stack";
  if(!entities.size) {parent.textContent="这个世界还没有实体。";return}
  for(const id of entities.keys()) select.add(new Option(name(id)+" · "+id,id));
  parent.append(select,canvas,list);

  function focus(id,reveal) {
    if(!entities.has(id))return;
    select.value=id;
    canvas.replaceChildren();
    list.replaceChildren();
    const neighbours=new Set();
    for(const link of links) {
      const from=String(link.from_entity),to=String(link.to_entity);
      if(from!==id && to!==id)continue;
      const other=id===from ? to:from;
      if(other!==id && entities.has(other))neighbours.add(other);
      const title=link.note || link.type_label || types.get(String(link.type_id)) || link.type_name || "关联";
      const button=document.createElement("button");
      button.type="button";
      button.className="relation-link";
      button.textContent=`${name(from)} → ${name(to)} · ${title}`;
      button.textContent+=Object.entries(link.properties||{}).map(([k,v])=>" · "+k+" "+v).join("");
      button.disabled=!entities.has(other);
      button.onclick=()=>focus(other,true);
      list.append(button);
    }
    if(!list.childElementCount)list.textContent="当前对象没有活动关系。";
    const show=[...neighbours].slice(0,8);
    const point=(key,x,y,root=false)=>{
      const g=svg("g",{"data-entity-id":key,role:"button",tabindex:"0","aria-label":name(key),
        transform:`translate(${x} ${y})`,class:root?"center":"node"});
      g.append(svg("circle",{cx:0,cy:0,r:root?19:10}),svg("circle",{cx:0,cy:0,r:3}));
      const label=svg("text",{"text-anchor":"middle",y:root?36:25});
      label.textContent=String(name(key)).slice(0,7);
      g.append(label);
      g.onclick=()=>focus(key,true);
      g.onkeydown=e=>{if(e.key==="Enter" || e.key===" "){e.preventDefault();focus(key,true)}};
      canvas.append(g);
    };
    show.forEach((key,n)=>{
      const angle=2*Math.PI*n/show.length;
      const x=165+116*Math.cos(angle),y=106+82*Math.sin(angle);
      canvas.prepend(svg("line",{x1:165,y1:106,x2:x,y2:y}));
      point(key,x,y);
    });
    point(id,165,106,true);
    if(reveal)onSelect(id);
  }

  select.onchange=()=>focus(select.value,true);
  const linked=links.find(l=>entities.has(String(l.from_entity)));
  const first=entities.has(String(selected))?String(selected):linked?String(linked.from_entity):select.value;
  focus(first,false);
}

export {showRelations};

// Stable coordinates across a timeline come from the union of the observed
// identities. Only the nodes and links present in the selected frame are drawn.
export function canLinkOpening(item) {
  if (!item) return false;
  if (!item.generated) return true;
  const id=Number(item.id);
  return Number.isSafeInteger(id) && id>=2**31 && id<2**32;
}

export class RelationCanvas {
  constructor(owner) {
    this.owner=owner;
    this.filter=document.getElementById("world-relation-filter");
    this.command=document.getElementById("world-build-link");
    this.filter.onchange=()=>{
      this.label=this.filter.value;
      this.owner.invalidate();
    };
    this.command.onclick=()=>{
      const selected=this.owner.selected;
      if (this.connecting) this.cancel();
      else if (canLinkOpening(selected)) {
        this.connecting=selected;
        this.owner.canvas.focus({preventScroll:true});
        this.selected(selected);
      }
      this.owner.invalidate();
    };
    this.reset();
  }
  reset() {
    this.key=this.plan=null;
    this.moved=new Map();
    this.label="";
    this.cancel();
    this.active=false;
    this.filter.hidden=this.command.hidden=true;
  }
  cancel() {
    this.connecting=null;
    this.command.textContent="从选区连线";
    this.command.setAttribute("aria-pressed","false");
  }
  show(active) {
    this.active=active;
    this.command.hidden=!active;
    if (!active) {this.cancel();this.filter.hidden=true;return;}
    const doc=this.owner.doc;
    const labels=new Set([...(doc.frame?.intervals||[]),...(doc.links||[]),...(doc.scheduled_links||[])].map(r=>r.label));
    if (!labels.has(this.label)) this.label="";
    this.filter.hidden=!labels.size;
    this.filter.replaceChildren(new Option("所有关系",""),...Array.from(labels,name=>new Option(name,name)));
    this.filter.value=this.label;
    this.selected(this.owner.selected);
  }
  selected(item) {
    this.command.disabled=!this.connecting && !canLinkOpening(item);
    if (this.connecting) {
      this.command.textContent="选择终点 · 取消";
      this.command.setAttribute("aria-pressed","true");
    }
  }
  select(item) {
    if (!this.active || !this.connecting) return false;
    if (!canLinkOpening(item)) return true;
    const origin=this.owner.doc.entities.find(e=>e.id===this.connecting.id);
    this.cancel();
    if (canLinkOpening(origin)) this.owner.connectObjects?.(origin,item,this.label);
    this.owner.invalidate();
    return true;
  }
  move(drag,dx,dy) {
    if (!drag.anchor || this.connecting || !this.active) return false;
    this.moved.set(String(drag.anchor.id),[drag.initial[0]+dx/this.owner.scale,drag.initial[1]+dy/this.owner.scale]);
    return true;
  }
  start(drag,event) {
    if (!this.active || this.connecting) return;
    drag.anchor=this.owner.hit(event);
    if (drag.anchor) drag.initial=this.moved.get(String(drag.anchor.id))||[0,0];
  }
  map(w,h) {
    const doc=this.owner.doc,key=doc.frame?.frames||doc;
    if (this.key===key && this.w===w && this.h===h) return this.plan;
    const collection=new Map(doc.entities.map(item=>[String(item.id),item]));
    if (doc.frame) for (const frame of doc.frame.frames)
      for (const item of frame.created||[]) collection.set(String(item.id),item);
    for (const item of doc.frame?.opening||[]) collection.set(String(item.id),item);
    const all=doc.frame?.intervals||[...doc.links||[],...doc.scheduled_links||[]];
    const cols=Math.ceil(Math.sqrt(collection.size*w/(h*1.45)));
    this.plan=relationLayout(collection.values(),all,cols);
    this.w=w;this.h=h;this.key=key;
    return this.plan;
  }
  neighbor(dx,dy) {
    const at=this.coords?.get(String(this.owner.selected?.id));
    if (!at) return;
    let best=Infinity,selected;
    for (const target of this.coords.values()) {
      const x=target.x-at.x,y=target.y-at.y;
      const along=dx*x+dy*y;
      if (along<=0) continue;
      const distance=along+3*Math.abs(y*dx-x*dy);
      if (distance<best) {best=distance;selected=target.item;}
    }
    return selected;
  }
  draw(ctx,w,h,cx,cy) {
    const view=this.owner,doc=view.doc;
    const plan=this.map(w,h);
    const width=Math.max(80,w-80),height=Math.max(90,h-164);
    const unit=Math.min(1.2,width/(plan.width*126),height/(plan.height*98));
    const spaceX=Math.min(width,Math.max(width*.76,plan.width*150*unit))*view.scale;
    const spaceY=Math.max(60,Math.min(height,plan.height*1.35*98*unit))*view.scale;
    const radius=Math.min(27,Math.max(3,unit*16*view.scale));
    const size=Math.max(10,Math.min(15,unit*view.scale*13));
    const coords=this.coords=new Map();
    const selected=String((this.connecting||view.selected)?.id);
    const hot=String(view.hover?.id);
    const visible=new Set([selected,hot]),current=new Map();
    const ref=edge=>String(edge.relation_id??[edge.from,edge.to,edge.label].join("/"));
    for (const edge of [...(doc.links||[]),...(doc.scheduled_links||[])])
      if (!this.label || this.label===edge.label) current.set(ref(edge),edge);
    for (const item of doc.entities) {
      const id=String(item.id),v=plan.vertices.get(id);
      if (!v) continue;
      const adjust=this.moved.get(id)||[0,0];
      coords.set(id,{item,x:cx+(v.x-.5)*spaceX+adjust[0]*view.scale,
        y:cy+(v.y-.5)*spaceY+adjust[1]*view.scale,degree:0});
    }
    if (view.revealSelection && coords.has(selected)) {
      view.revealSelection=false;
      const point=coords.get(selected);
      if (point.x<50 || point.x>w-50 || point.y<76 || point.y>h-78) {
        const dx=w/2-point.x,dy=h/2-point.y;
        view.pan[0]+=dx;view.pan[1]+=dy;
        for (const position of coords.values()) {position.x+=dx;position.y+=dy;}
      }
    }
    const focus=[],captions=[];
    const drawEdge=(edge,active)=>{
      const from=coords.get(edge.a.id),to=coords.get(edge.b.id),value=current.get(ref(edge.link));
      if (!from || !to || !value) return;
      if (!active && (edge.a.id===selected || edge.b.id===selected || edge.a.id===hot || edge.b.id===hot)) {
        focus.push(edge);return;
      }
      if (active) {visible.add(edge.a.id);visible.add(edge.b.id);}
      ++from.degree;if (to!==from) ++to.degree;
      const delayed=value.stage==="scheduled";
      const path=relationPath(from,to,edge,radius+5,Math.max(14,radius*1.6));
      const points=path.points;
      ctx.lineWidth=active?1.8:1;
      ctx.strokeStyle=delayed?(active?"#e9b871":"#b891526a"):(active?"#79dac5":"#51838b75");
      ctx.setLineDash(delayed?[6,5]:[]);
      ctx.beginPath();ctx.moveTo(points[0],points[1]);
      if (points.length===8) ctx.bezierCurveTo(...points.slice(2));
      else ctx.quadraticCurveTo(...points.slice(2));
      ctx.stroke();
      ctx.setLineDash([]);
      const arrow=relationArrow(path,active?9:6);
      ctx.beginPath();ctx.moveTo(arrow[0],arrow[1]);ctx.lineTo(arrow[2],arrow[3]);ctx.lineTo(arrow[4],arrow[5]);ctx.stroke();
      if (active || current.size<=10 || unit*view.scale>1.4) {
        const time=delayed?" · "+value.begin+" 生效":value.until!=null?" · "+value.until+" 到期":"";
        captions.push([path.x,path.y-3,value.label+time,delayed?"#f0ca8e":"#acd5d2",active]);
      }
    };
    for (const edge of plan.edges) drawEdge(edge,false);
    for (const edge of focus) drawEdge(edge,true);
    const occupied=new Set();
    const caption=(x,y,text,color,priority,maxWidth)=>{
      if (!text || x<0 || y<30 || x>w || y>h-15) return;
      const width=Math.min(maxWidth,ctx.measureText(text).width)+10;
      const x0=Math.floor((x-width/2)/20),x1=Math.ceil((x+width/2)/20),y0=Math.floor((y-8)/14),y1=Math.ceil((y+8)/14);
      const bins=[];
      for (let u=x0;u<x1;++u) for (let v=y0;v<y1;++v) bins.push(u+"/"+v);
      if (!priority && bins.some(key=>occupied.has(key))) return;
      for (const key of bins) occupied.add(key);
      ctx.fillStyle="#0d1b23ec";
      ctx.beginPath();ctx.roundRect(x-width/2,y-9,width,19,5);ctx.fill();
      ctx.fillStyle=color;
      ctx.fillText(text,x,y+.5,maxWidth);
    };
    ctx.textAlign="center";ctx.textBaseline="middle";ctx.lineCap="round";ctx.lineJoin="round";
    ctx.font="12px system-ui";
    for (const c of captions.reverse()) caption(c[0],c[1],c[2],c[3],false,168);
    const labels=[];
    const drawNode=([id,node])=>{
      const {x,y,item}=node;
      if (x<-100 || x>w+100 || y<-40 || y>h+40) return;
      const chosen=id===selected || id===hot;
      const r=radius+(chosen?3:0);
      let hue=0;
      for (const glyph of item.category||"") hue=(hue*31+glyph.codePointAt(0))%360;
      const color=chosen?"#8cf3d1":"hsl("+((hue+154)%360)+" 58% 68%)";
      const shape=new Path2D();
      shape.arc(x,y,r,0,2*Math.PI);
      ctx.fillStyle=chosen?"#244540":"#102735";
      ctx.fill(shape);
      ctx.strokeStyle=color;ctx.lineWidth=chosen?2.5:1.3;ctx.stroke(shape);
      if (item.generated) {
        ctx.beginPath();ctx.arc(x,y,r+3,0,2*Math.PI);
        ctx.strokeStyle="#e8bf81";ctx.lineWidth=1;ctx.stroke();
      }
      if (r>=11) {
        ctx.font="600 "+size+"px system-ui";ctx.fillStyle=color;
        ctx.fillText(String(node.degree),x,y,r*1.65);
      }
      const path=new Path2D();
      const hit=Math.max(8,r);
      path.arc(x,y,hit,0,Math.PI*2);
      view.hits.push({item,path,bounds:[x-hit,y-hit,x+hit,y+hit]});
      if (chosen || visible.has(id) || r>7) labels.push([x,y+r+15,item.name,chosen?"#fff1c7":"#dceff2",chosen]);
    };
    for (const item of coords) if (!visible.has(item[0])) drawNode(item);
    for (const id of visible) if (coords.has(id)) drawNode([id,coords.get(id)]);
    ctx.font="500 "+size+"px system-ui";
    for (const info of labels.reverse()) caption(...info,136);
    ctx.textAlign="left";ctx.font="12px system-ui";ctx.fillStyle="#b2cdd3";
    ctx.fillText(this.connecting?"点选开局对象作为终点，按 Esc 取消":
      coords.size+" 个对象 · "+current.size+" 条关系 · 虚线待生效 · 拖动节点调整布局",18,h-28,Math.max(10,w-36));
  }
}
