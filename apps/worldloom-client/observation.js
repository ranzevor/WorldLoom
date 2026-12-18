const element=(parent,tag,text,cls)=>{
  const node=document.createElement(tag);
  if(text!=null) node.textContent=text;
  if(cls) node.className=cls;
  parent.append(node);
  return node;
};
const button=(parent,text,action)=>{
  const node=element(parent,"button",text,"bare");
  node.type="button";node.onclick=action;
  return node;
};
const field=(parent,title,type="input")=>{
  const control=element(element(parent,"label",title),type);
  if(type==="input")control.autocomplete="off";
  return control;
};
const options=(node,entries)=>{
  const last=node.value;
  node.replaceChildren(...entries.map(([value,text])=>new Option(text,value)));
  if(entries.some(([value])=>String(value)===last))node.value=last;
};
const show=(node,value)=>node.hidden=!value;

export function expandTargets(view) {
  const names=new Map((view.entities||[]).map(row=>[row.id,row.name]));
  const groups=new Map();
  for(const [key,ids] of Object.entries(view.target_sets||{}))
    groups.set(key,ids.filter(id=>names.has(id)).map(id=>({id,name:names.get(id)})));
  for(const action of [...view.choices||[],...view.companion_choices||[]])
    action.targets=groups.get(action.target_set)||[];
  return view;
}


function nearbyFields(form,focus) {
  const root=element(form,"details");
  element(root,"summary","附近对象");
  const settings=element(root,"div",null,"bp-filter-grid");
  const metric=field(settings,"距离度量","select");
  options(metric,[["","不按距离筛选"],["plane","直线距离"],["sphere","大圆距离"],["torus","环面距离"],["poincare","圆盘距离"]]);
  const origin=field(settings,"中心编号 · 默认当前角色");
  origin.inputMode="numeric";
  origin.pattern="[1-9][0-9]*";
  const axes=[field(settings,"横坐标","select"),field(settings,"纵坐标","select"),field(settings,"第三坐标","select")];
  const bounds=Object.fromEntries([["distance","距离上限"],["limit","最近对象数 · 可选"],["radius","空间半径"],
    ["width","横向周期"],["height","纵向周期"]].map(([key,label])=>{
    const value=field(settings,label);
    value.type="number";value.min="0";value.step=key==="limit"?"1":"any";
    return [key,value];
  }));
  const self=field(settings,"包括中心","select");
  options(self,[["no","否"],["yes","是"]]);
  const hint=element(root,"small");
  const choose=focus?button(root,"使用当前选中对象",()=>origin.value=focus()||""):null;
  const update=()=>{
    const active=metric.value;
    const toggle=(control,on)=>{control.disabled=control.parentElement.hidden=!on;};
    for (const el of [origin,axes[0],axes[1],self,bounds.distance,bounds.limit]) toggle(el,active);
    toggle(axes[2],active==="plane");
    toggle(bounds.radius,active==="sphere" || active==="poincare");
    toggle(bounds.width,active==="torus");
    toggle(bounds.height,active==="torus");
    if (choose) choose.hidden=!active;
    hint.textContent=!active?"":active==="sphere"?"坐标为经度和纬度，单位为毫度。":"先按距离选取邻域，再应用属性和关系条件。";
  };
  metric.onchange=update;
  return {
    show(query,properties) {
      const spec=query.space||{};
      const fields=properties.filter(f=>f.visibility==="public" && ["int","real"].includes(f.kind)).map(f=>[f.field_id,f.label||f.name]);
      root.hidden=!query.space && fields.length<2;
      root.open=!!query.space;
      metric.value=spec.metric||"";
      self.value=spec.include_self?"yes":"no";
      origin.value=query.center||"";
      axes.forEach((el,i)=>{
        options(el,i===2?[["","不用"],...fields]:fields);
        el.value=String(spec[["x_field","y_field","z_field"][i]]??(i===2?"":fields[i]?.[0]??""));
      });
      for (const [key,el] of Object.entries(bounds)) el.value=spec[key]??"";
      update();
    },
    apply(query) {
      if (!metric.value) return;
      const space={metric:metric.value,x_field:Number(axes[0].value),y_field:Number(axes[1].value)};
      if (!axes[2].disabled && axes[2].value) space.z_field=Number(axes[2].value);
      const coordinates=[space.x_field,space.y_field,...(space.z_field?[space.z_field]:[])];
      if (coordinates.includes(0) || new Set(coordinates).size!==coordinates.length) throw Error("请指定不同的数值属性作为坐标。");
      for (const [key,el] of Object.entries(bounds)) {
        if (el.disabled || key==="limit" && !el.value) continue;
        if (!(el.valueAsNumber>0)) throw Error("请填写大于零的距离与范围。");
        space[key]=el.valueAsNumber;
      }
      if (origin.value) query.center=origin.value;
      if (self.value==="yes") space.include_self=true;
      query.space=space;
    }
  };
}

