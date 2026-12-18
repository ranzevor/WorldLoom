import {SurfaceHost,readField} from "/play/sdk/v1/surface.js";
import {creatorTool,getActivePrincipalToken} from "./api.js";

export function projectView(doc,bar) {
  let live=null;
  return new SurfaceHost(bar,{
    mode:"edit",
    notify:message=>doc.error(message),
    begin(signal) {
      const owner=live={record:null,writing:false};
      const principal=getActivePrincipalToken();
      let current=doc.reference(),attached=doc.draft;
      const owns=()=>live===owner && doc.active && doc.draft===attached &&
        principal===getActivePrincipalToken();
      function requireCurrent() {
        signal.throwIfAborted();
        if (!owns()) throw new DOMException("作品或创作身份已切换","AbortError");
      }
      async function write(operation) {
        requireCurrent();
        if (owner.writing) throw Error("上一笔编辑尚未完成");
        const origin=current;
        owner.writing=true;
        try {
          const answer=await operation(origin);
          const record=answer.draft;
          const revision=String(record.draft.revision);
          current={draft_id:origin.draft_id,expected_revision:revision};
          // Once accepted, the receipt belongs to the submitting session.
          // A new document must never inherit this draft or its close handler.
          if (owns() && !signal.aborted) {
            owner.record=record;
            doc.draft=attached=record.draft;
            try {doc.saved(record);}
            catch (error) {doc.error(error.message);}
          }
          return {revision,merged:Boolean(answer.merged)};
        } finally {
          owner.writing=false;
        }
      }
      return {
        busy:()=>owner.writing,
        revision:()=>current.expected_revision,
        async definition() {
          requireCurrent();
          const result=await creatorTool("compose",{op:"source",...current},{signal});
          return result.definition;
        },
        async define(proposal,intent=doc.intent,request_id=crypto.randomUUID()) {
          const result=await write(origin=>creatorTool("compose",{op:"define",...origin,
            request_id,proposal,intent},{prepare:false}));
          return result.revision;
        },
        sample:(query,abort,binary)=>readField("/api/v1/authoring/field",principal,current,query,abort,binary),
        save(changes,request_id=crypto.randomUUID()) {
          return write(async origin=>{
            const {entries,entity,field,properties}=structuredClone(changes);
            const span=1024;
            let start=0,stage;
            while (entries.length-start>span) {
              requireCurrent();
              const part=await creatorTool("compose",{op:"stage_pages",...origin,
                request_id,query:{entity,field,stage,entries:entries.slice(start,start+span)}},
                {signal,prepare:false});
              stage=part.stage;
              start+=span;
            }
            requireCurrent();
            return creatorTool("compose",{op:"patch_pages",...origin,request_id,
              query:{entity,field,properties,stage,entries:entries.slice(start)}},{prepare:false});
          });
        }
      };
    },
    async onClose() {
      const record=live?.record;
      live=null;
      if (!doc.active || !record || doc.draft!==record.draft) return;
      await doc.preview("resume",false,record);
    }
  });
}
