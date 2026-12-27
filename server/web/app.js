(() => {
    let historyMinutes = 30;
    let currentTestMode = false;
    let chart = null;

    const $ = (id) => document.getElementById(id);

    const pinInput = $('inp-pin');
    const savedPin = sessionStorage.getItem('alkozavr_pin') || '';
    if (pinInput && savedPin) {
        pinInput.value = savedPin;
    }
    if (pinInput) {
        pinInput.addEventListener('change', () => {
            sessionStorage.setItem('alkozavr_pin', pinInput.value.trim());
        });
    }

    function getPin() {
        const val = (pinInput && pinInput.value.trim())
            ? pinInput.value.trim()
            : (prompt('Введи WEB_PIN:') || '').trim();
        if (val && pinInput) {
            pinInput.value = val;
            sessionStorage.setItem('alkozavr_pin', val);
        }
        return val;
    }

    function setStatus(text, isErr = false) {
        const el = $('cmd-status');
        if (!el) return;
        el.textContent = text;
        el.style.color = isErr ? '#ff9c9c' : '#7ee2ab';
    }

    async function sendCommand(payload) {
        const pin = getPin();
        if (!pin) return null;
        try {
            const resp = await fetch('/api/command', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ pin, ...payload }),
            });
            const data = await resp.json();
            if (!resp.ok) {
                setStatus(data.error || `HTTP ${resp.status}`, true);
                return null;
            }
            setStatus('Команда поставлена в очередь');
            refreshState();
            return data;
        } catch (err) {
            setStatus(`Ошибка сети: ${err.message}`, true);
            return null;
        }
    }

    function syncInput(id, value) {
        const el = $(id);
        if (!el || value === undefined || value === null) return;
        if (document.activeElement !== el) {
            el.value = value;
        }
    }

    async function refreshState() {
        try {
            const resp = await fetch('/api/state', { cache: 'no-store' });
            if (!resp.ok) return;
            const data = await resp.json();
            const st = data.state || {};

            const onlineBadge = $('badge-online');
            onlineBadge.textContent = st.online ? 'ОНЛАЙН' : 'ОФФЛАЙН';
            onlineBadge.className = `badge ${st.online ? 'online' : 'offline'}`;

            $('badge-stage').textContent = data.stage_name || '---';
            $('badge-duration').textContent = data.stage_duration || '00:00';

            setGarlandStage(st.stage);

            currentTestMode = Boolean(st.test_mode);
            $('badge-test').classList.toggle('hidden', !currentTestMode);
            $('btn-test-mode').textContent = `Тест-режим: ${currentTestMode ? 'ВКЛ' : 'ВЫКЛ'}`;

            const alarmBanner = $('alarm-banner');
            if (Number(st.stage) === 5) {
                alarmBanner.textContent = `АВАРИЯ: ${st.alarm_msg || 'Сработала защита'}`;
                alarmBanner.classList.remove('hidden');
            } else {
                alarmBanner.classList.add('hidden');
            }

            $('val-temp-corr').textContent = st.ds_ok
                ? `${Number(st.temp_corr || 0).toFixed(2)} °C`
                : 'ОШИБКА DS';
            $('val-temp-raw').textContent = `Сырая: ${Number(st.temp_raw || 0).toFixed(2)} °C`;

            const abv = Number(st.alcohol || 0);
            $('val-alcohol').textContent = abv > 0 ? `${abv.toFixed(1)} %` : '--.- %';
            const dt = Number(st.dt_min || 0);
            $('val-dt').textContent = `dT/dt: ${dt >= 0 ? '+' : ''}${dt.toFixed(2)} °C/мин`;

            const pwr = Number(st.power || 0);
            $('val-power').textContent = `${pwr} %`;
            $('val-watts').textContent = `${Math.round((pwr * 3000) / 100)} Вт`;

            const slider = $('inp-power');
            if (document.activeElement !== slider) {
                slider.value = pwr;
                $('lbl-power').textContent = `${pwr}%`;
            }

            const pCorr = (Number(st.pressure || 760) - 760.0) * 0.037 + Number(st.wboil || 0);
            $('val-pressure').textContent = st.bmp_ok
                ? `${Number(st.pressure || 0).toFixed(1)} мм`
                : 'ОШИБКА BMP';
            $('val-env').textContent =
                `Помещение: ${Number(st.bmp_temp || 0).toFixed(1)} °C · Попр: ${pCorr >= 0 ? '+' : ''}${pCorr.toFixed(2)} °C`;

            document.querySelectorAll('.stage-btn').forEach((btn) => {
                btn.classList.toggle('active', Number(btn.dataset.stage) === Number(st.stage));
            });

            syncInput('inp-dt-warn', st.dt_warn);
            syncInput('inp-dt-crit', st.dt_crit);
            syncInput('inp-power-drop', st.power_drop);
            syncInput('inp-temp-stop', st.temp_stop);
            syncInput('inp-abv-tails', st.abv_tails);
            syncInput('inp-wboil', Number(st.wboil || 0).toFixed(2));

            const qKeys = Object.keys(data.queue || {});
            $('queue-info').textContent = qKeys.length
                ? `Очередь: ${qKeys.join(', ')}`
                : 'Очередь: пусто';

            $('ota-hash').textContent = `Последний образ: ${st.ota_sha256 || '—'}`;

            const list = $('events-list');
            list.innerHTML = '';
            (data.events || []).forEach((ev) => {
                const li = document.createElement('li');
                const ts = document.createElement('span');
                ts.className = 'mono hint';
                ts.textContent = ev.ts || '';

                const lvl = document.createElement('span');
                lvl.className = `mono lvl-${ev.level || 'INFO'}`;
                lvl.textContent = ev.level || 'INFO';

                const msg = document.createElement('span');
                msg.textContent = ev.message || '';

                li.append(ts, lvl, msg);
                list.appendChild(li);
            });
        } catch (err) {
            console.error('State refresh error:', err);
        }
    }

    function initChart() {
        const canvas = $('process-chart');
        if (!canvas || typeof Chart === 'undefined') return;
        chart = new Chart(canvas.getContext('2d'), {
            type: 'line',
            data: {
                labels: [],
                datasets: [
                    {
                        label: 'T приведённая (°C)',
                        data: [],
                        borderColor: '#ff7b54',
                        backgroundColor: 'rgba(255, 123, 84, 0.14)',
                        tension: 0.2,
                        pointRadius: 0,
                        borderWidth: 2,
                        yAxisID: 'yTemp',
                    },
                    {
                        label: 'Крепость (% об.)',
                        data: [],
                        borderColor: '#4cc9f0',
                        tension: 0.2,
                        pointRadius: 0,
                        borderWidth: 2,
                        yAxisID: 'yAbv',
                    },
                ],
            },
            options: {
                responsive: true,
                maintainAspectRatio: false,
                animation: false,
                interaction: { mode: 'index', intersect: false },
                plugins: {
                    legend: { labels: { color: '#e6edf3' } },
                },
                scales: {
                    x: {
                        ticks: { color: '#8b9bb0', maxTicksLimit: 10 },
                        grid: { color: 'rgba(44, 58, 71, 0.45)' },
                    },
                    yTemp: {
                        type: 'linear',
                        position: 'left',
                        ticks: { color: '#ff9e7d' },
                        grid: { color: 'rgba(44, 58, 71, 0.45)' },
                    },
                    yAbv: {
                        type: 'linear',
                        position: 'right',
                        min: 0,
                        max: 100,
                        ticks: { color: '#7ad7f5' },
                        grid: { drawOnChartArea: false },
                    },
                },
            },
        });
    }

    async function refreshHistory() {
        if (!chart) return;
        try {
            const resp = await fetch(`/api/history?minutes=${historyMinutes}`, { cache: 'no-store' });
            if (!resp.ok) return;
            const data = await resp.json();
            const pts = data.points || [];
            chart.data.labels = pts.map((p) => p.ts);
            chart.data.datasets[0].data = pts.map((p) => p.temp_corr);
            chart.data.datasets[1].data = pts.map((p) => p.alcohol_pct);
            chart.update();
        } catch (err) {
            console.error('History refresh error:', err);
        }
    }

    document.querySelectorAll('.stage-btn').forEach((btn) => {
        btn.addEventListener('click', () => {
            sendCommand({ set_stage: Number(btn.dataset.stage) });
        });
    });

    $('btn-reset-alarm').addEventListener('click', () => {
        sendCommand({ reset_alarm: true });
    });

    $('inp-power').addEventListener('input', (e) => {
        $('lbl-power').textContent = `${e.target.value}%`;
    });

    $('btn-apply-power').addEventListener('click', () => {
        sendCommand({ set_power: Number($('inp-power').value) });
    });

    $('btn-cal-100').addEventListener('click', () => {
        sendCommand({ cal_100c: true });
    });

    $('btn-test-mode').addEventListener('click', () => {
        sendCommand({ set_test_mode: !currentTestMode });
    });

    $('btn-clear-queue').addEventListener('click', () => {
        sendCommand({ clear_queue: true });
    });

    $('btn-save-settings').addEventListener('click', () => {
        const payload = {
            set_dt_warn: parseFloat($('inp-dt-warn').value),
            set_dt_crit: parseFloat($('inp-dt-crit').value),
            set_power_drop: parseInt($('inp-power-drop').value, 10),
            set_temp_stop: parseFloat($('inp-temp-stop').value),
            set_abv_tails: parseFloat($('inp-abv-tails').value),
            set_wboil: parseFloat($('inp-wboil').value),
        };
        Object.keys(payload).forEach((k) => {
            if (Number.isNaN(payload[k])) delete payload[k];
        });
        if (Object.keys(payload).length > 0) {
            sendCommand(payload);
        }
    });

    document.querySelectorAll('.range-btn').forEach((btn) => {
        btn.addEventListener('click', () => {
            document.querySelectorAll('.range-btn').forEach((b) => b.classList.remove('active'));
            btn.classList.add('active');
            historyMinutes = Number(btn.dataset.min);
            refreshHistory();
        });
    });

    $('btn-ota-upload').addEventListener('click', async () => {
        const fileInput = $('inp-ota-file');
        const statusEl = $('ota-status');
        const file = fileInput.files ? fileInput.files[0] : null;
        if (!file) {
            statusEl.textContent = 'Сначала выбери файл firmware.bin';
            return;
        }
        const pin = getPin();
        if (!pin) return;

        const form = new FormData();
        form.append('pin', pin);
        form.append('firmware', file);

        const btn = $('btn-ota-upload');
        btn.disabled = true;
        statusEl.textContent = 'Загрузка образа на сервер...';

        try {
            const resp = await fetch('/api/ota', { method: 'POST', body: form });
            const data = await resp.json();
            if (!resp.ok) {
                statusEl.textContent = `Ошибка: ${data.error || resp.status}`;
            } else {
                const kb = Math.round((data.size || 0) / 1024);
                statusEl.textContent = `Готово (${kb} КБ, sha256: ${data.sha256}). ESP32 заберёт образ за 3–5 сек.`;
                fileInput.value = '';
                refreshState();
            }
        } catch (err) {
            statusEl.textContent = `Сбой сети: ${err.message}`;
        } finally {
            btn.disabled = false;
        }
    });

    function buildGarland() {
        const box = $('garland');
        if (!box) return;
        const colors = ['#ff595e', '#ffca3a', '#4cc9f0', '#52d17c', '#ff924c'];
        const count = Math.max(10, Math.floor(window.innerWidth / 46));
        box.innerHTML = '';
        for (let i = 0; i < count; i++) {
            const bulb = document.createElement('span');
            bulb.className = 'bulb';
            bulb.style.setProperty('--c', colors[i % colors.length]);
            bulb.style.setProperty('--d', `${((i % 5) * 0.32).toFixed(2)}s`);
            bulb.style.setProperty('--t', `${(1.3 + (i % 3) * 0.45).toFixed(2)}s`);
            bulb.style.setProperty('--w', `${((i % 8) * 0.10).toFixed(2)}s`);
            box.appendChild(bulb);
        }
    }
    const garlandEl = $('garland');
    const btnGarland = $('btn-garland');
    let garlandOn = localStorage.getItem('alkozavr_garland') !== '0';

    const snowEl = $('snow');

    function applyGarlandState() {
        if (garlandEl) garlandEl.classList.toggle('off', !garlandOn);
        if (snowEl) snowEl.classList.toggle('off', !garlandOn);
        if (btnGarland) btnGarland.classList.toggle('active', garlandOn);
    }


    if (btnGarland) {
        btnGarland.addEventListener('click', () => {
            garlandOn = !garlandOn;
            localStorage.setItem('alkozavr_garland', garlandOn ? '1' : '0');
            applyGarlandState();
        });
    }

    function buildSnow() {
        const box = $('snow');
        if (!box) return;
        const count = Math.min(42, Math.max(16, Math.floor(window.innerWidth / 34)));
        box.innerHTML = '';
        for (let i = 0; i < count; i++) {
            const flake = document.createElement('span');
            flake.className = 'flake';
            const size = 2 + (i % 3);
            const dur = 10 + (i % 7) * 2.2;
            const drift = ((i % 2 === 0) ? 1 : -1) * (10 + (i % 4) * 7);
            flake.style.setProperty('--x', `${((i * 97) % 100)}%`);
            flake.style.setProperty('--s', `${size}px`);
            flake.style.setProperty('--o', `${(0.22 + (i % 4) * 0.1).toFixed(2)}`);
            flake.style.setProperty('--d', `${dur.toFixed(1)}s`);
            flake.style.setProperty('--delay', `-${((i * 1.7) % dur).toFixed(1)}s`);
            flake.style.setProperty('--drift', `${drift}px`);
            box.appendChild(flake);
        }
    }

    function setGarlandStage(stageNum) {
        if (!garlandEl) return;
        garlandEl.classList.remove('mode-heat', 'mode-run', 'mode-alarm');
        const s = Number(stageNum);
        if (s === 1) {
            garlandEl.classList.add('mode-heat');
        } else if (s === 2 || s === 3 || s === 4) {
            garlandEl.classList.add('mode-run');
        } else if (s === 5) {
            garlandEl.classList.add('mode-alarm');
        }
    }

    buildGarland();
    buildSnow();
    applyGarlandState();
    window.addEventListener('resize', () => {
        buildGarland();
        buildSnow();
    });

    initChart();
    refreshState();
    refreshHistory();
    setInterval(refreshState, 2000);
    setInterval(refreshHistory, 10000);
})();