export class ObservationBrowser {
  constructor(parent,run,focus) {
    this.run=run;this.focus=focus;
    this.reset();
    const root=this.root=element(parent,"div",null,"bp-observation");
    this.frame=element(root,"fieldset");
    const bar=element(this.frame,"div",null,"bp-page-line");
    this.toggle=button(bar,"筛选对象",()=>this.open(this.form.hidden));
    this.count=element(bar,"span");
    this.previous=button(bar,"上一页",()=>this.back());
    this.next=button(bar,"下一页",()=>this.forward("after",this.window.next_after));
    this.clear=button(bar,"恢复全域",()=>this.apply({}));
    this.links=element(this.frame,"div",null,"bp-page-line");
    this.linkCount=element(this.links,"span");
    this.firstLink=button(this.links,"关系首页",()=>this.forward("link_after","0"));
    this.nextLink=button(this.links,"下一页关系",()=>this.forward("link_after",this.window.next_link));
    this.note=element(this.frame,"small");
    const form=this.form=element(this.frame,"form",null,"bp-filter-form");
    const basic=element(form,"div",null,"bp-filter-grid");
    this.name=field(basic,"名称或编号");this.name.maxLength=120;
    this.category=field(basic,"对象类别");this.category.maxLength=96;
    this.born=field(basic,"出现时间","select");
    options(this.born,[["","不限"],["false","初始对象"],["true","演化后出现"]]);
    this.rule=field(basic,"可作为行动目标","select");
    this.number=field(basic,"每页上限","select");
    options(this.number,[["192","192"],["32","32"],["64","64"],["128","128"],["256","256"],["512","512"]]);
    const extra=element(form,"details");
    element(extra,"summary","按属性或关系查找");
    this.conditions=element(extra,"div",null,"bp-filter-conditions");
    this.add=button(extra,"添加属性条件",()=>this.addCondition());
    const related=element(extra,"div",null,"bp-filter-grid");
    this.anchor=field(related,"相邻对象编号");
    this.anchor.inputMode="numeric";this.anchor.pattern="[1-9][0-9]*";
    this.direction=field(related,"方向","select");
    options(this.direction,[["both","任意方向"],["in","指向此对象"],["out","从此对象出发"]]);
    this.label=field(related,"关系名");
    if (focus) button(extra,"取当前选中对象",()=>this.anchor.value=focus()||"");
    this.nearby=nearbyFields(form,focus);
    const actions=element(form,"div",null,"bp-page-line");
    this.message=element(form,"output");
    this.message.setAttribute("aria-live","polite");
    element(actions,"button","更新范围","primary").type="submit";
    button(actions,"恢复全域",()=>this.apply({}));
    form.onsubmit=event=>{
      event.preventDefault();
      const request={limit:Number(this.number.value)};
      if(this.name.value.trim()) request.name=this.name.value.trim();
      if(this.category.value.trim()) request.category=this.category.value.trim();
      if(this.born.value) request.generated=this.born.value==="true";
      if(this.rule.value) request.target_rule=this.rule.value;
      this.message.textContent="";
      try {
        if (this.anchor.value) request.adjacent={entity_id:this.anchor.value,direction:this.direction.value,
          ...(this.label.value.trim()?{label:this.label.value.trim()}:{})};
        else if(this.label.value.trim())throw Error("请选择相邻对象或填入它的编号。");
        this.nearby.apply(request);
        for(const row of this.conditions.children)(request.where??=[]).push(row.read());
        this.apply(request);
      } catch(error){this.message.textContent=error.message;}
    };
    this.open(false);
    this.root.hidden=true;
  }

