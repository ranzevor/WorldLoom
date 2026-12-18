import {creatorTool} from "./api.js";
import {mountMarks} from "/play/mark-panel.js";

const shapes=[["ellipse","椭圆"],["rect","矩形"],["polygon","多边形"],["line","折线"],["arc","弧线或扇面"],["text","文字"],["link","关系连线"]];
const kinds=new Map(shapes);
const initialDrawing=()=>({width:800,height:480,background:"#14242d",marks:[{shape:"ellipse"}]});

function authorScene(source,panel) {
  const names=source.fields.map((f,i)=>({...f,field_id:i+1}));
  const fields=new Map(names.filter(f=>f.visibility!=="author_only" &&
    (!panel.fields||panel.fields.some(id=>Number(id)===f.field_id))).map(f=>[f.name,f]));
  const ids=panel.objects && new Set(panel.objects.map(String));
  let entries=source.entities.map((record,index)=>{
    const metrics=record.values.flatMap((value,n)=>value===null||!names[n]||!fields.has(names[n].name)?[]:
      [{key:names[n].name,value,reading:String(value)+(names[n].unit||"")}]);
    return {id:String(index+1),name:record.name,category:record.category||"entity",values:record.values,metrics};
  }).filter(row=>(!ids||ids.has(row.id)) && (!panel.category||panel.category===row.category));
  if (panel.order_by) entries.sort((a,b)=>{
    const n=Number(panel.order_by)-1,left=a.values[n],right=b.values[n];
    return left==null||right==null?Number(left==null)-Number(right==null):
      (panel.descending?-1:1)*(typeof left==="number"?left-right:String(left).localeCompare(String(right),"zh-CN",{numeric:true}));
  });
  if (panel.max_rows) entries=entries.slice(0,panel.max_rows);
  const objects=new Map(entries.map(obj=>[obj.id,obj]));
  const relations=[],scheduled=[];
  for (const edge of source.links||[]) {
    const link={from_entity:String(edge.from),to_entity:String(edge.to),label:edge.label};
    if (panel.relation && panel.relation!==edge.label) continue;
    if (edge.delay) {link.stage="scheduled";scheduled.push(link);}
    else relations.push(link);
  }
  return {objects,relations,scheduled,fields};
}

