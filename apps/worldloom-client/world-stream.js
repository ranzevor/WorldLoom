import { FrameType, encodeClientHelloSubscribe, encodeClientDeliveryAck } from "./stream-wire.js";

// One subscription per active world. A subscribed connection also anchors
// the player's control grant, including in games without movement.
export class WorldStream {
  constructor(player, manifest, game) {
    this.player = player;
    this.game = game;
    this.key = manifest.world_key;
    this.branch = manifest.branch_id || "main";
    this.status = "连接中…";
    this.storageKey = player.game.mode === "preview" ? null :
      "worldloom.play."+player.game.mode+".cursor."+encodeURIComponent(player.name)+"."+this.key;
    this.ack = {transport:0,applied:0,playback:0,netSeq:0};
    if (this.storageKey) {
      try {
        const stored = JSON.parse(sessionStorage.getItem(this.storageKey));
        for (const name of Object.keys(this.ack))
          if (Number.isSafeInteger(stored?.[name]) && stored[name] >= 0) this.ack[name] = stored[name];
      } catch {}
    }
  }

  get connected() { return this.socket?.readyState === WebSocket.OPEN; }

  open() {
    const url = new URL("/ws",location.href);
    url.protocol = location.protocol === "https:" ? "wss:" : "ws:";
    url.search = new URLSearchParams({world:this.key,protocol:"wlst",token:this.player.token});
    const ws = this.socket = new WebSocket(url.href);
    ws.binaryType = "arraybuffer";
    this.player.menu(this.status);
    ws.onopen = () => {
      this.status = "已连接";
      this.player.menu(this.status);
      ws.send(encodeClientHelloSubscribe({
        participantName:this.player.name,
        requestedWorldId:this.key,
        requestedBranchId:this.branch,
        ...this.game.subscription,
      }));
    };
    ws.onmessage = ({data}) => {
      if (typeof data === "string") {
        let message;
        try { message = JSON.parse(data); } catch { return; }
        if (message?.type === "world_restored") {
          if (this.storageKey) {
            try { sessionStorage.removeItem(this.storageKey); } catch {}
          }
          if (this.player.busy) ws.close();
          else this.player.enter(this.key);
        }
        return;
      }
      if (data instanceof ArrayBuffer) this.receive(new Uint8Array(data));
    };
    ws.onclose = () => {
      this.status = "已断开";
      this.player.menu(this.status);
      this.game.agent.disconnect();
      this.game.offline();
      const reconnect = async () => {
        if (this.socket !== ws || !this.player.token) return;
        if (!this.player.busy) await this.player.enter(this.key);
        if (this.socket === ws) this.timer = setTimeout(reconnect,2500);
      };
      this.timer = setTimeout(reconnect,2500);
    };
  }

  receive(bytes) {
    let message;
    try { message = this.game.decode(bytes); }
    catch (error) {
      this.game.toast("无法读取世界消息。"+error.message,true);
      return;
    }
    if (!message) return;
    // High-frequency poses carry their own input cursor.
    if (message.type === FrameType.SERVER_POSE_SNAPSHOT) {
      this.game.frame(message);
      return;
    }
    const seq = ++this.ack.netSeq;
    this.receipt(0,0,seq,"rx-"+seq);
    const applied = this.game.frame(message);
    if (applied) this.receipt(1,0,seq,applied);
  }

  receipt(stage, mediaChannel, position, deliveryId) {
    if (!this.connected) return;
    const name = ["transport","applied","playback"][stage];
    this.ack[name] = Math.max(this.ack[name],position);
    if (this.storageKey) {
      try { sessionStorage.setItem(this.storageKey,JSON.stringify(this.ack)); } catch {}
    }
    this.socket.send(encodeClientDeliveryAck({
      ackStage:stage,mediaChannel,ackPosition:position,networkSeq:this.ack.netSeq,
      stateRevision:this.game.revision,subscriptionId:"wlst-"+this.key,deliveryId,
    }));
  }

  dispose() {
    clearTimeout(this.timer);
    if (!this.socket) return;
    this.socket.onclose = this.socket.onopen = this.socket.onmessage = null;
    this.socket.close();
    this.socket = null;
  }
}
