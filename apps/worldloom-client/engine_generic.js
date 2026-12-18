import {playView} from "./work-surface.js";
import {ObservationBrowser,expandTargets} from "./observation.js";
import {MemoryPanel} from "./knowledge.js";
import { ActionPanel, RolePicker, roleTitle } from "./blueprint-actions.js";
import { BlueprintScene } from "./blueprint-scene.js";
import { BlueprintAgent } from "./blueprint-agent.js";
import { mountBlueprint } from "./blueprint-view.js";
import { FrameType, unwrapWlstFrame, decodeServerHello } from "./stream-wire.js";

export const stylesheet = new URL("./blueprint.css", import.meta.url);
export function createGame(context) {
  mountBlueprint();
  return new BlueprintGame(context);
}

const $ = id => document.getElementById(id);

// Blueprint worlds expose named roles and actions. WLST is only a change
// signal here. Field numbers and entity bindings belong to the projection.
class BlueprintGame {
  constructor({player,manifest,title,signal,toast}) {
    this.player = player;
    this.signal = signal;
    this.toast = toast;
    this.agent = new BlueprintAgent(this);
    this.key = manifest.world_key;
    this.surface=playView(this,$("bp-surfaces"));
    this.memory=new MemoryPanel($("bp-cognition"),(args,signal)=>this.agent.observe("recall",args,signal),signal);
    this.revision = manifest.revision || 0;
    this.title = player.library ? "" : title;
    this.subscription = {viewRadiusXz:0,viewRadiusY:0,capabilityFlags:0};
    this.initial = true;
    this.online = false;
    this.pending = false;
    this.switching = false;
    this.scene = new BlueprintScene(id => {
      if (this.agent.open) this.agent.pickBlueprintTarget(id);
      else this.moves.pickTarget(id);
    },signal,toast,(query,signal)=>this.agent.observe("sample",{query,expected_revision:this.view.revision,
      ...(this.view.player?{role_id:this.view.player.role_id}:{})},signal),(...input)=>this.chooseAction(...input));
    this.range=new ObservationBrowser($("bp-range"),()=>{
      if (this.pending || this.disposed) return;
      this.loading=null;
      this.refresh();
    },()=>this.scene.selected);
    this.scene.followLink=id=>this.range.object(id);
    this.moves = new ActionPanel($("blueprint-actions"),
      action => this.run("act",{role_id:this.view.player.role_id,...action}),
      id => this.scene.select(id,true),
      () => this.targeting());
    this.moves.findTargets=rule=>this.range.target(rule);
    this.roles = new RolePicker($("bp-role-picker"),"blueprint",
      role_id => this.run("join",{role_id}),role_id => this.run("leave",{role_id}));
    $("btn-bp-refresh").onclick = () => this.refresh();
    $("btn-bp-switch").onclick = () => {
      this.switching = !this.switching;
      this.controls();
    };
    $("bp-title").textContent = this.title || manifest.title || manifest.display_name || "当前世界";
    $("bp-status").textContent = "正在进入世界…";
  }

  start() { return this.refresh(); }

  targeting() {
    const hidden = this.agent.open || this.switching || this.agent.controlling || this.view?.takeover;
    this.scene.targeting(hidden ? null : this.moves.choice);
  }

  agentViewChanged() {
    this.targeting();
    if (matchMedia("(max-width:800px)").matches) $("generic-stage").scrollTop = 0;
  }

  offline() {
    this.online = false;
    clearTimeout(this.timer);
    this.controls();
  }

  schedule(delay = 5000) {
    if (this.disposed || !this.online) return;
    clearTimeout(this.timer);
    this.timer = setTimeout(() => this.refresh(),delay);
  }

  decode(bytes) {
    const {frameType,reader} = unwrapWlstFrame(bytes);
    if (frameType === FrameType.SERVER_HELLO) return decodeServerHello(reader);
    if (frameType === FrameType.ENTITY_DELTA_BATCH)
      return {type:frameType,worldRevision:reader.readVarU64().toString()};
    return null;
  }

  frame(message) {
    this.revision = message.worldRevision;
    if (message.type === FrameType.SERVER_HELLO) {
      this.online = true;
      this.schedule(0);
      this.controls();
      return "hello-applied";
    }
    if (message.worldRevision !== this.view?.revision && !this.dirty) {
      this.dirty = true;
      this.schedule(200);
    }
    return "rev-"+message.worldRevision;
  }

  afterAgent(result, op) {
    // The companion can see different objects. Keep its projection out of the
    // player's scene and refresh the participant's view after every action.
    if (op === "act") {
      const publicNames=new Set(this.view.fields.filter(f=>f.visibility==="public").map(f=>f.name));
      const changes=(result.changes||[]).filter(change=>publicNames.has(change.field) ||
        (result.takeover && String(change.entity_id)===String(this.view.player?.actor_id)));
      this.effect={changes,summary:result.summary};
    }
    this.loading = null;
    this.schedule(0);
  }

