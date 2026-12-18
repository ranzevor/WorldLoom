const element=(parent,tag,text,cls)=>{
  const item=document.createElement(tag);
  if (text!=null) item.textContent=text;
  if (cls) item.className=cls;
  parent.append(item);
  return item;
};

function control(parent,title,value,options) {
  const label=element(parent,"label",title);
  const input=element(label,options?"select":"input");
  if (options) {
    for (const [id,text] of options) input.add(new Option(text,String(id)));
    if (![...input.options].some(option=>option.value===String(value))) input.add(new Option("#"+value,String(value)));
  }
  input.value=value??"";
  return input;
}
function numeric(parent,title,value,min=0,max=Number.MAX_SAFE_INTEGER) {
  const input=control(parent,title,value);
  input.type="number";
  input.step="1";input.min=min;input.max=max;
  return input;
}
function action(parent,title,click) {
  const command=element(parent,"button",title,"wl-text-btn");
  command.type="button";command.onclick=click;
  return command;
}
const changed=parent=>parent.dispatchEvent(new Event("input",{bubbles:true}));

export function pathEditor(goal,{objects=[],actor,filter,enabled=true}={}) {
  const root=document.createElement("div");
  root.className="probe-editor";
  const itemList=element(root,"div",null,"probe-editor");
  const redraw=()=>{
    itemList.replaceChildren();
    const routes=goal.routes||[];
    add.disabled=!enabled || !objects.length || routes.length>=16;
    root.hidden=!routes.length && add.disabled;
    for (const [index,path] of routes.entries()) {
      const block=element(itemList,"div",null,"gp-item agent-goal-condition");
      element(block,"strong","关系路径 "+(index+1));
      const endpoints=element(block,"div",null,"gp-row agent-goal-pair");
      const values=[...objects];
      for (const key of ["from","to"]) {
        const input=control(endpoints,key==="from"?"起点":"终点",path[key],values);
        input.oninput=()=>{path[key]=values.find(row=>String(row[0])===input.value)?.[0]??path[key];};
      }
      const form=element(block,"div",null,"gp-row agent-goal-pair");
      const direction=control(form,"通行方向",path.direction||"out",[["out","沿关系"],["in","逆关系"],["both","双向"]]);
      direction.oninput=()=>path.direction=direction.value;
      const want=control(form,"可见路径",path.present===false?"absent":"present",[["present","可达"],["absent","不可达"]]);
      want.oninput=()=>path.present=want.value==="present";
      const time=element(block,"div",null,"gp-row agent-goal-pair");
      const timing=control(time,"通行规则",path.timing||"snapshot",[["snapshot","当前最低成本"],["earliest","按有效期最早到达"]]);
      const delay=numeric(time,"出发延迟",path.depart_after??0);
      const explain=element(block,"small","每段成本代表经过时长，总成本包含等待时间。只能在生效后出发，最迟于到期时抵达。");
      const toggle=()=>{
        explain.hidden=delay.parentElement.hidden=timing.value!=="earliest";
      };
      toggle();
      delay.oninput=()=>{if (delay.value) path.depart_after=delay.valueAsNumber;else delete path.depart_after;};
      timing.oninput=()=>{
        if (timing.value==="earliest") {path.timing="earliest";delay.oninput();}
        else {delete path.depart_after;delete path.timing;}
        toggle();
      };
      const limits=element(block,"div",null,"gp-row agent-goal-pair");
      const depth=numeric(limits,"最多跳数",path.depth??64,1,512);
      depth.required=true;depth.oninput=()=>path.depth=depth.valueAsNumber;
      const max=numeric(limits,"成本上限 · 可留空",path.max_cost);
      max.oninput=()=>{if (max.value==="")delete path.max_cost;else path.max_cost=max.valueAsNumber;};
      const observe=control(block,"约束时点",path.throughout?"all":"end",[["end","目标达成时"],["all","起点与每次行动后"]]);
      observe.oninput=()=>path.throughout=observe.value==="all";
      const rule=control(block,"通行范围",path.costs?"table":path.cost_property?"property":"name",[["name","每段成本为一"],["table","按关系名设置成本"],["property","按关系属性计价"]]);
      const policy=element(block,"div",null,"probe-editor");
      const drawPolicy=()=>{
        policy.replaceChildren();
        if (rule.value!=="table") {
          if (rule.value==="property") {
            const attribute=control(policy,"成本属性名",path.cost_property||"");
            attribute.required=true;attribute.maxLength=64;
            attribute.oninput=()=>{path.cost_property=attribute.value.trim();};
            element(policy,"small","仅使用在该属性上有非负整数成本的关系。");
          }
          const label=control(policy,"关系名 · 留空允许所有可见关系",path.label||filter||"");
          label.maxLength=96;
          label.oninput=()=>{
            if (label.value.trim()) path.label=label.value.trim();
            else delete path.label;
          };
          return;
        }
        const entries=Object.entries(path.costs||{});
        if (!entries.length) entries.push([filter||"",1]);
        const rows=element(policy,"div",null,"probe-editor");
        const update=()=>{
          const pairs=[],used=new Set();
          for (const row of rows.children) {
            const [key,cost]=row.querySelectorAll("input");
            const name=key.value.trim();
            key.setCustomValidity(used.has(name)?"同一关系名只能设置一次。":!name?"请填写关系名。":"");
            used.add(name);
            pairs.push([name,cost.valueAsNumber]);
          }
          path.costs=Object.fromEntries(pairs);
          append.disabled=pairs.length>=128;
        };
        const addCost=(name,value)=>{
          const row=element(rows,"div",null,"gp-row agent-goal-pair");
          const key=control(row,"允许的关系名",name),cost=numeric(row,"每段成本",value);
          key.maxLength=96;key.required=cost.required=true;
          key.oninput=cost.oninput=update;
          action(row,"移除",()=>{
            row.remove();
            if (!rows.children.length) {rule.value="name";rule.oninput();}
            else update();
            changed(block);
          });
        };
        const append=action(policy,"＋ 通行关系",()=>{addCost("",1);update();changed(block);});
        for (const [name,value] of entries) addCost(name,value);
        update();
      };
      rule.oninput=()=>{
        delete path.label;delete path.costs;delete path.cost_property;
        if (rule.value==="table") path.costs={};
        else if (filter) path.label=filter;
        drawPolicy();
      };
      drawPolicy();
      const omit=control(block,"绕行对象编号 · 逗号分隔",(path.exclude||[]).join(","));
      omit.oninput=()=>{
        const ids=omit.value.split(/[,，\s]+/).filter(Boolean);
        const valid=ids.every(s=>/^[1-9]\d*$/.test(s) && (typeof path.from==="string" || Number.isSafeInteger(Number(s))));
        omit.setCustomValidity(!valid?"需要正整数编号。":new Set(ids).size<ids.length?"请删除重复的编号。":"");
        if (ids.length) path.exclude=typeof path.from==="string"?ids:ids.map(Number);
        else delete path.exclude;
      };
      action(block,"移除路径",()=>{
        goal.routes.splice(index,1);
        if (!goal.routes.length) delete goal.routes;
        redraw();changed(root);
      });
    }
  };
  const add=action(root,"＋ 关系路径",()=>{
    const from=objects.find(([id])=>String(id)===String(actor))?.[0]??objects[0][0];
    const to=objects.find(([id])=>String(id)!==String(from))?.[0]??from;
    (goal.routes??=[]).push({from,to,present:true,depth:64,...(filter?{label:filter}:{})});
    redraw();changed(root);
  });
  redraw();
  return root;
}

export function showPath(parent,value,choose) {
  const box=element(parent,"div",null,"relation-route");
  const timed=value.timing==="earliest";
  const label=value.found?value.legs.length+" 跳 · "+(timed?
    "时刻 "+value.depart+" 出发，"+value.arrival+" 到达 · 耗时 ":"总成本 ")+value.total_cost:
    "在指定条件和可见关系内不可达";
  element(box,"p",value.from+" → "+value.to+" · "+label,"bp-hint");
  if (!value.found) return;
  const steps=element(box,"ol");
  for (const leg of value.legs) {
    const row=element(steps,"li");
    const caption=[leg.from,leg.reversed?"←":"→",leg.to,leg.label,timed?
      ((Number(leg.wait)>0?"· 等待 "+leg.wait+" ":"")+"· "+leg.depart+" → "+leg.arrival):
      "· 成本 "+leg.cost,leg.until!=null?"· "+leg.until+" 到期":""].filter(Boolean).join(" ");
    if (choose) action(row,caption,()=>choose(leg));
    else row.textContent=caption;
  }
}
