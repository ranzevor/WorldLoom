const typeKey=ref=>JSON.stringify([ref.resource.authority,ref.resource.id,ref.version,ref.content_id]);
function element(tag,text,cls) {
  const node=document.createElement(tag);
  if (text!=null) node.textContent=text;
  if (cls) node.className=cls;
  return node;
}
function input(name,maxLength) {
  const entry=element("input");
  entry.setAttribute("aria-label",name);
  entry.placeholder=name;
  if (maxLength) entry.maxLength=maxLength;
  return entry;
}
function select(name,choices) {
  const entry=element("select");
  entry.setAttribute("aria-label",name);
  entry.replaceChildren(...choices.map(([key,value])=>new Option(value,key)));
  return entry;
}
function command(title,click,accent=false) {
  const button=element("button",title,accent?"btn btn-primary":"wl-text-btn");
  button.type="button";
  button.onclick=click;
  return button;
}
function row(...children) {
  const line=element("div",null,"compose-line");
  line.append(...children);
  return line;
}
function requireName(field) {
  if (!field.value.trim()) {
    field.focus();
    throw Error("请填写"+field.getAttribute("aria-label")+"。");
  }
  return field.value.trim();
}
function distinct(fields,title) {
  const names=fields.map(requireName);
  if (new Set(names).size!==names.length) throw Error(title+"不能重复。");
  return names;
}

export class ObjectTable {
  constructor(container,planner) {
    this.container=container;
    this.planner=planner;
    this.types=planner.catalog.classes || [];
    this.columns=[];
    this.rows=[];
    this.links=[];
    this.sequence=0;
    this.title=input("作品名称",96);
    this.title.value=document.getElementById("new-title").value;
    this.summary=element("textarea");
    this.summary.setAttribute("aria-label","世界简介");
    this.summary.placeholder="世界简介";
    this.summary.maxLength=1024;
    this.summary.rows=2;
    this.table=element("table");
    this.head=element("tr");
    this.head.append(element("th","对象与类别"));
    const thead=element("thead");
    thead.append(this.head);
    this.body=element("tbody");
    this.table.append(thead,this.body);
    const grid=element("div",null,"object-table");
    grid.tabIndex=0;
    grid.setAttribute("role","region");
    grid.setAttribute("aria-label","对象属性表");
    grid.append(this.table);
    this.edges=element("div",null,"object-edges");
    const help=element("small","勾选单元格表示对象拥有这项属性。文字可以留空。对象名和属性名各自唯一。");
    const addObject=command("＋ 对象",()=>this.addObject(true));
    const addField=command("＋ 属性",()=>this.addField(true));
    const addLink=command("＋ 关系",()=>this.addLink());
    this.status=element("small");
    container.replaceChildren(element("strong","按对象设计开局"),this.title,this.summary,
      row(addObject,addField,addLink,this.status),grid,help,this.edges,
      row(command("放入结构化任务",()=>this.create(true)),command("整理并试运行",()=>this.create(false),true)));
    this.addField(false);
    this.addObject(false);
    this.dirty=false;
    this.onEdit=()=>{this.dirty=true;};
    container.addEventListener("input",this.onEdit);
  }

  close() {this.container.removeEventListener("input",this.onEdit);}
  changed() {
    this.status.textContent=this.rows.length+" 个对象 · "+this.columns.length+" 项属性";
    this.dirty=true;
    this.planner.clearPlan();
  }
  addField(focus,defaults) {
    if (this.columns.length>=128) return this.planner.notice("对象表最多可编辑 128 项属性。",true);
    const name=input("属性名称",48),unit=input("单位",24);
    const kind=select("属性类型",[["int","整数"],["real","小数"],["text","文字"],["bool","开关"]]);
    const visibility=select("可见范围",[["public","公开"],["affiliated","所属角色"],["author_only","仅作者"]]);
    const header=element("th");
    const col={name,unit,kind,visibility,header};
    if (defaults) {
      name.value=defaults.name;
      unit.value=defaults.unit;
      kind.value=defaults.kind;
    }
    let previous=kind.value;
    kind.onchange=()=>{
      if (this.rows.some(r=>r.bindings?.has(col))) {
        kind.value=previous;
        return this.planner.notice("此属性已绑定对象类型。请先解除相关类型。",true);
      }
      const cells=this.rows.map(r=>r.cells.get(col));
      if (cells.some(c=>c.enabled.checked) && !window.confirm("改变属性类型会清空这一列已填写的值，继续？")) {
        kind.value=previous;
        return;
      }
      previous=kind.value;
      for (const cell of cells) cell.render();
      this.changed();
    };
    header.append(name,kind,unit,visibility,command("移除属性",()=>{
      if (this.rows.some(r=>r.bindings?.has(col))) return this.planner.notice("此属性仍有类型绑定。",true);
      if (this.rows.some(r=>r.cells.get(col).enabled.checked) && !window.confirm("移除此属性和这一列的值？")) return;
      this.columns.splice(this.columns.indexOf(col),1);
      for (const object of this.rows) {
        object.cells.get(col).box.remove();
        object.cells.delete(col);
      }
      header.remove();
      this.changed();
    }));
    this.head.append(header);
    this.columns.push(col);
    for (const object of this.rows) this.addCell(object,col);
    this.changed();
    if (focus) name.focus();
    return col;
  }

