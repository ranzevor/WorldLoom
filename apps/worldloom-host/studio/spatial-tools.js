import {packageEditor} from "./work-editors.js";
const $ = id => document.getElementById(id);
const flag = {true:"开启",false:"关闭"};

export function formatOption(spec,value) {
  if(Array.isArray(value)) return value.length+" 项";
  return spec?.enum_labels?.[value] ?? (typeof value === "boolean" ? flag[value] : String(value));
}

export function policyFields(doc, set) {
  const schema = doc.spatial?.authoring?.policy || {};
  const values = doc.policy || {};
  const root = $("policy-values");
  const keys = Object.keys(schema).filter(key => Object.hasOwn(values,key));
  root.replaceChildren();
  $("world-policy").hidden = !keys.length;
  for (const key of keys) {
    const spec = schema[key], v = values[key];
    if (packageEditor(doc.spatial?.authoring)?.setting?.(key,root,doc,v,set)) continue;
    const label = document.createElement("label");
    label.textContent = spec.title || key;
    const input = document.createElement(spec.enum ? "select" : "input");
    input.dataset.policy = key;
    input.id = "policy-"+key;
    if (spec.enum) {
      for (const option of spec.enum) input.add(new Option(formatOption(spec,option),option));
      input.value = v;
    } else if (spec.type === "boolean") {
      input.type = "checkbox";
      input.setAttribute("role","switch");
      input.checked = v;
      label.className = "policy-flag";
    } else {
      input.type = ["number","integer"].includes(spec.type) ? "number" : "text";
      input.step = spec.type === "integer" ? "1" : "any";
      if (spec.minimum != null) input.min = spec.minimum;
      if (spec.maximum != null) input.max = spec.maximum;
      input.required = true;
      input.value = v ?? "";
      input.onkeydown = e => { if (e.key === "Enter") input.blur(); };
    }
    input.onchange = () => {
      if (!input.reportValidity()) return;
      const value = input.type === "checkbox" ? input.checked : input.type === "number" ? input.valueAsNumber :
        spec.enum ? spec.enum[input.selectedIndex] : input.value;
      // Reverting to the original value is an explicit change as well.
      set({[key]:value});
    };
    label.append(input);
    root.append(label);
  }
}

export function packageParameter(container, key, spec, initial = spec.default) {
  const label = document.createElement("label");
  const title = spec.title || key;
  label.textContent = title;
  const choices = Array.isArray(spec.enum) ? spec.enum : spec.type === "boolean" ? [true, false] : null;
  const numeric = spec.type === "integer" || spec.type === "number";
  const json = ["array", "object", "null"].includes(spec.type) || Array.isArray(spec.type);
  const input = document.createElement(choices ? "select" : json ? "textarea" : "input");
  input.name = key in HTMLFormElement.prototype ? `params[${key}]` : key;
  if (choices) {
    input.add(new Option("不指定", ""));
    for (const value of choices) {
      const selected = JSON.stringify(value) === JSON.stringify(initial);
      const raw = typeof value === "string" ? value : JSON.stringify(value);
      const text = spec.enum_labels?.[raw] ?? (typeof value === "boolean" ? flag[value] : raw);
      const standard = JSON.stringify(value) === JSON.stringify(spec.default);
      input.add(new Option(standard ? `${text}（默认）` : text, raw, selected, selected));
    }
  } else {
    if (numeric) {
      input.type = "number";
      input.step = spec.type === "integer" ? "1" : "any";
      if (Number.isFinite(spec.minimum)) input.min = spec.minimum;
      if (Number.isFinite(spec.maximum)) input.max = spec.maximum;
    }
    input.placeholder = json ? "输入 JSON" : "不指定";
    if (initial !== undefined) input.defaultValue = json ? JSON.stringify(initial) : initial;
  }
  label.append(input);
  container.append(label);
  return () => {
    if (!input.reportValidity()) throw new Error(`请检查“${title}”的值`);
    if (choices) return choices[input.selectedIndex - 1];
    if (!input.value.trim()) return undefined;
    if (spec.type === "integer" && !Number.isSafeInteger(input.valueAsNumber)) {
      input.focus();
      throw new Error(`“${title}”超出了可精确表示的整数范围`);
    }
    if (numeric) return input.valueAsNumber;
    if (!json) return input.value;
    try {
      return JSON.parse(input.value);
    } catch {
      input.focus();
      throw new Error(`请检查“${title}”的 JSON 格式`);
    }
  };
}

export function packageSettings(box, {proposal,profile}, {input,group,readers}) {
  const params = group(box,profile.display_name || proposal.package_id);
  for (const [key,raw] of Object.entries(profile.instantiation_params_schema || {})) {
    const spec = {...raw,...profile.authoring?.parameters?.[key]};
    const initial = proposal.params?.[key] ?? spec.default;
    const read = packageParameter(params,key,spec,initial);
    readers.push(p => {
      const next = read();
      if (JSON.stringify(next) === JSON.stringify(initial)) return;
      p.params ??= {};
      if (next === undefined) delete p.params[key];
      else p.params[key] = next;
    });
  }
  packageEditor(profile.authoring)?.settings?.(box,proposal,profile,{input,group,formatOption});
}
