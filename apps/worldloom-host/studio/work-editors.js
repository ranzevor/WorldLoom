const loaded=new Map(),pending=new Map();

async function loadEditor(id) {
  if (!/^[a-z][a-z0-9_.-]*@\d+\.\d+\.\d+$/.test(id)) throw Error("创作工具标识无效");
  const response=await fetch("/api/v1/editor-modules",{cache:"no-store"});
  if (!response.ok) throw Error("无法读取已安装的创作工具");
  const {editors}=await response.json();
  if (!editors.includes(id)) throw Error("缺少作品编辑器 "+id);
  const tools=await import("/editors/"+id+"/index.js");
  loaded.set(id,tools);
}

export async function prepareEditors(result) {
  const ids=new Set();
  for (const data of [result,result.initial,result.preview,result.projection,result.profile,result.result,result.result?.initial,result.result?.preview,result.result?.projection]) {
    const id=data?.spatial?.authoring?.editor??data?.authoring?.editor;
    if (id && !loaded.has(id)) ids.add(id);
  }
  for (const id of ids) {
    if (!pending.has(id)) pending.set(id,loadEditor(id).finally(()=>pending.delete(id)));
    await pending.get(id);
  }
}
export function packageEditor(authoring) {
  if (!authoring?.editor) return;
  const entry=loaded.get(authoring.editor);
  if (!entry) throw Error("缺少作品编辑器 "+authoring.editor);
  return entry;
}
