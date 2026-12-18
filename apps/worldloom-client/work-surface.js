import {SurfaceHost,readField} from "./sdk/v1/surface.js";

export function playView(game,bar) {
  return new SurfaceHost(bar,{
    mode:"play",signal:game.signal,notify:game.toast,
    revision:()=>game.view.revision,
    sample(query,signal,binary) {
      const view=game.view;
      return readField("/api/v1/play/blueprint",game.player.token,{
        op:"sample",world_key:game.key,expected_revision:view.revision,
        ...(view.player?{role_id:view.player.role_id}:{})
      },query,signal,binary);
    },
    async act(rule_id,parameters) {
      const view=game.view;
      if (!game.online || game.disposed || game.pending || game.agent.job || game.agent.controlling || view.takeover)
        throw Error("当前角色暂不可操作");
      const choice=view.choices?.find(row=>String(row.rule_id)===String(rule_id));
      if (!view.player || !choice?.available) throw Error("请先返回角色面板，选择可执行此行动的角色。");
      game.pending="act";
      game.loading=null;
      game.controls();
      try {
        const next=await game.request({op:"act",rule_id:choice.rule_id,role_id:view.player.role_id,
          parameters,query:game.range.query,expected_revision:view.revision});
        if (!game.disposed) {
          try {game.accept(next,"act");}
          catch (error) {game.toast(error.message,true);}
        }
        return next.revision;
      } finally {
        game.pending=false;
        if (!game.disposed) {
          game.schedule(300);
          game.controls();
        }
      }
    },
    onClose(reason) {
      if (reason==="roles") {
        game.switching=Boolean(game.view.player);
        game.controls();
      }
    }
  });
}
