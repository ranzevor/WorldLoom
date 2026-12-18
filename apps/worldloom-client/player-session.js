const $ = id => document.getElementById(id);
const modes = new Set(["library","desktop","web","preview"]);

function label(world) {
  const branch = world.branch_id && world.branch_id !== "main" ? " · " + world.branch_id : "";
  return (world.title || world.world_id || "未命名世界") + branch;
}

function icon(name) {
  const node = document.createElementNS("http://www.w3.org/2000/svg","svg");
  const symbol = document.createElementNS(node.namespaceURI,"use");
  symbol.setAttribute("href","#" + name);
  node.setAttribute("aria-hidden","true");
  node.classList.add("icon");
  node.append(symbol);
  return node;
}

function newCredential() {
  const bytes=crypto.getRandomValues(new Uint8Array(32));
  return "wlp1-"+Array.from(bytes,byte=>byte.toString(16).padStart(2,"0")).join("");
}

async function profile(action,id,credential) {
  const db=await new Promise((resolve,reject)=>{
    const request=indexedDB.open("WorldLoom.Player",1);
    request.onupgradeneeded=()=>request.result.createObjectStore("players");
    request.onsuccess=()=>resolve(request.result);
    request.onerror=request.onblocked=()=>reject(Error("无法访问此设备上的玩家身份。"));
  });
  const scope=new TextEncoder().encode(id);
  try {
    let value;
    if (action==="store") {
      const key=await crypto.subtle.generateKey({name:"AES-GCM",length:256},false,["encrypt","decrypt"]);
      const iv=crypto.getRandomValues(new Uint8Array(12));
      const data=await crypto.subtle.encrypt({name:"AES-GCM",iv,additionalData:scope},key,new TextEncoder().encode(credential));
      value={key,iv,data};
    }
    const entry=await new Promise((resolve,reject)=>{
      const transaction=db.transaction("players",action==="read"?"readonly":"readwrite");
      const table=transaction.objectStore("players");
      const command=action==="store"?table.put(value,id):action==="forget"?table.delete(id):table.get(id);
      transaction.oncomplete=()=>resolve(command.result);
      transaction.onerror=transaction.onabort=()=>reject(Error("此设备没有完成玩家身份操作。"));
    });
    if (!entry || action!=="read") return "";
    const plain=await crypto.subtle.decrypt({name:"AES-GCM",iv:entry.iv,additionalData:scope},entry.key,entry.data);
    return new TextDecoder().decode(plain);
  } finally {db.close();}
}

export class PlayerSession {
  constructor({connect, disconnect}) {
    this.connect = connect;
    this.disconnect = disconnect;
    this.worlds = [];
    this.name = "";
    this.token = "";
    this.busy = false;
    this.bind();
  }

  get library() { return this.game?.mode === "library"; }
  get saving() { return this.game?.saving && ["desktop","web"].includes(this.game.mode); }
  get title() { return this.game?.title || (this.library ? "游玩大厅" : "开始游戏"); }

  get accounts() { return this.library || this.game?.mode==="web"; }

  profileId(player) {
    return JSON.stringify([this.game.mode,this.game.game_id||this.game.world_key||"",player]);
  }

  async copyCredential() {
    if (!this.accounts || !this.token) return;
    const message=$("profile-message");
    try {
      await navigator.clipboard.writeText(this.token);
      message.textContent="已复制当前玩家密钥。";
    } catch {
      const value=$("player-credential");
      value.value=this.token;
      value.hidden=false;
      value.focus();
      value.select();
      message.textContent="请复制选中的玩家密钥。";
    }
  }

  async forgetCredential() {
    if (!this.accounts || !this.name) return;
    const name=this.name;
    const message=$("profile-message");
    try {
      await profile("forget",this.profileId(name));
      if (this.name!==name) return;
      $("login-remember").checked=false;
      message.textContent=this.keyNotice="已移除此设备记住的身份。下次加入时需要输入玩家密钥。";
    } catch (error) {
      message.textContent=error.message;
    }
  }

