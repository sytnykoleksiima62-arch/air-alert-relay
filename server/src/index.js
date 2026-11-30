import { DurableObject } from "cloudflare:workers";

const UA_BASE = "https://api.ukrainealarm.com/api/v3";
const HEARTBEAT_MS = 15000;
const STALE_MS = 180000;
const MAX_REGIONS = 6;
const HOOK_LOG = 10;
const TG_CONFIRM_MS = 5 * 60 * 1000;
const LEAD_LOG = 300;
const POLL_SEEN_TTL_MS = 10 * 60 * 1000;

function alertKey(alert) {
  const type = String(alert.type ?? alert.alarmType);
  const levels = (alert.activeAlertLevels || []).map((l) => String(l.alertLevel || "").toLowerCase());
  if (!levels.length && alert.alertLevel) levels.push(String(alert.alertLevel).toLowerCase());
  const yellowOnly = levels.length > 0 && levels.every((l) => l === "yellow");
  return yellowOnly ? `${type}_YELLOW` : type;
}

export default {
  async fetch(request, env) {
    const { pathname } = new URL(request.url);
    if (["/ws", "/hook", "/tg", "/state", "/register", "/regions"].includes(pathname)) {
      return env.HUB.get(env.HUB.idFromName("main")).fetch(request);
    }
    return new Response("not found", { status: 404 });
  },
};

