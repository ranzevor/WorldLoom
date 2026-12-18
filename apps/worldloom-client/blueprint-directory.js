import { objectViews } from "./presentations.js";

const pageSize = 32;
const searchable = text => text.normalize("NFKC").toLowerCase();

// A text alternative to the diagram. Search includes both ends of each
// visible relationship. A link never implies permission to act on its peer.
class Directory {
  constructor({root,select}) {
    this.onSelect = select;
    root.innerHTML = `
      <div class="bp-filters">
        <input type="search" aria-label="查找对象、关系或属性" placeholder="查找对象、关系或属性">
        <label hidden><input type="checkbox">只看可选目标</label>
        <span role="status"></span>
        <button type="button" hidden>上一页</button>
        <button type="button" hidden>下一页</button>
      </div>
      <div class="bp-list"></div>
      <p class="bp-hint" hidden>没有符合条件的对象。请修改搜索内容或筛选条件。</p>`;
    this.search = root.querySelector('input[type="search"]');
    this.onlyTargets = root.querySelector('input[type="checkbox"]');
    this.status = root.querySelector('[role="status"]');
    this.list = root.querySelector(".bp-list");
    this.empty = root.querySelector(".bp-hint");
    [this.back,this.next] = root.querySelectorAll("button");
    this.search.oninput = this.onlyTargets.onchange = () => this.filter(true);
    this.back.onclick = () => this.draw(this.start-pageSize,true);
    this.next.onclick = () => this.draw(this.start+pageSize,true);
    this.buttons = new Map();
    this.start = 0;
  }

  update({objects},selected) {
    const first = !this.rows;
    this.selected = selected;
    this.rows = Array.from(objects.values(),item => {
      const title = [item.name,item.kind,item.seat].filter(Boolean).join(" · ");
      const values = item.metrics.map(metric => metric.label+" "+metric.reading).join("　");
      const links = item.connections.map(connection => connection.title).join("　");
      return {id:item.id,title,values,links,index:searchable([title,values,links].join(" "))};
    });
    this.filter(false,first ? selected : null);
  }

  targeting(target) {
    if (this.target === target) return;
    this.target = target;
    this.onlyTargets.parentElement.hidden = !target;
    this.onlyTargets.parentElement.title = target ? "当前行动 · "+target.title : "";
    if (!target) this.onlyTargets.checked = false;
    this.filter(false);
  }

  filter(reset, show) {
    const query = searchable(this.search.value.trim());
    this.results = this.rows.filter(row => (!this.onlyTargets.checked || this.target?.ids.has(row.id)) &&
      row.index.includes(query));
    const index = show ? this.results.findIndex(row => row.id === show) : -1;
    this.draw(index >= 0 ? index : reset ? 0 : this.start,reset);
  }

  draw(position, scroll) {
    const count = this.results.length;
    this.start = Math.max(0,Math.floor(Math.min(position,count-1)/pageSize)*pageSize);
    const end = Math.min(count,this.start+pageSize);
    this.back.hidden = this.next.hidden = count <= pageSize;
    this.back.disabled = !this.start;
    this.next.disabled = end >= count;
    this.empty.hidden = count > 0;
    const status = count > pageSize ? (this.start+1)+"–"+end+" / "+count : count+" 个对象";
    if (this.status.textContent !== status) this.status.textContent = status;
    const focused = this.list.contains(document.activeElement) && document.activeElement.dataset.entityId;
    this.buttons.clear();
    for (const row of this.results.slice(this.start,end)) {
      const button = document.createElement("button");
      button.type = "button";
      button.dataset.entityId = row.id;
      button.setAttribute("aria-pressed",String(row.id === this.selected));
      const title = document.createElement("strong");
      title.textContent = row.title;
      if (this.target?.ids.has(row.id)) {
        const hint = document.createElement("small");
        hint.textContent = "可选目标";
        title.prepend(hint);
      }
      button.append(title);
      for (const [kind,content] of [["links",row.links],["values",row.values]]) {
        if (!content) continue;
        const line = document.createElement("span");
        line.className = kind;
        line.textContent = content;
        button.append(line);
      }
      button.onclick = () => this.onSelect(row.id);
      this.buttons.set(row.id,button);
    }
    this.list.replaceChildren(...this.buttons.values());
    this.marker(focused)?.focus({preventScroll:true});
    if (scroll) this.list.scrollTop = 0;
  }

  select(id, reveal) {
    this.marker(this.selected)?.setAttribute("aria-pressed","false");
    this.selected = id;
    if (reveal && !this.marker(id)) {
      if (!this.results.some(row => row.id === id)) {
        this.search.value = "";
        this.onlyTargets.checked = false;
      }
      this.filter(false,id);
    }
    const current = this.marker(id);
    current?.setAttribute("aria-pressed","true");
    if (reveal) current?.scrollIntoView({block:"nearest"});
  }

  marker(id) { return this.buttons.get(id); }
}

objectViews.register({
  id:"directory", label:"对象名录", supports:projection => projection.objects.size > 0,
  mount:context => new Directory(context),
});
