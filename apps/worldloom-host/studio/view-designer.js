import {pointLayers} from "/play/application.js";
import {hasParameter,hasTarget} from "./blueprint-actions.js";
import {drawingEditor,sceneLibrary} from "./drawing-editor.js";
const components=[
  ["table","数据表"],["cards","对象条目"],["record","所选对象"],["summary","分组统计"],
  ["trend","观察趋势"],["chart","数值对比"],["diagram","关系图"],["directory","对象名录"],
  ["marks","自绘场景"],["space","空间"],["layers","连续场"],["actions","行动"],["","自定义组件"]
];
const metrics=new Set(["table","cards","record","summary","trend","chart","diagram","directory"]);
const range=n=>Array.from({length:n},(_,i)=>[i+1,String(i+1)]);
const same=(a,b)=>String(a)===String(b);

export class ViewDesigner {
  constructor(editor,source,ui) {
    this.source=source;
    this.editor=editor;
    this.ui=ui;
    this.boards=structuredClone(source.views||[]);
    this.fields=source.fields.flatMap((f,i)=>f.visibility==="author_only"?[]:[[i+1,f.label||f.name,f.kind||"int"]]);
    this.categories=[...new Set(source.entities.map(e=>e.category||"entity"))].map(k=>[k,k]);
    this.axes=this.fields.filter(([,_,type])=>type==="real"||type==="int");
    this.custom=new WeakSet();
  }

  write(target,enabled) {
    if (!this.boards.length) {delete target.views;return;}
    const views=structuredClone(this.boards);
    for (const board of views) {
      board.title=board.title.trim();
      if (board.roles && !enabled) throw Error("请打开角色分配或为视图「"+board.title+"」选择全部参与者。");
      for (const panel of board.panels) {
        if (panel.title && !panel.title.trim()) delete panel.title;
      }
    }
    target.views=views;
  }

  issue() {
    for (const board of this.boards) {
      if (!board.title.trim()) return "请填写作品视图名称。";
      if (!board.panels.length) return "每个作品视图至少需要一个面板。";
      for (const cue of board.feedback||[]) {
        if (!cue.text?.trim()) return "请填写反馈文字。";
        if (cue.rule_id && !this.editor.rules.some(([id])=>same(id,cue.rule_id))) return "请重新选择反馈对应的行动。";
        if (cue.field && !this.fields.some(([id])=>same(id,cue.field))) return "反馈需要可见的属性。";
        if (cue.notes?.reduce((t,n)=>t+n.ms+(n.gap||0),0)>8000) return "每组提示音最多持续 8 秒。";
      }
      if (board.roles && (!this.editor.enabled || !board.roles.every(id=>this.editor.data.roles.some(role=>same(id,role.id)))))
        return "视图「"+board.title+"」仍绑定已移除的角色，请重新选择。";
      for (const panel of board.panels) {
        if (!panel.type || !/^[a-z][a-z0-9.-]{0,79}$/.test(panel.type)) return "请输入组件的注册标识。";
        if (panel.actions?.some(id=>!this.editor.rules.some(([key])=>same(key,id))))
          return "请移除视图「"+board.title+"」中已经删除的行动。";
        for (const button of panel.interactions||[]) {
          const action=this.editor.catalog.rules.find(rule=>same(rule.id,button.rule_id));
          if (!button.title?.trim()) return "请为交互按钮填写文字。";
          if (!action || panel.actions && !panel.actions.some(id=>same(id,button.rule_id)))
            return "按钮「"+button.title+"」引用的行动已离开组件，请重新选择。";
          const ports=this.interactionPorts(action);
          for (const [id,origin] of Object.entries(button.inputs||{})) {
            if (!ports.some(port=>port.id===id)) return "请处理已移除的参数 "+id;
            if (["u","v"].includes(origin.source) && !pointLayers(this.source.application,panel,this.editor.layerDefs).length) return "请为「"+button.title+"」指定地图图层或更换取值方式。";
            if (origin.field && !this.fields.some(([key])=>same(key,origin.field))) return "请重新为 "+id+" 选择可用属性。";
          }
        }
        if (panel.type==="marks" && panel.graphics) {
          const check=value=>{
            if (!value || typeof value!=="object") return "";
            if (value.domain && value.domain[0]===value.domain[1]) return "数值映射的输入起点与终点不能相同。";
            const field=value.field??value.reading;
            if (field!=null && !this.fields.some(([id])=>same(id,field)))
              return "视图「"+board.title+"」的图形需要可见属性。";
            for (const child of Object.values(value)) {
              const issue=check(child);
              if (issue) return issue;
            }
            return "";
          };
          const issue=check(panel.graphics);
          if (issue) return issue;
        }
        if (panel.type==="space" && !panel.projection && !this.source.application?.spaces?.length)
          return "空间面板需要指定作品空间或选择投影和通道。";
        if (panel.type==="space" && panel.projection && panel.channels) {
          const axes=this.mapping(panel.projection);
          const ids=axes.map(([key])=>panel.channels[key]);
          if (ids.some(id=>!id) || new Set(ids.map(String)).size!==ids.length)
            return "空间组件需要为每个方向选择不同的数值属性。";
        }
      }
    }
    return "";
  }

