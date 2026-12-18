import {endpointForRole} from "./api.js";
import {apiGet,apiPost} from "./api.js";

const append=(parent,tag,text,css)=>{
  const el=document.createElement(tag);
  if (text!=null) el.textContent=text;
  if (css) el.className=css;
  parent.append(el);
  return el;
};
const button=(parent,title,fn)=>{
  const el=append(parent,"button",title,"wl-text-btn");
  el.type="button";el.onclick=fn;return el;
};
const field=(parent,title,tag="input")=>{
  const label=append(parent,"label",title);
  return append(label,tag);
};
const permissionName=key=>{
  const [area,op]=key.split(":");
  const target={capability:"能力",definition:"类型定义",draft:"作品",world:"世界",runtime:"实例",operation:"操作",
    model_task:"计算任务",model:"模型",budget:"预算",binding:"应用",audit:"记录",subscription:"订阅",policy:"采用策略",
    extension:"扩展",control:"控制权",task:"计划",connection:"世界连接",external:"外部系统",retention:"存档保留",
    lifecycle:"生命周期"}[area];
  const verb={query:"查询",read:"读取",manage:"管理",list:"查看目录",compile:"编译",register:"登记",create:"创建",
    edit:"编辑",validate:"校验",preview:"试运行",publish:"发行",migrate:"更新定义",action:"提交行动",interact:"参与",
    checkpoint:"建立存档",restore:"恢复",advance:"推进",deliver:"交付",recover:"补全执行",develop:"开发",build:"构建",
    test:"契约测试",request:"申请",claim:"领取",submit:"提交",review:"审阅",revoke_review:"撤回审阅",admin:"配置",
    adopt:"采用",input:"接收输入",execute:"执行外部请求"}[op];
  return target && verb?target+" · "+verb:key;
};

function atScope(rows,key) {
  return rows.filter(row=>(row.scope.instance?.id||"")===key);
}
function dateInput(utc) {
  if (!utc) return "";
  const instant=new Date(utc);
  return new Date(instant.valueOf()-instant.getTimezoneOffset()*60000).toISOString().slice(0,19);
}