  bind() {
    $("player-entry").onsubmit = event => {
      event.preventDefault();
      this.signIn($("login-username").value.trim());
    };
    $("btn-entry-retry").onclick = () => this.start();
    $("btn-profile").onclick=$("btn-library-key").onclick=()=>{
      if (!this.accounts || !this.token) return;
      $("profile-name").textContent=this.name;
      $("profile-message").textContent=this.keyNotice||"";
      $("player-profile").showModal();
    };
    $("player-profile").onclose=()=>{
      $("player-credential").value="";
      $("player-credential").hidden=true;
    };
    $("btn-profile-copy").onclick=()=>this.copyCredential();
    $("btn-profile-forget").onclick=()=>this.forgetCredential();
    $("btn-profile-remember").onclick=async()=>{
      try {
        await profile("store",this.profileId(this.name),this.token);
        $("profile-message").textContent=this.keyNotice="已在此设备记住该玩家。";
      } catch {
        $("profile-message").textContent="此浏览器无法记住身份。可复制密钥后在加入时填写。";
      }
    };
    $("login-username").addEventListener("input",()=>{$("login-key").value="";});
    $("btn-library-refresh").onclick = () => this.list();
    $("btn-library-user").onclick = () => this.logout();
    $("library-search").oninput = () => this.renderLibrary();
    $("world-select").onchange = () => this.updateChoice();
    $("btn-connect").onclick = () => this.enter($("world-select").value);
    $("btn-logout").onclick = () => this.finish("return");
    $("btn-save-game").onclick = () => this.finish("save");
    $("btn-quit-game").onclick = () => this.finish("quit");
  }

  async request(path, options = {}) {
    const headers = { ...options.headers };
    if (this.token) headers.Authorization = "Bearer " + this.token;
    if (options.body) headers["Content-Type"] = "application/json";
    const response = await fetch(path,{...options,headers,credentials:"omit",redirect:"error"});
    const data = await response.json().catch(() => ({ok:false}));
    return {status:response.status,data};
  }

  async start() {
    if (this.busy) return;
    this.lock(true);
    $("btn-entry-retry").hidden = true;
    $("login-error").textContent = "";
    $("entry-status").textContent = "正在载入…";
    try {
      const {status,data} = await this.request("/api/v1/game",{cache:"no-store",signal:AbortSignal.timeout(12000)});
      if (status !== 200 || !data.ok || !modes.has(data.mode) || (data.mode !== "library" && !data.world_key))
        throw new Error();
      this.game = data;
    } catch {
      $("login-error").textContent = "暂时无法读取游戏，请检查连接后重试。";
      $("btn-entry-retry").hidden = false;
      return;
    } finally {
      $("entry-status").textContent = "";
      this.lock(false);
    }
    const mode = this.game.mode;
    this.canRemember=!!globalThis.indexedDB && !!crypto.subtle;
    $("login-profile").hidden=$("btn-profile").hidden=!this.accounts;
    $("remember-label").hidden=$("btn-profile-remember").hidden=$("btn-profile-forget").hidden=!this.canRemember;
    document.body.dataset.mode = mode;
    if (mode === "preview" && document.referrer) {
      const launcher = new URL(document.referrer).origin;
      window.addEventListener("message", event => {
        if (event.origin === launcher && event.data === "worldloom.preview.end") window.close();
      });
    }
    this.requested = this.library ? new URLSearchParams(location.search).get("world") : null;
    this.address(this.requested);
    $("menu-worlds").hidden = !this.library;
    $("btn-save-game").hidden = !this.saving;
    $("btn-quit-game").hidden = mode !== "desktop";
    $("btn-quit-game").textContent = this.saving ? "保存并退出" : "退出游戏";
    $("btn-logout").textContent = this.library || mode === "preview" ? "切换玩家" :
      (this.saving && mode === "web" ? "保存并返回标题" : "返回标题");
    $("entry-title").textContent = document.title = this.title;
    $("entry-description").textContent = this.game.description || "";
    const remembered = this.nickname();
    const reload = this.library && this.canRemember && performance.getEntriesByType("navigation")[0]?.type === "reload";
    if (mode === "preview" || (reload && remembered)) {
      await this.signIn(mode === "preview" ? "试玩者" : remembered);
    } else {
      this.entry(remembered);
    }
  }

  nickname(value) {
    if (this.game.mode === "preview") return "试玩者";
    const key = this.library ? "worldloom.play.library.player" :
      "worldloom.play." + this.game.mode + "." + encodeURIComponent(this.game.world_key) + ".player";
    try {
      if (!this.library) {
        try {localStorage.removeItem(key);} catch {}
      }
      const storage = sessionStorage;
      if (value === undefined) return storage.getItem(key) || "";
      if (value) storage.setItem(key,value);
      else storage.removeItem(key);
    } catch { return ""; }
  }

  lock(busy) {
    this.busy = busy;
    $("player-entry").inert = $("game-library").inert = $("menu-options").inert = busy;
    $("btn-login-player").disabled = $("btn-resume-game").disabled = busy;
  }

