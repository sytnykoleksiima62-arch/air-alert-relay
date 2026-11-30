import asyncio
import configparser
import json
import pathlib
import statistics
import sys
import time
from collections import defaultdict
from datetime import datetime

import aiohttp

HERE = pathlib.Path(__file__).resolve().parent
LOG = HERE / "events.jsonl"

WORKER_MAX_REGIONS = 6
NEPTUN_WS = "wss://neptun.in.ua/api/v1/stream"
ALARMMAP = "https://alarmmap.online/api/v1"
UBILLING = "https://ubilling.net.ua/aerialalerts/"
UBILLING_SOURCES = ("klimenko", "jaam", "ual", "aiu", "skog")
UBILLING_RPS = 1.25
EVENT_WINDOW_MS = 300000

UA_IDS = {
    "31": "м. Київ", "4": "Вінницька область", "8": "Волинська область", "9": "Дніпропетровська область",
    "28": "Донецька область", "10": "Житомирська область", "11": "Закарпатська область", "12": "Запорізька область",
    "13": "Івано-Франківська область", "14": "Київська область", "15": "Кіровоградська область", "16": "Луганська область",
    "27": "Львівська область", "17": "Миколаївська область", "18": "Одеська область", "19": "Полтавська область",
    "5": "Рівненська область", "20": "Сумська область", "21": "Тернопільська область", "22": "Харківська область",
    "23": "Херсонська область", "3": "Хмельницька область", "24": "Черкаська область", "26": "Чернівецька область",
    "25": "Чернігівська область",
}
REGIONS = set(UA_IDS.values())


def now_ms():
    return int(time.time() * 1000)


def hms(ms):
    return datetime.fromtimestamp(ms / 1000).strftime("%H:%M:%S.%f")[:-3]


class Board:
    def __init__(self):
        self.state = {}
        self.log = open(LOG, "a", encoding="utf-8")

    def snapshot(self, source, active, detail=None):
        detail = detail or {}
        for region in REGIONS:
            self.update(source, region, region in active, detail.get(region, ""))

    def update(self, source, region, alert, detail=""):
        key = (source, region)
        prev = self.state.get(key)
        self.state[key] = alert
        if prev == alert:
            return
        t = now_ms()
        kind = "init" if prev is None else "change"
        self.log.write(json.dumps({"t": t, "src": source, "region": region, "alert": alert, "kind": kind, "detail": detail}, ensure_ascii=False) + "\n")
        self.log.flush()
        if kind == "change":
            print(f"{hms(t)}  {source:<17} {'ТРИВОГА' if alert else 'відбій '}  {region}  {detail}", flush=True)

    def error(self, source, err):
        print(f"{hms(now_ms())}  {source:<17} помилка: {err!r}", flush=True)


async def worker(board, http, host, key, ids):
    url = f"wss://{host}/ws?key={key}&r={','.join(ids)}&v=measure"
    while True:
        try:
            async with http.ws_connect(url, heartbeat=20) as ws:
                async for msg in ws:
                    d = json.loads(msg.data)
                    if d.get("t") != "state":
                        continue
                    a = d.get("a", {})
                    ts, rx = d.get("ts") or 0, d.get("rx") or 0
                    lag = f" затримка {(rx - ts) / 1000:.1f} с" if d.get("src") == "hook" and ts and rx else ""
                    for rid in ids:
                        types = a.get(rid, [])
                        board.update("worker", UA_IDS[rid], bool(types), f"{d.get('src', '')} {','.join(types)}{lag}")
        except Exception as e:
            board.error("worker", e)
        await asyncio.sleep(3)


async def neptun(board, http):
    while True:
        try:
            async with http.ws_connect(NEPTUN_WS, heartbeat=30, max_msg_size=0) as ws:
                async for msg in ws:
                    d = json.loads(msg.data)
                    if d.get("type") != "alerts":
                        continue
                    data = d.get("data") or {}
                    active, detail = set(), {}
                    for item in data.get("oblasts", []) + data.get("raions", []):
                        region = item.get("oblast") or item.get("name")
                        active.add(region)
                        detail[region] = f"{item.get('level', '')} з {item.get('since', '')[11:19]}"
                    board.snapshot("neptun", active, detail)
        except Exception as e:
            board.error("neptun", e)
        await asyncio.sleep(3)


async def alarmmap_prefixes(http, headers):
    async with http.get(f"{ALARMMAP}/atu/ua", headers=headers) as r:
        items = (await r.json())["data"]
    out = {}
    for i in items:
        name = "м. Київ" if i["category"] == "K" and i["name"] == "Київ" else f"{i['name']} область"
        if name in REGIONS:
            out[i["katottg"][:4]] = name
    return out


