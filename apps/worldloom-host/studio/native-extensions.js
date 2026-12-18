const element=(tag,text,style)=>{
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (style) el.className=style;
  return el;
};
function button(title,action,cls="wl-text-btn") {
  const control=element("button",title,cls);
  control.type="button";
  control.addEventListener("click",action);
  return control;
}
const label=entry=>entry.id+" @ "+entry.version;

function resolve(rows,catalog) {
  const seen=new Map(),active=new Set(),services=new Map(),errors=new Set();
  const visit=entry=>{
    if (active.has(entry.id)) {
      errors.add("存在循环依赖 · "+label(entry));return;
    }
    const prior=seen.get(entry.id);
    if (prior && prior.version!==entry.version) errors.add("版本冲突 · "+label(prior)+" 与 "+label(entry));
    if (prior) return;
    const item=catalog.find(ext=>ext.id===entry.id && ext.version===entry.version);
    seen.set(entry.id,item||entry);
    if (!item) {errors.add("尚未安装 · "+label(entry));return;}
    active.add(item.id);
    for (const dependency of item.requires||[]) visit(dependency);
    active.delete(item.id);
    for (const table of [item.runtime,item.studio]) {
      for (const [kind,ids] of Object.entries(table||{})) for (const id of ids) {
        const name=kind+"/"+id;
        if (services.has(name)) errors.add("能力重复 · "+name);
        services.set(name,item.id);
      }
    }
  };
  for (const row of rows) visit(row);
  return {dependencies:[...seen.values()].filter(item=>!rows.some(row=>row.id===item.id)),services,errors};
}

export function extensionEditor(parent,proposal,profile,readers,catalog) {
  const locked=proposal.kind==="package";
  const rows=structuredClone((locked?profile:proposal)?.native_extensions||[]);
  if (locked && !rows.length) return;
  const box=element("details",null,"compose-group native-dependencies");
  const heading=element("summary"),content=element("div",null,"native-list");
  const actions=element("div",null,"native-toolbar");
  const status=element("p","","wl-hint");
  const refresh=button("刷新已安装扩展",async()=>{
    if (!catalog) return;
    refresh.disabled=true;
    try {
      await catalog.loadCatalog();
      if (box.isConnected) render();
    } finally {refresh.disabled=false;}
  });
  actions.append(refresh);
  box.append(heading,element("p",locked?"依赖由世界包清单指定。":"选择当前作品依赖的版本。扩展所需的其他组件由宿主一并加载。","wl-hint"),content,actions,status);
  parent.append(box);
  let changed=false;
  const apply=()=>{
    changed=true;
    render();
    box.dispatchEvent(new Event("input",{bubbles:true}));
  };
  const render=()=>{
    const available=catalog?.nativeExtensions||[];
    heading.textContent="原生扩展 · "+rows.length+" 项";
    content.replaceChildren();
    const {dependencies,errors}=resolve(rows,available);
    for (const entry of [...rows,...dependencies]) {
      const block=element("div",null,"native-release");
      const header=element("div",null,"native-toolbar");
      const choices=available.filter(row=>row.id===entry.id);
      const selected=choices.find(row=>row.version===entry.version);
      const direct=rows.includes(entry);
      header.append(element("strong",selected?.title||entry.id));
      if (!direct || locked) header.append(element("span",entry.version+(direct?"":" · 间接依赖"),"wl-hint"));
      else {
        const versions=element("select");
        versions.setAttribute("aria-label",entry.id+" 的版本");
        if (!selected) versions.add(new Option(entry.version+" · 未安装",entry.version));
        for (const row of choices) versions.add(new Option(row.version,row.version));
        versions.value=entry.version;
        versions.onchange=()=>{entry.version=versions.value;apply();};
        header.append(versions,button("移除",()=>{rows.splice(rows.indexOf(entry),1);apply();}));
      }
      block.append(header,element("code",entry.id));
      const capabilities=[];
      for (const data of [selected?.runtime,selected?.studio]) {
        for (const [kind,ids] of Object.entries(data||{}))
          capabilities.push(kind+" · "+ids.join("、"));
      }
      if (capabilities.length) {
        const details=element("details");
        details.append(element("summary","提供的能力"));
        for (const item of capabilities) details.append(element("p",item,"wl-hint"));
        block.append(details);
      }
      if (selected?.requires?.length)
        block.append(element("p","依赖 "+selected.requires.map(label).join("、"),"wl-hint"));
      content.append(block);
    }
    actions.replaceChildren(refresh);
    if (!locked) {
      const choices=available.filter(item=>!rows.some(row=>row.id===item.id));
      if (choices.length) {
        const picker=element("select");
        picker.setAttribute("aria-label","选择原生扩展");
        choices.forEach((row,index)=>picker.add(new Option((row.title?row.title+" · ":"")+label(row),String(index))));
        const insert=button("添加依赖",()=>{
          const {id,version}=choices[Number(picker.value)];
          rows.push({id,version});apply();
        },"btn");
        actions.prepend(picker,insert);
      }
    }
    status.hidden=!errors.size && !!available.length;
    status.className=errors.size?"form-error":"wl-hint";
    status.textContent=errors.size?[...errors].join("。"):"当前目录没有已安装的原生扩展。";
  };
  box.addEventListener("toggle",()=>{if (box.open) render();});
  render();
  if (!locked) readers.push(next=>{
    if (!changed) return;
    if (rows.length) next.native_extensions=structuredClone(rows);
    else delete next.native_extensions;
  });
}

// A library picker can display multiple versions of one provider. Keep only
// the implementation selected by the work's own dependency closure.
export function modelsForWork(library,definition,installed) {
  const {dependencies}=resolve(definition?.native_extensions||[],installed||[]);
  const selected=[...(definition?.native_extensions||[]),...dependencies];
  return (library||[]).filter(row=>!row.native_extensions?.length ||
    row.native_extensions.every(need=>selected.some(ext=>need.id===ext.id && need.version===ext.version)));
}