  entry(name, error = "") {
    document.body.classList.add("entering");
    $("login-overlay").classList.add("visible");
    document.title = $("entry-title").textContent = this.title;
    $("game-library").hidden = true;
    $("player-entry").hidden = false;
    $("login-error").textContent = error;
    $("entry-status").textContent = "";
    $("login-username").value = name || (this.game.mode === "desktop" ? "玩家" : "");
    $("btn-login-player").querySelector("span").textContent =
      this.library ? (this.requested ? "进入世界" : "选择世界") : "开始游戏";
    $("login-username").focus();
    $("login-username").select();
  }

  async signIn(username) {
    if (this.busy || !this.game || this.token) return;
    if (!username || username.startsWith("[AI]")) {
      this.entry(username,username ? "昵称开头的 [AI] 留给队友，请换个名字。" : "请输入玩家昵称。");
      return;
    }
    this.lock(true);
    $("login-error").textContent = "";
    $("entry-status").textContent = "正在加入…";
    const id=this.profileId(username);
    let key=this.accounts?$("login-key").value.trim():"";
    const remember=this.accounts && this.canRemember && $("login-remember").checked;
    let known=false;
    try {
      if (!key && this.accounts && this.canRemember) {
        try {key=await profile("read",id);known=!!key;} catch {key="";}
      }
      if (!key && this.accounts) {
        if (this.joining?.id!==id) this.joining={id,key:newCredential()};
        key=this.joining.key;
      }
      const {status,data}=await this.request("/api/v1/auth/session",{
        method:"POST",body:JSON.stringify({username,role:"player",...(key?{player_key:key}:{})}),signal:AbortSignal.timeout(15000)
      });
      if (status!==200 || !data.ok || !data.token || data.role!=="player" || data.principal?.subject!=="player:"+username) {
        this.lock(false);
        this.entry(username,data.error||"无法加入，请检查昵称和连接后重试。");
        if (data.code==="player_key_required" || data.code==="invalid_player_key") $("login-key").focus();
        return;
      }
      $("login-key").value="";
      this.joining=null;
      this.token=data.token;
      this.name=username;
      this.keyNotice=known?"此设备已记住玩家。":"";
      this.nickname(username);
      if (remember && !known) {
        try {
          await profile("store",id,this.token);
          this.keyNotice="已在此设备记住该玩家。";
          known=true;
        } catch {
          this.keyNotice="此设备未能记住玩家，请复制密钥后继续。";
        }
      }
      if (this.accounts && !known && !this.keyNotice) this.keyNotice="此设备未记住玩家。再次加入需要这把密钥。";
    } catch {
      this.lock(false);
      this.entry(username,"无法加入，请检查昵称和连接后重试。");
      return;
    }
    if (this.accounts && !known) $("btn-profile").onclick();
    this.lock(false);
    if (this.library) await this.list(this.requested);
    else await this.enter(this.game.world_key);
  }

  async list(requested) {
    if (this.busy || !this.library || !this.token) return;
    this.lock(true);
    $("entry-status").textContent = "正在读取世界…";
    $("login-error").textContent = "";
    try {
      const {status,data} = await this.request("/api/v1/worlds",{signal:AbortSignal.timeout(15000)});
      if (status !== 200 || !data.ok || !Array.isArray(data.worlds)) throw new Error();
      this.worlds = data.worlds.filter(world => world.world_key);
      $("world-select").replaceChildren(...this.worlds.map(world=>new Option(label(world),world.world_key)));
    } catch {
      this.logout("无法读取可进入的世界，请重新加入。");
      return;
    } finally {
      this.lock(false);
    }
    const match = requested && (this.worlds.find(w=>w.world_key === requested) ||
      this.worlds.find(w=>w.world_id === requested && w.branch_id === "main"));
    if (match) return this.enter(match.world_key);
    this.address(null);
    $("player-entry").hidden = true;
    $("game-library").hidden = false;
    $("entry-title").textContent = document.title = "选择世界";
    $("library-name").textContent = this.name;
    $("entry-status").textContent = "";
    $("library-search").hidden = this.worlds.length < 7;
    $("library-search").value = "";
    this.renderLibrary();
    if (requested) $("login-error").textContent = "这个世界暂时不可进入，请选择其他世界。";
  }