export class Hub extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    this.alerts = {};
    this.changedAt = 0;
    this.lastOkAt = 0;
    this.lastHeartbeat = 0;
    this.lastError = null;
    this.hooks = [];
    this.tgOverlay = {};
    this.tgLog = [];
    this.pollSeen = {};
    this.leads = { hooks: 0, pollFirst: 0, log: [] };
    ctx.blockConcurrencyWhile(async () => {
      const snap = await ctx.storage.get("snapshot");
      if (snap) Object.assign(this, snap);
      this.hooks = (await ctx.storage.get("hooks")) || [];
      this.tgOverlay = (await ctx.storage.get("tgOverlay")) || {};
      this.tgLog = (await ctx.storage.get("tgLog")) || [];
      this.leads = (await ctx.storage.get("leads")) || this.leads;
      await this.loadTree();
    });
  }

  pollMs() {
    return Math.max(10000, Number(this.env.POLL_MS) || 65000);
  }

  authorized(url) {
    return url.searchParams.get("key") === this.env.RELAY_KEY;
  }

  dataFresh() {
    return this.lastOkAt > 0 && Date.now() - this.lastOkAt < STALE_MS;
  }

  async fetch(request) {
    const url = new URL(request.url);

    if (url.pathname === "/ws") {
      if (!this.authorized(url)) return new Response("forbidden", { status: 403 });
      if (request.headers.get("Upgrade") !== "websocket") return new Response("expected websocket", { status: 426 });
      const regions = (url.searchParams.get("r") || "")
        .split(",")
        .filter((id) => /^\d+$/.test(id))
        .slice(0, MAX_REGIONS);
      const [client, server] = Object.values(new WebSocketPair());
      this.ctx.acceptWebSocket(server);
      server.serializeAttachment({ regions, version: url.searchParams.get("v") || "" });
      if (this.dataFresh()) server.send(this.stateMessage(regions));
      await this.scheduleAlarm(this.pollMs());
      return new Response(null, { status: 101, webSocket: client });
    }

    if (url.pathname === "/hook" && request.method === "POST") {
      if (url.searchParams.get("secret") !== this.env.HOOK_SECRET) return new Response("forbidden", { status: 403 });
      const body = (await request.text()).slice(0, 2000);
      this.hooks = [{ at: Date.now(), body }, ...this.hooks].slice(0, HOOK_LOG);
      await this.ctx.storage.put("hooks", this.hooks);
      try {
        await this.applyHook(JSON.parse(body));
      } catch {}
      await this.ctx.storage.put("refreshAsap", true);
      await this.scheduleAlarm(0);
      return new Response("ok");
    }

    if (url.pathname === "/tg" && request.method === "POST") {
      if (!this.env.TG_SECRET || request.headers.get("x-key") !== this.env.TG_SECRET)
        return new Response("forbidden", { status: 403 });
      const event = await request.json();
      const receivedAt = Date.now();
      this.tgLog = [{ receivedAt, ...event }, ...this.tgLog].slice(0, HOOK_LOG);
      await this.ctx.storage.put("tgLog", this.tgLog);
      await this.applyTg(event, receivedAt);
      return Response.json({ ok: true, receivedAt });
    }

    if (url.pathname === "/register" && request.method === "POST") {
      if (!this.authorized(url)) return new Response("forbidden", { status: 403 });
      const webHookUrl = `${url.origin}/hook?secret=${encodeURIComponent(this.env.HOOK_SECRET)}`;
      const results = {};
      for (const method of ["POST", "PATCH"]) {
        const res = await fetch(`${UA_BASE}/webhook`, {
          method,
          headers: { Authorization: this.env.UA_KEY, "Content-Type": "application/json", Accept: "application/json" },
          body: JSON.stringify({ webHookUrl }),
        });
        results[method] = { status: res.status, body: (await res.text()).slice(0, 300) };
        if (res.ok) break;
      }
      return Response.json(results);
    }

    if (url.pathname === "/regions") {
      if (!this.authorized(url)) return new Response("forbidden", { status: 403 });
      let regions = await this.ctx.storage.get("regions");
      if (!regions) {
        const res = await fetch(`${UA_BASE}/regions`, {
          headers: { Authorization: this.env.UA_KEY, Accept: "application/json" },
        });
        if (!res.ok) return new Response(`ukrainealarm: HTTP ${res.status} ${(await res.text()).slice(0, 200)}`, { status: 502 });
        regions = await res.json();
        await this.ctx.storage.put("regions", regions);
      }
      const root = url.searchParams.get("id");
      if (!root) return Response.json(regions);
      const flat = [];
      const walk = (nodes, depth, inside) => {
        for (const n of nodes || []) {
          const hit = inside || String(n.regionId) === root;
          if (hit) flat.push({ id: String(n.regionId), name: n.regionName, type: n.regionType, depth, active: !!this.alerts[String(n.regionId)] });
          walk(n.regionChildIds, depth + 1, hit);
        }
      };
      walk(regions.states, 0, false);
      return Response.json(flat);
    }

    if (url.pathname === "/state") {
      if (!this.authorized(url)) return new Response("forbidden", { status: 403 });
      return Response.json({
        fresh: this.dataFresh(),
        lastOkAt: this.lastOkAt,
        changedAt: this.changedAt,
        alerts: this.alerts,
        clients: this.ctx.getWebSockets().map((ws) => ws.deserializeAttachment()),
        blockedUntil: (await this.ctx.storage.get("blockedUntil")) || 0,
        lastError: (await this.ctx.storage.get("lastError")) || null,
        hooks: this.hooks,
        tgOverlay: this.tgOverlay,
        tgLog: this.tgLog,
        sample: (await this.ctx.storage.get("sample")) || null,
        leads: this.leads,
      });
    }

    return new Response("not found", { status: 404 });
  }

  async applyHook(event) {
    const id = event.regionId != null ? String(event.regionId) : null;
    if (!id || !event.alarmType || !this.dataFresh()) return;
    const type = alertKey(event);
    const base = String(event.alarmType);
    const current = new Set(this.alerts[id] || []);
    const status = String(event.status || "").toLowerCase();
    if (status === "activate") {
      current.delete(type === base ? `${base}_YELLOW` : base);
      current.add(type);
    } else if (status === "deactivate") {
      current.delete(base);
      current.delete(`${base}_YELLOW`);
    } else {
      return;
    }

    const next = { ...this.alerts };
    if (current.size) next[id] = [...current].sort();
    else delete next[id];
    await this.trackLead(id, event, JSON.stringify(next[id] || []));
    if (JSON.stringify(next) === JSON.stringify(this.alerts)) return;

    this.alerts = next;
    const created = Date.parse(event.createdAt);
    this.changedAt = Number.isFinite(created) ? created : Date.now();
    this.changeSource = "hook";
    this.changeReceivedAt = Date.now();
    this.broadcast(({ regions }) => this.stateMessage(regions));
    await this.ctx.storage.put("snapshot", { alerts: this.alerts, changedAt: this.changedAt, lastOkAt: this.lastOkAt });
  }

  async trackLead(id, event, state) {
    const now = Date.now();
    const seen = this.pollSeen[id];
    this.leads.hooks++;
    if (seen && seen.state === state) {
      this.leads.pollFirst++;
      const created = Date.parse(event.createdAt);
      this.leads.log = [
        { id, status: event.status, createdAt: Number.isFinite(created) ? created : null, pollAt: seen.at, hookAt: now, leadMs: now - seen.at },
        ...this.leads.log,
      ].slice(0, LEAD_LOG);
    }
    delete this.pollSeen[id];
    await this.ctx.storage.put("leads", this.leads);
  }

  async applyTg(event, receivedAt) {
    const id = event.region != null ? String(event.region) : null;
    const status = String(event.status || "").toLowerCase();
    if (!id || !/^\d+$/.test(id)) return;
    if (status === "activate") {
      if (this.tgOverlay[id]) return;
      this.tgOverlay[id] = { at: receivedAt };
    } else if (status === "deactivate") {
      if (!this.tgOverlay[id]) return;
      delete this.tgOverlay[id];
    } else {
      return;
    }
    await this.ctx.storage.put("tgOverlay", this.tgOverlay);
    this.changedAt = Number(event.ts) || receivedAt;
    this.changeSource = "tg";
    this.changeReceivedAt = receivedAt;
    this.broadcast(({ regions }) => this.stateMessage(regions));
  }

  async pruneTgOverlay() {
    if (!this.dataFresh()) return;
    let changed = false;
    for (const [id, entry] of Object.entries(this.tgOverlay)) {
      if (Date.now() - entry.at > TG_CONFIRM_MS && !(this.alerts[id] || []).includes("AIR")) {
        delete this.tgOverlay[id];
        changed = true;
      }
    }
    if (changed) {
      await this.ctx.storage.put("tgOverlay", this.tgOverlay);
      this.broadcast(({ regions }) => this.stateMessage(regions));
    }
  }

  typesFor(id) {
    const types = new Set(this.alerts[id] || []);
    if (this.tgOverlay[id]) types.add("AIR");
    return types;
  }

  descendants(id) {
    if (!this.tree) return [];
    return this.tree.get(id) || [];
  }

  async loadTree() {
    if (this.tree) return;
    const regions = await this.ctx.storage.get("regions");
    if (!regions) return;
    const tree = new Map();
    const walk = (node) => {
      const ids = [];
      for (const child of node.regionChildIds || []) {
        const childId = String(child.regionId);
        ids.push(childId, ...walk(child));
      }
      tree.set(String(node.regionId), ids);
      return ids;
    };
    for (const state of regions.states || []) walk(state);
    this.tree = tree;
  }

  stateMessage(regions) {
    const a = {};
    for (const id of regions) {
      const types = this.typesFor(id);
      for (const child of this.descendants(id)) for (const t of this.typesFor(child)) types.add(t);
      if (types.size) a[id] = [...types].sort();
    }
    return JSON.stringify({ t: "state", ts: this.changedAt, src: this.changeSource || "poll", rx: this.changeReceivedAt || 0, a });
  }

  broadcast(build) {
    for (const ws of this.ctx.getWebSockets()) {
      try {
        ws.send(build(ws.deserializeAttachment() || { regions: [] }));
      } catch {}
    }
  }

  async scheduleAlarm(delayMs) {
    const at = Date.now() + delayMs;
    const current = await this.ctx.storage.getAlarm();
    if (current === null || current > at) await this.ctx.storage.setAlarm(at);
  }

  async alarm() {
    const asap = await this.ctx.storage.get("refreshAsap");
    if (this.ctx.getWebSockets().length === 0 && !asap) return;

    const blockedUntil = (await this.ctx.storage.get("blockedUntil")) || 0;
    if (Date.now() >= blockedUntil) {
      try {
        await this.refresh();
        await this.ctx.storage.delete(["refreshAsap", "lastError"]);
      } catch (e) {
        await this.ctx.storage.put("lastError", `${new Date().toISOString()} ${e}`);
      }
    }

    await this.pruneTgOverlay();
    const now = Date.now();
    if (now - this.lastHeartbeat >= HEARTBEAT_MS && this.dataFresh()) {
      this.lastHeartbeat = now;
      this.broadcast(() => JSON.stringify({ t: "hb", ts: now }));
    }

    const pending = await this.ctx.storage.get("refreshAsap");
    const blocked = (await this.ctx.storage.get("blockedUntil")) || 0;
    const untilPoll = Math.max(0, (this.lastOkAt || 0) + this.pollMs() - now);
    const untilFetch = Math.max(pending ? 0 : untilPoll, blocked - now);
    const untilHeartbeat = Math.max(1000, this.lastHeartbeat + HEARTBEAT_MS - now);
    await this.ctx.storage.setAlarm(now + Math.max(500, Math.min(untilFetch, untilHeartbeat)));
  }

  async refresh() {
    if (!(await this.ctx.storage.get("refreshAsap")) && Date.now() - this.lastOkAt < this.pollMs()) return;

    const res = await fetch(`${UA_BASE}/alerts`, {
      headers: { Authorization: this.env.UA_KEY, Accept: "application/json" },
    });
    if (!res.ok) {
      const body = (await res.text()).slice(0, 200);
      if (res.status === 429) {
        const retryS = Number(res.headers.get("retry-after")) || 60;
        await this.ctx.storage.put("blockedUntil", Date.now() + (retryS + 2) * 1000);
      }
      throw new Error(`/alerts: HTTP ${res.status} ${body}`);
    }
    const list = await res.json();

    const sets = {};
    for (const region of list) {
      for (const a of region.activeAlerts || []) {
        const id = String(a.regionId ?? region.regionId);
        (sets[id] ??= new Set()).add(alertKey(a));
      }
    }
    await this.ctx.storage.put("sample", list.slice(0, 2));
    const alerts = {};
    for (const id of Object.keys(sets).sort()) alerts[id] = [...sets[id]].sort();

    const changed = JSON.stringify(alerts) !== JSON.stringify(this.alerts);
    const wasFresh = this.dataFresh();
    this.lastOkAt = Date.now();
    for (const [id, seen] of Object.entries(this.pollSeen)) if (this.lastOkAt - seen.at > POLL_SEEN_TTL_MS) delete this.pollSeen[id];
    if (changed && wasFresh) {
      for (const id of new Set([...Object.keys(alerts), ...Object.keys(this.alerts)])) {
        const state = JSON.stringify(alerts[id] || []);
        if (state !== JSON.stringify(this.alerts[id] || [])) this.pollSeen[id] = { at: this.lastOkAt, state };
      }
    }
    if (changed) {
      this.alerts = alerts;
      this.changedAt = this.lastOkAt;
      this.changeSource = "poll";
      this.changeReceivedAt = this.lastOkAt;
    }
    if (changed || !wasFresh) this.broadcast(({ regions }) => this.stateMessage(regions));
    await this.ctx.storage.put("snapshot", { alerts: this.alerts, changedAt: this.changedAt, lastOkAt: this.lastOkAt });
  }

  webSocketMessage(ws, message) {
    if (message === "state" && this.dataFresh())
      ws.send(this.stateMessage((ws.deserializeAttachment() || {}).regions || []));
  }

  webSocketClose(ws, code, reason) {
    try {
      ws.close(code, reason);
    } catch {}
  }
}
