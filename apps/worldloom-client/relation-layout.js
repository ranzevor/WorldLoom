// Directed layers are formed on the acyclic graph of strongly connected
// components. All traversals use explicit stacks, including for long chains.
export function relationLayout(objects,links,columns) {
  const vertices=new Map();
  for (const entity of objects) {
    const id=String(entity.id);
    if (!vertices.has(id)) vertices.set(id,{id,rank:-1,order:vertices.size,in:[],out:[],cluster:null});
  }
  const groups=new Map(),edges=[];
  for (const link of links) {
    const a=vertices.get(String(link.from??link.from_entity)),b=vertices.get(String(link.to??link.to_entity));
    if (!a || !b) continue;
    const key=a.order<b.order?a.id+"/"+b.id:b.id+"/"+a.id;
    const pair=groups.get(key)||[];
    if (!pair.length && a!==b) {
      a.out.push(b);b.in.push(a);
    } else if (a!==b && !pair.some(item=>item.a===a)) {
      a.out.push(b);b.in.push(a);
    }
    const edge={a,b,link,index:pair.length,bend:0};
    edges.push(edge);pair.push(edge);groups.set(key,pair);
  }
  for (const pair of groups.values()) {
    for (const edge of pair) {
      const offset=edge.index-(pair.length-1)/2;
      edge.bend=(edge.a.order<=edge.b.order?offset:-offset);
    }
  }
  const finish=[],visited=new Set(),islands=[];
  for (const vertex of vertices.values()) {
    if (visited.has(vertex)) continue;
    if (!vertex.in.length && !vertex.out.length) {islands.push(vertex);continue;}
    const stack=[{vertex,next:0}];
    visited.add(vertex);
    while (stack.length) {
      const step=stack.at(-1);
      if (step.next<step.vertex.out.length) {
        const peer=step.vertex.out[step.next++];
        if (!visited.has(peer)) {visited.add(peer);stack.push({vertex:peer,next:0});}
      } else {
        stack.pop();finish.push(step.vertex);
      }
    }
  }
  const clusters=[];
  while (finish.length) {
    const first=finish.pop();
    if (first.cluster) continue;
    const cluster={level:0,members:[],to:new Set(),incoming:0};
    clusters.push(cluster);
    const stack=[first];first.cluster=cluster;
    while (stack.length) {
      const v=stack.pop();
      cluster.members.push(v);
      for (const peer of v.in) if (!peer.cluster) {peer.cluster=cluster;stack.push(peer);}
    }
  }
  for (const source of clusters) for (const vertex of source.members) {
    for (const peer of vertex.out) if (source!==peer.cluster && !source.to.has(peer.cluster)) {
      source.to.add(peer.cluster);peer.cluster.incoming++;
    }
  }
  const queue=clusters.filter(c=>!c.incoming),levels=[];
  for (let n=0;n<queue.length;n++) {
    const cluster=queue[n];
    const layer=levels[cluster.level]??=[];
    layer.push(cluster);
    for (const v of cluster.members) v.rank=cluster.level;
    for (const peer of cluster.to) {
      peer.level=Math.max(peer.level,cluster.level+1);
      if (!--peer.incoming) queue.push(peer);
    }
  }
  for (const layer of levels) {
    for (const component of layer) component.order=component.members.reduce((value,v)=>Math.min(value,v.order),Infinity);
    layer.sort((a,b)=>a.order-b.order);
  }
  // Barycentric sweeps keep the endpoints of independent chains together.
  for (let round=0;round<4;round++) {
    const down=round%2===0;
    for (let k=0;k<levels.length;k++) {
      const level=levels[down?k:levels.length-k-1];
      for (const c of level) {
        let sum=0,n=0;
        for (const v of c.members) for (const peer of down?v.in:v.out) {
          if (peer.cluster===c) continue;
          sum+=peer.cluster.order;++n;
        }
        c.center=n?sum/n:c.order;
      }
      level.sort((a,b)=>a.center-b.center || a.order-b.order);
      level.forEach((c,i)=>c.order=i);
    }
  }
  const width=Math.max(1,Math.floor(columns));
  const lines=[];
  const wrap=nodes=>{
    for (let i=0;i<nodes.length;i+=width) lines.push(nodes.slice(i,i+width));
  };
  // Fold long, narrow layer stacks into a serpentine strip.
  let strip=[];
  const flush=()=>{
    for (let i=0;i<strip.length;i+=width) {
      const row=strip.slice(i,i+width);
      if ((i/width)%2) row.reverse();
      lines.push(row);
    }
    strip=[];
  };
  for (const level of levels) {
    const nodes=level.flatMap(c=>c.members);
    if (nodes.length===1) strip.push(nodes[0]);
    else {flush();wrap(nodes);}
  }
  flush();
  wrap(islands);
  lines.forEach((line,j)=>line.forEach((v,i)=>{
    v.x=(i+.5)/line.length;v.y=(j+.5)/lines.length;
    v.row=j;v.col=i;
  }));
  return {vertices,edges,lines,width,height:Math.max(1,lines.length)};
}

export function relationPath(a,b,edge,radius,spacing) {
  const dx=b.x-a.x,dy=b.y-a.y,len=Math.hypot(dx,dy);
  if (len<.01) {
    const r=Math.max(radius,7),loop=r*(1.55+.45*edge.index);
    const points=[a.x-r*.7,a.y-r*.75,a.x-loop*1.4,a.y-loop*1.8,
      a.x+loop*1.4,a.y-loop*1.8,a.x+r*.7,a.y-r*.75];
    return {points,x:a.x,y:a.y-loop*1.4,angle:Math.atan2(points[7]-points[5],points[6]-points[4])};
  }
  const offset=(edge.bend*spacing*1.3)+(edge.bend===0?Math.min(len*.13,spacing):0);
  const cx=(a.x+b.x)/2+dy/len*offset,cy=(a.y+b.y)/2-dx/len*offset;
  const angle=Math.atan2(b.y-cy,b.x-cx),start=Math.atan2(cy-a.y,cx-a.x);
  const dist=Math.min(radius,len*.38);
  const points=[a.x+Math.cos(start)*dist,a.y+Math.sin(start)*dist,cx,cy,
    b.x-Math.cos(angle)*dist,b.y-Math.sin(angle)*dist];
  return {points,x:(points[0]+2*cx+points[4])/4,y:(points[1]+2*cy+points[5])/4,angle};
}

export function relationArrow({points,angle},size) {
  const x=points.at(-2),y=points.at(-1),dx=size*Math.cos(angle),dy=size*Math.sin(angle);
  return [x-dx-dy*.42,y-dy+dx*.42,x,y,x-dx+dy*.42,y-dy-dx*.42];
}
