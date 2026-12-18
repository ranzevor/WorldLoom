import {creatorTool} from "./api.js";
import {requestID} from "./authoring-tools.js";

const submit=body=>creatorTool("agent",body);
const statuses={personal:"个人创作",assigned:"待处理",awaiting_author:"等待作者回复",review:"等待接手",returned:"请修改",
  withdrawn:"已撤回提议",accepted:"已接手"};
const messages={brief:"发起需求",revise_brief:"修改需求",comment:"回复",accepted:"接手提议",returned:"退回提议",withdrawn:"撤回提议"};

function add(parent,tag,text,cls) {
  const node=document.createElement(tag);
  if (text!==undefined) node.textContent=text;
  if (cls) node.className=cls;
  parent.append(node);
  return node;
}
function button(parent,title,fn,style="btn") {
  const control=add(parent,"button",title,style);
  control.type="button";
  control.onclick=fn;
  return control;
}
function field(parent,title,multi=false) {
  const control=add(add(parent,"label",title),multi?"textarea":"input");
  if (multi) control.rows=4;
  return control;
}
function options(select,items,active) {
  select.replaceChildren(...items.map(([id,title])=>new Option(title,id)));
  if (items.some(([id])=>id===active)) select.value=active;
}

export class BriefBoard {
  constructor(owner,parent) {
    this.owner=owner;
    this.frame=add(parent,"details",undefined,"agent-correspondence");
    this.heading=add(this.frame,"summary","创作对话");
    const root=add(this.frame,"div",undefined,"agent-item");
    this.pick=add(root,"select");
    this.pick.setAttribute("aria-label","选择创作需求");
    this.pick.onchange=()=>{
      if (!this.leave()) {this.pick.value=this.active?.brief_id||"";return;}
      this.run(()=>this.show(this.pick.value,true));
    };
    this.info=add(root,"small","");
    this.history=add(root,"ol",undefined,"brief-history");
    this.history.setAttribute("aria-label","作者与受托方的对话");
    this.assignment=add(root,"div",undefined,"brief-details");
    this.title=field(this.assignment,"主题");
    this.title.maxLength=128;
    this.person=add(add(this.assignment,"label","协作身份"),"select");
    this.goals=add(add(this.assignment,"label","结构化目标"),"select");
    this.origin=add(add(this.assignment,"label","基于"),"select");
    options(this.origin,[["active","当前作品或分支"],["new","独立新作品"]],"active");
    this.scope=add(this.assignment,"small","");
    this.selected=add(this.assignment,"div",undefined,"brief-selection");
    this.object=add(add(this.selected,"label","附上画布选区"),"input");
    this.object.type="checkbox";
    this.origin.onchange=()=>this.selection();
    this.text=field(root,"描述世界、修改要求或回复",true);
    this.text.maxLength=16384;
    this.text.placeholder="写下希望世界发生的变化、保持不变的内容和需要你决定的地方。";
    this.commands=add(root,"div",undefined,"compose-line");
    this.status=add(root,"output","");
    this.status.setAttribute("role","status");
    this.frame.ontoggle=()=>{if (this.frame.open) this.load();};
    this.sending=false;
    this.pending=null;
    this.records=[];
  }

  reset() {
    this.loadKey=this.showKey=this.active=this.pending=this.planning=null;
    this.records=[];
    this.editing=false;
    this.text.value=this.title.value="";
    this.pick.replaceChildren();
    this.commands.replaceChildren();
    this.history.replaceChildren();
    this.heading.textContent="创作对话";
    this.object.checked=false;
    this.info.textContent=this.status.textContent="";
    this.frame.open=false;
  }

  get dirty() {return Boolean(this.pending || this.text.value.trim() || (!this.assignment.hidden && this.title.value.trim()));}
  leave() {return !this.dirty || window.confirm("放弃尚未发送的需求或回复？");}
  message(text,bad=false) {this.status.textContent=text;this.status.className=bad?"input-error":"";}
  async run(fn) {
    if (this.sending) return;
    this.sending=true;
    this.frame.inert=true;
    try {this.message("");await fn();}
    catch (error) {this.message(error.message,true);}
    finally {this.sending=false;this.frame.inert=false;}
  }

