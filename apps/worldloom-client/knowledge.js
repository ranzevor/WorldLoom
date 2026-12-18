const name={
  observed:"亲历",reported:"转述",asserted:"声称",expired:"过期",disputed:"存在分歧",unknown:"未知",
  superseded:"已被后续观察取代",supports:"支持",opposes:"不同"
};
const add=(p,tag,text,cls)=>{
  const el=document.createElement(tag);
  if (cls) el.className=cls;
  if (text!=null) el.textContent=text;
  p.append(el);
  return el;
};
const button=(p,title,fn)=>{
  const b=add(p,"button",title,"bare");
  b.type="button";
  b.onclick=fn;return b;
};
const input=(p,title,items)=>{
  const label=add(p,"label",title);
  const field=add(label,items?"select":"input");
  if(items)for(const [id,text] of items)field.add(new Option(text,id));
  return field;
};
const confidence=v=>typeof v==="number"?new Intl.NumberFormat("zh-CN",{style:"percent",maximumFractionDigits:2}).format(v):"";
const claim=v=>typeof v==="boolean"?v?"开启":"关闭":String(v);

export function renderKnowledge(root,cognition) {
  for (const memo of cognition.memories||[]) {
    const event=add(root,"article");
    add(event,"small","t "+memo.time+" · 行动 "+memo.rule_id);
    if (memo.channel) {
      add(event,"strong",memo.title+" · "+memo.from_role+" · r"+memo.revision);
      event.dataset.channel=memo.channel;
      if (memo.reply_rule_id) add(event,"small","回应行动 #"+memo.reply_rule_id+
        (memo.reply_revision?" · 已于 r"+memo.reply_revision+" 回应":" · 待回应"));
    }
    add(event,"p",memo.summary);
  }
  for (const item of cognition.observations||[]) {
    const card=add(root,"article");card.dataset.state=item.status;
    add(card,"small",[name[item.status],confidence(item.confidence),"t "+item.observed_time,
      item.valid_through!=null?"有效至 "+item.valid_through:""].filter(Boolean).join(" · "));
    add(card,"strong",item.subject+" · "+item.field+(Object.hasOwn(item,"claim")?" = "+claim(item.claim):""));
    add(card,"small","对象 "+item.subject_id+" · 属性 "+item.field_id);
    if (!item.sources?.length) continue;
    const refs=add(card,"details");
    add(refs,"summary",item.sources.length+" 条来源 · "+item.supporting+" 条支持 · "+item.opposing+" 条不同");
    if (item.opposing>0) refs.open=true;
    for (const source of item.sources) {
      const row=add(refs,"div",null,"bp-evidence-source");
      add(row,"b",(source.direct?"亲自观察":(source.asserted?"声称 · ":"")+(source.title || source.channel))+" · "+claim(source.claim));
      add(row,"small",[name[source.standing],"置信度 "+confidence(source.confidence),(source.asserted?"声称者 ":"观察者 ")+(source.origin_role||source.origin),
        source.direct?"":"传递者 "+source.speaker+" · "+source.hops+" 次转述"].filter(Boolean).join(" · "));
      add(row,"small","t "+source.observed_time+(source.asserted?" 声称 · r":" 观察 · r")+source.revision+"　t "+source.received_time+" 接收 · r"+source.received_revision);
    }
  }
  if (!root.childElementCount) add(root,"p","这个范围内没有可回忆的信息。","bp-hint");
}

export class MemoryPanel {
  constructor(details,reader,signal) {
    this.details=details;this.reader=reader;
    this.area=details.querySelector("div");
    const form=add(this.area,"form");
    const controls=add(form,"div",null,"bp-memory-search");
    this.type=input(controls,"记录",[["","全部"],["observations","观察"],["events","经历"],["messages","对白"]]);
    this.state=input(controls,"来源状态",[["","不限"],...["observed","reported","asserted","disputed","expired","unknown"].map(key=>[key,name[key]])]);
    const filters=add(form,"details");
    add(filters,"summary","限定范围");
    const extra=add(filters,"div",null,"bp-memory-search");
    this.filters={};
    for(const [key,title] of [["subject_id","对象编号"],["field_id","属性编号"],["rule_id","行动编号"],
      ["channel","通道标识"],["since","从时刻"],["until","到时刻"]]) {
      const el=this.filters[key]=input(extra,title);
      if (key!=="channel") {el.inputMode="numeric";el.pattern=["since","until"].includes(key)?"-?[0-9]+":"[0-9]+";}
    }
    form.onsubmit=event=>{event.preventDefault();this.refresh();};
    add(form,"button","读取当前记忆").type="submit";
    this.back=button(form,"清除筛选",()=>{form.reset();this.refresh();});
    this.status=add(this.area,"output");this.status.setAttribute("aria-live","polite");
    this.content=add(this.area,"div",null,"bp-memory-list");
    this.next=button(this.area,"继续读取",()=>this.refresh(this.cursor));
    this.next.hidden=true;
    this.form=form;
    const changed=()=>{
      this.job?.abort();this.job=null;this.cursor=null;
      this.next.hidden=true;
      this.status.textContent="筛选已变化，点击读取当前记忆。";
    };
    form.oninput=changed;
    details.ontoggle=()=>{if (details.open && this.role && !this.job) this.refresh();};
    signal.addEventListener("abort",()=>this.reset(),{once:true});
  }
  reset() {
    this.job?.abort();this.job=null;this.cursor=null;this.role=null;
    this.details.hidden=true;this.details.open=false;this.form.reset();
    this.next.hidden=true;this.status.textContent="";
    this.content.replaceChildren();
  }
  update(view,role,mode="") {
    if (!view?.cognition || !role || role!==view.cognition.role_id) {this.reset();return;}
    if (this.role!==role || this.mode!==mode) {
      this.reset();
      this.role=role;this.mode=mode;
      this.details.hidden=false;
      this.summary=view.cognition;
      this.stamp=view.revision;
      renderKnowledge(this.content,view.cognition);
    }
    this.latest=view.revision;
    if (this.latest!==this.stamp && this.details.open && !this.job) {
      this.next.hidden=true;
      this.status.textContent="显示的是修订 "+this.stamp+"，可重新读取最新记忆。";
    }
  }
  async refresh(cursor) {
    if (!this.role) return;
    this.job?.abort();
    const job=this.job=new AbortController();
    const query={limit:16};
    if (this.type.value) query.section=this.type.value;
    if (this.state.value) query.status=this.state.value;
    for (const [key,field] of Object.entries(this.filters)) if (field.value.trim()) query[key]=field.value.trim();
    if (cursor) query.cursor=cursor;
    this.next.hidden=true;this.status.textContent="正在回忆…";
    try {
      const result=await this.reader({role_id:this.role,...(this.mode?{mode:this.mode}:{}),query},job.signal);
      if (job!==this.job || result.cognition?.role_id!==this.role) return;
      const memory=result.cognition;
      if (!cursor) this.content.replaceChildren();
      renderKnowledge(this.content,memory);
      this.stamp=result.revision;
      this.status.textContent="t "+result.world_time+" · r"+this.stamp+" · 已读 "+this.content.childElementCount+" / "+memory.total;
      if (!memory.total) this.status.textContent="t "+result.world_time+" · r"+this.stamp+" · 没有记录";
      this.cursor=memory.next_cursor;this.next.hidden=!this.cursor;
    } catch (error) {
      if (this.job===job) this.status.textContent=error.message;
    } finally {if (this.job===job) this.job=null;}
  }
}