  mapping(mode) {
    if (mode==="globe"||mode==="atlas" || this.source.application?.projections?.[mode]?.domain==="angular") return [["longitude","经度"],["latitude","纬度"]];
    const pairs=[["x","横坐标"],["y","纵坐标"]];
    if (mode==="volume") pairs.push(["z","第三坐标"]);
    return pairs;
  }

  optional(container,name,options,record,field,refresh=false) {
    const {select,label}=this.ui;
    container.append(label(name,select(name,[["","不指定"],...options],record[field]??"",id=>{
      if (id==="") delete record[field];
      else record[field]=id;
      if (refresh) this.editor.render();
    })));
  }

  many(title,record,field,choices,available="留空显示全部") {
    const {pickMany}=this.ui;
    const selected=record[field]||[];
    const keys=choices.map(([id])=>String(id));
    const missing=selected.filter(id=>!keys.includes(String(id))).map(id=>[id,"已移除 · "+id]);
    const box=pickMany(title+" · "+available,[...choices,...missing],selected);
    box.oninput=()=>{
      if (selected.length) record[field]=selected;
      else delete record[field];
    };
    return box;
  }

  controls(items,index,key,unit) {
    const {row}=this.ui;
    const command=(name,callback)=>this.editor.command(name,callback,key);
    const move=delta=>()=>{const [item]=items.splice(index,1);items.splice(index+delta,0,item);};
    const group=row();
    if (index) group.append(command("上移",move(-1)));
    if (index+1<items.length) group.append(command("下移",move(1)));
    if (items.length>1 || items===this.boards) group.append(command("移除"+unit,()=>{items.splice(index,1);}));
    return group;
  }

