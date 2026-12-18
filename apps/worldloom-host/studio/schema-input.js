import {parseProposal} from "./authoring-tools.js";

function add(parent,tag,text,cls) {
  const element=document.createElement(tag);
  if (text!==undefined) element.textContent=text;
  if (cls) element.className=cls;
  parent.append(element);
  return element;
}
function action(parent,title,click) {
  const control=add(parent,"button",title,"wl-text-btn");
  control.type="button";
  control.onclick=click;
  return control;
}
function code(parent,value) {
  const area=add(parent,"textarea",undefined,"mono");
  area.rows=4;
  area.value=value===undefined?"":JSON.stringify(value,null,2);
  area.spellcheck=false;
  return area;
}
function readJSON(area,title) {
  try {return parseProposal(area.value);}
  catch (error) {area.focus();throw Error(title+" · "+error.message);}
}
function simple(parent,title,schema,value,depth) {
  const type=schema.type;
  if ("const" in schema) {
    add(parent,"code",JSON.stringify(schema.const));
    return ()=>schema.const;
  }
  if (schema.enum?.length || type==="boolean") {
    const values=schema.enum||[true,false];
    const choice=add(parent,"select");
    choice.append(new Option("请选择",""));
    values.forEach((item,index)=>{
      const label=typeof item==="boolean"?(item?"是":"否"):typeof item==="string"?item:JSON.stringify(item);
      choice.append(new Option(label,String(index)));
      if (JSON.stringify(item)===JSON.stringify(value)) choice.value=String(index);
    });
    return ()=>{
      if (choice.value==="") {choice.focus();throw Error("请选择"+title+"。");}
      return values[Number(choice.value)];
    };
  }
  if (type==="null") {
    add(parent,"code","null");
    return ()=>null;
  }
  if (type==="string" || type==="integer" || type==="number") {
    const control=add(parent,type==="string" && (!schema.maxLength || schema.maxLength>140)?"textarea":"input");
    if (type!=="string") {
      control.type="number";
      control.step=String(schema.multipleOf??(type==="integer"?1:"any"));
      if (schema.minimum!=null) control.min=String(schema.minimum);
      if (schema.maximum!=null) control.max=String(schema.maximum);
    } else {
      if ("rows" in control) control.rows=2;
      if (schema.minLength!=null) control.minLength=schema.minLength;
      if (schema.maxLength!=null) control.maxLength=schema.maxLength;
    }
    control.setAttribute("aria-label",title);
    control.value=value??"";
    return ()=>{
      if (type==="string" && (control.value || !schema.minLength)) return control.value;
      if (!control.value || !control.reportValidity() || !Number.isFinite(control.valueAsNumber) ||
          (type==="integer" && !Number.isSafeInteger(control.valueAsNumber))) {
        control.focus();
        throw Error("请填写有效的"+title+"。");
      }
      return control.valueAsNumber;
    };
  }
  if (depth<8 && type==="object" && schema.properties && Object.keys(schema.properties).length) {
    const required=new Set(schema.required);
    const members=Object.entries(schema.properties).map(([name,shape])=>{
      const current=value && Object.hasOwn(value,name)?value[name]:shape.default;
      const field=add(parent,"div",undefined,"schema-member");
      const head=add(field,"label",undefined,"schema-caption");
      const optional=!required.has(name);
      const participate=optional?add(head,"input"):null;
      if (participate) {
        participate.type="checkbox";
        participate.checked=current!==undefined;
      }
      const line=shape.title||name;
      head.append(line+(shape.title?" · "+name:"")+(optional?" · 可选":""));
      if (shape.description) add(field,"small",shape.description);
      const box=add(field,"div",undefined,"schema-fields");
      const read=simple(box,line,shape,current,depth+1);
      if (participate) {
        participate.onchange=()=>{box.hidden=!participate.checked;};
        participate.onchange();
      }
      return {name,read,participate};
    });
    const extras=Object.fromEntries(Object.entries(value||{}).filter(([k])=>!Object.hasOwn(schema.properties,k)));
    let additional;
    if (schema.additionalProperties!==false) {
      const more=add(parent,"details");
      add(more,"summary","其他属性");
      additional=code(more,extras);
    }
    return ()=>{
      const result=Object.create(null);
      if (additional) {
        const extra=readJSON(additional,title);
        if (!extra || typeof extra!=="object" || Array.isArray(extra) ||
            Object.keys(extra).some(k=>Object.hasOwn(schema.properties,k))) throw Error("其他属性只能包含未列出的键。");
        Object.assign(result,extra);
      }
      for (const field of members)
        if (!field.participate || field.participate.checked) result[field.name]=field.read();
      return result;
    };
  }
  if (depth<8 && type==="array" && schema.items && typeof schema.items==="object" && !Array.isArray(schema.items)) {
    const group=add(parent,"div",undefined,"schema-fields"),rows=new Set();
    const push=seed=>{
      if (rows.size>=schema.maxItems) return;
      const row=add(group,"div",undefined,"schema-member");
      const read=simple(row,title,schema.items,seed,depth+1);
      rows.add(read);
      action(row,"移除这一项",()=>{row.remove();rows.delete(read);});
    };
    if (Array.isArray(value)) for (const entry of value) push(entry);
    action(parent,"＋ 加入一项",()=>push(schema.items.default));
    return ()=>{
      if (rows.size<(schema.minItems||0)) throw Error(title+" 至少需要 "+schema.minItems+" 项。");
      return Array.from(rows,read=>read());
    };
  }
  const raw=code(parent,value);
  return ()=>readJSON(raw,title);
}

export function schemaInput(parent,title,schema,initial) {
  const frame=add(parent,"div",undefined,"schema-fields");
  const heading=add(frame,"div",undefined,"compose-line");
  add(heading,"strong",title);
  if (schema.description) add(frame,"small",schema.description);
  const body=add(frame,"div",undefined,"schema-fields");
  let read=simple(body,title,schema,initial===undefined?schema.default:initial,0);
  const direct=add(frame,"details");
  add(direct,"summary","按 JSON 填写");
  const area=code(direct,initial);
  const label=add(direct,"label",undefined,"schema-caption");
  const enabled=add(label,"input");
  enabled.type="checkbox";
  label.append("使用下方内容");
  enabled.onchange=()=>{
    body.hidden=enabled.checked;
    area.disabled=!enabled.checked;
  };
  direct.append(area);
  enabled.onchange();
  action(direct,"取表单内容",()=>{
    try {
      area.value=JSON.stringify(read(),null,2);
      area.setCustomValidity("");
    } catch (error) {
      enabled.checked=false;
      enabled.onchange();
      notice.textContent=error.message;
    }
  });
  const notice=add(direct,"small","","input-error");
  action(direct,"转入表单",()=>{
    try {
      const value=readJSON(area,title);
      const draft=document.createDocumentFragment();
      const next=simple(draft,title,schema,value,0);
      body.replaceChildren(draft);
      read=next;
      enabled.checked=false;
      enabled.onchange();
      notice.textContent="";
      direct.open=false;
    } catch (error) {notice.textContent=error.message;}
  });
  return ()=>enabled.checked?readJSON(area,title):read();
}