  reset() {
    this.query={};this.history=[];this.role=null;
    this.schemaKey=null;
    if (this.root) {
      this.root.hidden=true;
      this.conditions.replaceChildren();
      this.form.reset();this.open(false);
    }
  }
  open(visible) {
    this.form.hidden=!visible;
    this.toggle.setAttribute("aria-expanded",String(visible));
    if (visible) {this.populate();this.name.focus();}
  }
  addCondition(clause={}) {
    if(this.conditions.childElementCount>=16 || !this.fields.length) return;
    const row=element(this.conditions,"div",null,"bp-filter-grid");
    const prop=field(row,"属性","select"),operation=field(row,"比较","select");
    options(prop,this.fields.map(f=>[f.field_id,f.label||f.name]));
    if(clause.field_id)prop.value=clause.field_id;
    let input;
    const change=()=>{
      const spec=this.fields.find(f=>String(f.field_id)===prop.value);
      const numeric=["int","real"].includes(spec?.kind);
      options(operation,[["eq","等于"],["ne","不等于"],...(numeric?[["lt","低于"],["lte","至多"],["gt","高于"],["gte","至少"]]:[]),
        ["present","具有属性"],["absent","缺少属性"]]);
      input?.parentNode.remove();
      input=field(row,"数值",spec?.kind==="bool"?"select":"input");
      if(spec?.kind==="bool")options(input,[["true","是"],["false","否"]]);
      if(numeric) {input.type="number";input.required=true;input.step=spec.kind==="real"?"any":1;}
      row.append(remove);
      operation.onchange();
    };
    const remove=button(row,"移除",()=>row.remove());
    prop.onchange=change;
    operation.onchange=()=>{
      const unary=["present","absent"].includes(operation.value);
      input.parentNode.hidden=input.disabled=unary;
    };
    change();
    if(clause.op){operation.value=clause.op;operation.onchange();}
    if (Object.hasOwn(clause,"value")) input.value=String(clause.value);
    row.read=()=>{
      if (!prop.value || !operation.value)throw Error("请选择属性和比较方式。");
      const item={field_id:prop.value,op:operation.value};
      if (!input.disabled) {
        const v=input.type==="number"?input.valueAsNumber:input.tagName==="SELECT"?input.value==="true":input.value;
        if (typeof v==="number" && (!Number.isFinite(v) || Math.abs(v)>Number.MAX_SAFE_INTEGER))
          throw Error("请填写有效数值。");
        item.value=v;
      }
      return item;
    };
  }
  populate() {
    const spec=this.query;
    this.form.reset();this.message.textContent="";
    this.nearby.show(spec,this.fields||[]);
    this.name.value=spec.name||"";
    this.category.value=spec.category||"";
    this.rule.value=spec.target_rule||"";
    this.number.value=String(spec.limit||192);
    this.born.value=spec.generated==null?"":String(spec.generated);
    this.anchor.value=spec.adjacent?.entity_id||"";
    this.direction.value=spec.adjacent?.direction||"both";
    this.label.value=spec.adjacent?.label||"";
    this.conditions.replaceChildren();
    for (const clause of spec.where||[]) this.addCondition(clause);
  }
  navigate(next) {
    this.history.push(this.query);
    if(this.history.length>256)this.history.shift();
    this.query=next;this.run();
  }
  forward(key,value) {
    if(!value)return;
    const query={...this.query,[key]:value};
    if (key==="after") delete query.link_after;
    this.navigate(query);
  }
  back() {
    if (!this.history.length) return;
    this.query=this.history.pop();
    this.open(false);this.run();
  }
  apply(next) {
    this.open(false);
    if (!Object.keys(next).length) {this.history=[];this.query={};this.run();return;}
    this.navigate(next);
  }
  target(rule) {this.apply({target_rule:rule.rule_id});}
  object(id) {this.apply({objects:[String(id)]});}

  update(view,actor,choices,busy) {
    if (!view?.window) {this.root.hidden=true;return;}
    const role=actor?.role_id || "";
    if(this.role!=null && role!==this.role) this.reset();
    this.role=role;
    const state=this.window=view.window;
    this.root.hidden=state.visible<2 && !state.filtered && !this.history.length;
    this.frame.disabled=busy;
    const schemaKey=JSON.stringify([view.fields,choices?.map(c=>[c.rule_id,c.title,c.requires_target])]);
    if(this.schemaKey!==schemaKey) {
      this.fields=view.fields||[];
      this.add.disabled=!this.fields.length;
      options(this.rule,[["","不限"],...(choices||[]).filter(c=>c.requires_target).map(c=>[c.rule_id,c.title])]);
      this.schemaKey=schemaKey;
      if(!this.form.hidden)this.populate();
    }
    const extent=state.shown?(Number(state.before)+1)+"–"+(Number(state.before)+Number(state.shown)):"0";
    this.count.textContent=(state.filtered?"命中 "+state.matched+" · ":"")+"显示 "+extent+" / 可见 "+state.visible;
    show(this.previous,!!this.history.length);
    show(this.next,!!state.next_after);
    show(this.clear,state.filtered || state.partial || Number(state.link_after)>0);
    show(this.links,Boolean(state.next_link || Number(state.link_after)));
    this.linkCount.textContent="本页关联 "+state.links_shown+" / "+state.links;
    show(this.firstLink,Number(state.link_after)>0);
    show(this.nextLink,!!state.next_link);
    const hits=view.entities?.filter(e=>e.distance!=null).sort((a,b)=>a.rank-b.rank)||[];
    this.note.textContent=[
      state.space_error||"",
      state.nearby!=null && !state.space_error?"附近 "+state.nearby+" 个 · "+hits.slice(0,3)
        .map(e=>e.name+" "+Number(e.distance.toPrecision(6))).join("、"):"",
      state.partial || state.filtered?"图表与列表只统计当前页。":"",
      state.omitted_changes>0?"还有 "+state.omitted_changes+" 项变化在本次明细之外。":""
    ].filter(Boolean).join(" ");
    this.note.hidden=!this.note.textContent;
  }
}
