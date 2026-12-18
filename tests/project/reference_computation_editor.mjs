import assert from "node:assert/strict";
import {createRequire} from "node:module";
import {fileURLToPath} from "node:url";
import {editStructure} from "../../apps/worldloom-host/studio/blueprint-structure.js";
import {BlueprintActions} from "../../apps/worldloom-host/studio/blueprint-actions.js";
import {scopeFor,updateGraph} from "../../apps/worldloom-host/studio/computation-graph.js";

const model = {id:"consensus",version:1,description:"相邻见证者至少两票才生效",inputs:["votes","threshold"],
  expression:"votes >= threshold",tests:[{args:[2,2],expected:1},{args:[1,2],expected:0}]};
const binding = {id:"quorum",model:model.id,version:1,entity:3,field:3,inputs:["in:2:见证:同盟","const:2"]};
const builtin = {provider:"sphere.light.v1",id:"sphere.light",version:1,description:"水平面接收的直射强度",
  inputs:["elevation","normalFlux"],tests:[{args:[30000,1000],expected:500}]};
const source = {
  kind:"blueprint",title:"见证网络",summary:"按盟约传递见证",missing:[],
  fields:[{name:"发言",kind:"text",unit:""},{name:"票",unit:""},{name:"生效",kind:"bool",unit:""},{name:"比例",kind:"real",unit:""}],
  entities:[{name:"甲",values:["见证",1,true,0.5]},{name:"乙",values:["同意",1,true,0.5]},{name:"盟约",values:["待定",0,false,0]}],
  links:[{from:1,to:3,label:"见证:同盟"},{from:2,to:3,label:"见证:同盟"}],laws:[]
};

function structure() {
  const draft = structuredClone(source);
  const staticActions = new BlueprintActions(draft);
  assert.equal(staticActions.validate(true),"");
  const many = new BlueprintActions({...source,laws:Array.from({length:512},(_,i) =>
    ({name:"r"+i,trigger:"action",op:"add",entity:1,field:2,amount:i+1}))});
  const game = {roles:[{rule_ids:[98,100,"101",514]}],actions:[{rule_id:"101"}],restart_rule_id:514};
  assert.deepEqual(many.rules.slice(96,99).map(r => r.id),[98,100,101]);
  many.remove(many.rules[0],game);
  many.write({laws:[]},game);
  assert.deepEqual(game.roles[0].rule_ids,[97,98,"100",513]);
  assert.equal(game.actions[0].rule_id,"100");
  assert.equal(game.restart_rule_id,513);
  editStructure(draft,"entity",0,"add");
  assert.deepEqual(draft.entities.pop().values,["",0,false,0]);
  draft.computation = updateGraph(scopeFor(draft),null,binding,model);
  const actions = new BlueprintActions(draft);
  assert.equal(actions.validate(true),"");
  assert.deepEqual(actions.rules,[{id:1,title:"推进一步"}]);
  assert.equal(actions.add().effects[0].field,2);
  assert.throws(() => updateGraph(scopeFor(draft),binding,binding,{...model,expression:"votes < threshold"}),/版本/);
  assert.throws(() => updateGraph(scopeFor({...draft,laws:[{trigger:"step",entity:3,field:3}]}),null,binding,model),/自动法则/);
  assert.throws(() => editStructure(structuredClone(draft),"field",1,"remove"),/quorum/);
  const extra = {id:"appeal",entity:2,field:3,inputs:["result:quorum","entity:1:2"],model:model.id,version:1};
  draft.computation = updateGraph(scopeFor(draft),null,extra,model);
  assert.equal(draft.computation.models.length,1);
  assert.throws(() => updateGraph(scopeFor(draft),binding),/appeal/);
  assert.throws(() => updateGraph(scopeFor(draft),binding,{...binding,inputs:["result:appeal","const:1"]},model),/循环/);
  draft.computation = updateGraph(scopeFor(draft),binding,{...binding,id:"ratified"},model);
  editStructure(draft,"field",0,"remove");
  assert.deepEqual(draft.computation.bindings.map(b => b.inputs),[["in:1:见证:同盟","const:2"],["result:ratified","entity:1:1"]]);
  assert.deepEqual(draft.computation.bindings.map(b => b.field),[2,2]);
  const small = structuredClone(draft);
  small.links = [];
  small.computation.bindings[1].inputs[1] = "entity:3:1";
  editStructure(small,"entity",0,"remove");
  assert.equal(small.computation.bindings[1].inputs[1],"entity:2:1");
  assert.equal(small.computation.bindings[0].entity,2);
}

structure();

const require = createRequire(import.meta.url);
const {chromium} = require(process.env.WORLDLOOM_PLAYWRIGHT_MODULE || "playwright");
const browser = await chromium.launch({executablePath:process.env.WORLDLOOM_CHROMIUM});
const base = new URL("../../apps/worldloom-host/studio/",import.meta.url);
const requests = [], errors = [];
const opening = {...source,computation:{models:[model],bindings:[binding]},laws:[
  {trigger:"step",name:"自动投票",op:"add",entity:1,field:2,amount:1,source:0,threshold:0,otherwise:0,period:0}]};
