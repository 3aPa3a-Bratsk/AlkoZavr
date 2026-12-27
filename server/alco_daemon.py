import asyncio
import hashlib
import logging
import os
import time
from datetime import datetime

import aiohttp
import aiomysql
from aiohttp import web

import config

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s",
)
log = logging.getLogger("alco-daemon")

STAGE_NAMES = {
    0: "СТОП",
    1: "НАГРЕВ",
    2: "ГОЛОВЫ",
    3: "ТЕЛО",
    4: "ХВОСТЫ",
    5: "АВАРИЯ",
}

STAGE_ICONS = {
    0: "⏹",
    1: "🔥",
    2: "🧪",
    3: "🥃",
    4: "尾",
    5: "🆘",
}

db_pool = None
http_session = None
pending_cmds: dict = {}

state = {
    "online": False,
    "last_seen": 0.0,
    "offline_alerted": False,
    "steam_notified": False,
    "stage": 0,
    "power": 0,
    "temp_raw": 0.0,
    "temp_corr": 0.0,
    "pressure": 760.0,
    "bmp_temp": 0.0,
    "alcohol": 0.0,
    "dt_min": 0.0,
    "wboil": 0.0,
    "stage_sec": 0,
    "ds_ok": True,
    "bmp_ok": True,
    "abv_tails": 40.0,
    "dt_warn": 1.5,
    "dt_crit": 3.0,
    "power_drop": 15,
    "temp_stop": 97.5,
    "test_mode": False,
    "alarm_msg": "",
    "ota_sha256": "",
}


def fmt_duration(seconds: int) -> str:
    sec = max(0, int(seconds))
    h, rem = divmod(sec, 3600)
    m, s = divmod(rem, 60)
    if h > 0:
        return f"{h:02d}:{m:02d}:{s:02d}"
    return f"{m:02d}:{s:02d}"


async def send_telegram(html_text: str):
    token = getattr(config, "TG_BOT_TOKEN", "").strip()
    chat_id = str(getattr(config, "TG_CHAT_ID", "")).strip()
    api_base = getattr(config, "TG_API_BASE", "").strip().rstrip("/")
    proxy = getattr(config, "TG_PROXY_URL", "").strip() or None

    if not token or not chat_id or not api_base:
        return

    url = f"{api_base}/bot{token}/sendMessage"
    payload = {
        "chat_id": chat_id,
        "text": html_text,
        "parse_mode": "HTML",
        "disable_web_page_preview": True,
    }

    try:
        timeout = aiohttp.ClientTimeout(total=10)
        async with http_session.post(url, json=payload, proxy=proxy, timeout=timeout) as resp:
            if resp.status != 200:
                body = await resp.text()
                log.warning("Telegram HTTP %s: %s", resp.status, body[:200])
    except Exception as e:
        log.warning("Telegram send error: %s", e)


async def log_event(level: str, message: str, notify_tg: bool = True):
    plain = (
        message.replace("<b>", "")
        .replace("</b>", "")
        .replace("<code>", "")
        .replace("</code>", "")
    )
    log.info("[%s] %s", level, plain.replace("\n", " | "))

    if db_pool:
        try:
            async with db_pool.acquire() as conn:
                async with conn.cursor() as cur:
                    await cur.execute(
                        "INSERT INTO events_log (level, message) VALUES (%s, %s)",
                        (level, plain[:250]),
                    )
        except Exception as e:
            log.error("DB log_event error: %s", e)

    if notify_tg:
        icon = "🆘" if level == "ALARM" else ("⚠️" if level == "WARN" else "ℹ️")
        ts = datetime.now().strftime("%H:%M:%S")
        await send_telegram(f"{icon} <b>AlkoZavr ({ts})</b>\n{message}")


async def save_telemetry_row(data: dict):
    if not db_pool:
        return
    try:
        async with db_pool.acquire() as conn:
            async with conn.cursor() as cur:
                await cur.execute(
                    """
                    INSERT INTO telemetry
                    (stage, power_pct, temp_raw, temp_corr, pressure_mmhg,
                     alcohol_pct, dt_min, wboil_offset, stage_sec, ds_ok, bmp_ok)
                    VALUES (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)
                    """,
                    (
                        int(data.get("stage", 0)),
                        int(data.get("power", 0)),
                        float(data.get("temp_raw", 0.0)),
                        float(data.get("temp_corr", 0.0)),
                        float(data.get("pressure", 760.0)),
                        float(data.get("alcohol", 0.0)),
                        float(data.get("dt_min", 0.0)),
                        float(data.get("wboil", 0.0)),
                        int(data.get("stage_sec", 0)),
                        1 if data.get("ds_ok", True) else 0,
                        1 if data.get("bmp_ok", True) else 0,
                    ),
                )
    except Exception as e:
        log.error("DB insert telemetry error: %s", e)