  typeOptions() {
    return [["","自定义对象"],...this.types.map(t=>[typeKey(t.reference),t.class_name+" @"+t.reference.version])];
  }

  updateTypes(types) {
    this.types=types;
    for (const object of this.rows) {
      object.type.replaceChildren(...this.typeOptions().map(([key,label])=>new Option(label,key)));
      if (object.model) object.type.value=typeKey(object.model.reference);
      object.type.hidden=!types.length;
    }
  }

  bind(object) {
    const model=this.types.find(t=>typeKey(t.reference)===object.type.value);
    const specs=model?.definition.content.value.effective_fields||[];
    const occupied=new Map(this.columns.map(column=>[column.name.value.trim(),column]));
    const fresh=this.columns.length===1 && !this.columns[0].name.value.trim() &&
      !this.rows.some(r=>r.cells.get(this.columns[0]).enabled.checked) ? this.columns[0] : null;
    const chosen=new Set();
    const plan=specs.map(field=>{
      const name=specs.filter(item=>item.id===field.id).length===1 ? field.id : field.component+"."+field.id;
      const kind={integer:"int",number:"real",string:"text",boolean:"bool"}[field.type];
      const current=occupied.get(name);
      if (name.length>48 || field.unit.length>24 || chosen.has(name))
        throw Error("请在结构化任务里为 "+name+" 指定简短独立的属性名。");
      if (current && (current.kind.value!==kind || current.unit.value.trim()!==field.unit))
        throw Error("已有同名属性的类型或单位不同，无法连接 "+name+"。");
      chosen.add(name);
      return {field,name,kind,unit:field.unit,current};
    });
    if (this.columns.length+plan.filter(item=>!item.current).length-(fresh?1:0)>128)
      throw Error("绑定后超出对象表的属性容量。");
    let reusable=fresh;
    for (const column of object.bindings.keys()) object.cells.get(column).enabled.disabled=false;
    object.bindings.clear();
    for (const spec of plan) {
      let column=spec.current;
      if (!column && reusable) {
        column=reusable;
        reusable=null;
        column.name.value=spec.name;
        column.unit.value=spec.unit;
        column.kind.value=spec.kind;
        column.kind.onchange();
      }
      column ||= this.addField(false,spec);
      const cell=object.cells.get(column);
      if (!cell.enabled.checked) cell.fill(spec.field.default);
      cell.enabled.disabled=true;
      object.bindings.set(column,spec.field.component+"."+spec.field.id);
    }
    if (!object.category.value || object.category.value===object.model?.class_name)
      object.category.value=model?.class_name || "";
    object.model=model;
    this.changed();
  }

  addObject(focus) {
    if (this.rows.length>=512) return this.planner.notice("对象表最多可编辑 512 个对象。",true);
    const name=input("对象名称",48),category=input("对象类别",96);
    const tr=element("tr"),head=element("th");
    const type=select("绑定类型版本",this.typeOptions());
    type.hidden=!this.types.length;
    const object={key:String(++this.sequence),name,category,tr,cells:new Map(),type,bindings:new Map()};
    type.onchange=()=>{
      try {this.bind(object);}
      catch(error) {
        type.value=object.model?typeKey(object.model.reference):"";
        this.planner.notice(error.message,true);
      }
    };
    head.append(name,type,category,command("移除对象",()=>{
      if (this.links.some(l=>l.from.value===object.key || l.to.value===object.key))
        return this.planner.notice("请先调整使用这个对象的关系。",true);
      if ([...object.cells.values()].some(c=>c.enabled.checked) && !window.confirm("移除这个对象和它的值？")) return;
      this.rows.splice(this.rows.indexOf(object),1);
      tr.remove();
      this.refresh();
      this.changed();
    }));
    name.oninput=()=>this.refresh();
    tr.append(head);
    this.body.append(tr);
    this.rows.push(object);
    for (const field of this.columns) this.addCell(object,field);
    this.refresh();
    this.changed();
    if (focus) name.focus();
  }