  async chooseAction(rule,id,interaction) {
    const view=this.view,person=view?.player;
    if (!person || this.pending || this.moves.group.disabled || this.agent.open || this.agent.controlling) return;
    const request=this.preparation={};
    try {
      let data;
      if (interaction) {
        data=await this.request({op:"prepare",interaction,role_id:person.role_id,expected_revision:view.revision});
        if (request!==this.preparation || this.disposed || this.pending || this.agent.open || this.agent.controlling) return;
        if (this.view?.player?.role_id!==person.role_id || this.view.revision!==data.revision ||
            data.action.rule_id!==String(rule)) throw Error("世界已有新变化，请重新选择。");
      }
      const choice=this.view.choices.find(item=>item.rule_id===String(rule));
      if (!choice?.available) throw Error(choice?.reason||"此角色当前不能使用该行动。");
      if (data?.action.target && !choice.targets?.some(entry=>entry.id===data.action.target))
        throw Error("该目标不在当前行动页，请先定位对象。");
      this.switching=false;
      this.controls();
      this.moves.pickTarget(data?.action.target||id);
      this.moves.choose(choice,false,data?.action);
      const openPort=data?.missing?.find(name=>name!=="target");
      const missing=this.moves.named.controls.find(entry=>entry.id===openPort);
      const input=choice.requires_target&&!this.moves.target.value?this.moves.target:
        missing?.input||(choice.parameter?this.moves.parameter:this.moves.named.first||this.moves.send);
      input.focus({preventScroll:true});
      input.scrollIntoView({block:"nearest"});
      if (data) this.toast(data.ready?"已填入「"+data.title+"」，可修改后提交。":"请补全「"+data.title+"」的目标或参数。");
    } catch(error) {
      if (request===this.preparation && !this.disposed) {
        this.toast(error.message,true);
        this.schedule(0);
      }
    }
  }

  async request(body,signal) {
    const {status,data} = await this.player.request("/api/v1/play/blueprint",{
      method:"POST",body:JSON.stringify({world_key:this.key,...body}),
      signal:AbortSignal.any([this.signal,signal,AbortSignal.timeout(15000)].filter(Boolean)),
    }).catch(() => ({status:0}));
    if (!status) throw new Error("连接中断，请刷新世界查看结果。");
    if (!data.ok) throw new Error(data.error || data.reason || "当前行动未能完成。");
    return data;
  }

  async refresh() {
    if (this.disposed || this.pending || this.loading) return;
    if (this.agent.job || this.agent.session?.refresh || this.agent.session?.releasing) {
      this.schedule(1100);
      return;
    }
    this.dirty = false;
    const request = this.loading = {};
    $("btn-bp-refresh").disabled = true;
    try {
      const next = await this.request({op:"status",query:this.range.query});
      if (this.loading !== request || this.disposed) return;
      this.accept(next);
      const roles = next.roles.filter(role => role.player_allowed);
      const auto = this.initial && !next.player && roles.length === 1 && roles[0].shared && roles[0].available;
      this.initial = false;
      if (auto) await this.run("join",{role_id:roles[0].id});
    } catch (error) {
      if (this.loading !== request || this.disposed) return;
      this.problem = error.message;
      this.controls();
    } finally {
      if (!this.disposed && this.loading === request) {
        this.loading = null;
        $("btn-bp-refresh").disabled = false;
        this.schedule(this.dirty ? 200 : this.view?.control?1200:5000);
      }
    }
  }

  async run(op, args) {
    if (this.disposed || this.pending || this.agent.controlling || this.agent.job || this.view?.takeover) return;
    this.loading = null;
    this.problem = "";
    this.pending = op;
    this.controls();
    this.agent.render();
    let failed = false;
    try {
      const result = await this.request({op,...args,...(op==="act"?{query:this.range.query}:{}),expected_revision:this.view.revision});
      if (this.disposed) return;
      this.switching = false;
      this.accept(result,op);
    } catch (error) {
      if (this.disposed) return;
      failed = true;
      this.scene.feedback(error.message,[],true);
    } finally {
      if (!this.disposed) {
        this.pending = false;
        this.controls();
        this.agent.render();
        this.schedule(failed || this.dirty ? 100 : this.view?.control?1200:5000);
      }
    }
  }

