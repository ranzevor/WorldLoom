export const protocol="2026-07-28";

export function rpcMessage(method,params,id) {
  const metadata={"io.modelcontextprotocol/protocolVersion":protocol,
    "io.modelcontextprotocol/clientCapabilities":{},...params?._meta};
  return {jsonrpc:"2.0",...(id!=null?{id}:{}),method,params:{...params,_meta:metadata}};
}

export function rpcHeaders(streaming=false) {
  return {"Mcp-Protocol-Version":protocol,
    Accept:streaming?"application/json, text/event-stream":"application/json"};
}

// A UTF-8 character and an SSE record can both cross a fetch chunk boundary.
export async function rpcReply(response,request,progress) {
  if (!response.headers.get("content-type")?.toLowerCase().includes("text/event-stream"))
    return response.json();
  const reader=response.body?.getReader();
  const decoder=new TextDecoder("utf-8",{fatal:true});
  const fragments=[],lines=[];
  let length=0,reply;
  function accept(){
    if (!lines.length) return;
    const data=lines.join("\n");
    lines.length=0;
    if (!data) return;
    const rpc=JSON.parse(data);
    if (rpc.jsonrpc!=="2.0") throw Error("无法读取 MCP 消息版本");
    if (Object.hasOwn(rpc,"id")) {
      if (rpc.id!==request.id || reply) throw Error("MCP 回执与请求不匹配");
      reply=rpc;
      return;
    }
    if (rpc.method==="notifications/progress" && typeof progress==="function" &&
        rpc.params?.progressToken===request.params?._meta?.progressToken) {
      try {progress(rpc.params);} catch { /* The destination view may already be closed. */ }
    }
  }
  function line(){
    let value=fragments.join("");
    fragments.length=0;
    if (value.endsWith("\r")) value=value.slice(0,-1);
    if (!value.length) {accept();length=0;return;}
    if (value.startsWith("data:")) lines.push(value.slice(value[5]===" "?6:5));
    else if (value==="data") lines.push("");
  }
  function append(text){
    length+=text.length;
    if (length>64*1024*1024+1024) throw Error("单条 MCP 回执超出可读取的大小。");
    if (text.length) fragments.push(text);
  }
  try {
    for (;;) {
      const {done,value}=reader?await reader.read():{done:true};
      const text=reader?decoder.decode(value,{stream:!done}):await response.text();
      let start=0;
      for (let end=text.indexOf("\n");end!==-1;end=text.indexOf("\n",start)) {
        append(text.slice(start,end));
        line();
        start=end+1;
      }
      append(text.slice(start));
      if (done) break;
    }
    if (fragments.length) line();
    accept();
  } catch (error) {
    if (reader) await reader.cancel().catch(()=>{});
    throw error;
  } finally {reader?.releaseLock();}
  if (!reply) throw Error("连接在操作回执到达前已结束");
  return reply;
}
