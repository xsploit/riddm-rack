"use strict";

const webview = window.chrome?.webview;
const byId = id => document.getElementById(id);
const values = new Map();
const bindings = new Map();
const Expanded = new Set();
const routeFields = [
  ["source", "Source", "col-source"],
  ["amount", "Amount", "col-amount"],
  ["destination", "Destination", "col-dest"],
  ["bipolar", "Polarity", "col-pol"],
  ["aux", "Aux", "col-aux"],
  ["invert", "Aux inv", "col-inv"],
  ["curve", "Curve", "col-curve"],
  ["auxCurve", "Aux crv", "col-auxcurve"],
  ["output", "Output", "col-output"],
  ["bypass", "Bypass", "col-bypass"]
];
const routeKeys = new Set();
const routeBypassKeys = new Set();
const insertOrders = new Set();
const insertPowers = new Set();
const insertPresence = new Set();
const sourceMime = "application/x-riddm-source";
const insertMime = "application/x-riddm-insert";
const pageSize = 12;

let config;
let page = "effects";
let selectedEnv = 0;
let selectedLfo = 0;
let selectedAxis = 0;
let selectedSource = 1;
let selectedModule = -1;
let envExtraOpen = false;
let lfoExtraOpen = false;
let matrixPage = 0;
let matrixActive = false;
let focusRow = -1;
let activeOnly = false;
let dragSource = null;
let dragInsert = null;
let activeGesture = null;
let envCurveDraw = null;
let lfoCurveDraw = null;
let envCurveParams = new Set();
let lfoCurveParams = new Set();
let sourcesById;
let routeRows = [];
let routesByDestination = new Map();
let targetsBySelector = new Map();
let presenceByTarget = new Map();
let factoryPresets = [];
let currentPreset = -1;
let presetRevision = null;
let pendingPreset = null;
let pendingPresetSave = false;

const send = message => webview?.postMessage(message);
const clamp = value => Math.min(1, Math.max(0, value));
const param = id => config.params[id];
const read = id => values.get(id)?.[0] ?? param(id)?.defaultValue ?? 0;
const sourceTitle = id => sourcesById.get(id)?.name ?? "None";
const label = id => param(id)?.label ?? `Parameter ${id}`;

function display(id) {
  const meta = param(id);
  const value = read(id);
  const exact = values.get(id)?.[1];
  if (exact !== undefined && exact !== null && exact !== "") return String(exact);
  if (meta?.choices?.length) {
    const choice = meta.choices[Math.round(value * meta.steps)];
    if (choice != null) return typeof choice === "object" ? choice.label : String(choice);
  }
  return `${Math.round(100 * (meta?.bipolar ? 2 * value - 1 : value))}%`;
}

function node(tag, className, content) {
  const element = document.createElement(tag);
  if (className) element.className = className;
  if (content !== undefined) element.textContent = content;
  return element;
}

function button(text, onClick, className) {
  const element = node("button", className, text);
  element.type = "button";
  if (onClick) element.addEventListener("click", onClick);
  return element;
}

function observe(id, element, paint) {
  const group = bindings.get(id) ?? [];
  group.push({element, paint});
  bindings.set(id, group);
  paint();
}

function paintValue(id) {
  const group = bindings.get(id);
  if (!group) return;
  const live = group.filter(binding => binding.element.isConnected);
  if (live.length) bindings.set(id, live);
  else bindings.delete(id);
  for (const {paint} of live) paint();
}

function pruneBindings() {
  if (activeGesture && !activeGesture.element.isConnected) activeGesture.finish();
  for (const [id, group] of bindings) {
    const live = group.filter(binding => binding.element.isConnected);
    if (live.length) bindings.set(id, live);
    else bindings.delete(id);
  }
}

function beginPointerEdit(element, id, clear) {
  activeGesture?.finish();
  const finish = () => {
    if (activeGesture?.finish !== finish) return;
    activeGesture = null;
    send(`end ${id}`);
    clear();
  };
  activeGesture = {element, finish};
  send(`begin ${id}`);
  return finish;
}

function local(id, value) {
  const previous = values.get(id);
  if (previous && Math.fround(previous[0]) === Math.fround(value)) return;
  values.set(id, [value, undefined]);
  paintValue(id);
  if (envCurveParams.has(id)) envCurveDraw?.();
  if (lfoCurveParams.has(id)) lfoCurveDraw?.();
}

function normalize(id, value) {
  const steps = param(id)?.steps ?? 0;
  const bounded = clamp(value);
  return steps ? Math.round(bounded * steps) / steps : bounded;
}

function edit(id, value) {
  const normalized = normalize(id, value);
  local(id, normalized);
  send(`edit ${id} ${normalized}`);
}

function gesture(element, id, mayClick, horizontal = false, routeTarget = false) {
  const vertical = element.getAttribute("aria-orientation") === "vertical";
  let tracking;
  element.addEventListener("pointerdown", event => {
    if (event.button !== 0 || tracking) return;
    let edited = id;
    if (routeTarget && event.altKey) {
      event.preventDefault();
      const route = preferredRoute(id);
      if (!route) return;
      if (event.shiftKey) {
        togglePolarity(route);
        return;
      }
      edited = route.data.amount;
    }
    tracking = {pointer: event.pointerId, x: event.clientX, y: event.clientY,
      id: edited, position: read(edited), finish: null};
    element.setPointerCapture(event.pointerId);
  });
  element.addEventListener("pointermove", event => {
    if (!tracking || tracking.pointer !== event.pointerId) return;
    const edited = tracking.id;
    const distance = horizontal
      ? (event.clientX - tracking.x) + (tracking.y - event.clientY) * .25
      : (tracking.y - event.clientY) + (vertical ? 0 : (event.clientX - tracking.x) * .35);
    if (!tracking.finish && Math.abs(distance) >= 2)
      tracking.finish = beginPointerEdit(element, edited, () => { tracking = null; });
    if (!tracking.finish) return;
    const scale = event.shiftKey ? 900 : (horizontal ? 140 : 125);
    const next = normalize(edited, tracking.position + distance / scale);
    if (next === read(edited)) return;
    local(edited, next);
    send(`update ${edited} ${next}`);
  });
  function finish(event) {
    if (!tracking || tracking.pointer !== event.pointerId) return;
    if (tracking.finish) tracking.finish();
    else {
      tracking = null;
      if (event.type === "pointerup") mayClick?.();
    }
  }
  element.addEventListener("pointerup", finish);
  element.addEventListener("pointercancel", finish);
  element.addEventListener("lostpointercapture", finish);
  element.addEventListener("dblclick", event => {
    if (!mayClick && !(routeTarget && event.altKey)) edit(id, param(id)?.defaultValue ?? 0);
  });
  element.addEventListener("keydown", event => {
    let value = read(id);
    const step = param(id)?.steps ? 1 / param(id).steps : (event.shiftKey ? .002 : .02);
    if (event.key === "ArrowUp" || event.key === "ArrowRight") value += step;
    else if (event.key === "ArrowDown" || event.key === "ArrowLeft") value -= step;
    else if (event.key === "Home") value = param(id)?.defaultValue ?? 0;
    else return;
    event.preventDefault();
    edit(id, value);
  });
}

function setSelectOptions(select, options) {
  select.replaceChildren();
  for (const entry of options) {
    if (entry.options) {
      const group = node("optgroup");
      group.label = entry.label;
      for (const item of entry.options) group.append(new Option(item.label, item.value));
      select.append(group);
    } else select.append(new Option(entry.label, entry.value));
  }
}

function selectParameter(id, options, divisor, className) {
  const select = node("select", className);
  select.setAttribute("aria-label", label(id));
  if (param(id).destination) select.dataset.destination = id;
  setSelectOptions(select, options);
  observe(id, select, () => { select.value = String(Math.round(divisor * read(id))); });
  select.addEventListener("change", () => edit(id, Number(select.value) / divisor));
  return select;
}

function choiceOptions(id) {
  const meta = param(id);
  return Array.from({length: meta.steps + 1}, (_, value) => {
    const item = meta.choices?.[value];
    const name = typeof item === "object" ? item.label : item;
    return {value, label: name ?? `${value}`};
  });
}

function bindSourceDrag(element, source) {
  element.classList.add("source-chip");
  element.dataset.source = source;
  element.draggable = true;
  element.addEventListener("dragstart", event => {
    dragSource = source;
    event.dataTransfer.setData(sourceMime, String(source));
    event.dataTransfer.effectAllowed = "link";
  });
  element.addEventListener("dragend", () => { dragSource = null; resetDropMarks(); });
}

