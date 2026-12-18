export type Point = {u:number;v:number};
export interface Region {left:number;right:number;top:number;bottom:number;columns:number;rows:number}
export interface GridQuery {layer:string;region:Region}
export interface Grid {layer:{id:string};values:Float64Array;region:Region}
export interface Field {entity:number;field:number}
export interface PageRequest extends Field {pages:number[]}
export interface Change {page:number;slot:number;before:number|null;value:number|null}
export interface Property extends Field {before:unknown;value:unknown}
export interface Patch extends Field {entries:Change[];properties?:Property[]}
export interface SurfaceRequest<Config> {
  extension:string;id:string;title:string;config:Config;primary?:boolean;modes?:("edit"|"play")[];
}
export type Priority = "interactive" | "normal" | "background";
export interface Interval {first:number;last:number}
export interface PageScan extends Field,Interval {
  stride?:number;run?:number;slots?:Interval[];limit?:number;
}
export interface Workload {
  sample(query:object,signal?:AbortSignal,priority?:Priority):Promise<Record<string,unknown>>;
  grid(query:GridQuery,signal?:AbortSignal,priority?:Priority):Promise<Grid>;
  pages(query:PageRequest,signal?:AbortSignal,priority?:Priority):Promise<Map<number,Map<number,number>>>;
  /** Ordered little-endian records, uint32 page, uint32 slot and int64 value. */
  scan(query:PageScan,signal?:AbortSignal,priority?:Priority):AsyncIterableIterator<DataView>;
  promote(signal:AbortSignal):void;
  idle():Promise<void>;
  compact():Promise<void>;
  release():void;
}
export interface Common<Config,Projection> {
  workload():Workload;
  readonly api:"worldloom.surface/1";
  readonly root:HTMLElement;
  readonly options:Config;
  readonly signal:AbortSignal;
  readonly events:EventTarget;
  projection():Projection;
  revision():string;
  sample(query:object,signal?:AbortSignal):Promise<Record<string,unknown>>;
  grid(query:GridQuery,signal?:AbortSignal):Promise<Grid>;
  pages(query:PageRequest,signal?:AbortSignal):Promise<Map<number,Map<number,number>>>;
  close():Promise<void>;
  notify(message:string,failed?:boolean):void;
}
export interface Editor<Config,Projection> extends Common<Config,Projection> {
  readonly mode:"edit";
  save(patch:Patch,requestId?:string):Promise<{revision:string;merged:boolean}>;
  definition():Promise<Record<string,unknown>>;
  define(proposal:object,intent?:string,requestId?:string):Promise<string>;
}
export interface Player<Config,Projection> extends Common<Config,Projection> {
  readonly mode:"play";
  act(rule:string|number,parameters:Record<string,unknown>):Promise<string>;
  roles():Promise<void>;
}
export interface Surface {
  busy?():boolean;
  canLeave?():boolean;
  dispose():void;
}
export interface Extension<Config,Projection> {
  mount(context:Editor<Config,Projection>|Player<Config,Projection>):Promise<Surface>|Surface;
}
