const text=(tag,content,style)=>{
  const element=document.createElement(tag);
  if (style) element.className=style;
  element.textContent=content;
  return element;
};
const events={started:"开始",completed:"完成",cancelled:"取消",enter:"达到条件",leave:"离开条件",
  changed:"变化",connected:"建立关系",ended:"关系结束"};
const caption=item=>item.text+(item.count>1?" × "+item.count:"");

class ToneChannel {
  constructor(signal,report) {
    this.voices=new Set();
    this.report=report;
    this.signal=signal;
    signal.addEventListener("abort",()=>{
      this.stop();
      this.audio?.close().catch(()=>{});
    },{once:true});
    document.addEventListener("visibilitychange",()=>{if (document.hidden) this.stop();},{signal});
  }

  stop() {
    for (const voice of this.voices) {
      try {voice.stop();} catch {}
    }
    this.voices.clear();
  }

  async enable(enabled) {
    try {
      if (!enabled) {
        this.stop();
        await this.audio?.suspend();
      } else {
        if (!this.audio) this.audio=new AudioContext();
        await this.audio.resume();
      }
      if (!this.signal.aborted) this.report(this.audio?.state==="running");
    } catch {
      if (!this.signal.aborted) this.report(false,"当前设备无法播放提示音。");
    }
  }

  play(cue) {
    const audio=this.audio;
    if (!cue || !audio || audio.state!=="running" || this.signal.aborted || document.hidden) return;
    try {
      this.stop();
      let start=audio.currentTime+.015;
      const level=Math.min(.20,Math.max(.001,(cue.strength??40)*.002));
      for (const note of cue.notes) {
        const oscillator=audio.createOscillator(),gain=audio.createGain();
        oscillator.type=cue.wave||"sine";
        oscillator.frequency.value=Math.min(note.hz,audio.sampleRate*.45);
        const end=start+note.ms/1000;
        gain.gain.setValueAtTime(0,start);
        gain.gain.linearRampToValueAtTime(level,start+Math.min(.015,note.ms/4000));
        gain.gain.exponentialRampToValueAtTime(.0001,end);
        oscillator.connect(gain).connect(audio.destination);
        oscillator.onended=()=>{
          this.voices.delete(oscillator);
          oscillator.disconnect();
          gain.disconnect();
        };
        this.voices.add(oscillator);
        oscillator.start(start);
        oscillator.stop(end);
        start=end+(note.gap||0)/1000;
      }
    } catch {
      this.stop();
      this.report(false,"提示音无法播放。");
    }
  }
}

export class ViewFeedback {
  constructor(signal,toast) {
    this.root=document.getElementById("bp-messages");
    this.current=text("div","","bp-cue");
    this.current.setAttribute("role","status");
    this.current.setAttribute("aria-live","polite");
    this.history=document.createElement("details");
    this.header=text("summary","近期消息");
    this.list=document.createElement("ol");
    this.history.append(this.header,this.list);
    this.button=text("button","开启声音","bare");
    this.button.type="button";
    this.button.setAttribute("aria-pressed","false");
    this.channel=new ToneChannel(signal,(enabled,problem)=>{
      this.button.textContent=enabled?"关闭声音":"开启声音";
      this.button.setAttribute("aria-pressed",String(!!enabled));
      if (problem) toast(problem,true);
    });
    this.button.onclick=()=>this.channel.enable(this.button.getAttribute("aria-pressed")!=="true");
    this.button.hidden=typeof AudioContext==="undefined";
    this.root.replaceChildren(this.current,this.history,this.button);
  }

  update(view) {
    const role=view.player?.role_id||"";
    const revision=BigInt(view.revision||0);
    const changed=this.role!==role || revision<this.revision;
    if (changed) {
      this.channel.stop();
      this.history.open=false;
      this.key=null;
    }
    this.items=view.feedback||[];
    this.boards=view.views||[];
    this.arrivals=changed?[]:this.items.filter(item=>BigInt(item.revision)>this.revision);
    this.role=role;
    this.revision=revision;
  }

  show(id) {
    const board=this.boards?.find(item=>"board:"+item.id===id);
    const enabled=board?.has_feedback===true;
    this.root.hidden=!enabled;
    if (this.boardId!==board?.id) {
      this.channel.stop();
      this.boardId=board?.id;
      this.history.open=false;
    }
    if (enabled) {
      const items=this.items.filter(item=>item.board===board.id);
      const key=JSON.stringify([board.id,items]);
      if (this.key!==key) {
        this.key=key;
        const recent=items.at(-1);
        this.current.hidden=!recent;
        this.current.textContent=recent?caption(recent):"";
        this.header.textContent=items.length?"近期消息 · "+items.length:"尚无消息";
        this.list.replaceChildren(...[...items].reverse().map(item=>{
          const row=document.createElement("li");
          row.append(text("small","t "+item.world_time+" · "+events[item.on]+(item.action_id?" · #"+item.action_id:"")),
            text("p",caption(item)));
          return row;
        }));
      }
      const audible=this.arrivals?.filter(item=>item.board===board.id && item.notes?.length);
      this.channel.play(audible?.at(-1));
    }
    this.arrivals=[];
  }
}
