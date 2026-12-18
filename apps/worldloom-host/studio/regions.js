function node(parent,tag,text,cls) {
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (cls) el.className=cls;
  parent.append(el);
  return el;
}
function control(parent,title,value,options) {
  const wrap=node(parent,"label",title);
  const el=node(wrap,options?"select":"input");
  if (options) el.replaceChildren(...options.map(([id,label])=>new Option(label,id)));
  if (value!=null) el.value=value;
  return el;
}
function button(parent,title,action) {
  const el=node(parent,"button",title);
  el.type="button";
  el.onclick=action;
  return el;
}
function numeric(el) {
  const x=Number(el.value);
  if (!el.value.trim() || !Number.isFinite(x)) throw Error("请输入有限数值。");
  return x;
}
function time(el) {
  const value=numeric(el);
  if (!Number.isSafeInteger(value)) throw Error("世界时间需为整数。");
  return value;
}
function graph(source) {
  return source?.kind==="blueprint" ? source.computation :
    source?.rules?.find(rule=>rule.activation==="advance")?.computation;
}

export function regionEditor(surface,browser,signal) {
  const root=node(browser.root,"details",null,"field-regions");
  const heading=node(root,"summary","局部区域");
  const content=node(root,"div");
  const status=node(root,"output");
  const number=n=>new Intl.NumberFormat("zh-CN",{maximumSignificantDigits:9}).format(n);
  let prior="",point,coordinates,details,active;
  const current=()=>graph(surface.computation.definition);
  const locate=(model,id)=>model?.layers?.find(layer=>layer.id===id);

  function draw(id,preferred) {
    const source=surface.computation.definition;
    const model=current(),layer=locate(model,id);
    root.hidden=!layer || !surface.computation.available;
    if (root.hidden) return;
    const key=JSON.stringify(layer);
    if (prior===key && preferred===undefined) return;
    if (active!==id) point=null;
    active=id;
    prior=key;
    content.replaceChildren();
    const regions=layer.regions||[];
    heading.textContent="局部区域 · "+regions.length+"　"+layer.title;
    const proposal=source.kind==="blueprint";
    const actors=source.entities.map((e,i)=>[proposal?i+1:e.id,e.name]);
    const fields=source.fields.flatMap((f,i)=>["int","real"].includes(f.kind||"int")?
      [[proposal?i+1:f.field_id,f.label||f.name]]:[]);
    const selected=control(content,"区域与叠加顺序",preferred||"",
      [["","新增区域"],...regions.map((v,i)=>[v.id,(i+1)+" · "+v.id])]);
    const form=node(content,"fieldset");
    const analysis=node(content,"div",null,"region-trace");
    const render=()=>{
      status.textContent="";
      form.replaceChildren();
      const index=regions.findIndex(r=>r.id===selected.value);
      const item=regions[index];
      const name=control(form,"名称",item?.id);
      name.maxLength=96;
      const kind=control(form,"作用",item?.op||"set",[["set","设定"],["add","增减"],["scale","缩放"],["min","限制上界"],["max","限制下界"]]);
      const centers=[["point","地图坐标"]];
      if (fields.length) centers.push(["object","跟随对象"],["population","跟随同类新生对象"]);
      const center=control(form,"中心",item?.center.population?"population":item?.center.entity?"object":"point",centers);
      const category=control(form,"新生对象类别",item?.center.population);
      category.maxLength=96;
      const populationNote=node(form,"small","同类在场对象按身份顺序叠加。使用对象属性作半径时，取值为零会暂停该对象的影响。");
      const extent=control(form,"作用半径",typeof item?.extent==="number"?item.extent:point?.extent);
      const u=control(form,"横坐标 u",item?.center.u??point?.u),v=control(form,"纵坐标 v",item?.center.v??point?.v);
      const target=control(form,"跟随对象",item?.center.entity,actors);
      const sphere=layer.projection==="sphere";
      const x=control(form,sphere?"经度 · 毫度":"X 坐标",item?.center.x_field,fields);
      const y=control(form,sphere?"纬度 · 毫度":"Y 坐标",item?.center.y_field,fields);
      const valueTypes=[["fixed","数值"]];
      if (fields.length) valueTypes.push(["field","指定对象属性"],["self","各中心自身属性"]);
      const binding=v=>typeof v!=="object"?"fixed":v.entity?"field":"self";
      const radiusMode=control(form,"半径来源",binding(item?.extent),valueTypes);
      const radiusActor=control(form,"半径对象",item?.extent?.entity,actors);
      const radiusField=control(form,"半径属性",item?.extent?.field,fields);
      const bound=control(form,"作用值来源",binding(item?.value),valueTypes);
      const fixed=control(form,"作用值",typeof item?.value==="number"?item.value:null);
      const sender=control(form,"取值对象",item?.value?.entity,actors),field=control(form,"取值属性",item?.value?.field,fields);
      const reference=(mode,literal,owner,attr)=>{
        if (mode.value==="fixed") return numeric(literal);
        if (mode.value==="field") return {entity:Number(owner.value),field:Number(attr.value)};
        if (center.value==="point") throw Error("自身属性需要指定跟随的对象或类别。");
        return {field:Number(attr.value)};
      };
      const feather=control(form,"羽化比例 · 0 至 1",item?.feather??0);
      const start=control(form,"生效时刻 · 可留空",item?.start),end=control(form,"失效时刻 · 可留空",item?.end);
      const order=control(form,"叠加位置",(index<0?regions.length:index)+1);
      const visibility=()=>{
        u.parentElement.hidden=v.parentElement.hidden=center.value!=="point";
        target.parentElement.hidden=center.value!=="object";
        category.parentElement.hidden=populationNote.hidden=center.value!=="population";
        x.parentElement.hidden=y.parentElement.hidden=center.value==="point";
        for (const [mode,literal,owner,attr] of [[bound,fixed,sender,field],[radiusMode,extent,radiusActor,radiusField]]) {
          literal.parentElement.hidden=mode.value!=="fixed";
          owner.parentElement.hidden=mode.value!=="field";
          attr.parentElement.hidden=mode.value==="fixed";
          if (mode.options.length>2) mode.options[2].disabled=center.value==="point";
        }
      };
      center.onchange=radiusMode.onchange=bound.onchange=visibility;
      visibility();
      coordinates=(sample,refresh)=>{
        if (refresh || center.value!=="point") return;
        u.value=sample.u;
        v.value=sample.v;
        if (!extent.value) extent.value=sample.extent;
      };
      const write=async remove=>{
        const owner=surface.document;
        form.disabled=true;
        selected.disabled=true;
        try {
          if (!owner || owner.stale || owner.busy || surface.computation.dirty || surface.properties.dirty ||
              owner.clockDirty || JSON.stringify(locate(current(),id))!==key)
            throw Error("图层或其他输入已改变，请先完成当前编辑。");
          const next=structuredClone(current()),updated=locate(next,id);
          const rows=updated.regions??=[];
          if (index>=0) rows.splice(index,1);
          let row;
          if (!remove) {
            const position=time(order);
            if (position<1 || position>rows.length+1) throw Error("叠加位置超出区域列表。");
            row={id:name.value.trim(),op:kind.value,extent:reference(radiusMode,extent,radiusActor,radiusField),feather:numeric(feather),
              center:center.value==="point"?{u:numeric(u),v:numeric(v)}:
                {...(center.value==="population"?{population:category.value.trim()}:{entity:Number(target.value)}),
                  x_field:Number(x.value),y_field:Number(y.value)},
              value:reference(bound,fixed,sender,field)};
            if (center.value==="population" && !row.center.population) throw Error("请指定要跟随的对象类别。");
            if (!row.id || rows.some(other=>other.id===row.id)) throw Error("请填写未占用的区域名称。");
            if (row.extent<=0 || row.feather<0 || row.feather>1) throw Error("半径应大于零，羽化比例应在 0 至 1 之间。");
            if (start.value.trim()) row.start=time(start);
            if (end.value.trim()) row.end=time(end);
            if (row.start>=row.end) throw Error("生效时刻应早于失效时刻。");
            rows.splice(position-1,0,row);
          }
          if (!rows.length) delete updated.regions;
          owner.pause();
          if (await owner.setComputation(next,null,"")===false) throw Error("未能接入局部区域。");
          if (signal.aborted || surface.document!==owner) return;
          prior="";
          draw(id,row?.id||"");
          status.textContent=remove?"已移除局部区域。":"已将区域写入当前编辑。";
        } catch (error) {status.textContent=error.message;}
        finally {form.disabled=false;selected.disabled=false;}
      };
      const bar=node(form,"div",null,"field-nav");
      button(bar,item?"更新区域":"加入区域",()=>write(false));
      if (item) button(bar,"移除区域",()=>write(true));
      button(bar,"还原输入",render);
      node(form,"small","点选图层设置中心。半径使用图层的长度单位，羽化比例决定边缘过渡宽度。");
    };
    selected.onchange=render;
    render();
    details=async sample=>{
      analysis.replaceChildren();
      const ticket=node(analysis,"span","读取采样依据…");
      try {
        const reply=await surface.canvas.sample({layer:id,u:sample.u,v:sample.v},signal);
        if (!ticket.isConnected || sample!==point) return;
        analysis.replaceChildren();
        for (const entry of reply.contributions||[]) {
          const group=node(analysis,"div");
          node(group,"strong",entry.layer+" · "+number(entry.base)+" → "+number(entry.value));
          for (const part of entry.regions)
            node(group,"p",part.region+(part.source?" · #"+part.source:"")+" · "+number(100*part.weight)+"% · "+number(part.before)+" → "+number(part.after));
        }
      } catch (error) {if (!signal.aborted) ticket.textContent=error.message;}
    };
  }
  browser.layerLoaded=layer=>draw(layer.id);
  browser.locationPicked=(sample,refresh)=>{
    draw(sample.layer.id);
    point=sample;
    coordinates?.(sample,refresh);
    if (root.open && !refresh) details?.(sample);
  };
  root.ontoggle=()=>{
    if (!root.open) return;
    surface.document?.pause();
    if (point) details?.(point);
  };
}
