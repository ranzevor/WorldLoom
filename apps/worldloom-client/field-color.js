import {numericProgram} from "./application.js";
const clamp=(n,a,b)=>Math.max(a,Math.min(b,n));
const palette = [[16,30,63],[33,86,127],[35,148,148],[131,201,149],[245,215,134],[242,153,97],[203,86,74]];

const ramps=new WeakMap();
function ramp(field) {
  if (ramps.has(field)) return ramps.get(field);
  const custom=field.style?.palette;
  const stops=custom?.length>=2 ? custom.map(({value,color})=>[value,
    parseInt(color.slice(1,3),16),parseInt(color.slice(3,5),16),parseInt(color.slice(5,7),16),color.length===9?parseInt(color.slice(7,9),16):255]) :
    palette.map((rgb,i)=>[field.low+i*(field.high-field.low)/(palette.length-1),...rgb]);
  ramps.set(field,stops);
  return stops;
}

export function fill(buffer,at,value,field) {
  if (value==null) return;
  const colors=ramp(field);
  let low=0,high=colors.length-1;
  while (low+1<high) {
    const mid=(low+high)>>1;
    if (colors[mid][0]<=value) low=mid;
    else high=mid;
  }
  const a=colors[low],b=colors[high],t=clamp((value-a[0])/(b[0]-a[0]),0,1);
  for (let i=1;i<=3;i++) buffer[at+i-1]=a[i]+(b[i]-a[i])*t;
  buffer[at+3]=(a[4]??255)+(b[4]??255)*t-(a[4]??255)*t;
}

export function colorProgram(field,grid,sampler) {
  const style=field.style||{},bindings=Object.entries(style.inputs||{});
  const shader=style.shader && numericProgram(style.shader,
    ["u","v","value","low","high","r","g","b","a","dx","dy","edge","time",...bindings.map(([alias])=>alias)]);
  const channels=bindings.map(([,id])=>{
    const source=id===field.id?grid:grid.channels?.[id];
    if (!source) throw Error("该图层缺少着色输入 "+id);
    return sampler(source,style.sampling);
  });
  const opacity=style.opacity??1;
  if (shader) {
    shader.inputs[3]=field.low;
    shader.inputs[4]=field.high;
    shader.inputs[12]=Number(grid.world_time);
  }
  return (data,at,value,u,v,x,y,edge,dx,dy)=>{
    if (value==null) return;
    fill(data,at,value,field);
    if (!shader) {data[at+3]*=opacity;return;}
    const vars=shader.inputs;
    vars[0]=u;vars[1]=v;vars[2]=value;
    vars[5]=data[at];vars[6]=data[at+1];vars[7]=data[at+2];vars[8]=data[at+3];
    vars[9]=dx;vars[10]=dy;vars[11]=edge;
    for (let k=0;k<channels.length;k++) {
      const sample=channels[k](x,y);
      if (sample==null) {data[at+3]=0;return;}
      vars[13+k]=sample;
    }
    const rgba=shader.run();
    if (!rgba) {data[at+3]=0;return;}
    data[at]=rgba[0];data[at+1]=rgba[1];data[at+2]=rgba[2];
    data[at+3]=(rgba[3]??data[at+3])*opacity;
  };
}

export function surfaceQuery(field,region) {
  const channels=[...new Set(Object.values(field.style?.inputs||{}))].filter(id=>id!==field.id);
  return {layer:field.id,region,...(channels.length?{channels}:{})};
}