  async load(preferred,clear=false) {
    const key=this.loadKey={};
    try {
      const replies=[];
      let page,cursor;
      do {
        page=await submit({op:"briefs",...(cursor?{cursor}:{})});
        if (key!==this.loadKey) return;
        replies.push(...page.briefs);
        cursor=page.next_cursor;
      } while (cursor);
      this.records=replies.sort((a,b)=>b.updated_at.localeCompare(a.updated_at));
      const {assignees}=page;
      this.canCreate=page.can_create;
      this.assignees=assignees;
      this.heading.textContent="创作对话"+(replies.length?" · "+replies.length:"");
      const selected=preferred??(this.pick.value || (this.pick.options.length || this.dirty?"":replies[0]?.brief_id));
      options(this.pick,[...(this.canCreate?[["","＋ 新需求"]]:[]),
        ...replies.map(row=>[row.brief_id,row.title+" · "+(statuses[row.status]||row.status)])],selected);
      if (!this.frame.open && preferred===undefined) return;
      const current=this.records.find(s=>s.brief_id===this.pick.value);
      if (!clear && this.active && this.active.brief_id===current?.brief_id && current.revision===this.active.revision) return;
      if (!clear && this.dirty && this.active?.brief_id!==current?.brief_id) {
        this.message("对话有变化，发送前请先更新。",true);return;
      }
      await this.show(this.pick.value,clear);
    } catch (error) {if (this.loadKey===key) this.message(error.message,true);}
  }

  selection() {
    const doc=this.owner.surface.document;
    const bound=doc?.sourceKind==="instance";
    const current=this.origin.value==="active";
    const id=this.owner.selection;
    const proposal=(bound?this.owner.loaded:doc?.result)?.proposal;
    const who=bound?doc.doc?.entities?.find(e=>String(e.id)===String(id)):
      proposal?.entities?.[Number(id)-1]||proposal?.population?.flatMap(change=>change.roster||[]).find(e=>String(e.id)===String(id));
    this.selected.hidden=!current || !who;
    this.scope.textContent=!current?"从新作品的对象表或完整定义开始。":
      (bound?doc.key:doc?.draft?doc.result?.proposal?.title+" · r"+doc.draft.revision:"保存作品后可引用当前修订。")+
      (who?" · "+who.name+(who.generated?" · 运行时观察":""):"");
  }

  source() {
    if (this.origin.value==="new") return {};
    const doc=this.owner.surface.document;
    if (!doc || this.owner.blocked) throw Error("请先完成编辑并打开目标作品。");
    const choice={};
    if (doc.sourceKind==="instance") {
      choice.world_key=doc.key;
      if (this.owner.loaded?.definition_id) choice.base_id=this.owner.loaded.definition_id;
    } else {
      if (!doc.clean || doc.pending || doc.conflict) throw Error("请先保存作品，或选择独立新作品。");
      choice.draft_id=doc.draft.resource.id;
      choice.expected_revision=String(doc.draft.revision);
    }
    if (!this.selected.hidden && this.object.checked) choice.selection=[String(this.owner.selection)];
    return choice;
  }

  async show(id,clear=false) {
    const key=this.showKey={};
    const answer=id?await submit({op:"read_brief",brief_id:id}):null;
    if (this.showKey!==key) return;
    const brief=this.active=answer?.brief;
    this.owned=answer?.owned;
    if (clear) {
      this.text.value=this.title.value="";
      this.pending=null;
      this.planning=null;
      this.owner.clearPlan();
      this.editing=false;
    }
    this.pick.value=id||"";
    this.history.replaceChildren();
    this.history.hidden=!brief;
    if (brief) {
      const summary=[brief.personal?"个人需求":brief.owner+" → "+brief.assignee,brief.source_title||"独立新作品",brief.source.world_key,
        ...(brief.selection||[]).map(item=>item.name+(item.observed?" · t "+item.world_time+" · r"+item.runtime_revision+(item.pool?" · "+item.pool:""):"")),statuses[brief.status],"r"+brief.revision];
      this.info.textContent=summary.filter(Boolean).join(" · ");
      for (const msg of brief.messages) {
        const line=add(this.history,"li");
        add(line,"small",msg.sender+" · "+(messages[msg.kind]||msg.kind)+" · "+new Date(msg.at).toLocaleString());
        if (msg.text) add(line,"p",msg.text);
      }
      if (brief.requirements) {
        const panel=add(add(this.history,"li"),"details");
        add(panel,"summary","结构化目标 · "+Object.keys(brief.requirements).length+" 项");
        add(panel,"pre",JSON.stringify(brief.requirements,null,2));
      }
      this.history.scrollTop=this.history.scrollHeight;
    } else this.info.textContent=this.canCreate?
      "需求原文用于创作沟通。内置 Agent 使用附上的结构化目标规划。":"当前没有分配给你的需求。";
    if (this.planning && this.planning.revision!==brief?.revision) this.planning=null;
    this.draw();
  }