function useSourceDrop(element, dest) {
  element.addEventListener("dragover", event => {
    if (dragSource === null && !event.dataTransfer.types.includes(sourceMime)) return;
    event.preventDefault();
    event.dataTransfer.dropEffect = "link";
    element.dataset.drop = "true";
  });
  element.addEventListener("dragleave", event => {
    if (!element.contains(event.relatedTarget)) delete element.dataset.drop;
  });
  element.addEventListener("drop", event => {
    const source = dragSource ?? Number(event.dataTransfer.getData(sourceMime));
    if (!sourcesById.has(source) || source === 0) return;
    event.preventDefault();
    event.stopPropagation();
    dragSource = null;
    delete element.dataset.drop;
    send(`bind ${source} ${dest}`);
  });
  element.addEventListener("contextmenu", event => {
    event.preventDefault();
    openRouteMenu(dest, event.clientX, event.clientY, element);
  });
  element.addEventListener("keydown", event => {
    if (event.key !== "ContextMenu" && !(event.shiftKey && event.key === "F10")) return;
    event.preventDefault();
    const bounds = event.target.getBoundingClientRect();
    openRouteMenu(dest, bounds.left, bounds.bottom, event.target);
  });
}

function preferredRoute(id) {
  const routes = routesByDestination.get(id) ?? [];
  return routes.find(route => route.source === selectedSource && route.index === focusRow)
    ?? routes.find(route => route.source === selectedSource)
    ?? routes.find(route => route.index === focusRow)
    ?? routes.find(route => read(route.data.bypass) < .5)
    ?? routes[0];
}

function selectSource(source) {
  if (selectedSource === source) return;
  selectedSource = source;
  for (const chip of document.querySelectorAll(".perf-chip[data-source], .macro-chip[data-source]")) {
    chip.setAttribute("aria-pressed", String(Number(chip.dataset.source) === source));
  }
  repaintDestinationRoutes();
}

function offerSource(source) {
  selectSource(source);
  showRackStatus(`${sourceTitle(source)} selected. Drag it onto a control or right-click a control to assign it.`);
}

function togglePolarity(route) {
  const id = route.data.bipolar;
  edit(id, 1 - read(id));
}

function makeRouteChip(route) {
  const id = route.data.amount;
  const detail = button("", null, "route-chip");
  detail.dataset.target = route.dest;
  detail.dataset.row = route.index;
  detail.title = "Drag through zero to reverse depth. Click to open the route in Matrix.";
  detail.setAttribute("aria-label", `Depth from ${sourceTitle(route.source)} to ${label(route.dest)}`);
  observe(id, detail, () => {
    const depth = Math.round((2 * read(id) - 1) * 100);
    detail.textContent = `${sourceTitle(route.source)} ${depth > 0 ? "+" : ""}${depth}%`;
    detail.dataset.negative = String(depth < 0);
  });
  gesture(detail, id, () => showRoute(route.index));
  detail.addEventListener("keydown", event => {
    if (event.key === "Enter" || event.key === " ") { event.preventDefault(); showRoute(route.index); }
  });
  return detail;
}

function makePolarityButton(route) {
  const control = button("", () => togglePolarity(route), "route-polarity");
  control.setAttribute("aria-label", `Polarity for ${sourceTitle(route.source)} to ${label(route.dest)}`);
  observe(route.data.bipolar, control, () => {
    const bipolar = read(route.data.bipolar) >= .5;
    control.textContent = bipolar ? "BI" : "UNI";
    control.setAttribute("aria-pressed", String(bipolar));
    control.title = bipolar ? "Bipolar · moves on both sides of the knob" : "Unipolar · moves in one direction";
  });
  return control;
}

const routeMenu = byId("route-menu");

function openRouteMenu(dest, x, y, anchor) {
  const routes = routesByDestination.get(dest) ?? [];
  const title = node("strong", "route-menu-title", label(dest));
  const actions = node("div", "route-menu-actions");
  const chooser = node("select");
  chooser.setAttribute("aria-label", "Modulation route");
  for (const route of routes)
    chooser.append(new Option(`${sourceTitle(route.source)} · Row ${route.index + 1}`, route.index));
  const update = route => {
    const editDepth = makeHorizontalSlider(route.data.amount, "Signed modulation depth", true);
    const invert = button("Invert depth", () => edit(route.data.amount, 1 - read(route.data.amount)));
    const bypass = button("", () => edit(route.data.bypass, 1 - read(route.data.bypass)));
    observe(route.data.bypass, bypass, () => {
      bypass.textContent = read(route.data.bypass) >= .5 ? "Enable route" : "Bypass route";
    });
    const matrix = button("Open in Matrix", () => { routeMenu.hidePopover(); showRoute(route.index); });
    actions.replaceChildren(editDepth, makePolarityButton(route), invert, bypass, matrix);
    pruneBindings();
  };
  if (routes.length) {
    chooser.value = preferredRoute(dest).index;
    chooser.addEventListener("change", () => {
      const route = routes.find(item => item.index === Number(chooser.value));
      if (!route) return;
      focusRow = route.index;
      if (selectedSource === route.source) repaintDestinationRoutes();
      else selectSource(route.source);
      update(route);
    });
  }
  const offeredSource = selectedSource;
  const hasSelected = routes.some(route => route.source === offeredSource);
  const assign = !hasSelected && offeredSource ? button(`Assign ${sourceTitle(offeredSource)}`, () => {
    routeMenu.hidePopover();
    send(`bind ${offeredSource} ${dest}`);
  }) : null;
  if (routeMenu.matches(":popover-open")) routeMenu.hidePopover();
  routeMenu.replaceChildren(title, ...(routes.length ? [chooser, actions] : []), ...(assign ? [assign] : []));
  if (routes.length) update(preferredRoute(dest));
  routeMenu.showPopover();
  routeMenu.style.left = `${Math.max(6, Math.min(x, innerWidth - routeMenu.offsetWidth - 6))}px`;
  routeMenu.style.top = `${Math.max(6, Math.min(y, innerHeight - routeMenu.offsetHeight - 6))}px`;
  const first = routes.length ? chooser : assign;
  first?.focus({preventScroll: true});
  routeMenu.onkeydown = event => {
    if (event.key !== "Escape") return;
    event.preventDefault();
    routeMenu.hidePopover();
    (anchor.querySelector('[role="slider"], button, select') ?? anchor).focus({preventScroll: true});
  };
}

function refreshControlRoutes(element) {
  const id = Number(element.dataset.param);
  const rack = element.querySelector(".control-routes");
  const routes = routesByDestination.get(id) ?? [];
  element.dataset.modulated = String(routes.some(route => read(route.data.bypass) < .5));
  const active = preferredRoute(id);
  const dial = element.querySelector(".knob-face, .scream-fader");
  let range;
  if (dial) {
    dial.querySelector(".mod-range")?.remove();
    if (active) {
      range = node("span", "mod-range");
      range.setAttribute("aria-hidden", "true");
      dial.append(range);
    }
  }
  if (rack) {
    rack.replaceChildren(...(active ? [makeRouteChip(active), makePolarityButton(active)] : []));
    rack.hidden = !active;
  }
  if (range) {
    const paint = () => {
      const depth = (2 * read(active.data.amount) - 1) * read(active.data.output);
      const base = read(id);
      const edge = clamp(base + depth);
      const start = read(active.data.bipolar) >= .5 ? clamp(base - depth) : base;
      range.style.setProperty("--mod-start", `${Math.min(start, edge) * 270}deg`);
      range.style.setProperty("--mod-end", `${Math.max(start, edge) * 270}deg`);
      range.style.setProperty("--mod-low", `${Math.min(start, edge) * 100}%`);
      range.style.setProperty("--mod-high", `${Math.max(start, edge) * 100}%`);
      range.dataset.negative = String(depth < 0);
      range.hidden = read(active.data.bypass) >= .5;
    };
    for (const parameter of [id, active.data.amount, active.data.bipolar, active.data.output, active.data.bypass])
      observe(parameter, range, paint);
  }
}

function repaintDestinationRoutes() {
  for (const el of document.querySelectorAll("[data-mod-destination]")) refreshControlRoutes(el);
  pruneBindings();
}