  panel(board,index,open) {
    const {node,section,label,select,toggle,row}=this.ui;
    const panel=board.panels[index],type=panel.type;
    const item=components.find(([id])=>id===type);
    const key="panel:"+board.id+":"+index;
    const box=section(key,(index+1)+" · "+(panel.title||item?.[1]||type),open);
    const custom=this.custom.has(panel)||!item||!type;
    const change=value=>{
      const next={type:value};
      if (panel.span) next.span=panel.span;
      if (panel.title) next.title=panel.title;
      if (panel.interactions) next.interactions=panel.interactions;
      if (value==="") this.custom.add(next);
      if (value==="summary") next.aggregate="count";
      board.panels[index]=next;
      this.editor.render();
    };
    box.append(row(label("表现组件",select("表现组件",components,custom?"":type,change)),
      label("占用列数",select("占用列数",range(board.columns||1),panel.span||1,v=>panel.span=v))),
      this.editor.text("面板标题 · 可留空",panel,"title",true));
    if (custom) {
      box.append(this.editor.text("组件注册标识",panel,"type"));
      const options=node("textarea");
      options.value=JSON.stringify(panel.options||{},null,2);
      options.rows=5;
      options.spellcheck=false;
      options.oninput=()=>{
        try {
          const value=JSON.parse(options.value);
          if (!value || Array.isArray(value) || typeof value!=="object") throw Error();
          panel.options=value;
          options.setCustomValidity("");
        } catch {options.setCustomValidity("组件选项应为 JSON 对象。");}
      };
      box.append(label("组件选项",options));
    }
    const active=!custom?type:"";
    if (active==="actions") {
      box.append(this.many("行动",panel,"actions",this.editor.rules));
    } else if (active==="layers") {
      this.optional(box,"连续场",this.editor.catalog.layers,panel,"layer",true);
    } else {
      const filters=section("filter:"+key,"筛选与排序",open);
      this.optional(filters,"对象分类",this.categories,panel,"category");
      filters.append(this.many("对象",panel,"objects",this.editor.catalog.actors));
      this.optional(filters,"排序属性",this.fields,panel,"order_by");
      filters.append(toggle("降序",panel.descending,on=>panel.descending=on));
      const maximum=node("input");
      maximum.type="number";
      maximum.min=1;
      maximum.max=512;
      maximum.value=panel.max_rows??"";
      maximum.placeholder="全部";
      maximum.oninput=()=>{
        if (!maximum.value) delete panel.max_rows;
        else panel.max_rows=maximum.valueAsNumber;
      };
      filters.append(label("最多显示对象数",maximum));
      if (["diagram","cards","directory","record","marks"].includes(active)||custom)
        filters.append(this.editor.text("关系名称 · 可留空",panel,"relation",true));
      box.append(filters);
      if (active==="summary") {
        this.optional(box,"分组依据 · 默认分类",this.fields,panel,"group_by");
        box.append(label("统计方式",select("统计方式",[["count","计数"],["sum","求和"],["mean","平均值"],
          ["min","最小值"],["max","最大值"]],panel.aggregate||"count",value=>{
            panel.aggregate=value;
            this.editor.render();
          })));
      }
      if ((metrics.has(active)||custom) && !(active==="summary" && (panel.aggregate||"count")==="count")) {
        const choices=["summary","chart","trend"].includes(active)?this.axes:this.fields;
        box.append(this.many("显示属性",panel,"fields",choices));
      }
      if (active==="marks") drawingEditor(this,panel,box,key,open,this.lifecycle.signal);
      if (active==="space") {
        const spaces=this.source.application?.spaces||[];
        const modes=[["","使用作品空间"],...spaces.map(s=>["space:"+s.id,s.title+" · "+s.id]),
          ["plane","平面"],["volume","三维坐标"],["atlas","经纬图"],["globe","球面"],
          ...Object.keys(this.source.application?.projections||{}).map(id=>[id,id])];
        box.append(label("投影",select("投影",modes,panel.space?"space:"+panel.space:panel.projection||"",mode=>{
          delete panel.channels;delete panel.projection;delete panel.space;
          if (mode.startsWith("space:")) {
            panel.space=mode.slice(6);
            delete panel.layer;
            this.editor.render();return;
          }
          if (mode==="plane"||mode==="volume") delete panel.layer;
          if (mode) {
            panel.projection=mode;
            panel.channels=Object.fromEntries(this.mapping(mode).map(([axis],i)=>[axis,this.axes[i]?.[0]||""]));
          } else delete panel.projection;
          this.editor.render();
        })));
        {
          const ids=pointLayers(this.source.application,{...panel,layer:undefined},this.editor.layerDefs);
          const surfaces=this.editor.layerDefs.filter(item=>ids.includes(item.id)).map(item=>[item.id,item.title||item.id]);
          if (surfaces.length) this.optional(box,"球面底图",surfaces,panel,"layer",true);
        }
        if (panel.projection && panel.channels) {
          const map=panel.channels;
          for (const [axis,name] of this.mapping(panel.projection))
            box.append(label(name,select(name,[["","选择数值属性"],...this.axes],map[axis]||"",value=>map[axis]=value)));
          this.optional(box,"大小",this.axes,map,"magnitude");
          this.optional(box,"颜色",this.fields,map,"color");
          this.optional(box,"空间层",this.fields,map,"layer");
          if (map.longitude) box.append(node("p","角度单位支持度、毫度和弧度，留空按度处理。","wl-hint"));
        }
      }
    }
    this.addBindings(board,panel,box,key,open);
    box.append(this.controls(board.panels,index,"view:"+board.id,"面板"));
    return box;
  }

