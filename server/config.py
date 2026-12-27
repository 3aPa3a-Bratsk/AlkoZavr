# Конфигурация серверного демона «AlkoZavr» (/opt/alco-daemon/config.py)

LISTEN_HOST = "127.0.0.1"
LISTEN_PORT = 8085

# Авторизация веб-панели и ESP32
WEB_PIN = "1234"
API_TOKEN = "ef9a3aa5f53afc4c1de1d2ad042aefe60838fbe40a958f73fd72f24cf879f92c"

# Публичный адрес поддомена (убрать пробелы перед запуском)
PUBLIC_BASE_URL = "https://alco.bratsk-service.ru"

# Таймаут потери связи с ESP32 (сек)
OFFLINE_TIMEOUT_SEC = 35

# Порог уведомления о приходе первого пара в сухопарник на этапе НАГРЕВ (°C)
STEAM_ALERT_TEMP_C = 55.0

# Каталог веб-панели и путь для OTA-образа
WEB_DIR = "/opt/alco-daemon/web"
OTA_BIN_PATH = "/opt/alco-daemon/web/firmware.bin"
OTA_MAX_BYTES = 0x1E0000  # 1.875 МБ (слот ota_0 / ota_1)

# Telegram Bot API (убрать пробелы перед запуском)
TG_API_BASE = "https://api.telegram.org"
TG_BOT_TOKEN = "9246778805:AAHKWHVp4faIyrj3dQxj2lhufv2d_8dxneY"
TG_CHAT_ID = "-1005970974102"
# Локальный прокси для Telegram (например, "socks5 : // 127.0.0.1 : 1080" или "" если не нужен)
TG_PROXY_URL = "socks5://127.0.0.1:10808"

# Подключение к MySQL
DB_CONFIG = {
    "host": "127.0.0.1",
    "port": 3306,
    "user": "alcozavr",
    "password": "5qZx!2P.sjgg4HAR",
    "db": "alcozavr",
    "charset": "utf8mb4",
    "autocommit": True,
}