function stripPrefix(moduleName, paramLabel) {
  const firstWord = moduleName.split(/\s+/)[0];
  if (firstWord && firstWord.length >= 3 && paramLabel.toLowerCase().startsWith(firstWord.toLowerCase() + " ")) {
    const rest = paramLabel.slice(firstWord.length + 1);
    return rest.charAt(0).toUpperCase() + rest.slice(1);
  }
  return paramLabel;
}

function control(id, shortName, serumOrder = false, kind) {
  const meta = param(id);
  const group = node("div", "control");
  group.dataset.param = id;
  group.dataset.label = label(id);
  group.title = label(id);
  const title = node("span", "control-name", shortName ?? label(id));
  if (meta.steps === 1 && !meta.destination) {
    const toggle = button("", () => edit(id, 1 - read(id)), "switch");
    toggle.setAttribute("aria-label", label(id));
    observe(id, toggle, () => {
      toggle.textContent = display(id);
      toggle.setAttribute("aria-pressed", String(read(id) >= .5));
    });
    group.append(title, toggle);
  } else if (meta.destination) {
    group.append(title, selectParameter(id, destinationOptions(), config.destinationDomain));
  } else if (meta.steps > 1 && meta.steps <= 32 && kind !== "rotary") {
    group.append(title, selectParameter(id, choiceOptions(id), meta.steps));
  } else {
    group.classList.add("knob-control");
    const dial = node("div", kind === "fader" ? "scream-fader" : "knob-face");
    dial.tabIndex = 0;
    dial.setAttribute("role", "slider");
    if (kind === "fader") dial.setAttribute("aria-orientation", "vertical");
    dial.setAttribute("aria-label", label(id));
    dial.setAttribute("aria-valuemin", "0");
    dial.setAttribute("aria-valuemax", "100");
    const text = node("span", "value");
    observe(id, dial, () => {
      const value = read(id);
      dial.style.setProperty("--position", value);
      dial.style.setProperty("--angle", `${value * 270}deg`);
      dial.style.setProperty("--pointer", `${value * 270 - 135}deg`);
      dial.setAttribute("aria-valuenow", String(Math.round(value * 100)));
      dial.setAttribute("aria-valuetext", display(id));
      text.textContent = display(id);
    });
    gesture(dial, id, undefined, false, meta.modulatable);
    if (serumOrder) group.append(text, dial, title);
    else group.append(title, dial, text);
  }
  if (meta.modulatable) {
    group.dataset.modDestination = "";
    group.append(node("div", "control-routes"));
    refreshControlRoutes(group);
    useSourceDrop(group, id);
  }
  return group;
}

function on(module) { return Math.abs(read(module.power) - module.on) < .001; }
function present(module) { return module.present == null || read(module.present) >= .5; }
function canAddCompressor() { return config.modules.some(module => !present(module)); }

function modulePosition(module) {
  if (module.present == null) return read(module.order);
  const margin = Math.fround(config.orderMargin ?? 0);
  const scale = Math.fround(1 + 2 * margin);
  return Math.fround(Math.fround(read(module.order) * scale) - margin);
}

function orderedModules() {
  const modules = config.modules.map((module, index) => ({...module, index})).filter(present);
  modules.sort((a, b) => Number(a.fixed) - Number(b.fixed) ||
    (a.fixed ? a.index - b.index : modulePosition(a) - modulePosition(b) || a.order - b.order));
  return activeOnly ? modules.filter(on) : modules;
}

function selectModule(index, scrollNavigator = false) {
  selectedModule = index;
  for (const item of document.querySelectorAll(".nav-item[data-module], .effect[data-selected]"))
    item.dataset.selected = String(Number(item.dataset.module) === index);
  if (scrollNavigator)
    byId("nav-list").querySelector(`.nav-item[data-module="${index}"]`)?.scrollIntoView({block: "nearest"});
  byId("chain").querySelector(`.effect[data-module="${index}"]`)
    ?.scrollIntoView({behavior: "smooth", block: "nearest"});
}

function moduleHasRoutes(module) {
  return module.params.some(id => (routesByDestination.get(id) ?? []).some(r => read(r.data.bypass) < .5));
}

function renderNavigator(visible) {
  const nav = byId("nav-list");
  const scroll = nav.scrollTop;
  const items = visible.map(module => {
    const row = node("div", "nav-item");
    row.dataset.module = module.index;
    row.dataset.selected = String(module.index === selectedModule);
    const led = button("", event => {
      event.stopPropagation();
      edit(module.power, on(module) ? 0 : module.on);
    }, "nav-led");
    led.setAttribute("aria-label", `Toggle ${module.name}`);
    const name = node("span", "nav-name", module.name);
    name.title = module.name;
    observe(module.power, row, () => {
      const enabled = on(module);
      row.dataset.on = String(enabled);
      led.dataset.on = String(enabled);
      led.setAttribute("aria-pressed", String(enabled));
    });
    row.append(led, name);
    if (moduleHasRoutes(module)) {
      const dot = node("span", "nav-mod-dot");
      dot.title = "Has active modulation";
      row.append(dot);
    }
    row.addEventListener("click", () => selectModule(module.index));
    if (!module.fixed) {
      row.draggable = true;
      row.addEventListener("dragstart", event => {
        dragInsert = module.index;
        event.dataTransfer.setData(insertMime, String(module.index));
        event.dataTransfer.effectAllowed = "move";
      });
      row.addEventListener("dragend", () => { dragInsert = null; resetDropMarks(); });
      row.addEventListener("dragover", event => {
        if (dragInsert === null || dragInsert === module.index) return;
        event.preventDefault();
        event.dataTransfer.dropEffect = "move";
      });
      row.addEventListener("drop", event => {
        if (dragInsert === null || dragInsert === module.index) return;
        event.preventDefault();
        send(`move ${dragInsert} ${module.index}`);
        dragInsert = null;
        resetDropMarks();
      });
    }
    return row;
  });
  nav.replaceChildren(...items);
  nav.scrollTop = scroll;
}

function updateChainCount() {
  const installed = config.modules.filter(present);
  const activeCount = installed.filter(on).length;
  const total = activeOnly ? activeCount : installed.length;
  byId("chain-count").textContent = `${activeCount} active · ${total} shown`;
}

function renderChain() {
  const chain = byId("chain");
  const scroll = chain.scrollTop;
  const visible = orderedModules();
  const add = byId("add-compressor");
  add.disabled = !canAddCompressor();
  add.title = add.disabled ? "All Compressor slots are in use" : "Add a Compressor to the rack";
  byId("insert-status").textContent = add.disabled ? "All Compressor slots are in use." : "";
  updateChainCount();
  renderNavigator(visible);
  chain.replaceChildren(...visible.map(makeEffect));
  if (!visible.length) chain.append(node("p", "small-copy", "All effects are bypassed."));
  chain.scrollTop = scroll;
  pruneBindings();
}

function makeEffect(module) {
  const card = node("article", "effect");
  card.dataset.module = module.index;
  card.dataset.name = module.name;
  card.dataset.expanded = String(Expanded.has(module.index));
  if (module.present != null) card.dataset.selected = String(module.index === selectedModule);

  const heading = node("div", "effect-header");
  const headTop = node("div", "effect-head-top");
  const title = node("h3", "effect-title", module.name);
  title.title = module.name;

  const powerInfo = param(module.power);
  let power;
  if (powerInfo?.steps > 1) power = selectParameter(module.power, choiceOptions(module.power), powerInfo.steps, "effect-power");
  else {
    power = button("", () => edit(module.power, on(module) ? 0 : module.on), "effect-power");
    power.setAttribute("aria-label", `${module.name} power`);
  }
  power.dataset.power = module.power;
  power.title = `${module.name} power`;
  observe(module.power, card, () => {
    const enabled = on(module);
    card.dataset.on = String(enabled);
    power.dataset.on = String(enabled);
    if (power.tagName === "BUTTON") {
      power.textContent = enabled ? "On" : "Bypass";
      power.setAttribute("aria-pressed", String(enabled));
    }
  });
  if (!module.fixed) addEffectDrag(card, headTop, module.index);
  else headTop.append(node("span", "quiet", "Post"));
  headTop.append(power);
  heading.append(headTop, title);

  const controls = module.params.filter(id => id !== module.power && param(id));
  const limit = Expanded.has(module.index) || module.name === "OTT Multiband" ? controls.length : 8;
  const headBottom = node("div", "effect-head-bottom");
  if (module.present != null) {
    const copy = button("Copy", () => send(`copyCompressor ${module.index}`), "effect-more");
    copy.disabled = !canAddCompressor();
    copy.title = copy.disabled ? "All Compressor slots are in use" : `Copy ${module.name}`;
    const remove = button("Remove", () => send(`removeCompressor ${module.index}`), "effect-more");
    remove.setAttribute("aria-label", `Remove ${module.name}`);
    headBottom.classList.add("compressor-actions");
    headBottom.append(copy, remove);
  } else if (controls.length > 8 && module.name !== "OTT Multiband" && module.name !== "Scream 4") {
    const more = button(Expanded.has(module.index) ? "Less" : `All · ${controls.length}`, () => {
      if (Expanded.has(module.index)) Expanded.delete(module.index);
      else Expanded.add(module.index);
      renderChain();
    }, "effect-more");
    headBottom.append(more);
  }
  heading.append(headBottom);
  card.append(heading);

  const body = node("div", "effect-body");
  if (module.name === "Scream 4") {
    showScreamControls(body, controls);
  } else if (module.present != null) {
    addCompressorControls(body, module, controls);
  } else if (limit) {
    if (module.name === "OTT Multiband" && controls.length >= 21) {
      addOttControls(body, controls);
    } else {
      const area = node("div", "effect-controls");
      area.append(...controls.slice(0, limit).map(id => control(id, stripPrefix(module.name, label(id)), true)));
      body.append(area);
    }
  }
  card.append(body);
  return card;
}