  interactionPorts(rule) {
    if (!rule) return [];
    const ports=rule.action?.arguments||[];
    if (ports.length) return ports;
    const scalar=this.editor.data.actions?.find(action=>same(action.rule_id,rule.id))?.parameter;
    return scalar || hasParameter(rule)?[{id:"parameter",kind:"int",label:scalar?.label||"数值"}]:[];
  }

  addBindings(board,panel,container,key,open) {
    const {node,section,label,select,scalar,row}=this.ui;
    const groupKey="interactions:"+key;
    const group=section(groupKey,"交互绑定 · "+(panel.interactions?.length||0),open);
    const rules=this.editor.catalog.rules.filter(rule=>!panel.actions || panel.actions.some(id=>same(id,rule.id)));
    if (!rules.length && !panel.interactions) return;
    group.append(node("p","在此组件下放置行动按钮。点击后填入角色有权读取的内容，玩家可调整参数再提交。","wl-hint"));
    const names=rules.map(rule=>[rule.id,rule.title]);
    const get=id=>rules.find(rule=>same(id,rule.id));
    const setAction=(item,rule)=>{
      if (!item.title || item.title===get(item.rule_id)?.title) item.title=rule.title;
      item.rule_id=rule.id;
      delete item.inputs;
      if (hasTarget(rule)) item.target="selection";
      else delete item.target;
    };
    const points=pointLayers(this.source.application,panel,this.editor.layerDefs);
    const inputEditor=(form,button,port,tag)=>{
      const origin=Object.hasOwn(button.inputs||{},port.id)?button.inputs[port.id]:null;
      const numeric=port.kind==="int"||port.kind==="real";
      const candidates=numeric?this.axes:this.fields.filter(field=>field[2]===port.kind);
      const options=[["","交给操作者填写"],["constant","固定值"]];
      if (candidates.length) options.push(["selection","所选对象的属性"],["actor","当前角色的属性"]);
      if (numeric) {
        options.push(["selection_id","所选对象编号"],["actor_id","角色对象编号"],["time","当前世界时间"]);
        if (points.length) options.push(["u","地图标记 · 横向比例"],["v","地图标记 · 纵向比例"]);
      }
      if (origin && !options.some(([id])=>id===origin.source)) options.push([origin.source,"需要重新选择来源"]);
      const block=section(tag,(port.label||port.id)+(port.unit?" · "+port.unit:""),open);
      block.append(label("取值方式",select("参数来源",options,origin?.source||"",value=>{
        const entries=Object.entries(button.inputs||{}).filter(([id])=>id!==port.id);
        if (value) {
          const next={source:value};
          if (["actor","selection"].includes(value)) next.field=candidates[0][0];
          if (value==="constant") next.value=port.default??port.options?.[0]??(numeric?port.min??0:port.kind==="bool"?false:"");
          entries.push([port.id,next]);
        }
        if (entries.length) button.inputs=Object.fromEntries(entries);
        else delete button.inputs;
        this.editor.render(tag);
      })));
      if (origin) {
        if (origin.source==="constant") {
          const field=port.options?.length?select("默认取值",port.options.map((option,i)=>[i,String(option)]),
            port.options.indexOf(origin.value),index=>origin.value=port.options[Number(index)]):
            scalar("固定值",port.kind,origin.value,val=>origin.value=val);
          block.append(label("固定值",field));
        }
        if (origin.source==="actor" || origin.source==="selection")
          block.append(label("读取属性",select("属性",candidates,origin.field,id=>origin.field=id)));
        if (numeric) {
          const change=(attr,value,base)=>{if (value===base) delete origin[attr];else origin[attr]=value;};
          block.append(row(label("乘以",scalar("乘以","real",origin.scale??1,value=>change("scale",value,1))),
            label("再加上",scalar("再加上","real",origin.offset??0,value=>change("offset",value,0)))));
          if (["u","v"].includes(origin.source)) {
            block.append(node("small","地图比例范围为 0 至 1，从左向右、从上到下递增。"));
            if (points.length && points.every(id=>this.editor.layerDefs.some(item=>item.id===id && item.projection==="sphere")))
              for (const [unit,factor] of [["度",1],["毫度",1000],["弧度",Math.PI/180]]) {
                block.append(this.editor.command((origin.source==="u"?"经度":"纬度")+" · "+unit,()=>{
                  origin.scale=(origin.source==="u"?360:-180)*factor;
                  origin.offset=(origin.source==="u"?-180:90)*factor;
                },tag));
              }
          }
          if (port.kind==="int") block.append(node("small","换算结果四舍五入为整数。"));
        }
      }
      form.append(block);
    };
    for (const [index,item] of (panel.interactions||[]).entries()) {
      const rule=get(item.rule_id),id=groupKey+":"+item.id;
      const form=section(id,item.title||"交互按钮",open);
      const events=[["button","按钮"],["select","选中对象"],["key","按键"]];
      if (["space","layers"].includes(panel.type)) events.push(["probe","选点取样"],["activate","双击画布"]);
      form.append(label("触发方式",select("触发方式",events,item.event||"button",event=>{
        item.event=event;
        if (event==="key") item.key="Enter";else delete item.key;
        this.editor.render(id);
      })));
      if (item.event==="key") form.append(this.editor.text("按键或键码",item,"key",false,true));
      const text=this.editor.text("交互名称",item,"title",false,true);
      text.lastChild.maxLength=128;
      text.lastChild.addEventListener("input",()=>form.firstChild.textContent=item.title);
      form.append(text,label("行动",select("行动",rule?names:[["","重新选择"],...names],rule?.id??"",value=>{
        const choice=get(value);
        if (!choice) return;
        setAction(item,choice);
        this.editor.render(id);
      })));
      if (rule && hasTarget(rule)) form.append(label("行动目标",select("目标",
        [["","手动选择"],["selection","组件当前选区"],["actor","当前角色"]],item.target||"",value=>{
          if (value) item.target=value;
          else delete item.target;
        })));
      const ports=this.interactionPorts(rule);
      for (const input of ports) inputEditor(form,item,input,id+":"+input.id);
      for (const binding of Object.keys(item.inputs||{})) {
        if (!ports.some(port=>port.id===binding)) form.append(this.editor.command("移除失效参数 "+binding,()=>{
          delete item.inputs[binding];
          if (!Object.keys(item.inputs).length) delete item.inputs;
        },id));
      }
      form.append(this.editor.command("移除按钮",()=>{
        panel.interactions.splice(index,1);
        if (!panel.interactions.length) delete panel.interactions;
      },groupKey));
      group.append(form);
    }
    if (rules.length && (panel.interactions?.length||0)<32) group.append(this.editor.command("＋ 添加交互按钮",()=>{
      const ids=new Set(board.panels.flatMap(part=>(part.interactions||[]).map(item=>item.id)));
      let next=1;
      while (ids.has("interaction"+next)) ++next;
      const button={id:"interaction"+next};
      setAction(button,rules[0]);
      (panel.interactions??=[]).push(button);
      return groupKey+":"+button.id;
    },groupKey));
    container.append(group);
  }

