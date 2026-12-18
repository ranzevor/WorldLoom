export function mountBlueprint() {
  document.getElementById("viewport-root").innerHTML = `
<svg class="symbols" aria-hidden="true" xmlns="http://www.w3.org/2000/svg">
    <symbol id="bp-person" viewBox="0 0 64 64">
      <path fill="var(--shadow)" d="M11 51l5-14 9-5-5-8 2-10 10-7 10 7 2 10-5 8 9 5 5 14-21 6Z"/>
      <path fill="currentColor" opacity=".52" d="M12 50l5-13 8-4 7 9 7-9 8 4-15 19Z"/>
      <path d="M21 24q11-11 22 0m-20 1 2 7 7 5 7-5 2-7M17 38l15 9 15-9m-15 9v9M26 16l6-4"/>
    </symbol>
    <symbol id="bp-keep" viewBox="0 0 64 64">
      <path fill="var(--shadow)" d="M10 53V29l-2-2v-9h6v5h5v-5h6v9l-3 2h20l-3-2v-9h6v5h5v-5h6v9l-2 2v24Z"/>
      <path fill="currentColor" opacity=".42" d="M10 29h12v24H10zm32 0h12v24H42z"/>
      <path d="M32 29V8l12 4-12 4M10 29h12m20 0h12M16 36v5m32-5v5M26 53V43q6-9 12 0v10M6 53h52"/>
    </symbol>
</svg>
    <section id="generic-stage" class="active" aria-label="世界">
      <header class="bp-header">
        <span><svg class="icon" aria-hidden="true"><use href="#i-helm"/></svg>游玩模式</span>
        <span id="bp-time"></span>
        <span id="bp-surfaces" hidden></span>
        <button id="btn-bp-refresh" class="bare" type="button" aria-label="刷新世界" title="刷新世界"><svg class="icon" aria-hidden="true"><use href="#i-refresh"/></svg></button>
      </header>
      <div class="bp-layout">
        <article class="bp-world">
          <h1 id="bp-title"></h1>
          <p id="bp-description"></p>
          <p id="bp-objective"></p>
          <section id="bp-passage" aria-live="polite" aria-atomic="true" hidden>
            <h2></h2>
            <p></p>
          </section>
          <section id="bp-range" aria-label="我的观察范围"></section>
          <div id="bp-views" role="group" aria-label="世界视图" hidden></div>
          <div class="bp-board">
            <div id="blueprint-scene" role="group" aria-label="选择世界中的对象"></div>
          </div>
          <section id="blueprint-object" aria-labelledby="bp-object-title" hidden>
            <div><h2 id="bp-object-title"></h2><span id="bp-object-kind"></span></div>
            <dl id="bp-stats"></dl>
            <div id="bp-connections"></div>
          </section>
          <section id="bp-messages" aria-label="作品消息" hidden></section>
          <div id="blueprint-feedback" role="status" aria-live="polite"></div>
          <div id="blueprint-ending" role="status" hidden>
            <svg aria-hidden="true" viewBox="0 0 64 64"><use href="#bp-star"/></svg>
            <span></span><h2></h2>
          </div>
        </article>
        <aside id="bp-turn" aria-label="我的行动">
          <section id="bp-player" hidden>
            <div class="bp-byline">我的角色</div>
            <div class="bp-seat-line">
              <h2 id="bp-player-name"></h2>
              <button type="button" id="btn-bp-switch" class="bare" aria-expanded="false" aria-controls="bp-roles">换角色</button>
            </div>
          </section>
          <section id="bp-roles" hidden>
            <h2 id="bp-choose-title">选择角色</h2>
            <div id="bp-role-picker"></div>
          </section>
          <p id="bp-status" role="status">正在进入世界…</p>
          <section id="bp-moves" hidden>
            <details class="bp-memory" id="bp-cognition" hidden><summary>我的记忆</summary><div></div></details>
  <div class="bp-byline">可用行动</div>
            <div id="blueprint-actions"></div>
          </section>
        </aside>
      </div>
    </section>
`;
  document.getElementById("game-agent-actions").innerHTML = `
<section id="agent-blueprint-moves" hidden>
  <div id="bp-agent-range"></div>
  <details id="agent-goal">
    <summary>目标与行动路线</summary>
    <fieldset id="agent-objective">
      <label>目标类型<select id="agent-goal-type"></select></label>
      <label>条件组合<select id="agent-goal-match"><option value="all">全部满足</option><option value="any">满足任一项</option></select></label>
      <div id="agent-goal-conditions"></div>
      <div id="agent-goal-population"></div>
      <button type="button" id="agent-add-population">添加对象数量条件</button>
      <div id="agent-goal-relations"></div>
      <button type="button" id="agent-add-relation">添加关系条件</button>
      <details><summary>到达时间范围</summary>
        <div class="agent-goal-pair">
          <label>最早世界时间<input id="agent-goal-start" inputmode="numeric" placeholder="不限"></label>
          <label>最晚世界时间<input id="agent-goal-end" inputmode="numeric" placeholder="不限"></label>
        </div>
      </details>
      <button type="button" id="agent-add-condition">添加属性条件</button>
      <details>
        <summary>规划范围</summary>
        <div class="agent-goal-pair">
          <label>最多步数<input id="agent-goal-depth" type="number" min="1" max="32" value="8"></label>
          <label>候选上限<input id="agent-goal-budget" type="number" min="1" max="32768" value="2048"></label>
        </div>
        <div class="agent-goal-pair">
          <label>总成本上限<input id="agent-cost-limit" type="number" min="0" max="32000000" placeholder="不限"></label>
          <label>可重新规划次数<input id="agent-replans" type="number" min="0" max="16" value="0" required></label>
        </div>
        <p>成本只影响行动选择，默认每步为 1。重新规划共用这次委托的步数和候选上限。</p>
        <div id="agent-rule-range"></div>
      </details>
      <button type="button" id="btn-agent-decide">规划行动</button>
      <div id="agent-route" aria-live="polite"></div>
    </fieldset>
  </details>
  <details class="bp-memory" id="agent-cognition" hidden><summary>角色记忆</summary><div></div></details>
  <div class="bp-byline">可用行动</div>
  <div id="agent-blueprint-actions"></div>
</section>
<div id="agent-blueprint-roles" hidden></div>
`;
}