function showScreamControls(body, ids) {
  const controls = new Map(ids.map(id => [label(id), id]));
  const sections = [
    ["Damage", [["Damage On", "On"], ["Damage Type", "Type", "rotary"], ["Damage", "Damage Control"],
      ["Damage P1", "P1"], ["Damage P2", "P2"]]],
    ["Cut", [["Cut On", "On"], ["Cut Low", "Low", "fader"], ["Cut Mid", "Mid", "fader"], ["Cut High", "High", "fader"]]],
    ["Body", [["Body On", "On"], ["Body Resonance", "Resonance"], ["Body Scale", "Scale"],
      ["Body Auto", "Auto"], ["Body Type", "Type", "rotary"]]],
    ["Output", [["Scream Master", "Master"]]]
  ];
  const modeKnobs = [
    ["Tone", "Presence"], ["Tone", "Presence"], ["Tone", "Presence"], ["Contour", "Bias"],
    ["Speed", "Compression"], ["Size", "Frequency"], ["Ring", "Frequency"], ["Sharpness", "Bias"],
    ["Resolution", "Rate"], ["Tone", "Frequency"]
  ];
  const panel = node("div", "scream-panel");
  const damageType = controls.get("Damage Type");
  for (const [name, fields] of sections) {
    const section = node("fieldset", "scream-section");
    section.dataset.section = name;
    section.append(node("legend", "", name));
    const row = node("div", "scream-controls");
    for (const [key, caption, kind] of fields) {
      const id = controls.get(key);
      const item = control(id, caption, true, kind);
      if (key === "Damage P1" || key === "Damage P2") {
        const knob = key.endsWith("1") ? 0 : 1;
        const title = item.querySelector(".control-name");
        const dial = item.querySelector("[role=slider]");
        observe(damageType, item, () => {
          const mode = Math.round(read(damageType) * (modeKnobs.length - 1));
          const functionName = modeKnobs[mode][knob];
          title.textContent = functionName;
          dial.setAttribute("aria-label", key + ": " + functionName);
          item.title = key + ": " + functionName;
        });
      }
      row.append(item);
    }
    section.append(row);
    panel.append(section);
  }
  body.append(panel);
}

function addCompressorControls(body, module, ids) {
  const main = node("div", "effect-controls");
  const bands = node("div", "effect-controls compressor-bands");
  const shared = new Set(["threshold", "ratio", "attack", "release", "gain", "mix"]);
  for (const id of ids) {
    if (id === module.present || id === module.order) continue;
    const name = label(id).slice(module.name.length + 1);
    const key = name.toLowerCase();
    if (key === "mode") {
      const group = node("div", "control compressor-mode");
      group.append(node("span", "control-name", name), selectParameter(id, choiceOptions(id), param(id).steps));
      observe(id, bands, () => { bands.hidden = read(id) < .5; });
      main.prepend(group);
    } else {
      (shared.has(key) ? main : bands).append(control(id, name, true));
    }
  }
  body.append(main, bands);
}

function addOttControls(container, ids) {
  const group = node("div", "effect-controls ott-global");
  const bands = node("div", "ott-bands");
  const bandNames = ["Low", "Mid", "High"];
  const bandPairs = bandNames.map(name => [name, []]);
  for (const id of ids) {
    const name = label(id).replace(/^OTT\s+/i, "");
    const found = bandPairs.find(([band]) => name.startsWith(`${band} `));
    if (found) found[1].push(control(id, name.slice(found[0].length + 1), true));
    else group.append(control(id, name, true));
  }
  for (const [labelText, controls] of bandPairs) {
    if (!controls.length) continue;
    const band = node("section", "ott-band");
    const controlsRow = node("div", "ott-band-controls");
    controlsRow.append(...controls);
    band.append(node("h3", null, `${labelText} band`), controlsRow);
    bands.append(band);
  }
  container.append(group, bands);
}

function resetDropMarks() {
  for (const item of document.querySelectorAll("[data-drop]")) delete item.dataset.drop;
}

function addEffectDrag(card, headTop, index) {
  const grip = button("⠿", null, "effect-grip");
  grip.draggable = true;
  grip.dataset.reorder = index;
  grip.title = "Drag to reorder. Arrow Up/Down also moves this effect.";
  grip.setAttribute("aria-label", `Reorder ${config.modules[index].name}`);
  grip.addEventListener("dragstart", event => {
    dragInsert = index;
    event.dataTransfer.setData(insertMime, String(index));
    event.dataTransfer.effectAllowed = "move";
  });
  grip.addEventListener("dragend", () => { dragInsert = null; resetDropMarks(); });
  grip.addEventListener("keydown", event => {
    const direction = event.key === "ArrowUp" ? -1 : event.key === "ArrowDown" ? 1 : 0;
    if (!direction) return;
    event.preventDefault();
    const cards = Array.from(byId("chain").querySelectorAll(".effect:has(.effect-grip)"));
    const next = cards[cards.indexOf(card) + direction];
    if (next) send(`move ${index} ${next.dataset.module}`);
  });
  headTop.append(grip);
  card.addEventListener("dragover", event => {
    if (dragInsert === null || dragInsert === index) return;
    event.preventDefault();
    event.dataTransfer.dropEffect = "move";
    const source = byId("chain").querySelector(`[data-module="${dragInsert}"]`);
    card.dataset.drop = source && source.offsetTop < card.offsetTop ? "below" : "above";
  });
  card.addEventListener("dragleave", event => {
    if (!card.contains(event.relatedTarget)) delete card.dataset.drop;
  });
  card.addEventListener("drop", event => {
    if (dragInsert === null || dragInsert === index) return;
    event.preventDefault();
    send(`move ${dragInsert} ${index}`);
    dragInsert = null;
    resetDropMarks();
  });
}

function groupSources(list) {
  return list.filter(source => source.id > 0).map(source => ({label: source.name, value: source.id}));
}

function sourceOptions() {
  const lfos = config.lfos.map(lfo => sourcesById.get(lfo.source));
  const axes = config.lfos.map(lfo => sourcesById.get(lfo.ySource));
  const envs = config.envelopes.map(envelope => sourcesById.get(envelope.source));
  const macros = config.macros.map(macro => sourcesById.get(macro.source));
  return [
    {label: "None", value: 0},
    {label: "LFOs", options: groupSources(lfos.filter(Boolean))},
    {label: "LFO Y axes", options: groupSources(axes.filter(Boolean))},
    {label: "Envelopes", options: groupSources(envs.filter(Boolean))},
    {label: "Macros", options: groupSources(macros.filter(Boolean))},
    {label: "MIDI / audio", options: groupSources(performanceSources())}
  ];
}