export function drawingEditor(designer,panel,holder,key,open,signal) {
  const {node,section,select,label,toggle,row}=designer.ui;
  const graphics=panel.graphics??=initialDrawing();
  const {editor,axes,fields}=designer;
  const refresh=focus=>editor.render(focus);
  const text=(name,record,key)=>editor.text(name,record,key,true);
  const choice=(title,list,value,change)=>label(title,select(title,list,value,change));
  function number(title,record,key,defaultValue,min=-1000000,max=1000000) {
    const field=node("input");
    field.type="number";
    field.min=min;field.max=max;field.step="any";field.required=true;
    field.value=record[key]??defaultValue;
    field.oninput=()=>{record[key]=field.valueAsNumber;};
    return label(title,field);
  }
  function color(title,record,key,otherwise) {
    const field=node("input");
    field.type="color";field.value=record[key]||otherwise;
    field.oninput=()=>{record[key]=field.value;};
    return label(title,field);
  }
  const extent=(details,ref)=>{
    details.append(toggle("按当前可见范围换算",!ref.domain,on=>{
      if (on) delete ref.domain;
      else ref.domain=[0,1];
      refresh();
    }));
    if (ref.domain) details.append(row(number("输入起点",ref.domain,0,0,Number.MIN_SAFE_INTEGER,Number.MAX_SAFE_INTEGER),
      number("输入终点",ref.domain,1,1,Number.MIN_SAFE_INTEGER,Number.MAX_SAFE_INTEGER)));
  };
  function encoding(group,record,key,title,defaults,mode="number") {
    const colorMode=mode==="paint";
    const optional=mode==="grid" || colorMode;
    const current=record[key],dynamic=typeof current==="object" && current!=null;
    const code=dynamic?current.field:current==null&&optional?"auto":"fixed";
    const choices=[...(optional?[["auto",mode==="grid"?"自动排列":"使用图形默认配色"]]:[]),["fixed","固定值"],...axes];
    const controls=node("div",null,"shape-channel");
    group.append(controls);
    const selector=choice(title,choices,code,id=>{
      if (id==="auto") delete record[key];
      else if (id==="fixed") record[key]=defaults[0];
      else record[key]=colorMode?{field:id,low:defaults[0],high:defaults[1]}:{field:id,range:defaults.slice(-2)};
      refresh();
    });
    if (dynamic) {
      controls.append(selector);
      if (colorMode) controls.append(row(color("起点颜色",current,"low",defaults[0]),color("终点颜色",current,"high",defaults[1])));
      else controls.append(row(number("输出起点",current.range,0,defaults[1]),number("输出终点",current.range,1,defaults[2])));
      extent(controls,current);
    } else if (code==="fixed") controls.append(row(selector,colorMode?color("颜色",record,key,defaults[0]):number("固定值",record,key,defaults[0])));
    else controls.append(selector);
  }
  const coordinates=section(key+":coordinates","画幅与排布",open);
  coordinates.append(row(number("宽",graphics,"width",800,80,8192),number("高",graphics,"height",480,80,8192)),
    color("底色",graphics,"background","#14242d"));
  encoding(coordinates,graphics,"x","中心 X",[graphics.width*.5,graphics.width*.08,graphics.width*.92],"grid");
  encoding(coordinates,graphics,"y","中心 Y",[graphics.height*.5,graphics.height*.92,graphics.height*.08],"grid");
  holder.append(coordinates);
  const scene=node("div",null,"drawing-preview");
  holder.append(node("small","当前开局 · 点选图形查看对应对象"),scene);
  let display,selected;
  const preview=mountMarks({root:scene,spec:panel,signal,select:id=>{selected=id;preview.select(id);}});
  const repaint=()=>{
    try {
      display=authorScene(designer.source,panel);
      preview.update(display,selected);
    } catch (error) {scene.querySelector("output").textContent=error.message;}
  };
  const draw=()=>{if (holder.open) repaint();};
  holder.addEventListener("input",draw,{signal});
  holder.addEventListener("toggle",draw,{signal});
  draw();
  graphics.marks.forEach((mark,i)=>{
    const mode=mark.shape,styleKey=key+":mark_"+i;
    const box=section(styleKey,(i+1)+" · "+kinds.get(mode)+(mark.category?" · "+mark.category:""),open);
    box.append(choice("形状",shapes,mode,shape=>{
      const next={shape};
      for (const key of ["category","when","dx","dy","angle","opacity","fill","stroke","weight","width","height"])
        if (mark[key]!=null) next[key]=mark[key];
      if (shape==="polygon" || shape==="line") next.points=mark.points||[[0,-1],[1,1],[-1,1]];
      graphics.marks[i]=next;
      refresh(styleKey);
    }));
    designer.optional(box,mode==="link"?"起点对象分类":"分类",designer.categories,mark,"category");
    box.append(choice("显示条件",[["","始终显示"],...fields],mark.when?.field||"",id=>{
      if (!id) delete mark.when;
      else {
        const kind=fields.find(([n])=>n===id)[2];
        mark.when={field:id,equals:kind==="text"?"":kind==="bool"?true:0};
      }
      refresh(styleKey);
    }));
    if (mark.when) {
      const kind=fields.find(([n])=>String(n)===String(mark.when.field))?.[2];
      if (kind==="bool") box.append(choice("等于",[[true,"开启"],[false,"关闭"]],mark.when.equals,v=>mark.when.equals=v));
      else if (kind==="text") {
        const input=node("input");input.value=mark.when.equals;input.oninput=()=>mark.when.equals=input.value;
        box.append(label("等于",input));
      } else box.append(number("等于",mark.when,"equals",0,Number.MIN_SAFE_INTEGER,Number.MAX_SAFE_INTEGER));
    }
    if (mode==="link") box.append(text("关系名称 · 留空包含全部",mark,"relation"),
      toggle("带方向",mark.arrow,on=>mark.arrow=on),toggle("显示预约关系",mark.scheduled,on=>mark.scheduled=on));
    if (mode==="text") {
      box.append(text("文字或前缀 · 均留空显示对象名",mark,"text"));
      designer.optional(box,"读数",fields,mark,"reading");
    }
    if (mode==="polygon" || mode==="line") {
      const vertices=section(styleKey+":vertices","顶点 · 相对中心的半宽、半高倍数",open);
      mark.points.forEach((point,index)=>{
        const del=editor.command("移除",()=>{mark.points.splice(index,1);},styleKey+":vertices");
        del.disabled=mark.points.length<=(mode==="line"?2:3);
        vertices.append(row(number("X "+(index+1),point,0,0,-4,4),number("Y "+(index+1),point,1,0,-4,4),del));
      });
      const add=editor.command("＋ 添加顶点",()=>{mark.points.push([0,0]);},styleKey+":vertices");
      add.disabled=mark.points.length>=128;
      vertices.append(add);box.append(vertices);
    }
    const channels=section(styleKey+":channels","图形参数",open);
    if (mode!=="text") encoding(channels,mark,"width",mode==="link"?"自环宽度":"宽",[32,8,64]);
    encoding(channels,mark,"height",mode==="text"?"字号":mode==="link"?"自环高度":"高",mode==="text"?[16,12,24]:[32,8,64]);
    encoding(channels,mark,"dx","水平偏移",[0,-80,80]);
    encoding(channels,mark,"dy","垂直偏移",[0,-80,80]);
    if (mode!=="link") encoding(channels,mark,"angle","旋转角度",[0,0,360]);
    else encoding(channels,mark,"bend","弯曲距离",[0,-80,80]);
    if (mode==="arc") encoding(channels,mark,"sweep","扫过角度",[270,0,360]);
    box.append(channels);
    const palette=section(styleKey+":palette","颜色与线条",open);
    if (mode!=="link") encoding(palette,mark,"fill","填色",[mode==="text"?"#f0f5f1":"#66d6bf","#ffcd88"],"paint");
    encoding(palette,mark,"stroke","线条",["#83a8bc","#bfe3fa"],"paint");
    encoding(palette,mark,"weight","线宽",[["link","arc","line"].includes(mode)?2:0,1,8]);
    encoding(palette,mark,"opacity","不透明度",[1,.1,1]);
    box.append(palette,designer.controls(graphics.marks,i,key,"图形"));
    holder.append(box);
  });
  const add=editor.command("＋ 叠加图形",()=>{
    graphics.marks.push({shape:"ellipse"});
    return key+":mark_"+(graphics.marks.length-1);
  });
  add.disabled=graphics.marks.length>=32;
  holder.append(add);
}