export async function accessDesk(parent,signal) {
  const area=append(parent,"section",null,"tool-block member-editor");
  const heading=append(area,"div",null,"compose-line");
  append(heading,"h3","协作身份");
  const issued=append(area,"div",null,"tool-stack");
  const status=append(area,"output");
  status.setAttribute("aria-live","polite");
  const menu=append(area,"div",null,"tool-stack");
  const form=append(area,"form",null,"tool-stack");
  let directory,selected="",key="",job=0;
  const reload=async()=>{
    const current=++job;
    status.textContent="正在读取授权目录…";
    menu.replaceChildren();form.replaceChildren();
    try {
      const data=await apiGet("/api/v1/principals",{signal});
      if(signal.aborted || current!==job) return;
      directory=data;status.textContent="授权修订 "+directory.authority_revision;
      render();
    } catch(error) {
      if(!signal.aborted && current===job) status.textContent=error.message;
    }
  };
  const render=()=>{
    menu.replaceChildren();form.replaceChildren();
    const people=directory.principals;
    const picker=field(menu,"选择成员","select");
    picker.add(new Option("创建协作身份",""));
    for (const person of people) {
      const title=person.label===person.principal.subject?person.label:person.label+" · "+person.principal.subject;
      picker.add(new Option(title+(person.managed?"":" · 工作台内置"),person.principal.subject));
    }
    const member=people.find(person=>person.principal.subject===selected);
    picker.value=member?selected:"";
    picker.onchange=()=>{selected=picker.value;key="";render();};
    const summary=append(menu,"div",null,"member-summary");
    const grants=member?.grants||[];
    if (member) {
      const keys=new Set(grants.map(g=>g.scope.instance?.id||""));
      for (const id of keys) {
        const held=atScope(grants,id);
        const record=append(summary,"details");
        append(record,"summary",(id||"整个项目")+" · "+held.length+" 项权限");
        for (const grant of held) {
          const expires=grant.expires_at?" · 至 "+new Date(grant.expires_at).toLocaleString():"";
          append(record,"p",permissionName(grant.action)+expires,"wl-hint");
        }
      }
      if (!keys.size) append(summary,"p","当前没有有效授权。","wl-hint");
      if (!member.managed) return;
    }
    const box=append(form,"fieldset",null,"tool-stack");
    const subject=field(box,"主体标识");
    Object.assign(subject,{required:true,maxLength:96,value:member?.principal.subject||"",readOnly:!!member,autocomplete:"off"});
    subject.placeholder="英文字母、数字、点、下划线或短横线";
    const label=member?null:field(box,"显示名称");
    if (label) label.maxLength=160;
    const role=field(box,"职责","select");
    for (const duty of directory.roles) role.add(new Option(duty.title,duty.id));
    if (member) {role.value=member.role;role.disabled=true;}
    const purpose=append(box,"p",null,"wl-hint");
    const address=append(box,"div",null,"creation-address");
    const path=append(address,"input",null,"mono");
    path.readOnly=true;path.setAttribute("aria-label","该职责的 MCP 地址");path.onclick=()=>path.select();
    const copyAddress=button(address,"复制地址",async()=>{
      try {await navigator.clipboard.writeText(path.value);copyAddress.textContent="已复制";}
      catch {path.select();copyAddress.textContent="请选择并复制";}
    });
    const scope=field(box,"生效范围","select");
    scope.add(new Option("整个项目与所有实例",""));
    const available=new Set([""]);
    for (const item of directory.instances) {
      scope.add(new Option(item.title+" · "+item.world_key,item.world_key));
      available.add(item.world_key);
    }
    for (const grant of grants) {
      const id=grant.scope.instance?.id;
      if (id && !available.has(id)) {scope.add(new Option(id+" · 仅可收回",id));available.add(id);}
    }
    scope.value=available.has(key)?key:"";
    const hint=append(box,"p",null,"wl-hint");
    const expiry=field(box,"到期时间 · 本地时区，留空长期有效");
    expiry.type="datetime-local";expiry.step="1";
    const shortcuts=append(box,"div",null,"compose-line");
    const choices=append(box,"div",null,"member-options");
    const controls=append(box,"div",null,"compose-line");
    const save=append(controls,"button",member?"更新此范围权限":"创建并签发凭证","wl-primary");
    save.type="submit";
    const redraw=()=>{
      const duty=directory.roles.find(item=>item.id===role.value);
      if (!duty) return;
      const active=atScope(grants,scope.value);
      purpose.textContent=duty.purpose;
      const endpoint=endpointForRole(duty.id);
      address.hidden=!endpoint;
      if (endpoint) {
        path.value=new URL(endpoint,location.origin).href;
        if (copyAddress) copyAddress.textContent="复制地址";
      }
      key=scope.value;
      expiry.value=dateInput(active[0]?.expires_at);
      const inherited=key?atScope(grants,""):[];
      hint.textContent=key?"仅修改该实例的直接授权。项目继承权限 "+inherited.length+" 项。":
        "项目范围包含所有分支。单独授予实例的权限可在对应实例下修改。";
      shortcuts.replaceChildren();choices.replaceChildren();
      button(shortcuts,"选择职责内全部权限",()=>{for(const c of choices.querySelectorAll("input")) c.checked=true;});
      button(shortcuts,"清空本范围",()=>{for(const c of choices.querySelectorAll("input")) c.checked=false;});
      for (const action of duty.permissions) {
        const line=append(choices,"label");
        const check=append(line,"input");
        check.type="checkbox";check.value=action;check.checked=active.some(g=>g.action===action);
        const copy=append(line,"span",permissionName(action));
        append(copy,"small",action+(inherited.some(g=>g.action===action)?" · 项目已授予":""),"mono");
      }
    };
    scope.onchange=role.onchange=redraw;
    redraw();
    form.onsubmit=async event=>{
      event.preventDefault();
      if (box.disabled || !form.reportValidity()) return;
      const actions=Array.from(choices.querySelectorAll("input:checked"),el=>el.value);
      if (!actions.length && !member) {status.textContent="请至少选择一项权限。";return;}
      const expires_at=expiry.value?new Date(expiry.value).toISOString().replace(/\.\d{3}Z$/,"Z"):undefined;
      if (expires_at && new Date(expires_at)<=new Date()) {status.textContent="请选择未来的到期时间。";return;}
      const request={subject:subject.value.trim(),role:role.value,label:label?.value.trim(),actions,expires_at,
        expected_revision:directory.authority_revision,area:key?"instance":"project",world_key:key||undefined};
      const summaryText=(key?"实例 "+key:"整个项目")+" · "+actions.length+" 项权限";
      if (!confirm((member?"替换":"授予")+"「"+request.subject+"」在所选范围的直接权限？\n"+summaryText)) return;
      const current=++job;
      box.disabled=picker.disabled=refresh.disabled=true;
      try {
        const result=await apiPost("/api/v1/auth/"+(member?"grants":"principals"),request,{signal});
        if (current!==job || signal.aborted) return;
        selected=result.principal.subject;
        if (result.token) {
          issued.replaceChildren();
          append(issued,"strong","已签发 · "+selected);
          append(issued,"p","接入凭证仅在此显示一次。关闭后可在成员目录管理授权。","wl-hint");
          const value=field(issued,"凭证");
          value.type="password";value.readOnly=true;value.autocomplete="off";value.value=result.token;
          const tools=append(issued,"div",null,"compose-line");
          button(tools,"显示或隐藏",()=>value.type=value.type==="text"?"password":"text");
          const copy=button(tools,"复制凭证",async()=>{
            try {await navigator.clipboard.writeText(value.value);copy.textContent="已复制";}
            catch {value.type="text";value.select();copy.textContent="请复制选中内容";}
          });
          button(tools,"关闭",()=>{value.value="";issued.replaceChildren();});
          signal.addEventListener("abort",()=>{value.value="";issued.replaceChildren();},{once:true});
        }
        await reload();
      } catch(error) {
        if (current===job && !signal.aborted) status.textContent=error.message;
      } finally {box.disabled=picker.disabled=refresh.disabled=false;}
    };
  };
  const refresh=button(heading,"刷新",reload);
  await reload();
}
