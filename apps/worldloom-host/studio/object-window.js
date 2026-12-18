const $=id=>document.getElementById(id);
const create=(parent,type,text="")=>{
  const node=document.createElement(type);
  node.textContent=text;
  parent.append(node);
  return node;
};
const button=(parent,name,run)=>{
  const node=create(parent,"button",name);
  node.type="button";
  node.className="wl-text-btn";
  node.onclick=run;
  return node;
};
const field=(parent,title,items)=>{
  const label=create(parent,"label",title);
  const control=create(label,items?"select":"input");
  if (items) control.replaceChildren(...items.map(([id,name])=>new Option(name,String(id))));
  return control;
};
const row=parent=>{
  const pair=create(parent,"div");
  pair.className="compose-line";
  return pair;
};

export class ObjectWindow {
  constructor(trial) {
    this.trial=trial;
    this.box=$("world-object-view");
    this.toggle=$("world-visible");
    this.toggle.onclick=()=>{
      trial.openTask("settings");
      this.box.open=true;
      this.search.focus();
    };
    this.inputs=create(this.box,"fieldset");
    this.inputs.className="tool-stack";
    const form=create(this.inputs,"form");
    form.className="tool-stack";
    this.search=field(form,"对象名或编号");
    this.category=field(form,"所属类别");
    const page=row(form);
    this.limit=field(page,"每页对象",[[32,"32"],[96,"96"],[192,"192"],[384,"384"],[768,"768"],[1024,"1024"]]);
    this.focus=field(form,"以此对象的关系为中心 · 编号");
    this.focus.inputMode="numeric";
    this.focus.pattern="[1-9][0-9]*";
    const range=row(form);
    this.depth=field(range,"关系层数",[[1,"1 层"],[2,"2 层"],[3,"3 层"],[4,"4 层"]]);
    this.relation=field(range,"沿着关系名");
    this.focus.oninput=()=>{range.hidden=!this.focus.value;};
    const bar=row(form);
    create(bar,"button","显示范围").type="submit";
    button(bar,"还原",()=>this.show({limit:384}));
    form.onsubmit=event=>{
      event.preventDefault();
      const view={limit:Number(this.limit.value)};
      if (this.search.value.trim()) view.search=this.search.value.trim();
      if (this.category.value.trim()) view.category=this.category.value.trim();
      if (this.focus.value) {
        view.focus=this.focus.value;view.depth=Number(this.depth.value);
        if (this.relation.value.trim()) view.relation=this.relation.value.trim();
      }
      if (this.settings.pins?.length) view.pins=this.settings.pins;
      this.show(view,view.focus);
    };
    this.pages=row(this.inputs);
    this.actions=row(this.inputs);
    const run=callback=>{
      const selection=this.trial.canvas.selected;
      if (!selection?.id) return this.trial.notice("请先选择一个对象。");
      callback(String(selection.id));
    };
    button(this.actions,"展开选中对象的关系",()=>run(id=>this.center(id)));
    button(this.actions,"固定选中对象",()=>run(id=>this.pin(id)));
    this.list=create(this.inputs,"div");
    this.list.className="tool-stack";
  }

  async show(settings,select) {
    const trial=this.trial;
    if (trial.busy || !trial.active) return;
    if (trial.unfinished) return trial.notice("请先保留或还原尚未完成的编辑。");
    const loaded=await trial.request("open",{view:{objects:settings}});
    if (loaded && trial.active && select) {
      const item=trial.doc.entities.find(entry=>String(entry.id)===String(select));
      if (item) trial.canvas.select(item,true);
      else trial.notice("该对象已不在当前世界中。");
    }
  }

  pin(id) {
    const pins=[...new Set([...(this.settings.pins||[]),String(id)])];
    if (pins.length>32) return this.trial.notice("已固定 32 个对象，请先取消部分固定。");
    return this.show({...this.settings,pins,link_after:0},id);
  }

  center(id) {
    const settings={focus:String(id),depth:Number(this.depth.value)||1,limit:this.settings.limit||384};
    if (this.settings.pins?.length) settings.pins=this.settings.pins;
    return this.show(settings,id);
  }

  render(doc,settings={}) {
    const data=doc.canvas_window;
    this.toggle.hidden=this.box.hidden=!data;
    if (!data) return;
    this.settings=settings;
    this.search.value=settings.search||"";
    this.category.value=settings.category||"";
    this.focus.value=settings.focus||"";
    this.relation.value=settings.relation||"";
    this.depth.value=settings.depth||1;
    this.limit.value=settings.limit||384;
    this.focus.oninput();
    this.toggle.textContent="画布 "+data.shown+" / "+data.active;
    this.pages.replaceChildren();
    create(this.pages,"span",data.matches?(data.returned?data.offset+1+"–"+(data.offset+data.returned):"页末")+" / "+data.matches:"没有匹配对象");
    if (data.previous!=null) button(this.pages,"上一页",()=>this.show({...settings,after:data.previous,link_after:0}));
    if (data.next!=null) button(this.pages,"下一页",()=>this.show({...settings,after:data.next,link_after:0}));
    if (data.previous_link!=null) button(this.pages,"上一组关系",()=>this.show({...settings,link_after:data.previous_link}));
    if (data.next_link!=null) button(this.pages,"下一组关系",()=>this.show({...settings,link_after:data.next_link}));
    this.list.replaceChildren();
    const names=new Map(doc.entities.map(item=>[String(item.id),item.name]));
    const identify=id=>names.get(id)||"#"+id;
    if (settings.pins?.length) {
      create(this.list,"small","已固定");
      for (const id of settings.pins) button(this.list,"取消固定 · "+identify(id),()=>{
        this.show({...settings,pins:settings.pins.filter(item=>item!==id),link_after:0});
      });
    }
    if (data.outside_links) {
      create(this.list,"small",data.links+" 条画布内关系 · "+data.outside_links+" 条通往范围外");
      for (const edge of data.neighbors) {
        const caption=(edge.direction==="out"?identify(edge.source)+" → "+edge.name:edge.name+" → "+identify(edge.source))+
          (edge.label?" · "+edge.label:"");
        button(this.list,caption,()=>this.pin(edge.entity));
      }
    }
  }
}