async def watchdog_loop():
    timeout_sec = int(getattr(config, "OFFLINE_TIMEOUT_SEC", 35))
    while True:
        await asyncio.sleep(5)
        now = time.time()
        if state["last_seen"] > 0 and (now - state["last_seen"]) > timeout_sec:
            state["online"] = False
            if not state["offline_alerted"] and (state["stage"] > 0 or state["power"] > 0):
                state["offline_alerted"] = True
                stage_name = STAGE_NAMES.get(state["stage"], "?")
                asyncio.create_task(
                    log_event(
                        "ALARM",
                        f"Потеряна связь с ESP32 более <b>{timeout_sec} сек</b>!\n"
                        f"Этап: <b>{stage_name}</b> | ТЭН: <b>{state['power']}%</b>\n"
                        f"Последняя T: <b>{state['temp_corr']:.1f} °C</b>",
                        notify_tg=True,
                    )
                )


async def handle_telemetry(request: web.Request):
    token = request.headers.get("X-Api-Token", "")
    if token != config.API_TOKEN:
        return web.json_response({"error": "unauthorized"}, status=401)

    try:
        data = await request.json()
    except Exception:
        return web.json_response({"error": "bad json"}, status=400)

    prev_stage = state["stage"]
    prev_stage_sec = state["stage_sec"]
    was_offline = state["offline_alerted"]
    is_boot = bool(data.get("boot", False))
    is_first_seen = state["last_seen"] == 0.0

    state["online"] = True
    state["last_seen"] = time.time()
    state["offline_alerted"] = False
    state["stage"] = int(data.get("stage", 0))
    state["power"] = int(data.get("power", 0))
    state["temp_raw"] = float(data.get("temp_raw", 0.0))
    state["temp_corr"] = float(data.get("temp_corr", 0.0))
    state["pressure"] = float(data.get("pressure", 760.0))
    state["bmp_temp"] = float(data.get("bmp_temp", state["bmp_temp"]))
    state["alcohol"] = float(data.get("alcohol", 0.0))
    state["dt_min"] = float(data.get("dt_min", 0.0))
    state["wboil"] = float(data.get("wboil", 0.0))
    state["stage_sec"] = int(data.get("stage_sec", 0))
    state["ds_ok"] = bool(data.get("ds_ok", True))
    state["bmp_ok"] = bool(data.get("bmp_ok", True))
    state["abv_tails"] = float(data.get("abv_tails", state["abv_tails"]))
    state["dt_warn"] = float(data.get("dt_warn", state["dt_warn"]))
    state["dt_crit"] = float(data.get("dt_crit", state["dt_crit"]))
    state["power_drop"] = int(data.get("power_drop", state["power_drop"]))
    state["temp_stop"] = float(data.get("temp_stop", state["temp_stop"]))
    state["test_mode"] = bool(data.get("test_mode", False))
    state["alarm_msg"] = str(data.get("alarm_msg", ""))[:64]

    if is_boot or is_first_seen:
        env_str = (
            f"{state['bmp_temp']:.1f} °C / {state['pressure']:.1f} мм рт. ст."
            if state["bmp_ok"]
            else "⚠️ Ошибка BMP280"
        )
        ds_str = f"OK ({state['temp_raw']:.1f} °C)" if state["ds_ok"] else "⚠️ Ошибка DS18B20"
        p_corr = (state["pressure"] - 760.0) * 0.037 + state["wboil"]
        boot_msg = (
            "🔥 <b>ДядяСэм на связи! Аппарат готов к работе.</b>\n"
            f"🏠 В помещении: <b>{env_str}</b>\n"
            f"🌡 Сухопарник: <b>{ds_str}</b> | Поправка: <b>{p_corr:+.2f} °C</b>"
        )
        asyncio.create_task(log_event("INFO", boot_msg, notify_tg=True))
    elif was_offline:
        asyncio.create_task(
            log_event("INFO", "✅ Связь с ESP32 восстановлена.", notify_tg=True)
        )

    if bool(data.get("power_restored", False)):
        stage_label = STAGE_NAMES.get(state["stage"], "?")
        restore_msg = (
            "⚡ <b>Питание 220 В восстановлено!</b>\n"
            f"▶️ Авто-возврат в этап: <b>{stage_label}</b> ({fmt_duration(state['stage_sec'])})\n"
            f"🔌 ТЭН: <b>{state['power']}%</b> | T: <b>{state['temp_corr']:.1f} °C</b>"
        )
        asyncio.create_task(log_event("WARN", restore_msg, notify_tg=True))

    if prev_stage != state["stage"] and not is_boot:
        old_name = STAGE_NAMES.get(prev_stage, "?")
        new_name = STAGE_NAMES.get(state["stage"], "?")
        if state["stage"] == 5:
            reason = state["alarm_msg"] or "Сработала защита"
            asyncio.create_task(
                log_event(
                    "ALARM",
                    f"АВАРИЙНЫЙ СТОП (было: {old_name})\n"
                    f"Причина: <b>{reason}</b>\n"
                    f"T: <b>{state['temp_corr']:.1f} °C</b> | dT/dt: <b>{state['dt_min']:+.2f} °C/мин</b>",
                    notify_tg=True,
                )
            )
        else:
            mode_tag = " [ТЕСТ]" if state["test_mode"] else ""
            icon = STAGE_ICONS.get(state["stage"], "▶️")
            abv_part = f" | Струя: <b>{state['alcohol']:.1f}%</b>" if state["alcohol"] > 0 else ""
            asyncio.create_task(
                log_event(
                    "INFO",
                    f"{icon} Этап: <b>{old_name} → {new_name}</b>{mode_tag}\n"
                    f"Прошлый этап длился: <code>{fmt_duration(prev_stage_sec)}</code>\n"
                    f"🔌 ТЭН: <b>{state['power']}%</b> | T: <b>{state['temp_corr']:.1f} °C</b>{abv_part}",
                    notify_tg=True,
                )
            )

    steam_alert_c = float(getattr(config, "STEAM_ALERT_TEMP_C", 55.0))
    if state["stage"] == 1 and state["temp_corr"] >= steam_alert_c:
        if not state["steam_notified"]:
            state["steam_notified"] = True
            asyncio.create_task(
                log_event(
                    "INFO",
                    f"💨 <b>Пар в первом сухопарнике ({state['temp_corr']:.1f} °C)!</b>\n"
                    f"🔌 Мощность: <b>{state['power']}%</b> — пора готовить тару под головы.",
                    notify_tg=True,
                )
            )
    elif state["stage"] == 0:
        state["steam_notified"] = False

    asyncio.create_task(save_telemetry_row(data))

    cmds_to_send = dict(pending_cmds)
    pending_cmds.clear()
    return web.json_response(cmds_to_send)


