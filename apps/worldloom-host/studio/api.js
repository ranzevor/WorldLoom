import {prepareEditors} from "./work-editors.js";
import {rpcMessage,rpcReply,rpcHeaders} from "/play/mcp-transport.js";
const TOKEN_STORAGE_KEY = "wl_bearer_token";
let activePrincipalToken = "";
let activeEndpoint="/mcp";
let creationDirectory=[];
export function endpointForRole(id) {
  return creationDirectory.find(role=>role.id===id || role.role===id)?.endpoint;
}
export function authoringEndpoint() {
  return activeEndpoint==="/mcp" ? (endpointForRole("director")||activeEndpoint) : activeEndpoint;
}
const mcpPath=path=>/^\/mcp(?:\/creation\/[a-z][a-z0-9_-]*)?$/.test(path);
try {
  activePrincipalToken = window.sessionStorage?.getItem(TOKEN_STORAGE_KEY) || "";
} catch {
  activePrincipalToken = "";
}

export function setActivePrincipalToken(token,endpoint="/mcp",roles=[]) {
  if (!mcpPath(endpoint)) throw Error("创作角色地址无效");
  activeEndpoint=endpoint;
  creationDirectory=roles.filter(item=>mcpPath(item.endpoint));
  if (typeof token === "string" && token.trim() !== "") {
    activePrincipalToken = token.trim();
    try {
      window.sessionStorage?.setItem(TOKEN_STORAGE_KEY, activePrincipalToken);
    } catch {
      // ignore storage errors
    }
  }
}

export function clearActivePrincipalToken() {
  activeEndpoint="/mcp";
  creationDirectory=[];
  activePrincipalToken = "";
  try {
    window.sessionStorage?.removeItem(TOKEN_STORAGE_KEY);
  } catch {
    // ignore storage errors
  }
}

export function getActivePrincipalToken() {
  return activePrincipalToken;
}

export class StudioApiError extends Error {
  constructor(message, status = 400, code = "api_error", details = null) {
    super(message);
    this.name = "StudioApiError";
    this.status = status;
    this.code = code;
    this.details = details;
  }
}

const rpcPrefix = crypto.randomUUID?.() || Math.random().toString(36).slice(2);
let rpcId = 0;

async function request(path, body, options = {}) {
  const {signal, sendAuth = true, suppressAuthEvent = false, keepalive = false, download = false} = options;
  const headers = {};
  const token = activePrincipalToken;
  if (sendAuth && token) headers.Authorization = "Bearer " + token;
  if (body) headers["Content-Type"] = "application/json";
  if (mcpPath(path)) Object.assign(headers,rpcHeaders(typeof options.progress==="function"));
  const response = await fetch(path, {
    method:body ? "POST" : "GET", headers, signal, keepalive, cache:"no-store",
    body:body ? JSON.stringify(body) : undefined,
  });
  if (response.status === 401 && sendAuth && !suppressAuthEvent && token === activePrincipalToken)
    window.dispatchEvent(new Event("worldloom:auth-required"));
  if (download && response.ok && !response.headers.get("content-type")?.includes("json")) return response;
  if (response.status === 202) return null;
  let value;
  try {
    value=mcpPath(path)?await rpcReply(response,body,options.progress):await response.json();
  } catch (error) {
    if (signal?.aborted) throw error;
    throw new StudioApiError("无法读取宿主的响应。",response.status,"invalid_json");
  }
  if (!response.ok || value?.ok === false)
    throw new StudioApiError(value?.error?.message || value?.error || `请求失败 (${response.status})`,
      response.status,value?.code || "request_failed",value?.details || value);
  return value;
}

const apiGet = (path,options) => request(path,null,options);
const apiPost = (path,body = {},options) => request(path,body,options);