  draw() {
    const brief=this.active;
    const create=!brief && this.canCreate;
    const editing=Boolean(create || this.editing);
    this.assignment.hidden=!editing;
    this.commands.replaceChildren();
    if (editing) {
      options(this.person,[["","个人创作 · 仅自己可见"],...(this.assignees||[]).map(person=>[person,person])],
        brief&&!brief.personal?brief.assignee:"");
      options(this.goals,[["keep",brief?.requirements?"保留已有目标":"仅保存原文和选区"],
        ["task","附上当前结构化任务"],["plan","附上已规划的目标"],
        ...(brief?.requirements?[["clear","移除已有目标"]]:[])],"keep");
      if (!this.owner.surface.document?.result && this.owner.surface.document?.sourceKind!=="instance") this.origin.value="new";
      this.selection();
    }
    const pending=!!brief?.offer_id;
    const ended=brief?.status==="accepted";
    this.text.parentElement.hidden=!(editing || brief && !pending && !ended);
    const action=(label,fn,primary=false)=>button(this.commands,label,()=>this.run(fn),primary?"btn btn-primary":"btn");
    if (!this.text.parentElement.hidden)
      action(editing?(brief?"更新需求":"保存需求"):brief.personal?"添加说明":"发送回复",()=>this.send(editing?(brief?"revise_brief":"brief"):"comment"),true);
    if (brief && !pending && this.owned) {
      if (this.editing) action("取消修改",()=>{
        this.editing=false;
        this.text.value="";
        this.draw();
      });
      else {
        action("更新来源或要求",()=>{
          if (!this.leave()) return;
          this.editing=true;
          this.title.value=brief.title;
          this.text.value=brief.intent;
          this.origin.value=brief.base_id?"active":"new";
          this.object.checked=false;
          this.draw();
        });
        action("删除对话",()=>{
          if (window.confirm("删除此需求和对话内容？不会改动已接手的作品。")) return this.send("close_brief");
        });
      }
    }
    if (brief && !pending && !ended && !this.editing && (brief.personal || !this.owned)) {
      if (brief.requirements) {
        action("载入目标",()=>{
          const current=document.getElementById("agent-task");
          if (current.value.trim() && !window.confirm("用保存的目标替换正在编辑的结构化任务？")) return;
          this.planning=brief;
          current.value=JSON.stringify(brief.requirements,null,2);
          current.dispatchEvent(new Event("input",{bubbles:true}));
          this.draw();
          this.message("已载入目标。修改后可重新规划。");
        });
        action("按保存的目标规划",async()=>{
          if (this.owner.job || this.owner.blocked) throw Error("请先完成当前编辑。");
          if (brief.source.draft_id && this.owner.doc?.draft?.resource?.id!==brief.source.draft_id)
            throw Error("请先打开关联作品 "+brief.source_title+"。");
          this.planning=brief;
          this.draw();
          await this.owner.plan({...structuredClone(brief.requirements),use_requirements:true});
        },true);
      }
      action(this.planning?"解除关联":"关联当前规划",()=>{
        this.planning=this.planning?null:brief;
        this.owner.clearPlan();
        this.draw();
        this.message(this.planning?(brief.personal?"规划将沿用此需求的作品和选区。":"规划结果可提交给需求作者。"):"已解除规划关联。");
      });
    }
    if (pending) {
      const link=()=>this.owner.offers?.find(offer=>offer.offer_id===brief.offer_id);
      if (this.owned) action("查看提议",async()=>{
        if (!link()) await this.owner.refresh();
        if (link()) await this.owner.inspect(link());
      },true);
      else action("撤回提议",async()=>{
        const {offer}=await submit({op:"inspect",offer_id:brief.offer_id});
        await submit({op:"withdraw",offer_id:brief.offer_id,plan_id:offer.plan_id});
        await this.owner.refresh();
      });
    }
    action("更新对话",()=>this.load(brief?.brief_id));
  }

