import { PlayerSession } from "./player-session.js";
import { WorldStream } from "./world-stream.js";
import { gameAdapters } from "./presentations.js";

const $ = id => document.getElementById(id);

function toast(message, failed = false) {
  const el = document.createElement("div");
  el.className = failed ? "toast error" : "toast";
  el.textContent = message;
  $("toast-stack").append(el);
  setTimeout(() => el.remove(), 3400);
}

function loadStyle(url) {
  return new Promise((resolve, reject) => {
    const link = document.createElement("link");
    link.rel = "stylesheet";
    link.href = url.href;
    link.onload = () => resolve(link);
    link.onerror = () => {
      link.remove();
      reject(new Error("无法加载游戏样式。"));
    };
    document.head.append(link);
  });
}

class PlayerApp {
  constructor() {
    this.player = new PlayerSession({
      connect: (manifest,title) => this.connect(manifest,title),
      disconnect: () => this.disconnect(),
    });
    $("btn-open-menu").onclick = () => this.setMenu(!this.menuOpen);
    $("btn-resume-game").onclick = () => this.setMenu(false);
    window.addEventListener("keydown", event => this.keyDown(event));
    const suspend = () => {
      this.game?.suspend?.();
      this.game?.agent.suspend();
    };
    window.addEventListener("blur", suspend);
    window.addEventListener("pagehide", suspend);
    document.addEventListener("visibilitychange", () => { if (document.hidden) suspend(); });
    this.player.start();
  }

  async connect(manifest, title) {
    // Keep the current session live until the next game assets are ready.
    const [adapter] = gameAdapters.matching(manifest,entry => toast("无法确认「"+entry.label+"」能否用于这个世界。",true));
    if (!adapter) throw new Error("作品没有可用的表现入口。");
    const module = await adapter.load(manifest);
    if (typeof module.createGame !== "function") throw new Error("游戏组件缺少入口。");
    const style = module.stylesheet ? await loadStyle(module.stylesheet) : null;
    this.disconnect();
    this.style = style;
    this.events = new AbortController();
    const game = this.game = module.createGame({
      player:this.player, manifest, title, toast,
      signal:this.events.signal, closeMenu:() => this.setMenu(false),
    });
    game.stream = new WorldStream(this.player, manifest, game);
    await game.start();
    game.stream.open();
  }

  disconnect() {
    this.game?.agent.disconnect();
    this.game?.stream.dispose();
    this.events?.abort();
    this.game?.dispose();
    this.game = null;
    this.style?.remove();
    this.style = null;
    this.menuOpen = false;
    $("menu-overlay").classList.remove("visible");
    $("toast-stack").replaceChildren();
    for (const slot of document.querySelectorAll("[data-game-slot]")) slot.replaceChildren();
  }

  setMenu(open) {
    if (!this.game || this.player.busy) return;
    this.menuOpen = open;
    if (open) {
      this.game.agent.suspend();
      this.player.openMenu(this.game.stream.status);
    }
    this.game.menuChanged?.(open);
    $("menu-overlay").classList.toggle("visible", open);
  }

  keyDown(event) {
    const game = this.game;
    if (!game || game.surface?.opened || this.player.busy || event.isComposing || event.defaultPrevented) return;
    const {agent} = game;
    if (event.code === "Escape" && agent.escape()) {
      event.preventDefault();
      return;
    }
    if (agent.confirm.open) return;
    if (event.code === game.shortcuts?.debug && game.toggleDebug) {
      event.preventDefault();
      game.toggleDebug();
      return;
    }
    if (document.activeElement?.matches("input, textarea, select")) return;
    if (event.code === game.shortcuts?.agent && !event.repeat && !this.menuOpen && !agent.trigger.hidden && game.canOpenAgent !== false) {
      event.preventDefault();
      agent.toggle();
      return;
    }
    if (agent.open || agent.controlling) return;
    if (event.code === "Escape") {
      if (game.modalOpen) game.closeModal();
      else this.setMenu(!this.menuOpen);
      return;
    }
    if (!this.menuOpen) game.keyDown?.(event);
  }
}

new PlayerApp();