let cachedDestinations;
function destinationOptions() {
  if (cachedDestinations) return cachedDestinations;
  const catalogue = [{label: "None", value: 0}];
  const indexed = new Set();
  function add(name, ids) {
    const options = [];
    for (const id of ids) {
      const selector = param(id)?.target;
      if (!Number.isInteger(selector) || selector <= 0 || selector > config.destinationDomain || indexed.has(id)) continue;
      const owner = presenceByTarget.get(id);
      if (owner != null && read(owner) < .5) continue;
      options.push({label: label(id), value: selector});
      indexed.add(id);
    }
    if (options.length) catalogue.push({label: name, options});
  }
  add("Rack and macros", [config.globals.mix, ...config.macros.map(macro => macro.param)]);
  add("Modulators", [
    ...config.lfos.flatMap(lfo => [lfo.rate, lfo.phase]),
    ...config.envelopes.flatMap(env => [env.attack, env.decay, env.sustain, env.release])
  ]);
  for (const module of config.modules.filter(present)) add(module.name, module.params);
  add("Other targets", Object.keys(config.params).map(Number));
  cachedDestinations = catalogue;
  return catalogue;
}

function refreshRoutes() {
  routeRows = config.matrix.map((data, index) => ({
    data, index,
    source: Math.round(read(data.source) * config.sourceMax),
    dest: targetsBySelector.get(Math.round(read(data.destination) * config.destinationDomain)) ?? -1
  }));
  routesByDestination = new Map();
  const active = routeRows.filter(route => route.source > 0 && route.dest >= 0);
  for (const route of active) {
    const routes = routesByDestination.get(route.dest) ?? [];
    routes.push(route);
    routesByDestination.set(route.dest, routes);
  }
  byId("route-count").textContent = active.length ? String(active.length) : "";
  repaintDestinationRoutes();
  renderNavigator(orderedModules());
  pruneBindings();
}

function showRoute(index) {
  focusRow = index;
  const visible = matrixActive ? routeRows.filter(route => route.source > 0 && route.dest >= 0) : routeRows;
  const place = visible.findIndex(row => row.index === index);
  if (place >= 0) matrixPage = Math.floor(place / pageSize);
  showPage("matrix");
}

function showPage(next) {
  if (routeMenu.matches(":popover-open")) routeMenu.hidePopover();
  page = next;
  byId("rack-page").hidden = page !== "effects";
  byId("matrix-page").hidden = page !== "matrix";
  byId("page-effects").setAttribute("aria-pressed", String(page === "effects"));
  byId("page-matrix").setAttribute("aria-pressed", String(page === "matrix"));
  if (page === "matrix") renderMatrix();
}

function makeHorizontalSlider(id, ariaLabel, bipolar) {
  const track = node("div", "hslider");
  track.tabIndex = 0;
  track.setAttribute("role", "slider");
  track.setAttribute("aria-label", ariaLabel);
  track.setAttribute("aria-valuemin", bipolar ? "-100" : "0");
  track.setAttribute("aria-valuemax", "100");
  if (bipolar) track.append(node("span", "hslider-center"));
  const fill = node("span", "hslider-fill");
  const text = node("span", "hslider-text");
  track.append(fill, text);
  observe(id, track, () => {
    const v = read(id);
    if (bipolar) {
      const signed = v - .5;
      track.dataset.neg = String(signed < -.0005);
      fill.style.setProperty("--fill-left", `${signed >= 0 ? 50 : v * 100}%`);
      fill.style.setProperty("--fill-width", `${Math.abs(signed) * 100}%`);
      track.setAttribute("aria-valuenow", String(Math.round((2 * v - 1) * 100)));
    } else {
      delete track.dataset.neg;
      fill.style.setProperty("--fill-left", "0%");
      fill.style.setProperty("--fill-width", `${v * 100}%`);
      track.setAttribute("aria-valuenow", String(Math.round(v * 100)));
    }
    const formatted = display(id);
    track.setAttribute("aria-valuetext", formatted);
    text.textContent = formatted;
  });
  gesture(track, id, undefined, true);
  return track;
}

function renderMatrix() {
  const allRows = matrixActive ? routeRows.filter(route => route.source > 0 && route.dest >= 0) : routeRows;
  const lastPage = Math.max(0, Math.ceil(allRows.length / pageSize) - 1);
  matrixPage = Math.min(lastPage, Math.max(0, matrixPage));
  const first = matrixPage * pageSize;
  const rows = allRows.slice(first, first + pageSize);
  byId("matrix-count").textContent = rows.length ? `${first + 1}–${first + rows.length} / ${allRows.length}` : "No assigned routes";
  byId("matrix-back").disabled = matrixPage === 0;
  byId("matrix-next").disabled = matrixPage === lastPage;

  const grid = node("table", "matrix");
  const head = node("thead");
  const headers = node("tr");
  headers.append(node("th", "row-index", "#"));
  for (const [, name, cls] of routeFields) headers.append(node("th", cls, name));
  head.append(headers);

  const body = node("tbody");
  const sourceList = sourceOptions();
  for (const row of rows) {
    const tr = node("tr");
    tr.dataset.row = row.index;
    tr.dataset.focus = String(row.index === focusRow);
    tr.append(node("td", "row-index", row.index + 1));
    for (const [key, name] of routeFields) {
      const id = row.data[key];
      const td = node("td");
      if (key === "source" || key === "aux") {
        td.append(selectParameter(id, sourceList, config.sourceMax));
      } else if (key === "destination") {
        td.append(selectParameter(id, destinationOptions(), config.destinationDomain));
      } else if (param(id).steps === 1) {
        const toggle = button("", () => edit(id, 1 - read(id)), "matrix-toggle");
        const ariaTitle = key === "invert" ? "Invert auxiliary source" : name;
        toggle.setAttribute("aria-label", `Route ${row.index + 1} ${ariaTitle}`);
        observe(id, toggle, () => {
          const active = read(id) >= .5;
          toggle.setAttribute("aria-pressed", String(active));
          if (key === "bypass") toggle.textContent = active ? "Yes" : "No";
          else if (key === "bipolar") toggle.textContent = active ? "↔ Bi" : "→ Uni";
          else toggle.textContent = display(id);
        });
        td.append(toggle);
      } else {
        const bipolar = key === "amount" || Boolean(param(id)?.bipolar);
        td.append(makeHorizontalSlider(id, `Route ${row.index + 1} ${name}`, bipolar));
      }
      tr.append(td);
    }
    body.append(tr);
  }
  grid.append(head, body);
  byId("matrix").replaceChildren(grid);
  pruneBindings();
}

function performanceSources() {
  const assigned = new Set([
    ...config.lfos.flatMap(lfo => [lfo.source, lfo.ySource]),
    ...config.envelopes.map(env => env.source),
    ...config.macros.map(macro => macro.source)
  ]);
  return config.sources.filter(item => item.id !== 0 && !assigned.has(item.id));
}

/* ---- Simultaneous 4-Panel Modulation Deck ---- */
function renderMacrosPanel() {
  const grid = byId("macro-grid");
  const cells = config.macros.map((macro, index) => {
    const cell = node("div", "macro-cell");
    const dial = node("div", "knob-face");
    dial.tabIndex = 0;
    dial.setAttribute("role", "slider");
    dial.setAttribute("aria-label", sourceTitle(macro.source));
    dial.setAttribute("aria-valuemin", "0");
    dial.setAttribute("aria-valuemax", "100");
    const meta = node("div", "macro-meta");
    const chip = button(`M${index + 1}`, () => offerSource(macro.source), "macro-chip");
    chip.title = `${sourceTitle(macro.source)} · click to select or drag onto a control`;
    bindSourceDrag(chip, macro.source);
    chip.setAttribute("aria-pressed", String(macro.source === selectedSource));
    const val = node("span", "macro-val");
    observe(macro.param, dial, () => {
      const value = read(macro.param);
      dial.style.setProperty("--angle", `${value * 270}deg`);
      dial.style.setProperty("--pointer", `${value * 270 - 135}deg`);
      dial.setAttribute("aria-valuenow", String(Math.round(value * 100)));
      dial.setAttribute("aria-valuetext", display(macro.param));
      val.textContent = display(macro.param);
    });
    const isTarget = param(macro.param)?.modulatable;
    gesture(dial, macro.param, undefined, false, isTarget);
    meta.append(chip, val);
    cell.append(dial, meta);
    if (isTarget) {
      cell.dataset.param = macro.param;
      cell.dataset.modDestination = "";
      refreshControlRoutes(cell);
      useSourceDrop(cell, macro.param);
    }
    return cell;
  });
  grid.replaceChildren(...cells);
}