async function mcpRpc(method,params = {},options) {
  const id = rpcPrefix+"-"+(++rpcId);
  const {signal,cancelSignal,progress,endpoint=activeEndpoint}=options || {};
  if (!mcpPath(endpoint)) throw new StudioApiError("请选择当前宿主的 MCP 服务。");
  const message=rpcMessage(method,params,id);
  if (method==="tools/call" && typeof progress==="function") message.params._meta.progressToken=id;
  let pending=true;
  const cancel=()=>{
    if (!pending) return;
    pending=false;
    request(endpoint,rpcMessage("notifications/cancelled",{requestId:id}),{keepalive:true,suppressAuthEvent:true}).catch(()=>{});
  };
  if (method==="tools/call") {
    if (cancelSignal?.aborted || signal?.aborted) throw new DOMException("操作已取消","AbortError");
    signal?.addEventListener("abort",cancel,{once:true});
    cancelSignal?.addEventListener("abort",cancel,{once:true});
  }
  let response;
  try {response=await request(endpoint,message,options);}
  finally {
    pending=false;
    signal?.removeEventListener("abort",cancel);
    cancelSignal?.removeEventListener("abort",cancel);
  }
  if (response?.id !== id || response?.error || !response?.result)
    throw new StudioApiError(response?.error?.message || "MCP 返回的请求编号或结果不匹配。",400,"mcp_error");
  return response.result;
}

async function creatorTool(tool, body = {}, options) {
  const result = await mcpRpc("tools/call",{name:"worldloom_authoring_"+tool,arguments:body},options);
  const value = result.structuredContent;
  if (result.isError || !value?.ok)
    throw new StudioApiError(value?.error?.reason || value?.error || "当前身份无法执行此操作。",
      value?.status || 403, value?.code || "mcp_rejected", value?.details);
  if (options?.prepare!==false) await prepareEditors(value);
  if (options?.signal?.aborted) throw new DOMException("操作已取消","AbortError");
  return value;
}

export {apiGet,apiPost,creatorTool,mcpRpc};

export function watchStudio(onMessage,onStatus) {
  const events=["notifications/worldloom/studio","notifications/tools/list_changed"];
  const subscriptionId=rpcPrefix+"-studio-"+(++rpcId);
  const controller=new AbortController();
  let timer,cursor,failures=0,refresh=false;
  const poll=async()=>{
    if (controller.signal.aborted) return;
    let delay=document.hidden?5500:1100;
    try {
      const page=await mcpRpc("subscriptions/listen",{subscriptionId,events,
        ...(cursor==null?{startAtCurrent:true}:{afterCursor:cursor})},{signal:controller.signal});
      if (controller.signal.aborted) return;
      if (page.isError || page.nextCursor==null) throw Error(page.structuredContent?.error?.reason||"无法取得订阅游标");
      const resync=page.resyncRequired || refresh;
      if (resync) onMessage({topic:"resync"});
      const distinct=new Map();
      for (const notice of page.notifications||[]) {
        if (notice.event==="notifications/tools/list_changed") distinct.set("access",{topic:"access_changed"});
        else if (notice.event==="notifications/worldloom/studio")
          distinct.set(notice.payload.topic+"#"+(notice.payload.data?.world_key||""),notice.payload);
      }
      for (const event of distinct.values()) onMessage(event);
      cursor=page.nextCursor;
      if (page.hasMore) delay=40;
      failures=0;refresh=false;onStatus(true);
    } catch(error) {
      if (controller.signal.aborted) return;
      if (error.code==="mcp_error" && cursor!=null) {cursor=null;refresh=true;}
      ++failures;
      delay=Math.min(20000,1000*2**Math.min(failures,5));
      onStatus(false);
    }
    if (!controller.signal.aborted) timer=setTimeout(poll,delay);
  };
  void poll();
  return ()=>{
    controller.abort();
    clearTimeout(timer);
    mcpRpc("subscriptions/close",{subscriptionId},{keepalive:true,suppressAuthEvent:true}).catch(()=>{});
  };
}
