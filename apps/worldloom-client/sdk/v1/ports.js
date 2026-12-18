// The shell owns the mount points. Their document IDs are private to this adapter.
const targets=Object.freeze({
  viewport:"viewport-root", controls:"game-controls", display:"game-display",
  overlays:"game-overlays", tools:"game-tools", agentBefore:"game-agent-before",
  agentInfo:"game-agent-info",agentActions:"game-agent-actions",participant:"agent-name",
  position:"agent-position",planCount:"agent-replans",routeLimit:"agent-route-budget",
  consent:"consent-description",introduction:"play-agent-intro"
});
export function port(name) {
  if (!Object.hasOwn(targets,name)) throw Error("未知的客户端插槽 "+name);
  return document.getElementById(targets[name]);
}
export function mounted(id) {
  for (const node of document.querySelectorAll("[data-game-slot]")) {
    const child=node.querySelector("#"+CSS.escape(id));
    if (child) return child;
  }
  return null;
}
export async function submit(player,world,command,options={}) {
  return player.request("/api/v1/worlds/"+encodeURIComponent(world)+"/actions",
    {...options,method:"POST",body:JSON.stringify(command)});
}