function renderPerfPanel() {
  const host = byId("perf-chips");
  const chips = performanceSources().map(src => {
    const chip = button(src.name, () => offerSource(src.id), "perf-chip");
    chip.title = `${src.name} · click to select or drag onto a control`;
    bindSourceDrag(chip, src.id);
    chip.setAttribute("aria-pressed", String(src.id === selectedSource));
    return chip;
  });
  host.replaceChildren(...chips);
}

function paintCurve(canvas, points, handles = false) {
  const bounds = canvas.getBoundingClientRect();
  const density = window.devicePixelRatio || 1;
  const width = Math.round(bounds.width * density);
  const height = Math.round(bounds.height * density);
  if (!width || !height) return;
  if (canvas.width !== width) canvas.width = width;
  if (canvas.height !== height) canvas.height = height;
  const ctx = canvas.getContext("2d");
  ctx.clearRect(0, 0, width, height);

  const pad = 6 * density;
  const x = phase => pad + phase * (width - 2 * pad);
  const y = amplitude => pad + (1 - amplitude) * (height - 2 * pad);

  ctx.strokeStyle = "rgba(130, 165, 195, 0.14)";
  ctx.lineWidth = density;
  ctx.beginPath();
  for (let i = 0; i <= 8; i++) { ctx.moveTo(x(i / 8), y(0)); ctx.lineTo(x(i / 8), y(1)); }
  for (let i = 0; i <= 4; i++) { ctx.moveTo(x(0), y(i / 4)); ctx.lineTo(x(1), y(i / 4)); }
  ctx.stroke();

  if (!points.length) return;

  // Serum-style translucent cyan fill beneath the curve
  const grad = ctx.createLinearGradient(0, y(1), 0, y(0));
  grad.addColorStop(0, "rgba(50, 180, 238, 0.34)");
  grad.addColorStop(1, "rgba(50, 180, 238, 0.03)");
  ctx.fillStyle = grad;
  ctx.beginPath();
  ctx.moveTo(x(points[0][0]), y(0));
  for (const [phase, amplitude] of points) ctx.lineTo(x(phase), y(amplitude));
  ctx.lineTo(x(points[points.length - 1][0]), y(0));
  ctx.closePath();
  ctx.fill();

  ctx.lineWidth = 1.75 * density;
  ctx.strokeStyle = "#3ec2fa";
  ctx.beginPath();
  points.forEach(([phase, amplitude], index) => {
    if (index) ctx.lineTo(x(phase), y(amplitude));
    else ctx.moveTo(x(phase), y(amplitude));
  });
  ctx.stroke();

  if (handles) {
    ctx.fillStyle = "#b8ecff";
    ctx.strokeStyle = "#0e2230";
    ctx.lineWidth = density;
    for (const [phase, amplitude] of points) {
      ctx.beginPath();
      ctx.arc(x(phase), y(amplitude), 2.8 * density, 0, Math.PI * 2);
      ctx.fill();
      ctx.stroke();
    }
  }
}

function wave(shape, phase) {
  if (shape === 1) return 1 - Math.abs(2 * phase - 1);
  if (shape === 2) return phase;
  if (shape === 3) return 1 - phase;
  if (shape === 4) return phase < .5 ? 1 : 0;
  return .5 + .5 * Math.sin(2 * Math.PI * phase);
}

function renderEnvPanel() {
  const tabs = byId("env-tabs");
  const body = byId("env-body");
  const env = config.envelopes[selectedEnv] ?? config.envelopes[0];
  if (!env) return;

  tabs.replaceChildren(...config.envelopes.map((item, idx) => {
    const tab = button("", () => {
      selectedEnv = idx;
      selectSource(item.source);
      renderEnvPanel();
    }, "deck-tab");
    tab.setAttribute("aria-pressed", String(idx === selectedEnv));
    tab.title = `${sourceTitle(item.source)} · click to edit, drag onto any control`;
    tab.append(node("span", "drag-dot"), document.createTextNode(`ENV ${idx + 1}`));
    bindSourceDrag(tab, item.source);
    return tab;
  }));

  const wrap = node("div", "curve-wrap");
  const canvas = node("canvas", "source-curve");
  canvas.setAttribute("aria-label", `${sourceTitle(env.source)} curve`);
  wrap.append(canvas);

  envCurveParams = new Set([
    env.attack, env.hold, env.decay, env.sustain, env.release,
    env.attackCurve, env.decayCurve, env.releaseCurve, env.levelStart, env.levelEnd
  ]);
  envCurveDraw = () => {
    const [attack, decay, release] = [env.attack, env.decay, env.release].map(id => 2 ** (13 * read(id)));
    const hold = 2 ** (13 * read(env.hold)) - 1;
    const sustain = read(env.sustain);
    const start = read(env.levelStart);
    const end = read(env.levelEnd);
    const gate = Math.max(attack, hold, decay, release) / 2;
    const total = attack + hold + decay + gate + release;
    const points = [[0, start]];
    function segment(begin, duration, initial, goal, ctrl) {
      const exponent = 2 ** ((.5 - read(ctrl)) * 4);
      for (let i = 1; i <= 8; i++)
        points.push([(begin + duration * i / 8) / total, initial + (goal - initial) * (i / 8) ** exponent]);
    }
    segment(0, attack, start, 1, env.attackCurve);
    points.push([(attack + hold) / total, 1]);
    segment(attack + hold, decay, 1, sustain, env.decayCurve);
    points.push([(attack + hold + decay + gate) / total, sustain]);
    segment(total - release, release, sustain, end, env.releaseCurve);
    paintCurve(canvas, points);
  };

  const strip = node("div", "deck-strip");
  for (const [id, name] of [
    [env.attack, "ATK"], [env.hold, "HOLD"], [env.decay, "DEC"],
    [env.sustain, "SUS"], [env.release, "REL"]
  ]) {
    if (param(id)) strip.append(control(id, name, true));
  }
  const moreBtn = button(envExtraOpen ? "×" : "⋯", () => {
    envExtraOpen = !envExtraOpen;
    renderEnvPanel();
  }, "deck-more-btn");
  moreBtn.title = "Envelope curves, sync, legato, and direct routing";
  strip.append(moreBtn);

  const elements = [wrap, strip];
  if (envExtraOpen) {
    const extra = node("div", "deck-extra");
    for (const [id, name] of [
      [env.sync, "Sync"], [env.legato, "Legato"],
      [env.attackCurve, "Atk crv"], [env.decayCurve, "Dec crv"], [env.releaseCurve, "Rel crv"],
      [env.amount, "Amount"], [env.destination, "Destination"],
      [env.levelStart, "Start"], [env.levelEnd, "End"]
    ]) {
      if (param(id)) extra.append(control(id, name, true));
    }
    elements.push(extra);
  }
  body.replaceChildren(...elements);
  requestAnimationFrame(envCurveDraw);
  pruneBindings();
}

function editCurve(canvas, ids) {
  canvas.dataset.editable = "true";
  let drag;
  function change(event) {
    const bounds = canvas.getBoundingClientRect();
    const value = clamp(1 - (event.clientY - bounds.top - 6) / (bounds.height - 12));
    if (value === read(drag.id)) return;
    local(drag.id, value);
    send(`update ${drag.id} ${value}`);
    lfoCurveDraw?.();
  }
  canvas.addEventListener("pointerdown", event => {
    if (event.button !== 0 || drag) return;
    const bounds = canvas.getBoundingClientRect();
    const phase = clamp((event.clientX - bounds.left - 6) / (bounds.width - 12));
    const id = ids[Math.round(phase * (ids.length - 1))];
    drag = {id, pointer: event.pointerId};
    canvas.setPointerCapture(event.pointerId);
    drag.finish = beginPointerEdit(canvas, id, () => { drag = null; });
    change(event);
  });
  canvas.addEventListener("pointermove", event => { if (drag?.pointer === event.pointerId) change(event); });
  for (const name of ["pointerup", "pointercancel", "lostpointercapture"]) {
    canvas.addEventListener(name, event => {
      if (drag?.pointer !== event.pointerId) return;
      drag.finish();
    });
  }
}

