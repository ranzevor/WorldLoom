import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { rpcHeaders, rpcMessage } from "../../apps/worldloom-client/mcp-transport.js";
import { resolve } from "node:path";
import { mkdtempSync, readFileSync, unlinkSync, rmdirSync, existsSync } from "node:fs";
import { tmpdir } from "node:os";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { setTimeout as delay } from "node:timers/promises";

const root = fileURLToPath(new URL("../../",import.meta.url));
let origin, author;

async function post(path,user,body,status = 200) {
  const response = await fetch(origin+path,{method:"POST",body:JSON.stringify(body),redirect:"error",
    headers:{"Content-Type":"application/json",...(path==="/mcp" && rpcHeaders()),...(user && {Authorization:"Bearer "+user})},
    signal:AbortSignal.timeout(15000)});
  const data = await response.json();
  assert.equal(response.status,status,path+" "+(data.error || ""));
  return data;
}

async function tool(user,name,args,status=200) {
  const message=rpcMessage("tools/call",{name:"worldloom_"+name,arguments:args},randomUUID());
  const {result}=await post("/mcp",user,message);
  const view=result.structuredContent;
  assert.equal(result.isError ? view.status : 200,status,view.error);
  assert.equal(view.ok,status===200);
  return view;
}
const compose = (body,status) => tool(author,"authoring_compose",body,status);
const release = body => tool(author,"authoring_release",{...body,confirm:true,request_id:randomUUID()});
const login = async username => (await post("/api/v1/auth/session","",{username,role:"player"})).token;
async function publish(proposal,world_id) {
  const {steps,preview_id} = await compose({op:"preview",proposal});
  const {draft} = await compose({op:"save",proposal,steps,preview_id,request_id:randomUUID()});
  const ref = {draft_id:draft.draft.resource.id,expected_revision:String(draft.draft.revision)};
  const published = await release({op:"publish",...ref});
  const {world_key} = await release({op:"create",world_id,release_ref:published.release.reference});
  return {world_key,...ref};
}

function game(world_key,user) {
  const player = (op,args = {},status) => post("/api/v1/play/blueprint",user,{world_key,op,...args},status);
  const act = (view,rule_id,params = {},status) => player("act",{role_id:view.player.role_id,
    expected_revision:view.revision,rule_id,...params},status);
  const agent = (op,args,status) => tool(user,"play_agent",{world_key,op,...args},status);
  return {player,act,agent};
}

const action = (name,field,amount,extra={}) => ({
  name,trigger:"action",entity:1,field,op:"set",amount,period:0,source:0,threshold:0,otherwise:0,...extra,
});
const condition = (entity_id,field_id,value) => ({entity_id,field_id,op:"eq",value});
const ordered = {strategy:"first_available"};

async function shared(user) {
  const proposal = {
    kind:"blueprint",title:"Shared role",summary:"Role order and transitions",links:[],
    fields:[{name:"phase",unit:""}],entities:[{name:"a",values:[0]}],
    laws:[action("complete",1,2),action("reset",1,0),action("start",1,1),action("abort",1,-1)],
    gameplay:{
      roles:[{id:"shared",title:"Shared",actor_id:1,shared:true,player_allowed:true,agent_allowed:true,
        rule_ids:[2,4,5,3]}],
      actions:[{rule_id:2,conditions:[condition(1,1,1)]},{rule_id:4,conditions:[condition(1,1,0)]}],
      scenes:[{title:"before",text:"A",conditions:[condition(1,1,0)]},
        {title:"after",text:"B",conditions:[condition(1,1,1)]}],
      endings:[{title:"done",outcome:"win",conditions:[condition(1,1,2)]},
        {title:"cancelled",outcome:"lose",conditions:[condition(1,1,-1)]}],
      restart_rule_id:3,
    },
  };
  const {world_key,...ref} = await publish(proposal,"shared-seat");
  const preview = await compose({op:"rehearse",...ref,trial_inputs:[{rule_id:4},{rule_id:2}]});
  assert.equal(preview.ending.outcome,"win");

  const {player,act,agent} = game(world_key,user);
  const start = await player("join",{role_id:"shared"});
  assert.equal(start.scene.title,"before");
  assert.equal(start.choices.find(c=>c.rule_id==="2").available,false);
  await act(start,"2",{},409);
  const joined = await agent("join",{role_id:"shared"});
  assert.equal(joined.player.actor_id,joined.companion.actor_id);
  await agent("act",{...ordered,rule_id:"4"},400);
  await agent("act",{action_name:"sta"},400);
  const next = await agent("act",{...ordered,role_id:"shared",expected_revision:start.revision});
  assert.equal(next.strategy,ordered.strategy);
  assert.deepEqual(next.actions,[{rule_id:"4"}]);
  assert.equal(next.scene.title,"after");
  await act(start,"2",{},409);
  await agent("act",{...ordered,expected_revision:start.revision},409);
  let view = await agent("act",{action_name:"complete",expected_revision:next.revision});
  assert.deepEqual(view.ending,preview.ending);
  assert.deepEqual(view.choices.map(c=>c.rule_id),["3"]);
  assert.equal((await agent("act",ordered,409)).code,"game_ended");
  await act(view,"4",{},409);
  view = await act(view,"3");
  assert.deepEqual(view.entities,start.entities);
  view = await agent("act",{actions:[{rule_id:"5"}]});
  assert.equal(view.ending.outcome,"lose");
}