async def handle_state(request: web.Request):
    events = []
    if db_pool:
        try:
            async with db_pool.acquire() as conn:
                async with conn.cursor(aiomysql.DictCursor) as cur:
                    await cur.execute(
                        "SELECT DATE_FORMAT(created_at, '%H:%i:%s') AS ts, level, message "
                        "FROM events_log ORDER BY id DESC LIMIT 15"
                    )
                    events = await cur.fetchall()
        except Exception as e:
            log.error("DB fetch events error: %s", e)

    return web.json_response(
        {
            "state": state,
            "stage_name": STAGE_NAMES.get(state["stage"], "---"),
            "stage_duration": fmt_duration(state["stage_sec"]),
            "events": events,
            "queue": pending_cmds,
        }
    )


async def handle_history(request: web.Request):
    minutes = int(request.query.get("minutes", "60"))
    minutes = max(5, min(1440, minutes))
    rows = []
    if db_pool:
        try:
            async with db_pool.acquire() as conn:
                async with conn.cursor(aiomysql.DictCursor) as cur:
                    await cur.execute(
                        """
                        SELECT DATE_FORMAT(created_at, '%H:%i:%s') AS ts,
                               temp_corr, alcohol_pct, dt_min, power_pct, stage
                        FROM telemetry
                        WHERE created_at >= NOW() - INTERVAL %s MINUTE
                        ORDER BY id ASC
                        """,
                        (minutes,),
                    )
                    rows = await cur.fetchall()
                    for r in rows:
                        r["temp_corr"] = float(r["temp_corr"])
                        r["alcohol_pct"] = float(r["alcohol_pct"])
                        r["dt_min"] = float(r["dt_min"])
        except Exception as e:
            log.error("DB fetch history error: %s", e)

    return web.json_response({"points": rows})