function renderLfoPanel() {
  const tabs = byId("lfo-tabs");
  const body = byId("lfo-body");
  const lfo = config.lfos[selectedLfo] ?? config.lfos[0];
  if (!lfo) return;

  tabs.replaceChildren(...config.lfos.map((item, idx) => {
    const tab = button("", () => {
      selectedLfo = idx;
      selectedAxis = 0;
      selectSource(item.source);
      renderLfoPanel();
    }, "deck-tab");
    tab.setAttribute("aria-pressed", String(idx === selectedLfo));
    tab.title = `${sourceTitle(item.source)} · click to edit, drag onto any control`;
    tab.append(node("span", "drag-dot"), document.createTextNode(`LFO ${idx + 1}`));
    bindSourceDrag(tab, item.source);
    return tab;
  }));

  const kind = Math.round(read(lfo.kind) * (param(lfo.kind)?.steps ?? 5));
  const mode = Math.round(read(lfo.mode) * 2);
  const sync = read(lfo.sync) >= .5;

  const top = node("div", "lfo-top");
  const sidebar = node("div", "lfo-sidebar");

  const kindMeta = param(lfo.kind);
  if (kindMeta) sidebar.append(selectParameter(lfo.kind, choiceOptions(lfo.kind), kindMeta.steps));
  const modeMeta = param(lfo.mode);
  if (modeMeta) sidebar.append(selectParameter(lfo.mode, choiceOptions(lfo.mode), modeMeta.steps));
  if (kind === 0 && param(lfo.shape)) {
    const sm = param(lfo.shape);
    sidebar.append(selectParameter(lfo.shape, choiceOptions(lfo.shape), sm.steps));
  }
  if (kind === 2 || kind === 3 || kind === 5) {
    const axisRow = node("div", "lfo-sidebar-row");
    const yChip = button("Y Src", () => {
      selectedAxis = 1;
      offerSource(lfo.ySource);
      renderLfoPanel();
    }, "perf-chip");
    yChip.title = `${sourceTitle(lfo.ySource)} · click to select or drag onto a control`;
    bindSourceDrag(yChip, lfo.ySource);
    yChip.setAttribute("aria-pressed", String(lfo.ySource === selectedSource));
    axisRow.append(yChip);
    if (kind === 5) {
      for (const axis of [0, 1]) {
        const axBtn = button(axis ? "Y" : "X", () => {
          selectedAxis = axis;
          selectSource(axis ? lfo.ySource : lfo.source);
          renderLfoPanel();
        });
        axBtn.setAttribute("aria-pressed", String(selectedAxis === axis));
        axisRow.append(axBtn);
      }
    }
    sidebar.append(axisRow);
  }

  const toggleRow = node("div", "lfo-sidebar-row");
  if (param(lfo.sync)) {
    const syncBtn = button("BPM", () => edit(lfo.sync, 1 - read(lfo.sync)));
    syncBtn.title = "Tempo sync";
    observe(lfo.sync, syncBtn, () => {
      const onSync = read(lfo.sync) >= .5;
      syncBtn.setAttribute("aria-pressed", String(onSync));
      syncBtn.textContent = onSync ? "BPM" : "Hz";
    });
    toggleRow.append(syncBtn);
  }
  if (param(lfo.anchor)) {
    const hostBtn = button("HOST", () => edit(lfo.anchor, 1 - read(lfo.anchor)));
    hostBtn.disabled = mode === 0;
    hostBtn.title = mode === 0 ? "Host anchor is available in Retrigger and One Shot modes" : "Host transport anchor";
    observe(lfo.anchor, hostBtn, () => {
      hostBtn.setAttribute("aria-pressed", String(read(lfo.anchor) >= .5));
    });
    toggleRow.append(hostBtn);
  }
  sidebar.append(toggleRow);

  const wrap = node("div", "curve-wrap");
  const canvas = node("canvas", "source-curve");
  canvas.setAttribute("aria-label", `${sourceTitle(lfo.source)} waveform`);
  wrap.append(canvas);

  const ids = kind === 5 && selectedAxis === 1 ? lfo.yPoints : lfo.points;
  lfoCurveParams = new Set(kind >= 4 ? ids : [lfo.shape, lfo.direction]);
  lfoCurveDraw = () => {
    const shape = Math.round(read(lfo.shape) * (param(lfo.shape)?.steps ?? 4));
    const direction = Math.round(read(lfo.direction) * (param(lfo.direction)?.steps ?? 2));
    const cycles = phase => direction === 1 ? 1 - phase : direction === 2 ? 1 - Math.abs(2 * phase - 1) : phase;
    if (kind >= 4) paintCurve(canvas, ids.map((id, point) => [point / (ids.length - 1), read(id)]), true);
    else if (kind === 0) paintCurve(canvas, Array.from({length: 97}, (_, i) => [i / 96, wave(shape, cycles(i / 96))]));
    else paintCurve(canvas, []);
  };
  if (kind > 0 && kind < 4) wrap.append(node("span", "curve-note", "Generated during playback"));
  if (kind >= 4 && ids.length) editCurve(canvas, ids);

  top.append(sidebar, wrap);

  const strip = node("div", "deck-strip");
  const primaryPairs = [
    [sync ? lfo.division : lfo.rate, sync ? "RATE" : "RATE"],
    [lfo.rise, "RISE"], [lfo.delay, "DELAY"], [lfo.smooth, "SMOOTH"],
    [lfo.phase, "PHASE"], [lfo.direction, "DIR"]
  ];
  for (const [id, name] of primaryPairs) {
    if (param(id)) strip.append(control(id, name, true));
  }
  const moreBtn = button(lfoExtraOpen ? "×" : "⋯", () => {
    lfoExtraOpen = !lfoExtraOpen;
    renderLfoPanel();
  }, "deck-more-btn");
  moreBtn.title = "Loop, rate range, and direct routing";
  strip.append(moreBtn);

  const elements = [top, strip];
  if (lfoExtraOpen) {
    const extra = node("div", "deck-extra");
    const extraPairs = [[lfo.amount, "Direct amt"], [lfo.destination, "Direct dst"]];
    if (mode === 2) {
      extraPairs.unshift([lfo.loop, "Loop"]);
      if (read(lfo.loop) >= .5) extraPairs.splice(1, 0, [lfo.loopStart, "Loop start"]);
    }
    if (!sync) extraPairs.unshift([lfo.rateRange, "Range"]);
    for (const [id, name] of extraPairs) {
      if (param(id)) extra.append(control(id, name, true));
    }
    elements.push(extra);
  }
  body.replaceChildren(...elements);
  requestAnimationFrame(lfoCurveDraw);
  pruneBindings();
}

function renderAllDecks() {
  renderMacrosPanel();
  renderEnvPanel();
  renderLfoPanel();
  renderPerfPanel();
}

function setup(data) {
  config = data;
  selectedModule = -1;
  cachedDestinations = null;
  values.clear();
  bindings.clear();
  routeKeys.clear();
  routeBypassKeys.clear();
  insertOrders.clear();
  insertPowers.clear();
  insertPresence.clear();
  presenceByTarget.clear();
  targetsBySelector = new Map();
  for (const [id, meta] of Object.entries(config.params)) {
    if (Number.isInteger(meta.target) && meta.target > 0) targetsBySelector.set(meta.target, Number(id));
  }
  sourcesById = new Map(config.sources.map(source => [source.id, source]));
  for (const row of config.matrix) {
    routeKeys.add(row.source);
    routeKeys.add(row.destination);
    routeBypassKeys.add(row.bypass);
  }
  for (const module of config.modules) {
    if (!module.fixed) insertOrders.add(module.order);
    insertPowers.add(module.power);
    if (module.present != null) {
      insertPresence.add(module.present);
      for (const id of module.params) presenceByTarget.set(id, module.present);
    }
  }
  delete document.body.dataset.ready;
}

function renderInitialState() {
  refreshRoutes();
  const globals = byId("globals");
  globals.replaceChildren(
    control(config.globals.mix, "Rack mix"),
    control(config.globals.bypass, "Rack bypass"),
    control(config.globals.latch, "Note latch")
  );
  renderChain();
  renderAllDecks();
  showPage(page);
}