  async send(op) {
    const current=this.active;
    const body={op};
    if (current) Object.assign(body,{brief_id:current.brief_id,expected_brief_revision:current.revision});
    if (op!=="close_brief") {
      body.intent=this.text.value.trim();
      if (!body.intent) throw Error("请输入需求或回复。");
    }
    if (op==="brief" || op==="revise_brief") {
      body.title=this.title.value.trim();
      if (this.person.value) body.assignee=this.person.value;
      else body.personal=true;
      if (!body.title) throw Error("请填写主题。");
      if (current && body.assignee && current.assignee!==body.assignee &&
          !window.confirm("改派后，新协作身份将能阅读已有的对话和附带目标。确认改派？")) return;
      Object.assign(body,this.source());
      if (this.goals.value==="clear") body.clear_requirements=true;
      if (this.goals.value==="task" || this.goals.value==="plan") {
        const task=this.goals.value==="plan"?this.owner.result?.request:
          JSON.parse(document.getElementById("agent-task").value.trim()||"{}");
        if (!task || Array.isArray(task) || typeof task!=="object") throw Error("请先填写任务或完成规划。");
        if (body.world_key && task.world_key && task.world_key!==body.world_key ||
            body.draft_id && task.draft_id && task.draft_id!==body.draft_id)
          throw Error("目标所属作品与所选来源不一致。");
        let attached=false;
        for (const key of ["seed","proposal","edits","type_bindings","goals","transitions","pairings","model_specs",
          "constraints","semantic_specs","tune","monitor","variants","variant","compare_models","graphics","graphs","steps","measure","rehearsals"]) {
          if (key==="proposal" && (body.world_key || body.draft_id) && this.goals.value==="plan") continue;
          if (Object.hasOwn(task,key)) {body[key]=task[key];if (key!=="steps") attached=true;}
        }
        if (!attached) throw Error("任务中还没有可保存的结构化目标。");
      }
    }
    const key=JSON.stringify(body);
    if (this.pending?.key!==key) this.pending={key,request_id:requestID()};
    const sent=await submit({...body,request_id:this.pending.request_id});
    this.pending=null;
    this.editing=false;
    await this.load(sent.brief?.brief_id||"",true);
    this.message(op==="close_brief"?"已删除对话。":"已提交。");
  }

  attach(request) {
    const brief=this.planning;
    if (!brief) return;
    if (brief.source.world_key && brief.source.world_key!==this.owner.doc?.key)
      throw Error("请先打开需求指定的世界分支。");
    if (brief.source.draft_id && brief.personal && this.owner.doc?.draft?.resource?.id!==brief.source.draft_id)
      throw Error("请先打开需求关联的作品。");
    if (!request.intent) request.intent=brief.intent;
    if (brief.base_id && (request.seed || request.proposal)) throw Error("这项需求需要在指定开局上提交编辑。");
    Object.assign(request,{brief_id:brief.brief_id,expected_brief_revision:brief.revision});
    for (const key of ["world_key","draft_id","expected_revision"]) if (brief.source[key]) request[key]=brief.source[key];
    if (brief.base_id) request.base_id=brief.base_id;
  }

  async offer(pending) {
    if (!pending?.request.brief_id || this.sending) return;
    const id=pending.offerRequest??=requestID();
    await this.run(async()=>{
      let reply;
      try {reply=await submit({...pending.request,op:"offer",plan_id:pending.result.plan_id,request_id:id});}
      catch(error) {
        if (error.name!=="AbortError") await this.owner.readReceipt("request_id",id);
        throw error;
      }
      this.owner.showReceipt(reply);
      this.planning=null;
      this.owner.clearPlan();
      this.owner.notice(reply.closed?"这份提议已处理，决定见回执。":"已将「"+reply.offer.title+"」交给发起作者。");
      await this.owner.refresh();
    });
  }
}