async function separate(user) {
  const enabled = condition(2,1,1);
  const proposal = {
    kind:"blueprint",title:"Independent roles",summary:"Bound targets and parameters",links:[],
    fields:[{name:"active",unit:""},{name:"value",unit:""}],
    entities:[{name:"a",values:[0,0]},{name:"b",values:[0,0]}],
    laws:[action("enable",1,1,{selector:"target"}),action("write",2,1,{selector:"actor",use_parameter:true}),
      action("return",2,1,{selector:"target",use_parameter:true})],
    gameplay:{hide_unavailable:true,roles:[
      {id:"a",title:"A",actor_id:1,shared:false,player_allowed:true,agent_allowed:false,rule_ids:[2]},
      {id:"b",title:"B",actor_id:2,shared:false,player_allowed:false,agent_allowed:true,rule_ids:[3,4]},
    ],actions:[
      {rule_id:2,targets:[2]},
      {rule_id:3,parameter:{label:"n",min:1,max:4},conditions:[enabled]},
      {rule_id:4,targets:[1],parameter:{label:"m",min:2,max:2},conditions:[enabled,condition(1,2,0)]},
    ]},
  };
  const {world_key} = await publish(proposal,"independent-seats");
  const {player,act,agent} = game(world_key,user);
  await player("join",{role_id:"b"},403);
  const start = await player("join",{role_id:"a"});
  await game(world_key,await login("other")).player("join",{role_id:"a"},409);
  await agent("join",{role_id:"a"},403);
  const joined = await agent("join",{role_id:"b"});
  assert.deepEqual(joined.companion_choices,[]);
  assert.equal((await agent("act",ordered,409)).code,"action_unavailable");
  assert.deepEqual(start.choices[0].targets.map(t=>t.id),["2"]);
  await act(start,"3",{parameters:"3"},403);
  await act(start,"2",{target:"1"},403);
  await act(start,"2",{target:"2",actor_id:"2"},400);
  const cue = await act(start,"2",{target:"2"});
  assert.equal(cue.changes[0].entity_id,"2");
  await agent("act",{action_name:"write"},400);
  const fixed = await agent("act",{...ordered,expected_revision:cue.revision});
  assert.deepEqual(fixed.actions,[{rule_id:"4",target:"1",parameters:"2"}]);
  assert.equal((await agent("act",ordered,409)).code,"choice_required");
  const variable = {role_id:"b",rule_id:"3",expected_revision:fixed.revision};
  await agent("act",{...variable,parameters:"5"},400);
  const result = await agent("act",{...variable,parameters:"4"});
  assert.deepEqual(result.entities.map(e=>e.fields.value),[2,4]);
  assert.equal((await player("leave")).companion,null);
}

async function withHost(exercise) {
  origin=author=undefined;
  const folder=mkdtempSync(resolve(tmpdir(),"wl-client-"));
  const access=resolve(folder,"author.json");
  const host = spawn(resolve(process.argv[2]), ["--bootstrap-token-file",access,"--host","127.0.0.1","--port","0","--manual-world-clock",
    "--packages-dir",resolve(root,"worlds")],
    {cwd:root,windowsHide:true,stdio:["ignore","pipe","ignore"]});
  const closed = new Promise(done=>host.once("close",done));
  try {
    createInterface({input:host.stdout}).on("line",line=>{
      origin ||= line.match(/listening on (http:\/\/127\.0\.0\.1:\d+)/)?.[1];
      if (origin && !author) author=JSON.parse(readFileSync(access,"utf8")).author_token;
    });
    for (let i=0;i<200 && !(origin && author);i++) {
      assert.equal(host.exitCode,null);
      await delay(100);
    }
    assert.ok(origin && author);
    await exercise();
  } finally {
    host.kill();
    await closed;
    if (existsSync(access)) unlinkSync(access);
    rmdirSync(folder);
  }
}

await withHost(async()=>{
  const user = await login("participant");
  await shared(user);
  await separate(user);
});
