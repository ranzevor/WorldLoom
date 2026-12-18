const $ = id => document.getElementById(id);

export function objectProperties(doc,item,manual) {
  const fields=(doc.objects.fields||[]).map(field=>({
    ...field,
    label:(field.label||field.name)+(field.unit?"（"+field.unit+"）":""),
    value:item.fields[field.name],min_val:field.min,max_val:field.max,
  })).filter(field=>field.value!=null);
  return {id:item.id,fields,manual,caption:manual?"试运行属性":"开局属性"};
}

export function objectEdits(meta,changes) {
  const values=changes.map(change=>{
    const field=meta.fields.find(f=>String(f.id)===String(change.field_id));
    if (!field || field.editable===false) throw Error("请选择世界包允许编辑的属性。");
    return {entity:Number(change.entity_id),field:field.name,value:change.value};
  });
  return {kind:"objects",values,links:[]};
}

function control(field) {
  const {kind,value} = field;
  const toggle = typeof value === "boolean";
  const input = document.createElement(toggle || field.allowed ? "select" : kind === "text" ? "textarea" : "input");
  if (field.allowed) {
    for (const option of field.allowed) input.add(new Option(String(option),String(option)));
  } else if (toggle) {
    input.add(new Option("开启","true"));
    input.add(new Option("关闭","false"));
  } else if (kind === "real" || kind === "integer") {
    input.type = "number";
    input.step = kind === "integer" ? "1" : "any";
    if (kind === "integer") {
      input.min = Number.MIN_SAFE_INTEGER;
      input.max = Number.MAX_SAFE_INTEGER;
    }
    if (field.min_val != null) input.min = field.min_val;
    if (field.max_val != null) input.max = field.max_val;
    input.required = true;
  } else if (kind === "int") {
    // Existing instances can carry integers larger than the browser's number range.
    input.inputMode = "numeric";
    input.pattern = "-?[0-9]+";
    input.required = true;
  }
  if (field.editable===false) input.disabled=true;
  input.value = String(value);
  return input;
}

function typed(input,field) {
  if (field.allowed) return field.allowed[input.selectedIndex];
  if (typeof field.value === "boolean") return input.value === "true";
  if (input.type === "number") return input.valueAsNumber;
  if (field.kind === "int" && Number.isSafeInteger(Number(input.value))) return Number(input.value);
  return input.value;
}

// Keep visited inputs across selections. A new simulation frame changes the
// readout on the canvas, never the opening values the author is editing.
export class PropertyInspector {
  constructor(surface) {
    this.surface = surface;
    this.fields = $("property-values");
    this.reset();
    $("focus-property").onclick = () => this.focus();
    $("preview-properties").onclick = () => this.submit();
    $("cancel-properties").onclick = () => {
      const item = this.surface.canvas.selected;
      this.reset();
      if (item) this.surface.select(item);
      this.surface.document.inputChanged();
      this.surface.document.sync?.();
    };
    this.fields.onkeydown = event => {
      if (event.key === "Enter" && !event.isComposing && this.dirty &&
          (event.target.tagName !== "TEXTAREA" || event.ctrlKey || event.metaKey)) {
        event.preventDefault();
        this.submit();
      }
    };
  }

  reset() {
    this.rows = new Map();
    this.pending = new Map();
    this.fields.replaceChildren();
    $("world-properties").hidden = $("focus-property").hidden = true;
    $("property-actions").hidden = true;
  }

  get dirty() { return this.pending.size > 0; }
  get valid() { return [...this.pending.keys()].every(input => input.validity.valid); }

  show({id,fields,caption,manual,readOnly=false,instanceScope=false}) {
    if (readOnly) {
      $("world-properties").hidden=false;
      $("focus-property").hidden=true;
      $("property-caption").textContent=caption;
      this.fields.replaceChildren(...fields.map(field=>{
        const row=document.createElement("label"),output=document.createElement("output");
        output.textContent=String(field.value);
        row.append(field.label,output);return row;
      }));
      return;
    }
    $("world-properties").hidden = $("focus-property").hidden = !fields.length;
    $("property-caption").textContent = caption;
    if (!fields.length) return this.fields.replaceChildren();
    let row = this.rows.get(id);
    if (!row) {
      row = document.createElement("div");
      row.className = "property-grid";
      this.rows.set(id,row);
      let scope;
      if (instanceScope) {
        const label=document.createElement("label");
        scope=document.createElement("select");
        scope.append(new Option("同时更新作品开局","opening"),new Option("仅修改当前实例","instance"));
        scope.onchange=()=>{if (this.dirty) this.surface.document.propertyInput(false);};
        label.append("应用范围",scope);
        row.append(label);
      }
      for (const field of fields) {
        const label = document.createElement("label");
        const input = control(field);
        input.id = "property-"+id+"-"+field.id;
        input.dataset.field = field.id;
        label.append(field.label,input);
        row.append(label);
        const change = composing => {
          if (!input.validity.valid || input.value !== String(field.value)) this.pending.set(input,{id,field,scope});
          else this.pending.delete(input);
          $("property-actions").hidden = !manual || !this.dirty;
          $("preview-properties").textContent = "预览修改 · "+this.pending.size;
          this.surface.document.propertyInput(composing);
        };
        input.oninput = e => change(e.isComposing);
        input.oncompositionend = () => change(false);
      }
    }
    if (this.fields.firstChild !== row) this.fields.replaceChildren(row);
  }

  read() {
    const edits = [];
    for (const [input,{id,field,scope}] of this.pending) {
      if (!input.validity.valid) {
        const item = this.surface.canvas.doc?.entities.find(entry => String(entry.id) === String(id));
        if (item) this.surface.canvas.select(item,true);
        input.reportValidity();
        throw new Error("请检查「"+field.label+"」的值。");
      }
      edits.push({kind:"field",entity_id:id,field_id:field.id,value:typed(input,field),
        ...(field.birthId?{scope:"instance",birth_id:field.birthId}:scope?.value==="instance"?{scope:"instance"}:{})});
    }
    return edits;
  }

  submit() {
    if (!this.dirty) return;
    try { this.surface.document.previewProperties(this.read()); }
    catch (error) { this.surface.notice(error.message); }
  }

  focus(id) {
    const input = [...this.fields.querySelectorAll("[data-field]")].find(
      el => id == null || el.dataset.field === String(id));
    input?.focus();
    input?.select?.();
  }
}
