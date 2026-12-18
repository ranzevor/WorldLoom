import {relationLayout,relationPath,relationArrow} from "./relation-layout.js";
import { objectViews } from "./presentations.js";

const svgNS = "http://www.w3.org/2000/svg";
function svg(tag, attrs) {
  const node = document.createElementNS(svgNS,tag);
  for (const [key,value] of Object.entries(attrs)) node.setAttribute(key,value);
  return node;
}

const symbols = new Map([
  ["actor","person"],["player","person"],["facility","keep"],["institution","keep"],
  ["artifact","gem"],["item","gem"],["resource","gem"],["plant","leaf"],
]);

function emblem(entity, cast) {
  return symbols.get(entity.category) ?? (cast.has(entity.id) ? "person" : "star");
}

class Diagram {
  constructor({root,select,details,stats,inPanel}) {
    this.inPanel=inPanel;
    this.root = root;
    this.details = details;
    this.stats = stats;
    this.root.innerHTML = `
      <svg class="bp-compass" aria-hidden="true" viewBox="0 0 480 480">
        <circle cx="240" cy="240" r="225" stroke-dasharray="1 9.4" stroke-width="7"/>
        <circle cx="240" cy="240" r="211"/><circle cx="240" cy="240" r="185"/>
        <path d="M12 240H468M240 12V468M90 90L390 390M90 390L390 90" stroke-dasharray="2 8"/>
        <path d="M240 10l5 16-5 9-5-9Zm0 460 5-16-5-9-5 9ZM10 240l16 5 9-5-9-5Zm460 0-16 5-9-5 9-5Z"/>
      </svg>
      <svg class="bp-links" viewBox="0 0 1000 600" preserveAspectRatio="none" aria-hidden="true"></svg>
      <div class="bp-markers"></div>
      <p class="bp-no-objects" hidden>当前视角还看不到任何对象。</p>`;
    this.orbits = root.querySelector(".bp-links");
    this.markers = root.querySelector(".bp-markers");
    this.onSelect = select;
    this.buttons = new Map();
    this.resize = new ResizeObserver(() => this.layout());
    this.resize.observe(root);
  }

  update({objects,relations,scheduled=[],cast},selected) {
    this.objects = objects;
    this.relations = [...relations,...scheduled];
    this.selected = selected;
    for (const [id,button] of this.buttons) {
      if (this.objects.has(id)) continue;
      this.buttons.delete(id);
      button.remove();
    }
    for (const item of this.objects.values()) {
      let button = this.buttons.get(item.id);
      if (!button) {
        button = document.createElement("button");
        button.type = "button";
        button.className = "bp-marker";
        button.dataset.entityId = item.id;
        const crest = svg("svg",{viewBox:"0 0 64 64","aria-hidden":"true"});
        crest.append(svg("use",{}));
        button.append(crest,...["strong","small","em"].map(tag => document.createElement(tag)));
        button.onclick = () => this.onSelect(item.id);
        this.buttons.set(item.id,button);
        this.markers.append(button);
      }
      const symbol = emblem(item,cast);
      button.dataset.emblem = symbol;
      button.querySelector("use").setAttribute("href","#bp-"+symbol);
      button.querySelector("strong").textContent = item.name;
      button.title = item.name;
      button.querySelector("small").textContent = item.seat;
      const reading = item.metrics[0]?.reading;
      const compact = this.objects.size > 1 && item.metrics.length === 1 && reading.length <= 10;
      button.querySelector("em").textContent = compact ? reading : "";
    }
    this.root.classList.toggle("bp-solo",this.objects.size === 1);
    this.root.querySelector(".bp-no-objects").hidden = Boolean(this.objects.size);
    this.layout();
  }

  arrangeStats(width) {
    if (this.inPanel) return;
    const items = [...this.stats.children];
    const orbit = this.objects.size === 1 && width >= 520 && !this.relations.length &&
      items.length >= 2 && items.length <= 6 && items.every(item => item.textContent.length <= 16);
    this.details.hidden = !this.objects.size || orbit;
    if (!orbit) {
      if (!this.inPanel && this.stats.parentElement === this.root) this.details.lastElementChild.before(this.stats);
      return;
    }
    if (this.stats.parentElement !== this.root) this.root.append(this.stats);
    items.forEach((item,index) => {
      const count = Math.floor((items.length+1-index%2)/2);
      item.style.top = (Math.floor(index/2)+0.5)*100/count + "%";
    });
  }

  layout() {
    const width = this.root.clientWidth;
    this.arrangeStats(width);
    if (!this.objects.size || !width) {
      this.orbits.replaceChildren();
      return;
    }
    const map=relationLayout(this.objects.values(),this.relations,Math.max(1,Math.floor(width/148)));
    this.root.style.minHeight=Math.max(this.inPanel?270:290,map.height*(width<465?122:150))+"px";
    const height=this.root.clientHeight;
    const screen=new Map();
    for (const [id,button] of this.buttons) {
      const v=map.vertices.get(String(id));
      if (!v) continue;
      screen.set(v,{x:v.x*width,y:v.y*height});
      button.style.left=100*v.x+"%";
      button.style.top=100*v.y+"%";
      button.setAttribute("aria-pressed",String(id===this.selected));
    }
    this.orbits.setAttribute("viewBox","0 0 "+width+" "+height);
    const lines=document.createDocumentFragment();
    for (const edge of map.edges) {
      const a=screen.get(edge.a),b=screen.get(edge.b);
      if (!a || !b) continue;
      const active=edge.a.id===String(this.selected) || edge.b.id===String(this.selected);
      const future=edge.link.stage==="scheduled";
      const path=relationPath(a,b,edge,width<465?36:50,30);
      const {points}=path;
      const style=[active?"active":"",future?"planned":""].join(" ");
      const curve=svg("path",{d:"M"+points.slice(0,2).join(" ")+(points.length===8?" C":" Q")+points.slice(2).join(" "),
        class:style,"vector-effect":"non-scaling-stroke"});
      const arrow=svg("polyline",{points:relationArrow(path,active?10:8).join(" "),class:style});
      lines.append(curve,arrow);
      if ((active || map.edges.length<=6) && width>270 && edge.link.label) {
        const text=svg("text",{x:path.x,y:path.y-5,class:style,"text-anchor":"middle"});
        text.textContent=edge.link.label;
        lines.append(text);
      }
    }
    this.orbits.replaceChildren(lines);
  }

  select(id, reveal) {
    this.selected = id;
    this.layout();
    if (reveal) this.marker(id)?.scrollIntoView({block:"nearest"});
  }

  marker(id) { return this.buttons.get(id); }

  dispose() {
    this.resize.disconnect();
    if (!this.inPanel && this.stats.parentElement === this.root) this.details.lastElementChild.before(this.stats);
    this.root.classList.remove("bp-solo");
    this.root.style.removeProperty("min-height");
  }
}

objectViews.register({
  id:"diagram", label:"关系图", supports:() => true,
  mount:context => new Diagram(context),
});