  addCell(object,field) {
    const box=element("td");
    const enabled=input("此对象拥有这项属性");
    enabled.type="checkbox";
    let value;
    const reset=()=>{
      value=field.kind.value==="bool" ? select("开关",[["false","关闭"],["true","开启"]]) : input("开局值");
      if (["int","real"].includes(field.kind.value)) {
        value.type="number";
        value.step=field.kind.value==="int"?"1":"any";
      }
      value.oninput=()=>{enabled.checked=true;};
      enabled.checked=false;
      enabled.onchange=()=>{
        if (enabled.checked && !value.value && value.type==="number") value.value="0";
        if (enabled.checked) value.focus();
      };
      box.replaceChildren(enabled,value);
    };
    const read=()=>{
      if (!enabled.checked) return null;
      if (field.kind.value==="text") return value.value;
      if (field.kind.value==="bool") return value.value==="true";
      const n=value.valueAsNumber;
      if (!value.validity.valid || !Number.isFinite(n) || (Number.isInteger(n) && !Number.isSafeInteger(n))) {
        value.focus();
        throw Error(object.name.value+" 的 "+field.name.value+" 需要可精确表示的有效数值。");
      }
      return n;
    };
    const fill=v=>{value.value=String(v);enabled.checked=true;};
    object.cells.set(field,{box,enabled,read,render:reset,fill});
    object.tr.append(box);
    reset();
  }

  addLink() {
    if (this.links.length>=2048) return this.planner.notice("对象表最多可编辑 2048 条关系。",true);
    const from=select("起点",[]),to=select("终点",[]),label=input("关系名称",96);
    const link={from,to,label};
    const container=element("div",null,"agent-grid");
    container.append(from,label,to,command("移除关系",()=>{
      this.links.splice(this.links.indexOf(link),1);container.remove();this.changed();
    }));
    this.links.push(link);
    this.edges.append(container);
    this.refresh();
    if (to.options.length>1) to.selectedIndex=1;
    this.changed();
    label.focus();
  }
  refresh() {
    for (const link of this.links) for (const field of [link.from,link.to]) {
      const old=field.value;
      field.replaceChildren(...this.rows.map((row,i)=>new Option(row.name.value.trim()||"第 "+(i+1)+" 行",row.key)));
      if (old) field.value=old;
    }
  }
  read() {
    const title=requireName(this.title),summary=requireName(this.summary);
    const keys=distinct(this.columns.map(c=>c.name),"属性名称");
    const names=distinct(this.rows.map(r=>r.name),"对象名称");
    const fields=this.columns.map((column,i)=>{
      const field={name:keys[i],kind:column.kind.value,unit:column.unit.value.trim()};
      if (column.visibility.value!=="public") field.visibility=column.visibility.value;
      return field;
    });
    const objects=this.rows.map((object,i)=>{
      const properties=Object.create(null);
      for (const [j,col] of this.columns.entries()) {
        const value=object.cells.get(col).read();
        if (value!==null) properties[keys[j]]=value;
      }
      const out={name:names[i],properties};
      if (object.model) {
        out.class_ref=object.model.reference;
        out.mapping=Object.fromEntries([...object.bindings].map(([column,port])=>[port,requireName(column.name)]));
      }
      if (object.category.value.trim()) out.category=object.category.value.trim();
      return out;
    });
    const nameFor=key=>names[this.rows.findIndex(r=>r.key===key)];
    const links=this.links.map(link=>({from:nameFor(link.from.value),to:nameFor(link.to.value),label:requireName(link.label)}));
    return {title,summary,fields,objects,links};
  }
  create(edit) {
    try {this.planner.composeSeed(this.read(),edit);}
    catch (error) {this.planner.notice(error.message,true);}
  }
}