async def handle_command(request: web.Request):
    try:
        body = await request.json()
    except Exception:
        return web.json_response({"error": "bad json"}, status=400)

    if str(body.get("pin", "")) != str(config.WEB_PIN):
        return web.json_response({"error": "Неверный PIN-код"}, status=403)

    if body.get("clear_queue") is True:
        pending_cmds.clear()
        await log_event("INFO", "Очередь команд очищена с веб-панели", notify_tg=False)
        return web.json_response({"ok": True, "queued": {}})

    allowed = {
        "set_power": int,
        "set_stage": int,
        "set_wboil": float,
        "cal_100c": bool,
        "reset_alarm": bool,
        "set_test_mode": bool,
        "set_abv_tails": float,
        "set_dt_warn": float,
        "set_dt_crit": float,
        "set_power_drop": int,
        "set_temp_stop": float,
        "ota_url": str,
    }

    applied = {}
    for key, caster in allowed.items():
        if key in body:
            try:
                val = bool(body[key]) if caster is bool else caster(body[key])
                pending_cmds[key] = val
                applied[key] = val
            except Exception:
                return web.json_response({"error": f"Некорректное значение {key}"}, status=400)

    return web.json_response({"ok": True, "queued": applied})


async def handle_ota_upload(request: web.Request):
    reader = await request.multipart()
    pin = ""
    final_path = getattr(config, "OTA_BIN_PATH", "/opt/alco-daemon/web/firmware.bin")
    tmp_path = f"{final_path}.tmp"
    max_size = int(getattr(config, "OTA_MAX_BYTES", 0x1E0000))
    total_bytes = 0
    first_byte = None
    digest = hashlib.sha256()

    try:
        async for part in reader:
            if part.name == "pin":
                pin = (await part.text()).strip()
            elif part.name == "firmware":
                os.makedirs(os.path.dirname(final_path), exist_ok=True)
                with open(tmp_path, "wb") as f:
                    while True:
                        chunk = await part.read_chunk(65536)
                        if not chunk:
                            break
                        if first_byte is None:
                            first_byte = chunk[0]
                        total_bytes += len(chunk)
                        if total_bytes > max_size:
                            raise ValueError("Файл больше раздела OTA (1.875 МБ)")
                        digest.update(chunk)
                        f.write(chunk)
    except ValueError as e:
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        return web.json_response({"error": str(e)}, status=400)
    except Exception as e:
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        return web.json_response({"error": f"Ошибка чтения файла: {e}"}, status=400)

    if str(pin) != str(config.WEB_PIN):
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        return web.json_response({"error": "Неверный PIN-код"}, status=403)

    if total_bytes < 4096 or first_byte != 0xE9:
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        return web.json_response({"error": "Некорректный .bin образ ESP32"}, status=400)

    os.replace(tmp_path, final_path)
    short_hash = digest.hexdigest()[:10]
    state["ota_sha256"] = short_hash

    base_url = getattr(config, "PUBLIC_BASE_URL", "").strip().rstrip("/")
    fw_url = f"{base_url}/firmware.bin"
    pending_cmds["ota_url"] = fw_url

    await log_event(
        "WARN",
        f"📦 Загружена прошивка (<b>{total_bytes // 1024} КБ</b>, sha256: <code>{short_hash}</code>)\n"
        f"OTA поставлено в очередь — ESP32 заберёт образ на следующем цикле.",
        notify_tg=True,
    )
    return web.json_response(
        {"ok": True, "size": total_bytes, "sha256": short_hash, "ota_url": fw_url}
    )


async def on_startup(app: web.Application):
    global db_pool, http_session
    http_session = aiohttp.ClientSession()
    db_pool = await aiomysql.create_pool(**config.DB_CONFIG)
    app["watchdog"] = asyncio.create_task(watchdog_loop())
    log.info("Демон AlkoZavr запущен на %s:%s", config.LISTEN_HOST, config.LISTEN_PORT)


async def on_cleanup(app: web.Application):
    global db_pool, http_session
    wd = app.get("watchdog")
    if wd:
        wd.cancel()
    if db_pool:
        db_pool.close()
        await db_pool.wait_closed()
    if http_session:
        await http_session.close()


def main():
    app = web.Application(client_max_size=4 * 1024 * 1024)
    app.on_startup.append(on_startup)
    app.on_cleanup.append(on_cleanup)
    app.router.add_post("/api/telemetry", handle_telemetry)
    app.router.add_get("/api/state", handle_state)
    app.router.add_get("/api/history", handle_history)
    app.router.add_post("/api/command", handle_command)
    app.router.add_post("/api/ota", handle_ota_upload)
    web.run_app(app, host=config.LISTEN_HOST, port=config.LISTEN_PORT, print=None)


if __name__ == "__main__":
    main()
