import {apiPost,creatorTool} from "./api.js";

const $ = id => document.getElementById(id);
const authoring = "/api/v1/authoring/";

function streamToBrowser(key) {
  const form=document.createElement("form");
  form.action=authoring+"download";
  form.method="post";
  const input=document.createElement("input");
  input.type="hidden";
  input.name="stream";
  input.value=key;
  form.append(input);
  document.body.append(form);
  try {form.submit();}
  finally {form.remove();}
}

export function offerOriginal(error,body,parent,label,retry) {
  if (!body.world_key || body.trial || body.original || error.code !== "opening_unavailable") return;
  const button = document.createElement("button");
  button.type = "button";
  button.className = "wl-text-btn use-original";
  button.textContent = label;
  button.onclick = () => retry({world_key:body.world_key,original:true});
  parent.append(button);
}

export class Delivery {
  constructor({source,review,pause,notify}) {
    this.source = source;
    this.review = review;
    this.pause = pause;
    this.notify = notify;
    $("btn-playtest").onclick = () => {
      this.pause();
      const doc = this.source();
      if (!doc) return this.notify("请先完成独立预览。","err");
      if (doc.unfinished) return this.notify("请先预览或清空尚未提交的输入。","err");
      this.playtest({title:doc.title,body:doc.trial ? {...doc.body,trial:doc.trial} : doc.body});
    };
    $("btn-export-game").onclick = () => this.choose(doc => this.openExport(doc));
    $("export-download").onclick = () => this.download();
    $("export-close").onclick = () => $("export-dialog").close();
    $("export-dialog").onclose = () => {
      if ($("export-dialog").open) return;
      this.targetRequest?.abort();
      this.downloadRequest?.abort();
      this.disposeDownload();
      this.downloadRequest = this.selected = null;
    };
    $("playtest-close").onclick = () => this.endTrial();
    window.addEventListener("pagehide",() => {this.endTrial();this.disposeDownload();});
    $("export-platforms").addEventListener("change",event=>{
      this.disposeDownload();
      if (event.target!==$("export-system")) this.systems();
      else $("export-status").textContent="";
    });
  }

  clear() {
    $("opening-confirm").close();
    $("export-dialog").close();
    this.endTrial();
  }

  async choose(action) {
    this.pause();
    const source = this.source();
    if (!source) return this.notify("先打开一份作品，完成独立预览。","err");
    if (source.unconfirmed) {
      const dialog = $("opening-confirm");
      $("opening-note").textContent = "「"+source.title+"」还有未应用的编辑。可以先查看并应用，或保留这些编辑，使用已采用的开局。";
      dialog.returnValue = "";
      dialog.showModal();
      await new Promise(done => dialog.addEventListener("close",done,{once:true}));
      if (dialog.returnValue === "review") return this.review();
      if (dialog.returnValue !== "adopted") return;
      if (this.source()?.body.world_key !== source.body.world_key) return;
    }
    action(source);
  }

  disposeDownload() {
    const id=this.downloadState?.ticket?.transfer_id;
    if (this.downloadState?.file) void this.downloadState.file.abort().catch(()=>{});
    this.downloadState=null;
    $("export-download").textContent="下载 ZIP";
    if (id) creatorTool("delivery",{op:"close",transfer_id:id},{keepalive:true,suppressAuthEvent:true}).catch(()=>{});
  }

  systems() {
    const input=$("export-system"),status=$("export-status");
    const web=$("export-web").checked;
    const choices=this.platforms?.[web?"web":"desktop"]||[];
    const names={windows:"Windows",linux:"Linux",both:"Windows 与 Linux"};
    const previous=input.value;
    input.replaceChildren(...choices.map(id=>new Option(names[id]||id,id)));
    input.value=choices.includes(previous)?previous:choices.includes(this.platforms?.host)?this.platforms.host:choices[0]||"";
    status.textContent=choices.length?"":"宿主还没有可交付的运行程序。";
    $("export-download").disabled=!choices.length;
    $("export-system-info").textContent=web?
      "此处选择部署服务器的操作系统。玩家使用浏览器连接。":"此处选择玩家电脑的操作系统。双平台包内包含两个启动程序。";
  }

  async openExport(doc) {
    this.disposeDownload();
    this.selected=doc;
    this.platforms=null;
    this.targetRequest?.abort();
    const request=this.targetRequest=new AbortController();
    $("export-name").textContent=doc.title;
    $("export-origin").textContent=doc.description+"。从作品开局启动，不包含玩家存档和试运行进度。";
    $("export-status").textContent="读取可用的运行程序…";
    $("export-system").replaceChildren();
    $("export-platforms").disabled=$("export-download").disabled=true;
    $("export-dialog").showModal();
    try {
      const info=await creatorTool("delivery",{op:"targets"},{signal:request.signal});
      if (this.targetRequest!==request || request.signal.aborted) return;
      this.platforms=info;
      $("export-platforms").disabled=false;
      this.systems();
    } catch (error) {
      if (this.targetRequest===request && !request.signal.aborted) $("export-status").textContent=error.message;
    }
  }