const fields = source.fields.map((f,i) => ({...f,field_id:i+1}));
const entities = source.entities.map((e,i) => ({id:i+1,name:e.name,fields:Object.fromEntries(fields.map((f,j) => [f.name,e.values[j]]))}));
const frame = {fields,entities,links:source.links,world_time:0};
const world = {world_key:"network@main",world_id:"network",entity_count:3,relation_count:2};
const step = {rule_id:1,name:"world_step",ops:[],computation:opening.computation};
let reject = true;

// Intercept the transport so the component tests exercise editor state,
// including rejected checks, without a running host.
try {
  const page = await browser.newPage({viewport:{width:1250,height:850}});
  page.setDefaultTimeout(5000);
  page.on("pageerror",err => errors.push(err));
  await page.routeWebSocket("**/ws",() => {});
  await page.route("**/*",async route => {
    const path = new URL(route.request().url()).pathname.slice(1);
    if (!path || /^[a-z0-9-]+\.(js|css|svg)$/.test(path))
      return route.fulfill({path:fileURLToPath(new URL(path || "index.html",base))});
    const send = json => route.fulfill({json});
    if (path === "api/v1/auth/session") return send({actions:["draft:edit","world:preview"],role:"author"});
    if (path === "api/v1/worlds") return send({worlds:[world]});
    if (path === "api/v1/authoring/projects") return send({projects:[]});
    const body = route.request().postDataJSON();
    if (path === "mcp") {
      const {name,arguments:args} = body.params;
      requests.push(args);
      if (name === "worldloom_authoring_catalog") return send({id:body.id,result:{structuredContent:{
        ok:true,packages:[],blueprint_schema:{type:"object"},computation:{library:[{model,content_id:"catalog-entry"},
          {model:builtin,content_id:"builtin-entry"}]}}}});
      if (args.op === "check_model") return send({id:body.id,result:{isError:reject,structuredContent:reject
        ? {ok:false,error:"测试未通过"} : {ok:true,content_id:"tested-entry",tests_passed:args.model_spec.tests.length}}});
    }
    if (path === "api/v1/authoring/compose" && body.op === "preview") {
      requests.push(body);
      return send({proposal:body.proposal,steps:body.steps,preview_id:"fixture",
        initial:frame,preview:{...frame,world_time:body.steps,model_trace:[{...binding,args:[2,2],value:1}]}});
    }
    if (path === "api/v1/authoring/trial") {
      requests.push(body);
      const changes = body.edits || [];
      return send({...world,...frame,revision:"3",source_revision:1,draft_id:"trial",mode:changes.length ? "trial" : "source",
        changes,rules:changes.length ? [{...step,computation:changes[0].value}] : [step]});
    }
    errors.push(Error("Unexpected route "+path));
    return route.abort();
  });
  await page.goto("https://studio.test/");
  const byId = id => page.locator("#"+id);
  const task = value => page.locator('[data-task="'+value+'"]').click();
  const panel = byId("model-editor");
  const click = text => panel.getByRole("button",{name:text,exact:true}).click();
  await byId("auth-token-input").fill(crypto.randomUUID());
  await byId("btn-auth-login-token").click();
  await byId("compose-external-toggle").click();
  await byId("compose-external").fill(JSON.stringify(opening));
  await byId("compose-import").click();
  await byId("world-entity").selectOption("3");
  await byId("model-inspect").click();
  assert.match(await panel.textContent(),/入向.*见证:同盟.*票.*= 2/);
  assert.equal(await panel.getByLabel("相邻对象 · 2").locator("option").count(),2);
  await byId("agent-edits").fill("票 = 2");
  await byId("agent-edits").press("Control+Enter");
  await page.locator("#commit-edits:enabled").waitFor();
  assert.equal(requests.at(-1).op,"preview");
  assert.equal(requests.at(-1).proposal.entities[2].values[1],2);
  await click("编辑计算");
  assert.equal(await byId("commit-edits").isDisabled(),true);
  await click("验证模型");
  await panel.getByText("测试未通过").waitFor();
  assert.deepEqual(requests.at(-1).model_spec,model);
  reject = false;
  await panel.getByLabel("常量值").fill("3");
  await click("接入并试运行");
  await page.locator("#commit-edits:enabled").waitFor();
  assert.deepEqual(requests.at(-1).proposal.computation.bindings[0],{...binding,inputs:["in:2:见证:同盟","const:3"]});
  await click("＋ 添加计算");
  await panel.getByLabel("选用模型").selectOption("2");
  await panel.getByLabel("写入对象").selectOption("2");
  await panel.getByLabel("votes").selectOption("result");
  await click("接入并试运行");
  await page.locator("#commit-edits:enabled").waitFor();
  assert.equal(requests.at(-1).proposal.computation.bindings[1].inputs[0],"result:quorum");
  assert.equal(requests.at(-1).proposal.computation.models.length,1);
  await click("＋ 添加计算");
  await panel.getByLabel("写入对象").selectOption("1");
  await panel.getByLabel("写入属性").selectOption("2");
  await panel.getByLabel("模型标识").fill("pledge");
  await panel.getByLabel("用途").fill("根据盟约状态决定是否保留本票");
  await panel.getByLabel("参数名",{exact:false}).fill("pledge,valid");
  await panel.getByLabel("结果表达式").fill("valid ? pledge : 0");
  await panel.getByLabel("输入值 · 按参数顺序").fill("4,0");
  await panel.getByLabel("预期结果").fill("0");
  await panel.getByLabel("valid").selectOption("entity");
  await panel.getByLabel("对象",{exact:true}).selectOption("3");
  await panel.getByLabel("属性",{exact:true}).last().selectOption("3");
  await click("接入并试运行");
  await panel.getByText(/已有自动法则写入/).waitFor();
  await panel.getByLabel(/改用模型计算/).check();
  await click("接入并试运行");
  await page.locator("#commit-edits:enabled").waitFor();
  const extended = requests.at(-1).proposal.computation;
  assert.deepEqual(requests.at(-1).proposal.laws,[]);
  assert.equal(extended.models[1].id,"pledge");
  assert.deepEqual(extended.bindings[2].inputs,["self:2","entity:3:3"]);
  await click("＋ 添加计算");
  await panel.getByLabel("选用模型").selectOption("4");
  assert.equal(await panel.getByLabel("结果表达式").count(),0);
  await click("验证模型");
  await panel.getByText(/已通过 1 个测试/).waitFor();
  assert.deepEqual(requests.at(-1).model_spec,builtin);
  await click("取消");
  await click("＋ 添加计算");
  await panel.getByLabel("计算类型").selectOption("typed");
  await panel.getByLabel("写入属性").selectOption("1");
  await panel.getByLabel("模型标识").fill("witness");
  await panel.getByLabel("用途").fill("记录同盟称谓");
  await panel.getByLabel("参数名",{exact:false}).fill("label,rate,active");
  await panel.getByLabel("结果表达式").fill('active && rate > 0.5 ? label : ""');
  await panel.getByLabel("输入值 · 按参数顺序").fill('["同盟",0.75,true]');
  await panel.getByLabel("预期结果").fill('"同盟"');
  await panel.getByLabel("label",{exact:true}).selectOption("literal");
  await panel.getByLabel("常量 JSON 值").fill('"同盟"');
  await panel.getByLabel("属性",{exact:true}).first().selectOption("4");
  await panel.getByLabel("属性",{exact:true}).last().selectOption("3");
  await click("接入并试运行");
  await page.locator("#commit-edits:enabled").waitFor();
  const typed = requests.at(-1).proposal.computation;
  assert.equal(typed.models.at(-1).profile,"typed");
  assert.deepEqual(typed.models.at(-1).tests,[{args:["同盟",0.75,true],expected:"同盟"}]);
  assert.deepEqual(typed.bindings.at(-1).inputs,['literal:"同盟"',"self:4","self:3"]);
  await task("participation");
  await byId("compose-participation-enabled").check();
  await byId("compose-participation-editor").getByText("角色与权限",{exact:false}).first().click();
  assert.match(await byId("compose-participation-editor").textContent(),/推进一步/);
  await task("settings");
  await byId("property-3-1").fill("盟约\n已订");
  await byId("property-3-3").selectOption("true");
  await byId("property-3-4").fill("0.75");
  await page.locator("#commit-edits:enabled").waitFor();
  assert.deepEqual(requests.at(-1).proposal.entities[2].values,["盟约\n已订",2,true,0.75]);
  page.once("dialog",dialog => dialog.accept());
  await byId("world-select").selectOption(world.world_key);
  await page.locator('#world-preview-state:text-is("原世界")').waitFor();
  await task("models");
  await click("编辑计算");
  await panel.getByLabel("常量值").fill("4");
  await click("接入并试运行");
  await page.locator("#commit-edits:enabled").waitFor();
  const edit = requests.at(-1).edits[0];
  assert.equal(edit.kind,"computation");
  assert.deepEqual(edit.expected,opening.computation);
  assert.equal(edit.value.bindings[0].inputs[1],"const:4");
  await page.setViewportSize({width:370,height:770});
  // Wait for the compact-layout listener to close the desktop dock before reopening it.
  await page.locator('#toggle-editor[aria-expanded="false"]').click();
  await click("＋ 添加计算");
  assert.equal(await panel.evaluate(el => el.scrollWidth <= el.clientWidth+1),true);
  await click("取消");
  assert.deepEqual(errors,[]);
} finally {
  await browser.close();
}