export function sceneLibrary(designer,board,holder,open,signal) {
  const catalog=designer.editor.graphics;
  if (!catalog?.length) return;
  const {node,select,section,row,label}=designer.ui;
  const panel=section("library:"+board.id,"从其他作品接入自绘场景",open);
  const choose=select("自绘场景",catalog.map(g=>[g.content_id,g.project+" · "+g.title+" · "+g.content_id.slice(7,13)]),
    catalog[0].content_id,()=>configure());
  const form=node("div",null,"tool-stack");
  const submit=node("button","添加到当前视图","btn");
  submit.type="button";
  const issue=node("output");
  const configure=()=>{
    form.replaceChildren();issue.textContent="";
    const source=catalog.find(g=>g.content_id===choose.value);
    const fields=new Map(),terms=[];
    const info=node("small","来源修订 "+source.draft.revision+" · "+source.graphics.marks.length+" 层图形");
    form.append(info);
    for (const slot of source.fields) {
      const candidates=designer.fields.filter(([id,_,kind])=>kind===slot.kind &&
        (designer.source.fields[Number(id)-1].unit||"")===slot.unit);
      const matched=candidates.filter(([id])=>{
        const field=designer.source.fields[Number(id)-1];
        return slot.semantic?slot.semantic===field.semantic:field.name===slot.name;
      });
      const options=[["",candidates.length?"请选择":"无同类型、同单位的可见属性"],...candidates];
      const ref=select(slot.name,options,matched.length===1?matched[0][0]:"");
      fields.set(String(slot.id),ref);
      form.append(label([slot.name,slot.semantic,slot.unit].filter(Boolean).join(" · "),ref));
    }
    for (const name of ["categories","relations"]) for (const text of source[name]) {
      const control=node("input");control.value=text;
      terms.push([name,text,control]);
      form.append(label((name==="categories"?"对象分类":"关系")+" · "+text,control));
    }
    submit.onclick=async()=>{
      const request={content_id:source.content_id,fields:{},categories:Object.create(null),relations:Object.create(null)};
      issue.textContent="";
      for (const [key,ref] of fields) {
        if (!ref.value) {ref.focus();issue.textContent="请选择目标属性。";return;}
        request.fields[key]=Number(ref.value);
      }
      for (const [key,original,input] of terms) {
        if (!input.value.trim()) {input.focus();issue.textContent="对应名称不能为空。";return;}
        request[key][original]=input.value.trim();
      }
      try {
        submit.disabled=choose.disabled=true;
        form.inert=true;
        const {graphics}=await creatorTool("agent",{op:"map_graphic",graphics:[request],
          proposal:{fields:designer.source.fields}},{signal});
        if (signal.aborted || !holder.isConnected) return;
        board.panels.push({type:"marks",title:source.title,graphics});
        designer.editor.render("panel:"+board.id+":"+(board.panels.length-1));
        designer.editor.box.dispatchEvent(new Event("input",{bubbles:true}));
      } catch (error) {if (!signal.aborted) issue.textContent=error.message;}
      finally {
        form.inert=false;
        submit.disabled=board.panels.length>=24;choose.disabled=false;
      }
    };
  };
  configure();
  submit.disabled=board.panels.length>=24;
  panel.append(label("场景版本",choose),form,row(submit),issue);
  holder.append(panel);
}