  cues(board,parent,open) {
    const {section,node,row,label,select,number,scalar}=this.ui;
    const groupKey="feedback:"+board.id;
    const group=section(groupKey,"事件反馈 · "+(board.feedback?.length||0),open);
    group.append(node("p","只有能感知事件的角色才会收到反馈。切换到这个视图可查阅近期消息。","wl-hint"));
    const events=[["started","行动开始"],["completed","行动完成"],["cancelled","行动取消"],
      ["changed","属性值变化"],["enter","开始满足条件"],["leave","不再满足条件"],
      ["connected","关系生效"],["ended","关系结束"]].filter(([on],i)=>
        i<3?this.editor.rules.length:i<6?this.fields.length:!!on);
    const fieldEvent=on=>["changed","enter","leave"].includes(on);
    const actionEvent=on=>["started","completed","cancelled"].includes(on);
    const useField=(record,id)=>{
      record.field=id;
      if (record.on==="changed") return;
      const kind=this.source.fields[Number(id)-1]?.kind;
      record.op="eq";
      record.value=kind==="bool"?true:kind==="text"?"":0;
    };
    const setup=(item,on)=>{
      const output={id:item.id,on,text:item.text};
      if (item.notes) Object.assign(output,{notes:item.notes,wave:item.wave||"sine",strength:item.strength??40});
      if (actionEvent(on)) {
        output.rule_id=item.rule_id??this.editor.rules[0][0];
        output.participant=item.participant||(this.editor.enabled?"self":"visible");
      }
      if (fieldEvent(on)) useField(output,item.field??this.fields[0][0]);
      if (on==="connected"||on==="ended") if (item.relation) output.relation=item.relation;
      return output;
    };
    for (const [index,item] of (board.feedback||[]).entries()) {
      const key=groupKey+":"+item.id;
      const body=section(key,item.text||"新反馈",open);
      const message=this.editor.text("显示文字",item,"text",false,true);
      message.lastChild.maxLength=512;
      message.lastChild.addEventListener("input",()=>body.firstChild.textContent=item.text||"新反馈");
      body.append(message,label("触发事件",select("事件",events,item.on,on=>{
        board.feedback[index]=setup(item,on);
        this.editor.render(key);
      })));
      if (actionEvent(item.on)) {
        body.append(row(label("行动",select("行动",this.editor.rules,item.rule_id,value=>item.rule_id=value)),
          label("涉及角色",select("涉及角色",[["self","本人行动"],["target","本人是目标"],["visible","可见的行动"]],
            item.participant||"self",value=>item.participant=value))));
      } else if (fieldEvent(item.on)) {
        body.append(label("属性",select("属性",this.fields,item.field,value=>{
          useField(item,value);
          this.editor.render(key);
        })));
        this.optional(body,"限定对象",this.editor.catalog.actors,item,"entity");
        body.append(this.editor.text("限定类别 · 可留空",item,"category",true));
        if (item.on!=="changed") {
          const type=this.source.fields[Number(item.field)-1]?.kind||"int";
          const ops=[["eq","等于"],["ne","不等于"]];
          if (type==="int" || type==="real") ops.push(["lt","小于"],["lte","不超过"],["gt","大于"],["gte","至少"]);
          body.append(row(label("比较",select("比较",ops,item.op,value=>item.op=value)),
            label("目标值",scalar("目标值",type,item.value,value=>item.value=value))));
        }
      } else body.append(this.editor.text("关系名 · 留空表示任意关系",item,"relation",true));
      const cmd=(text,fn)=>this.editor.command(text,fn,key);
      const sound=section(key+":tones",item.notes?.length?"提示音 · "+item.notes.length+" 个音符":"提示音 · 可选",open);
      if (item.notes?.length) {
        sound.append(row(label("波形",select("波形",[["sine","正弦"],["triangle","三角"],["square","方波"],["sawtooth","锯齿"]],
          item.wave||"sine",value=>item.wave=value)),label("音量",number("提示音量",item.strength??40,v=>item.strength=v,1,100))));
        item.notes.forEach((part,n)=>{
          sound.append(row(label("频率 · 赫兹",number("频率",part.hz,v=>part.hz=v,20,16000)),
            label("时长 · 毫秒",number("时长",part.ms,v=>part.ms=v,1,3000)),
            label("间隔 · 毫秒",number("间隔",part.gap??0,v=>{if (v) part.gap=v;else delete part.gap;},0,3000))));
          sound.append(cmd("移除第 "+(n+1)+" 个音符",()=>{
            item.notes.splice(n,1);
            if (!item.notes.length) {delete item.notes;delete item.wave;delete item.strength;}
          }));
        });
      }
      if ((item.notes?.length??0)<12) sound.append(cmd("＋ 添加音符",()=>{
        (item.notes??=[]).push({hz:item.notes?.at(-1)?.hz||440,ms:180});
        return key+":tones";
      }));
      body.append(sound,this.editor.command("移除反馈",()=>{
        board.feedback.splice(index,1);
        if (!board.feedback.length) delete board.feedback;
      },groupKey));
      group.append(body);
    }
    if ((board.feedback?.length??0)<64) group.append(this.editor.command("＋ 添加反馈",()=>{
      const list=board.feedback??=[];
      let id=1;
      while (list.some(item=>item.id==="cue_"+id)) ++id;
      const next=setup({id:"cue_"+id,text:""},events[0][0]);
      list.push(next);
      return groupKey+":"+next.id;
    },groupKey));
    parent.append(group);
  }