function receiveValues(data) {
  if (!config) return;
  const initial = document.body.dataset.ready !== "true";
  const activeLfo = config.lfos[selectedLfo];
  let ordersChanged = false;
  let powersChanged = false;
  let presenceChanged = false;
  let routeTopologyChanged = false;
  let routeBypassChanged = false;
  let lfoDeckChanged = false;
  let envChartChanged = false;
  let lfoChartChanged = false;

  for (const [rawId, state] of Object.entries(data)) {
    const id = Number(rawId);
    if (!param(id) || !Array.isArray(state) || !Number.isFinite(state[0])) continue;
    if (!initial) presenceChanged ||= insertPresence.has(id) && (read(id) >= .5) !== (state[0] >= .5);
    values.set(id, state);
    if (initial) continue;
    paintValue(id);
    ordersChanged ||= insertOrders.has(id);
    powersChanged ||= insertPowers.has(id);
    routeTopologyChanged ||= routeKeys.has(id);
    routeBypassChanged ||= routeBypassKeys.has(id);
    lfoDeckChanged ||= activeLfo != null && (id === activeLfo.sync || id === activeLfo.kind ||
      id === activeLfo.mode || (lfoExtraOpen && id === activeLfo.loop));
    envChartChanged ||= envCurveParams.has(id);
    lfoChartChanged ||= lfoCurveParams.has(id);
  }
  if (initial) {
    renderInitialState();
    document.body.dataset.ready = "true";
    send("painted");
    return;
  }
  if (presenceChanged) {
    cachedDestinations = null;
    const options = destinationOptions();
    for (const select of document.querySelectorAll("select[data-destination]")) {
      const id = Number(select.dataset.destination);
      setSelectOptions(select, options);
      select.value = String(Math.round(config.destinationDomain * read(id)));
    }
    if (selectedModule >= 0 && !present(config.modules[selectedModule])) selectedModule = -1;
  }
  if (presenceChanged || ordersChanged || (activeOnly && powersChanged)) renderChain();
  else if (powersChanged) updateChainCount();
  if (lfoDeckChanged) renderLfoPanel();
  else if (lfoChartChanged) lfoCurveDraw?.();
  if (envChartChanged) envCurveDraw?.();
  if ((routeTopologyChanged || presenceChanged) && routeMenu.matches(":popover-open")) routeMenu.hidePopover();
  if (routeTopologyChanged || routeBypassChanged) {
    refreshRoutes();
    if (page === "matrix" && matrixActive) renderMatrix();
  }
}

function receiveInsert(index) {
  if (index < 0) {
    byId("insert-status").textContent = "All Compressor slots are in use.";
    return;
  }
  const module = config.modules[index];
  if (!module || !present(module)) return;
  if (activeOnly && !on(module)) byId("active-only").click();
  selectModule(index, true);
}

function showRackStatus(message) {
  const status = byId("route-status");
  status.textContent = message;
  status.title = message;
}

function receiveRoute(index) {
  if (index < 0) {
    showRackStatus("Matrix is full (64 routes).");
    return;
  }
  const selected = routeRows[index];
  if (!selected) return;
  focusRow = index;
  if (selectedSource === selected.source) repaintDestinationRoutes();
  else selectSource(selected.source);
  renderNavigator(orderedModules());
  pruneBindings();
  showRackStatus(`${sourceTitle(selected.source)} → ${label(selected.dest)} (Row ${index + 1})`);
  if (page === "matrix") showRoute(index);
}

function syncPresetControls() {
  const selected = factoryPresets.findIndex(item => item.id === currentPreset);
  const select = byId("factory-preset");
  const busy = pendingPreset !== null || pendingPresetSave;
  select.value = String(pendingPreset ?? currentPreset);
  select.title = select.selectedOptions[0]?.textContent ?? "";
  select.disabled = presetRevision === null || pendingPresetSave;
  select.setAttribute("aria-busy", String(pendingPreset !== null));
  byId("factory-preset-back").disabled = busy || selected < 1;
  byId("factory-preset-next").disabled = busy || selected >= factoryPresets.length - 1;
  byId("factory-preset-refresh").disabled = presetRevision === null || busy;
  byId("factory-preset-save").disabled = presetRevision === null || busy;
}

function receivePresets(items, current, revision) {
  if (!Array.isArray(items) || !Number.isSafeInteger(revision)) return;
  const select = byId("factory-preset");
  const unchanged = presetRevision === revision;
  if (!unchanged) {
    const groups = new Map();
    for (const item of items) {
      if (!item || !Number.isSafeInteger(item.id) || item.id < 0 || typeof item.name !== "string") continue;
      const group = item.group || "Factory";
      if (!groups.has(group)) groups.set(group, []);
      groups.get(group).push(item);
    }
    factoryPresets = Array.from(groups.values()).flat();
    const placeholder = factoryPresets.length ? "Choose a preset" : "No presets found";
    const options = [{label: placeholder, value: -1}];
    for (const [label, presets] of groups) {
      options.push({label, options: presets.map(item => ({label: item.name, value: item.id}))});
    }
    setSelectOptions(select, options);
    select.options[0].disabled = true;
    presetRevision = revision;
  }
  currentPreset = factoryPresets.some(item => item.id === current) ? current : -1;
  const loaded = unchanged && pendingPreset !== null && currentPreset === pendingPreset;
  pendingPreset = null;
  syncPresetControls();
  if (loaded) showRackStatus(`Loaded ${select.title}`);
}

function requestPreset(id) {
  if (pendingPresetSave || presetRevision === null || pendingPreset !== null || !factoryPresets.some(item => item.id === id)) {
    syncPresetControls();
    return;
  }
  activeGesture?.finish();
  if (routeMenu.matches(":popover-open")) routeMenu.hidePopover();
  pendingPreset = id;
  syncPresetControls();
  send(`preset ${id} ${presetRevision}`);
}

function stepPreset(direction) {
  const selected = factoryPresets.findIndex(item => item.id === currentPreset);
  const next = factoryPresets[selected + direction];
  if (next) requestPreset(next.id);
}

byId("page-effects").addEventListener("click", () => { if (config) showPage("effects"); });
byId("page-matrix").addEventListener("click", () => { if (config) showPage("matrix"); });
const presetPicker = byId("factory-preset");
const refreshPresets = () => {
  if (presetRevision !== null && pendingPreset === null && !pendingPresetSave) send("refreshPresets");
};
presetPicker.addEventListener("pointerdown", refreshPresets);
presetPicker.addEventListener("keydown", event => {
  if (["Enter", " ", "ArrowDown", "ArrowUp", "F4"].includes(event.key)) refreshPresets();
});
presetPicker.addEventListener("change", event => requestPreset(Number(event.target.value)));
byId("factory-preset-back").addEventListener("click", () => stepPreset(-1));
byId("factory-preset-next").addEventListener("click", () => stepPreset(1));
byId("factory-preset-refresh").addEventListener("click", refreshPresets);
byId("factory-preset-save").addEventListener("click", () => {
  activeGesture?.finish();
  pendingPresetSave = true;
  syncPresetControls();
  send("savePreset");
});
byId("add-compressor").addEventListener("click", () => send("addCompressor"));
byId("active-only").addEventListener("click", event => {
  if (!config) return;
  activeOnly = !activeOnly;
  event.currentTarget.setAttribute("aria-pressed", String(activeOnly));
  renderChain();
});
byId("matrix-active").addEventListener("click", event => {
  if (!config) return;
  matrixActive = !matrixActive;
  event.currentTarget.setAttribute("aria-pressed", String(matrixActive));
  matrixPage = 0;
  renderMatrix();
});
byId("matrix-back").addEventListener("click", () => { matrixPage--; renderMatrix(); });
byId("matrix-next").addEventListener("click", () => { matrixPage++; renderMatrix(); });
window.addEventListener("resize", () => { envCurveDraw?.(); lfoCurveDraw?.(); });
window.addEventListener("dragend", () => { dragInsert = null; dragSource = null; resetDropMarks(); });

webview?.addEventListener("message", event => {
  const data = typeof event.data === "string" ? JSON.parse(event.data) : event.data;
  if (data.type === "config") setup(data);
  else if (data.type === "values") receiveValues(data.values);
  else if (data.type === "route") receiveRoute(data.row);
  else if (data.type === "insert") receiveInsert(data.index);
  else if (data.type === "presets") receivePresets(data.items, data.current, data.revision);
  else if (data.type === "resumed") {
    activeGesture?.finish();
    dragInsert = dragSource = null;
    resetDropMarks();
    if (routeMenu.matches(":popover-open")) routeMenu.hidePopover();
    pendingPreset = null;
    pendingPresetSave = false;
    syncPresetControls();
  }
  else if (data.type === "presetSaved") {
    pendingPresetSave = false;
    syncPresetControls();
    if (data.success) showRackStatus("Preset saved");
  }
  else if (data.type === "presetError") {
    pendingPreset = null;
    syncPresetControls();
    showRackStatus(data.message || "Could not load the preset.");
  }
});
send("ready");
