// Only client modules register code. Manifests and projections supply data
// to the matching predicates, never a URL or an executable expression.
class Presentations extends EventTarget {
  #entries = new Map();

  constructor(method) {
    super();
    this.method = method;
  }

  register(entry) {
    const {id, label, supports, priority = 0} = entry;
    if (typeof id !== "string" || !/^[a-z][a-z0-9.-]*$/.test(id) ||
        typeof label !== "string" || !label.trim() ||
        typeof supports !== "function" || typeof entry[this.method] !== "function" ||
        !Number.isFinite(priority)) throw new TypeError("表现组件的注册信息不完整。");
    if (this.#entries.has(id)) throw new Error("表现组件名称重复 " + id);
    this.#entries.set(id,Object.freeze({...entry,priority}));
    this.dispatchEvent(new Event("change"));
  }

  entry(id) { return this.#entries.get(id); }

  matching(context, onError) {
    return [...this.#entries.values()].filter(entry => {
      try { return entry.supports(context) === true; }
      catch (error) {
        if (!onError) throw error;
        onError(entry);
        return false;
      }
    }).sort((a,b) => b.priority - a.priority);
  }
}

// A game adapter owns its protocol and controls. An object view shares
// the current game's projected objects, selection and action panel.
export const gameAdapters = new Presentations("load");
export const objectViews = new Presentations("mount");
export const panelViews = new Presentations("mount");

// Entries are resolved from the installed provider table by the host.
gameAdapters.register({
  id:"installed",label:"作品表现",priority:-1,
  supports:manifest=>/^extensions\/[a-z][a-z0-9_.-]*@\d+\.\d+\.\d+\/(?:[a-zA-Z0-9_-]+\/)*[a-zA-Z0-9_.-]+\.m?js$/.test(manifest.presentation),
  load:manifest=>import(new URL(manifest.presentation,import.meta.url).href)
});
gameAdapters.register({
  id:"objects",label:"对象与关系",priority:-2,
  supports:manifest=>manifest.presentation==="engine_generic.js",
  load:manifest=>import(new URL(manifest.presentation,import.meta.url).href)
});