  async download() {
    if (this.downloadRequest || !this.selected) return;
    if (this.selected.body.world_key && !this.selected.unconfirmed && this.source()?.unconfirmed) {
      $("export-dialog").close();
      return this.choose(doc => this.openExport(doc));
    }
    const {title,body} = this.selected;
    const target = $("export-web").checked ? "web" : "desktop";
    const system=$("export-system").value;
    if (!system) return;
    const request = this.downloadRequest = new AbortController();
    const status = $("export-status");
    $("export-platforms").disabled = $("export-download").disabled = true;
    const state=this.downloadState??={request_id:crypto.randomUUID?.()||Date.now()+"-"+Math.random(),
      ticket:null,offset:0,file:null};
    const name=Array.from((title||"WorldLoom").replace(/[<>:"/\\|?*\x00-\x1f]/g,"_")).slice(0,45).join("");
    const filename=name+"-"+target+"-"+system+".zip";
    const active=()=>this.downloadRequest===request && !request.signal.aborted && this.downloadState===state;
    status.textContent="正在准备游戏开局…";
    try {
      if (!state.file && typeof window.showSaveFilePicker==="function") {
        try {
          const handle=await window.showSaveFilePicker({
            suggestedName:filename,types:[{description:"ZIP",accept:{"application/zip":[".zip"]}}]
          });
          if (!active()) return;
          const file=await handle.createWritable();
          if (!active()) {await file.abort();return;}
          state.file=file;
        } catch (error) {
          if (error.name==="AbortError") {this.disposeDownload();status.textContent="已取消下载";return;}
          if (!["SecurityError","NotSupportedError"].includes(error.name)) throw error;
        }
      }
      if (!state.ticket) {
        state.ticket=await creatorTool("delivery",{...body,op:"open",target,system,request_id:state.request_id},
          {signal:request.signal,progress:event=>{if(active())status.textContent=event.message;}});
      }
      if (!active()) return;
      const {transfer_id,size}=state.ticket;
      if (!transfer_id || !Number.isSafeInteger(size) || size<1) throw Error("宿主未返回可读取的游戏包。");
      if (state.file) {
        while (state.offset<size) {
          status.textContent="下载游戏包 · "+Math.floor(state.offset/size*100)+"%";
          const response=await apiPost(authoring+"export-game",{op:"read",transfer_id,offset:state.offset},
            {download:true,signal:request.signal});
          const block=await response.arrayBuffer();
          if (!active()) return;
          if (!block.byteLength || block.byteLength>size-state.offset) throw Error("游戏包分块长度不正确。");
          await state.file.write({type:"write",position:state.offset,data:block});
          state.offset+=block.byteLength;
        }
        await state.file.close();
        state.file=null;
      } else {
        const handoff=await apiPost(authoring+"export-game",{op:"stream",transfer_id,filename},{signal:request.signal});
        if (!active()) return;
        streamToBrowser(handoff.stream);
        state.ticket=null;
      }
      $("export-dialog").close();
      this.notify((state.ticket?"已保存":"已开始下载")+(target === "web" ? "网页游戏包" : "独立游戏包"));
    } catch (error) {
      if (request.signal.aborted) return;
      if (["transfer_expired","transfer_changed","forbidden","request_conflict"].includes(error.code)) this.disposeDownload();
      else if (state.ticket && state.offset) $("export-download").textContent="继续下载";
      status.textContent = error.message;
      offerOriginal(error,body,status,"改用原始开局下载",source => {
        this.disposeDownload();
        this.selected.body = source;
        $("export-origin").textContent = "使用初次发布或安装时的原始开局。";
        this.download();
      });
    } finally {
      if (request === this.downloadRequest) {
        this.downloadRequest = null;
        $("export-platforms").disabled = $("export-download").disabled = false;
      }
    }
  }

  async playtest({title,body}) {
    this.endTrial();
    const popup = window.open("about:blank","_blank");
    const trial = this.trial = {popup};
    const link = $("trial-window"), status = $("playtest-status");
    $("playtest-title").textContent = title;
    $("trial-status").hidden = false;
    status.textContent = "正在启动独立试玩…";
    link.hidden = true;
    if (popup) {
      popup.opener = null;
      popup.document.title = "正在启动试玩 · "+title;
      popup.document.body.textContent = status.textContent;
    }
    try {
      const result = await apiPost(authoring+"playtest",body);
      trial.id = result.id;
      if (trial !== this.trial) return this.release(trial);
      const url = new URL(result.url,location.origin);
      if (!trial.id || !["http:","https:"].includes(url.protocol) || url.origin === location.origin ||
          !["localhost","127.0.0.1","[::1]"].includes(url.hostname))
        throw new Error("宿主未提供独立的本机游戏地址。");
      status.textContent = body.trial ? "正在试玩待应用的编辑 · 进度不会写回原世界" : "独立试玩中";
      if (!popup || popup.closed) {
        link.href = url.href;
        link.hidden = false;
        status.textContent = "请打开独立试玩窗口。";
        return;
      }
      popup.location.replace(url.href);
      trial.origin = url.origin;
      trial.monitor = setInterval(() => {
        if (popup.closed && this.trial === trial) this.endTrial();
      },600);
    } catch (error) {
      if (trial !== this.trial) return;
      popup?.close();
      status.textContent = error.message;
      offerOriginal(error,body,status,"改用原始开局试玩",source => this.playtest({title,body:source}));
    }
  }

  endTrial() {
    if (!this.trial) return;
    const trial = this.trial;
    this.trial = null;
    clearInterval(trial.monitor);
    if (trial.popup && !trial.popup.closed) {
      if (trial.origin) trial.popup.postMessage("worldloom.preview.end",trial.origin);
      else trial.popup.close();
    }
    $("trial-status").hidden = true;
    $("trial-window").removeAttribute("href");
    $("playtest-status").replaceChildren();
    this.release(trial);
  }

  release({id}) {
    if (!id) return;
    return apiPost(authoring+"playtest/close",{id},{keepalive:true,suppressAuthEvent:true})
      .catch(error => this.notify("临时游戏清理失败。"+error.message,"err"));
  }
}