async def alarmmap_fetch(board, http, headers, prefixes):
    async with http.get(f"{ALARMMAP}/emergencies/ua", headers=headers) as r:
        items = (await r.json())["data"]
    active, detail = set(), {}
    for i in items:
        region = prefixes.get(i["katottg"][:4])
        if region and i["type"] == "air" and not i.get("end"):
            active.add(region)
            detail[region] = f"рівень {i['level']} з {i['start'][11:19]}"
    board.snapshot("alarmmap", active, detail)


async def alarmmap(board, http, key):
    headers = {"Authorization": f"Bearer {key}"}
    prefixes = None
    while True:
        try:
            prefixes = prefixes or await alarmmap_prefixes(http, headers)
            await alarmmap_fetch(board, http, headers, prefixes)
            sse = dict(headers, Accept="text/event-stream")
            async with http.get(f"{ALARMMAP}/monitoring/emergencies", headers=sse, timeout=aiohttp.ClientTimeout(total=None, sock_read=90)) as r:
                event = ""
                async for raw in r.content:
                    line = raw.decode("utf-8", "replace").rstrip("\r\n")
                    if line.startswith("event:"):
                        event = line[6:].strip()
                    elif line.startswith("data:") and event != "heartbeat":
                        await alarmmap_fetch(board, http, headers, prefixes)
        except Exception as e:
            board.error("alarmmap", e)
        await asyncio.sleep(5)


async def ubilling(board, http):
    i = 0
    while True:
        src = UBILLING_SOURCES[i % len(UBILLING_SOURCES)]
        i += 1
        t0 = time.monotonic()
        try:
            async with http.get(UBILLING, params={"source": src}) as r:
                if r.status == 429:
                    board.error("ubilling", "429, пауза 60 с")
                    await asyncio.sleep(60)
                    continue
                states = (await r.json(content_type=None)).get("states", {})
            if states:
                board.snapshot(f"ubilling/{src}", {k for k, v in states.items() if v.get("alertnow")})
        except Exception as e:
            board.error(f"ubilling/{src}", e)
        await asyncio.sleep(max(0, 1 / UBILLING_RPS - (time.monotonic() - t0)))


def report():
    rows = [json.loads(x) for x in LOG.read_text(encoding="utf-8").splitlines() if x.strip()]
    rows = sorted((r for r in rows if r.get("kind") == "change" and r.get("region")), key=lambda r: r["t"])
    open_events, events = {}, []
    for r in rows:
        key = (r["region"], r["alert"])
        e = open_events.get(key)
        if not e or r["t"] - e["t0"] > EVENT_WINDOW_MS:
            e = {"region": r["region"], "alert": r["alert"], "t0": r["t"], "seen": {}}
            open_events[key] = e
            events.append(e)
        e["seen"].setdefault(r["src"], r["t"])

    lags, wins = defaultdict(list), defaultdict(int)
    for e in events:
        print(f"\n{'ТРИВОГА' if e['alert'] else 'ВІДБІЙ '} {e['region']} — перше джерело о {hms(e['t0'])}")
        order = sorted(e["seen"].items(), key=lambda kv: kv[1])
        wins[order[0][0]] += 1
        for src, t in order:
            lag = (t - e["t0"]) / 1000
            lags[src].append(lag)
            print(f"  {src:<18} +{lag:6.1f} с")

    print(f"\nПІДСУМОК ({len(events)} подій)")
    print(f"  {'джерело':<18} {'перше':>6} {'подій':>6} {'медіана':>9} {'макс':>8}")
    for src, xs in sorted(lags.items(), key=lambda kv: statistics.median(kv[1])):
        print(f"  {src:<18} {wins[src]:>6} {len(xs):>6} {statistics.median(xs):>8.1f}с {max(xs):>7.1f}с")


async def main():
    keys = configparser.ConfigParser()
    keys.read(HERE / "keys.ini", encoding="utf-8")
    board = Board()
    print(f"слухаю {len(REGIONS)} регіонів, журнал {LOG}", flush=True)
    ids = list(UA_IDS)
    async with aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=15)) as http:
        tasks = []
        if keys.has_option("worker", "host"):
            tasks += [worker(board, http, keys["worker"]["host"], keys["worker"]["key"], ids[i:i + WORKER_MAX_REGIONS])
                      for i in range(0, len(ids), WORKER_MAX_REGIONS)]
        tasks += [neptun(board, http), ubilling(board, http)]
        if keys.has_option("alarmmap", "key"):
            tasks.append(alarmmap(board, http, keys["alarmmap"]["key"]))
        await asyncio.gather(*tasks)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    if "--report" in sys.argv:
        report()
    else:
        asyncio.run(main())