  render(open) {
    this.lifecycle?.abort();
    this.lifecycle=new AbortController();
    const {section,node,label,select,row}=this.ui;
    const group=section("views","作品视图 · "+this.boards.length,open);
    group.append(node("p","第一个可用视图会在进入世界时打开。各面板共享选择，显示内容以角色视野为准。","wl-hint"));
    this.boards.forEach((board,index)=>{
      const key="view:"+board.id;
      const box=section(key,board.title||"未命名视图",open);
      const title=this.editor.text("视图名称",board,"title");
      title.lastChild.addEventListener("input",()=>box.firstChild.textContent=board.title||"未命名视图");
      box.append(row(title,label("列数",select("列数",range(4),board.columns||1,value=>{
        board.columns=value;
        for (const item of board.panels) if (item.span>value) item.span=value;
        this.editor.render();
      }))));
      if (this.editor.enabled||board.roles)
        box.append(this.many("限定角色",board,"roles",this.editor.enabled?this.editor.data.roles.map(r=>[r.id,r.title]):[],"留空对所有人开放"));
      board.panels.forEach((_,n)=>box.append(this.panel(board,n,open)));
      const add=this.editor.command("＋ 添加面板",()=>{
        board.panels.push({type:"table"});
        return "panel:"+board.id+":"+(board.panels.length-1);
      });
      add.disabled=board.panels.length>=24;
      this.cues(board,box,open);
      sceneLibrary(this,board,box,open,this.lifecycle.signal);
      box.append(add,this.controls(this.boards,index,"views","视图"));
      group.append(box);
    });
    const create=this.editor.command("＋ 新建作品视图",()=>{
      let n=1;
      while (this.boards.some(b=>b.id==="view_"+n)) ++n;
      const view={id:"view_"+n,title:"视图 "+n,columns:1,panels:[{type:"table"}]};
      this.boards.push(view);
      return "view:"+view.id;
    });
    create.disabled=this.boards.length>=32;
    group.append(create);
    return group;
  }
}