  accept(view, op = "status") {
    if (this.disposed) return;
    if (!view?.ok || !["observer","blueprint"].includes(view.kind) || view.world_key !== this.key)
      throw new Error("暂时无法读取这个世界，请刷新重试。");
    this.observing = view.kind === "observer" || !view.roles.length;
    this.problem = "";
    const previous = this.view;
    const changedRole = previous?.player?.role_id !== view.player?.role_id;
    if (changedRole) {
      this.switching = false;
      this.effect = null;
      this.scene.selected = view.player?.actor_id;
      this.scene.feedback("");
    }
    expandTargets(view);
    const changed = this.view?.revision !== view.revision || changedRole ||
      JSON.stringify(previous?.window)!==JSON.stringify(view.window) ||
      JSON.stringify(this.renderedRange)!==JSON.stringify(this.range.query) ||
      JSON.stringify(previous?.views)!==JSON.stringify(view.views) ||
      this.view?.companion?.role_id !== view.companion?.role_id;
    this.renderedRange=this.range.query;
    this.view = view;
    this.shortcuts=view.application?.shortcuts;
    $("bp-title").textContent = this.title || view.title || "当前世界";
    $("bp-description").textContent = view.description || "";
    $("bp-objective").textContent = view.objective || "";
    const time=$("bp-time");
    const worldTime=view.world_time==null?"":"世界时间 "+view.world_time;
    if (view.local_times?.length) {
      let select=time.firstElementChild;
      if (!select) {
        select=document.createElement("select");
        select.setAttribute("aria-label","切换历法");
        time.replaceChildren(select);
      }
      const last=select.value;
      const items=view.local_times.map(d=>new Option(d.title+" · "+(d.error||
        [d.tick+" "+d.unit,"周期 "+d.cycle,d.phase_title?d.phase_title+" "+d.elapsed+"/"+d.length:d.position+"/"+d.period].join(" · ")),d.id));
      items.push(new Option(worldTime,""));
      select.replaceChildren(...items);
      if (this.clockChosen && items.some(item=>item.value===last)) select.value=last;
      select.onchange=()=>{this.clockChosen=true;};
    } else time.textContent=worldTime;
    const passage = $("bp-passage");
    passage.hidden = !view.scene;
    if (view.scene?.title !== previous?.scene?.title || view.scene?.text !== previous?.scene?.text) {
      passage.querySelector("h2").textContent = view.scene?.title || "";
      passage.querySelector("p").textContent = view.scene?.text || "";
    }
    const ending = $("blueprint-ending");
    ending.hidden = !view.ending;
    if (view.ending) {
      ending.dataset.outcome = view.ending.outcome;
      ending.querySelector("span").textContent = {win:"达成目标",lose:"挑战失败",end:"结局"}[view.ending.outcome] || "结局";
      ending.querySelector("h2").textContent = view.ending.title;
    } else if (previous?.ending) {
      delete ending.dataset.outcome;
      ending.querySelector("span").textContent = ending.querySelector("h2").textContent = "";
    }
    if (changed) {
      this.scene.update(view);
      this.surface.update(view,this.key,Boolean(view.player || this.observing));
    }
    const acted = op === "act" || Boolean(this.effect);
    if (op !== "status") this.scene.feedback(view.summary,view.changes,view.complete === false);
    else if (this.effect) {
      const visible = (this.effect.changes || []).filter(change => {
        const hasField = item => item.entities.some(e => e.id === change.entity_id &&
          Object.hasOwn(e.fields || {},change.field));
        return hasField(previous) && hasField(view);
      });
      this.scene.feedback(this.effect.summary,visible);
    }
    this.effect = null;
    this.memory.update(view,view.player?.role_id);
    if (this.online) this.agent.sync(view);
    this.controls();
    if (acted) {
      const receipt = view.ending ? ending : view.scene ? passage : $("blueprint-feedback");
      receipt.scrollIntoView({block:"nearest"});
    }
  }

  controls() {
    if (this.disposed) return;
    const status = $("bp-status");
    $("btn-bp-refresh").disabled = Boolean(this.pending || this.loading);
    if (!this.view) {
      status.textContent = this.problem || "正在进入世界…";
      return;
    }
    const {player,choices,takeover} = this.view;
    const delegated = this.agent.controlling || takeover;
    const locked = Boolean(this.pending || delegated || this.agent.job || this.problem || !this.online);
    $("bp-player").hidden = !player;
    $("bp-player-name").textContent = player ? roleTitle(player) : "";
    $("btn-bp-switch").disabled = locked;
    $("btn-bp-switch").setAttribute("aria-expanded",String(this.switching));
    const alternatives = this.view.roles.some(role => role.available && role.player_allowed && role.id !== player?.role_id);
    $("btn-bp-switch").textContent = this.switching ? "返回行动" : alternatives ? "换角色" : "角色设置";
    $("bp-roles").hidden = Boolean(this.observing || (player && !this.switching));
    $("bp-choose-title").hidden = Boolean(player);
    $("bp-moves").hidden = !player || this.switching;
    this.range.update(this.view,player,choices,Boolean(this.pending || this.agent.job));
    this.roles.update(this.view,locked);
    this.moves.update(player,player ? choices : [],locked,"player",this.view.pending,this.view.control);
    this.targeting();
    status.textContent = this.problem || (this.pending ? {join:"正在进入角色…",leave:"正在退出角色…",act:"正在执行行动…"}[this.pending] :
      !this.online ? "正在连接世界…" : this.observing ? "你正在旁观这个世界。" :
      delegated ? "角色交给 Agent 操控，按 Esc 收回。" : this.view.clock_blocked ? "世界时钟暂停，等待处理未完成的行动。" : "");
  }

  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    clearTimeout(this.timer);
    this.surface.dispose();
    this.scene.dispose();
  }
}