  renderLibrary() {
    const items = $("library-worlds");
    const query = $("library-search").value.trim().toLocaleLowerCase();
    items.replaceChildren();
    for (const world of this.worlds) {
      const title = label(world);
      if (query && !(title+" "+(world.summary || "")).toLocaleLowerCase().includes(query)) continue;
      const button = document.createElement("button");
      button.type = "button";
      button.dataset.worldKey = world.world_key;
      const info = document.createElement("span");
      const name = document.createElement("strong");
      name.textContent = title;
      info.append(name);
      if (world.summary) {
        const desc = document.createElement("small");
        desc.textContent = world.summary;
        info.append(desc);
      }
      const symbol = Number(world.dimensions) === 3 ? "bp-gem" : Number(world.dimensions) === 2 ? "bp-leaf" : "bp-star";
      button.append(icon(symbol),info,icon("i-next"));
      button.onclick = () => this.enter(world.world_key);
      items.append(button);
    }
    if (!items.childElementCount) items.textContent = query ? "没有匹配的世界。" : "暂时没有开放的世界。";
  }

  address(key) {
    this.requested = this.library ? key : null;
    const path = location.pathname + (this.requested ? "?world=" + encodeURIComponent(this.requested) : "");
    if (path !== location.pathname + location.search + location.hash) {
      try { history.replaceState(null,"",path); } catch {}
    }
  }

  async enter(key) {
    if (!key || this.busy || !this.token) return;
    const world = this.library ? this.worlds.find(w=>w.world_key === key) : this.game;
    if (world?.world_key !== key) return;
    this.lock(true);
    $("entry-status").textContent = "正在进入世界…";
    $("menu-feedback").textContent = "";
    try {
      const {status,data} = await this.request("/api/v1/worlds/"+encodeURIComponent(key)+"/manifest",{
        signal:AbortSignal.timeout(30000),
      });
      if (status === 401) return this.logout("连接已失效，请重新进入。");
      if (status !== 200 || !data.ok || data.world_key !== key) throw new Error();
      const title = this.library ? label(world) : this.game.title || data.title || this.title;
      await this.connect(data,title);
      this.address(key);
      this.current = key;
      $("world-select").value = key;
      this.updateChoice();
      $("entry-status").textContent = $("login-error").textContent = "";
      $("login-overlay").classList.remove("visible");
      document.body.classList.remove("entering");
      $("menu-title").textContent = document.title = title;
    } catch {
      const message = "暂时无法进入，请检查连接后重试。";
      if ($("menu-overlay").classList.contains("visible")) this.notice(message,true);
      else this.logout(message);
    } finally {
      this.lock(false);
    }
  }

  logout(message = "") {
    this.disconnect();
    this.token = this.name = this.current = "";
    this.keyNotice="";
    $("login-key").value="";
    $("login-remember").checked=false;
    $("player-profile").close();
    this.worlds = [];
    this.nickname("");
    $("world-select").replaceChildren();
    $("library-worlds").replaceChildren();
    $("library-name").textContent = $("menu-conn-info").textContent = "";
    this.lock(false);
    this.entry("",message);
  }

  menu(status) {
    $("menu-conn-info").textContent = this.name + " · " + status;
  }

  updateChoice() {
    const key = $("world-select").value;
    $("btn-connect").disabled = !key || key === this.current;
  }

  openMenu(status) {
    this.notice("");
    this.menu(status);
    if (this.library) {
      $("world-select").value = this.current;
      this.updateChoice();
      $("menu-worlds").hidden = this.worlds.length < 2;
    }
  }

  notice(message, failed = false) {
    $("menu-feedback").textContent = message;
    $("menu-feedback").classList.toggle("error-text",failed);
  }

  async finish(action) {
    if (this.busy || !this.token) return;
    const quit = action === "quit";
    if ((quit && this.game.mode !== "desktop") || (action === "save" && !this.saving)) return;
    if (action === "return" && !this.saving) return this.logout();
    this.lock(true);
    this.notice(quit ? "正在退出…" : "正在保存进度…");
    try {
      const {status,data} = await this.request(quit ? "/api/v1/game/quit" : "/api/v1/game/save",{
        method:"POST",body:"{}",signal:AbortSignal.timeout(60000),
      });
      if (status !== 200 || !data.ok) throw new Error();
      if (action === "save") {
        this.notice("进度已保存。");
        return;
      }
      this.logout();
      if (quit) {
        $("player-entry").hidden = true;
        $("entry-status").textContent = "游戏已退出，可以关闭窗口。";
      }
    } catch {
      this.notice(quit ? "退出未完成，请检查连接后重试。" : "进度未保存，请重试。",true);
    } finally {
      this.lock(false);
    }
  }
}
