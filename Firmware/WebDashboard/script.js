import { initializeApp } from "https://www.gstatic.com/firebasejs/12.14.0/firebase-app.js";
import { getDatabase, ref, onValue, set } from "https://www.gstatic.com/firebasejs/12.14.0/firebase-database.js";


// ─── 1. QUẢN LÝ TRẠNG THÁI HỆ THỐNG (STATE) ───
// ─── 1. QUẢN LÝ TRẠNG THÁI HỆ THỐNG (STATE) ───
const state = {
    pm25: null,
    co2: null,
    aqi: null,
    mode: 'manual',
    fanLevel: 0,
    timerValue: 0,

    db: null,
    app: null,
    history: { pm25: [], co2: [], labels: [] },
    historyMaxPoints: 1200, // Số điểm tối đa hiển thị (1200 × 3s = 1 giờ)
    countdownInterval: null
};

// Cấu hình Database URL Realtime của bạn
const firebaseConfig = {
    apiKey: "AIzaSyDm3zALnIEyb9lsL3M_IQIRPSGNgfkpD1c",
    authDomain: "air-purifier-a6832.firebaseapp.com",
    databaseURL: "https://air-purifier-a6832-default-rtdb.firebaseio.com",
    projectId: "air-purifier-a6832",
    storageBucket: "air-purifier-a6832.firebasestorage.app",
    messagingSenderId: "332892588195",
    appId: "1:332892588195:web:154384f2c9c58f2a19d716",
    measurementId: "G-F38VH0GYNS"
};

let pm25Chart = null;
let co2Chart  = null;

// ─── 2. HÀM KHỞI CHẠY CHÍNH (INIT) ───
function init() {
    initCharts();

    // Kiểm tra xem người dùng đã thay URL thật chưa
    if (!firebaseConfig.databaseURL.includes("YOUR-PROJECT-ID")) {
        try {
            state.app = initializeApp(firebaseConfig);
            state.db = getDatabase(state.app);
            setupFirebaseListeners();
            updateStatus("Trạng thái: Đã kết nối Firebase", true);
            // Tải lịch sử 1 giờ gần nhất ngay khi mở trang
            loadHistory(1);
        } catch (e) {
            console.error("Lỗi kết nối Firebase:", e);
            updateStatus("Trạng thái: Lỗi cấu hình mạng", false);
        }
    } else {
        // Chế độ chạy thử Local nếu chưa cấu hình Firebase URL
        updateStatus("Trạng thái: Chế độ Demo (Chưa cấu hình URL)", false);
        setupDemoMode();
    }

    setupEventListeners();
}

// ─── 3. LẮNG NGHE DỮ LIỆU TỪ FIREBASE ───
function setupFirebaseListeners() {
    // [CHIỀU LÊN]: Chỉ lắng nghe dữ liệu cảm biến do ESP32 tự gửi lên để vẽ đồ thị
    onValue(ref(state.db, 'sensors'), (snapshot) => {
        const data = snapshot.val();
        console.log("Dữ liệu cảm biến nhận được:", data);
        if (data) {
            state.pm25 = data.pm25 ?? state.pm25;
            state.co2 = data.co2 ?? state.co2;
            state.aqi = data.aqi ?? calculateAQIPM25(state.pm25);

            updateHistory();
            renderSensors();
            updateChart();
        }
    });

    // Lắng nghe đồng bộ trạng thái điều khiển (Hữu ích khi có nhiều thiết bị/web cùng vào)
    onValue(ref(state.db, 'control'), (snap) => {
        const d = snap.val();
        if (d) {
            state.mode = d.mode ?? state.mode;
            state.fanLevel = d.fan_level ?? state.fanLevel;

            // Nếu giá trị timer trên Firebase thay đổi (hoặc do ESP32 reset về 0 khi hết giờ)
            if (d.timer !== undefined && d.timer !== state.timerValue) {
                state.timerValue = d.timer;
                startWebCountdown(state.timerValue);
            }
            renderControls();
        }
    });
}

// [CHIỀU XUỐNG]: Hàm ghi lệnh xuống nhánh control để ESP32 kéo về xử lý
function writeControl(key, value) {
    if (state.db) {
        set(ref(state.db, 'control/' + key), value);
    }
}

// ─── 4. SỰ KIỆN XỬ LÝ 5 CHỨC NĂNG GỬI XUỐNG ESP32 ───
function setupEventListeners() {
    // CHỨC NĂNG 1: Thay đổi chế độ (Auto / Thủ công)
    document.getElementById('btnMode').addEventListener('click', () => {
        state.mode = (state.mode === 'auto') ? 'manual' : 'auto';
        writeControl('mode', state.mode);
        renderControls();
        showToast(state.mode === 'auto' ? "Chuyển sang Tự động" : "Chuyển sang Thủ công");
    });

    // CHỨC NĂNG 2, 3, 4: Ba nút chọn mức Quạt (Mức 1, 2, 3) riêng biệt
    const fanButtons = document.querySelectorAll('.fan-level-btn');
    fanButtons.forEach(btn => {
        btn.addEventListener('click', (e) => {
            if (state.mode === 'auto') {
                showToast("Đang ở chế độ Auto, không thể chỉnh quạt tay!", "warn");
                return;
            }
            const level = parseInt(e.currentTarget.getAttribute('data-level'));
            // Nhấn vào mức đang kích hoạt thì tắt quạt (về mức 0), ngược lại thì đổi sang mức đó
            let targetpwm = 0;
            if (level === 1) targetpwm = 180;
            else if (level === 2) targetpwm = 220;
            else if (level === 3) targetpwm = 255;
            state.fanLevel = (state.fanLevel === targetpwm) ? 0 : targetpwm;

            writeControl('fan_level', state.fanLevel);
            renderControls();
            showToast(state.fanLevel > 0 ? `Quạt chuyển sang mức ${level}` : "Đã tắt quạt");
        });
    });

    // CHỨC NĂNG 5: Nút Timer tuần hoàn gửi số giây đích xuống phần cứng (15s -> 25s -> 30s -> Hủy)
    document.getElementById('btnTimerCycle').addEventListener('click', () => {
        if (state.timerValue === 0) state.timerValue = 15;
        else if (state.timerValue === 15) state.timerValue = 25;
        else if (state.timerValue === 25) state.timerValue = 30;
        else state.timerValue = 0;

        writeControl('timer', state.timerValue);
        startWebCountdown(state.timerValue);
        renderControls();
    });

    // Nút Hủy hẹn giờ nhanh
    document.getElementById('btnCancelTimer').addEventListener('click', () => {
        if (state.timerValue === 0) return;
        state.timerValue = 0;
        writeControl('timer', 0);
        startWebCountdown(0);
        renderControls();
        showToast("Đã hủy bộ hẹn giờ", "warn");
    });
}

// ─── 5. QUẢN LÝ BỘ ĐẾM NGƯỢC HIỂN THỊ (TIMER) ───
function startWebCountdown(seconds) {
    clearInterval(state.countdownInterval);
    if (seconds <= 0) {
        document.getElementById('timerDisplay').textContent = "00:00";
        return;
    }

    let timeLeft = seconds;
    updateTimerText(timeLeft);

    state.countdownInterval = setInterval(() => {
        timeLeft--;
        if (timeLeft <= 0) {
            clearInterval(state.countdownInterval);
            state.timerValue = 0;
            // Web cập nhật UI tắt quạt đồng bộ với rơ-le phần cứng
            state.fanLevel = 0;
            renderControls();
            document.getElementById('timerDisplay').textContent = "00:00";
            pushLog("Hết thời gian hẹn giờ. Thiết bị tự ngắt.", "warn");
        } else {
            updateTimerText(timeLeft);
        }
    }, 1000);
}

function updateTimerText(sec) {
    const m = Math.floor(sec / 60).toString().padStart(2, '0');
    const s = (sec % 60).toString().padStart(2, '0');
    document.getElementById('timerDisplay').textContent = `${m}:${s}`;
}

// ─── 6. CẬP NHẬT GIAO DIỆN NGƯỜI DÙNG (UI RENDER) ───
function renderSensors() {
    document.getElementById('pm25Value').textContent = state.pm25 !== null ? Math.round(state.pm25) : '--';
    document.getElementById('co2Value').textContent = state.co2 !== null ? parseFloat(state.co2).toFixed(2) : '--';
    updateAQICard(state.aqi);
}

// ─── 6.1. HÀM TÍNH TOÁN & CẬP NHẬT THẺ AQI ───
function calculateAQIPM25(pm25) {
    if (pm25 === null || pm25 === undefined || isNaN(pm25)) return null;
    const val = parseFloat(pm25);
    if (val < 0) return 0;
    
    if (val <= 25.0) {
        return Math.round((50.0 / 25.0) * val);
    } else if (val <= 50.0) {
        return Math.round(((100.0 - 51.0) / (50.0 - 25.0)) * (val - 25.0) + 51.0);
    } else if (val <= 80.0) {
        return Math.round(((150.0 - 101.0) / (80.0 - 50.0)) * (val - 50.0) + 101.0);
    } else if (val <= 150.0) {
        return Math.round(((200.0 - 151.0) / (150.0 - 80.0)) * (val - 80.0) + 151.0);
    } else if (val <= 250.0) {
        return Math.round(((300.0 - 201.0) / (250.0 - 150.0)) * (val - 150.0) + 201.0);
    } else if (val <= 500.0) {
        return Math.round(((500.0 - 301.0) / (500.0 - 250.0)) * (val - 250.0) + 301.0);
    } else {
        return 500;
    }
}

function updateAQICard(aqi) {
    const card = document.getElementById('aqiCard');
    const valueEl = document.getElementById('aqiValue');
    const textEl = document.getElementById('aqiStatusText');
    const iconEl = document.getElementById('aqiIcon');
    
    if (!card || !valueEl || !textEl || !iconEl) return;
    
    if (aqi === null || aqi === undefined) {
        valueEl.textContent = '--';
        textEl.textContent = 'Đang tải...';
        iconEl.textContent = '🍃';
        card.className = 'card sensor-card aqi';
        return;
    }
    
    valueEl.textContent = aqi;
    
    // Reset các class màu sắc động
    card.className = 'card sensor-card aqi';
    
    if (aqi <= 50) {
        card.classList.add('aqi-good');
        textEl.textContent = 'Tốt';
        iconEl.textContent = '🍃';
    } else if (aqi <= 100) {
        card.classList.add('aqi-moderate');
        textEl.textContent = 'Trung bình';
        iconEl.textContent = '🌤️';
    } else if (aqi <= 150) {
        card.classList.add('aqi-unhealthy-sensitive');
        textEl.textContent = 'Kém';
        iconEl.textContent = '😷';
    } else if (aqi <= 200) {
        card.classList.add('aqi-unhealthy');
        textEl.textContent = 'Xấu';
        iconEl.textContent = '🚨';
    } else if (aqi <= 300) {
        card.classList.add('aqi-very-unhealthy');
        textEl.textContent = 'Rất xấu';
        iconEl.textContent = '⚠️';
    } else {
        card.classList.add('aqi-hazardous');
        textEl.textContent = 'Nguy hại';
        iconEl.textContent = '💀';
    }
}

function renderControls() {
    const isAuto = state.mode === 'auto';

    // Khối chế độ
    const btnMode = document.getElementById('btnMode');
    btnMode.classList.toggle('active', isAuto);
    document.getElementById('txtModeStatus').textContent = isAuto ? "Chế độ: Tự động" : "Chế độ: Thủ công";

    // Khối 3 nút quạt hút
    const fanButtons = document.querySelectorAll('.fan-level-btn');
    fanButtons.forEach(btn => {
        const lvl = parseInt(btn.getAttribute('data-level'));

        // Kiểm tra xem giá trị PWM hiện tại khớp với Mức nào để làm sáng nút đó
        let isCurrentLevel = false;
        if (lvl === 1 && state.fanLevel === 180) isCurrentLevel = true;
        if (lvl === 2 && state.fanLevel === 220) isCurrentLevel = true;
        if (lvl === 3 && state.fanLevel === 255) isCurrentLevel = true;

        btn.classList.toggle('active', isCurrentLevel);

        // Vô hiệu hóa hiệu ứng bấm nút quạt nếu đang ở chế độ Auto
        if (isAuto) {
            btn.style.opacity = "0.3";
            btn.style.cursor = "not-allowed";
        } else {
            btn.style.opacity = "1";
            btn.style.cursor = "pointer";
        }
    });

    // Khối hiển thị Text nút Hẹn giờ tuần hoàn
    const txtTimer = document.getElementById('txtTimerStatus');
    const btnTimer = document.getElementById('btnTimerCycle');
    if (state.timerValue > 0) {
        btnTimer.classList.add('active');
        txtTimer.textContent = `Hẹn giờ: ${state.timerValue} giây`;
    } else {
        btnTimer.classList.remove('active');
        txtTimer.textContent = "Nhấn để hẹn giờ";
    }
}

function updateHistory() {
    const now = new Date().toLocaleTimeString('vi-VN', { hour: '2-digit', minute: '2-digit', second: '2-digit' });
    state.history.labels.push(now);
    state.history.pm25.push(state.pm25);
    state.history.co2.push(state.co2);

    // Giới hạn số điểm hiển thị theo khoảng đã chọn
    if (state.history.labels.length > state.historyMaxPoints) {
        ['labels', 'pm25', 'co2'].forEach(k => state.history[k].shift());
    }
}

function updateChart() {
    const labels = state.history.labels;
    if (pm25Chart) {
        pm25Chart.data.labels = labels;
        pm25Chart.data.datasets[0].data = state.history.pm25;
        pm25Chart.update('none');
    }
    if (co2Chart) {
        co2Chart.data.labels = labels;
        co2Chart.data.datasets[0].data = state.history.co2;
        co2Chart.update('none');
    }
}

function updateStatus(text, isOnline) {
    const el = document.getElementById('connectionStatus');
    if (el) {
        el.textContent = text;
        el.style.color = isOnline ? "var(--accent-green)" : "var(--text-secondary)";
    }
}

// ─── 7. KHỞI TẠO 2 ĐỒ THỊ CHART.JS RIÊNG BIỆT ───
function makeGradient(ctx, color1, color2) {
    const grad = ctx.createLinearGradient(0, 0, 0, ctx.canvas.offsetHeight || 160);
    grad.addColorStop(0, color1);
    grad.addColorStop(1, color2);
    return grad;
}

// Hàm tạo màu tooltip động theo giá trị PM2.5
function pm25Color(val) {
    if (val <= 25)  return '#10b981';
    if (val <= 50)  return '#eab308';
    if (val <= 80)  return '#f97316';
    if (val <= 150) return '#ef4444';
    return '#8b5cf6';
}
// Hàm tạo màu tooltip động theo giá trị CO2
function co2Color(val) {
    if (val <= 800)  return '#10b981';
    if (val <= 1200) return '#eab308';
    return '#ef4444';
}

const COMMON_OPTS = {
    responsive: true,
    maintainAspectRatio: false,
    animation: { duration: 350 },
    interaction: { mode: 'index', intersect: false },
    plugins: {
        legend: { display: false },
        tooltip: {
            backgroundColor: 'rgba(255,255,255,0.95)',
            borderColor: 'rgba(0,0,0,0.08)',
            borderWidth: 1,
            titleColor: '#1a1d2e',
            bodyColor: '#475569',
            padding: 10,
            boxPadding: 5,
            cornerRadius: 10,
            titleFont: { size: 11, weight: '600' },
            bodyFont: { size: 12, weight: '700' },
            callbacks: {
                labelColor(ctx) {
                    const c = ctx.dataset.borderColor;
                    return { backgroundColor: c, borderColor: 'transparent', borderRadius: 3 };
                }
            }
        }
    },
    scales: {
        x: {
            grid: { color: 'rgba(0,0,0,0.04)', drawBorder: false },
            ticks: { color: '#94a3b8', maxTicksLimit: 5, font: { size: 10 } }
        }
    }
};

function initCharts() {
    const ctxPM = document.getElementById('pm25Chart');
    const ctxCO = document.getElementById('co2Chart');
    if (!ctxPM || !ctxCO) return;

    // ── Biểu đồ PM2.5 ──
    pm25Chart = new Chart(ctxPM.getContext('2d'), {
        type: 'line',
        data: {
            labels: state.history.labels,
            datasets: [{
                label: 'PM2.5 (µg/m³)',
                data: state.history.pm25,
                borderColor: '#0ea5e9',
                backgroundColor: (ctx) => {
                    const chart = ctx.chart;
                    const { ctx: c, chartArea } = chart;
                    if (!chartArea) return 'rgba(14,165,233,0.1)';
                    const grad = c.createLinearGradient(0, chartArea.top, 0, chartArea.bottom);
                    grad.addColorStop(0, 'rgba(14,165,233,0.35)');
                    grad.addColorStop(1, 'rgba(14,165,233,0.01)');
                    return grad;
                },
                borderWidth: 2,
                pointRadius: 0,
                pointHoverRadius: 5,
                pointHoverBackgroundColor: '#0ea5e9',
                pointHoverBorderColor: '#fff',
                pointHoverBorderWidth: 2,
                fill: true,
                tension: 0.4,
                yAxisID: 'y'
            }]
        },
        options: {
            ...COMMON_OPTS,
            plugins: {
                ...COMMON_OPTS.plugins,
                tooltip: {
                    ...COMMON_OPTS.plugins.tooltip,
                    callbacks: {
                        ...COMMON_OPTS.plugins.tooltip.callbacks,
                        label(ctx) {
                            const val = ctx.parsed.y;
                            const color = pm25Color(val);
                            return `  PM2.5: ${val !== null ? val.toFixed(1) : '--'} µg/m³`;
                        },
                        labelColor(ctx) {
                            const val = ctx.parsed.y;
                            const c = pm25Color(val);
                            return { backgroundColor: c, borderColor: 'transparent', borderRadius: 3 };
                        }
                    }
                }
            },
            scales: {
                x: COMMON_OPTS.scales.x,
                y: {
                    position: 'left',
                    suggestedMin: 0,
                    suggestedMax: 60,
                    grace: '8%',
                    grid: { color: 'rgba(14,165,233,0.07)', drawBorder: false },
                    ticks: { color: '#0ea5e9', maxTicksLimit: 5, font: { size: 10 }, callback: v => Math.round(v) },
                    border: { color: 'rgba(14,165,233,0.15)' }
                }
            }
        }
    });

    // ── Biểu đồ CO2 ──
    co2Chart = new Chart(ctxCO.getContext('2d'), {
        type: 'line',
        data: {
            labels: state.history.labels,
            datasets: [{
                label: 'CO2 (ppm)',
                data: state.history.co2,
                borderColor: '#10b981',
                backgroundColor: (ctx) => {
                    const chart = ctx.chart;
                    const { ctx: c, chartArea } = chart;
                    if (!chartArea) return 'rgba(16,185,129,0.1)';
                    const grad = c.createLinearGradient(0, chartArea.top, 0, chartArea.bottom);
                    grad.addColorStop(0, 'rgba(16,185,129,0.35)');
                    grad.addColorStop(1, 'rgba(16,185,129,0.01)');
                    return grad;
                },
                borderWidth: 2,
                pointRadius: 0,
                pointHoverRadius: 5,
                pointHoverBackgroundColor: '#10b981',
                pointHoverBorderColor: '#fff',
                pointHoverBorderWidth: 2,
                fill: true,
                tension: 0.4,
                yAxisID: 'y'
            }]
        },
        options: {
            ...COMMON_OPTS,
            plugins: {
                ...COMMON_OPTS.plugins,
                tooltip: {
                    ...COMMON_OPTS.plugins.tooltip,
                    callbacks: {
                        ...COMMON_OPTS.plugins.tooltip.callbacks,
                        label(ctx) {
                            const val = ctx.parsed.y;
                            return `  CO2: ${val !== null ? Math.round(val) : '--'} ppm`;
                        },
                        labelColor(ctx) {
                            const val = ctx.parsed.y;
                            const c = co2Color(val);
                            return { backgroundColor: c, borderColor: 'transparent', borderRadius: 3 };
                        }
                    }
                }
            },
            scales: {
                x: COMMON_OPTS.scales.x,
                y: {
                    position: 'left',
                    suggestedMin: 400,
                    suggestedMax: 1400,
                    grace: '8%',
                    grid: { color: 'rgba(16,185,129,0.07)', drawBorder: false },
                    ticks: { color: '#10b981', maxTicksLimit: 5, font: { size: 10 }, callback: v => Math.round(v) },
                    border: { color: 'rgba(16,185,129,0.15)' }
                }
            }
        }
    });
}

// ─── 8. TẢI LỊCH SỬ TỪ FIREBASE (REST API) ───
// hours: khoảng thời gian muốn xem (1, 6, 24)
async function loadHistory(hours = 1) {
    const FIREBASE_DB = firebaseConfig.databaseURL;
    // Chuỗi ngày YYYYMMDD theo múi giờ Việt Nam (UTC+7)
    const getVNDateStr = (offsetDays = 0) => {
        const d = new Date(Date.now() + 7 * 3600 * 1000 + offsetDays * 86400000);
        return d.toISOString().slice(0, 10).replace(/-/g, '');
    };

    const limit = Math.min(Math.ceil(hours * 3600 / 3), 2400);
    state.historyMaxPoints = limit;

    // Fetch hôm nay (+ hôm qua nếu cần > 6h)
    const days = [getVNDateStr(0)];
    if (hours > 6) days.push(getVNDateStr(-1));

    let allRecords = [];
    for (const dayStr of days) {
        try {
            const url = `${FIREBASE_DB}/history/${dayStr}.json?orderBy="$key"&limitToLast=${limit}`;
            const res = await fetch(url);
            if (!res.ok) continue;
            const data = await res.json();
            if (data && typeof data === 'object') {
                Object.entries(data).forEach(([ts, val]) => {
                    if (val && val.pm25 !== undefined && val.co2 !== undefined) {
                        allRecords.push({ ts: parseInt(ts), pm25: val.pm25, co2: val.co2 });
                    }
                });
            }
        } catch (e) { console.warn('loadHistory fetch lỗi:', e); }
    }

    // Sắp xếp và giữ `limit` điểm gần nhất
    allRecords.sort((a, b) => a.ts - b.ts);
    if (allRecords.length > limit) allRecords = allRecords.slice(-limit);
    if (allRecords.length === 0) { console.log('loadHistory: chưa có dữ liệu.'); return; }

    state.history.labels = allRecords.map(r => {
        const d = new Date(r.ts * 1000);
        return d.toLocaleTimeString('vi-VN', { hour: '2-digit', minute: '2-digit', second: '2-digit' });
    });
    state.history.pm25 = allRecords.map(r => r.pm25);
    state.history.co2  = allRecords.map(r => r.co2);
    updateChart();
    console.log(`loadHistory: Nạp ${allRecords.length} điểm (${hours}h).`);
}

// ─── 9. MÔ PHỎNG GIẢ LẬP KHI CHƯA CẮM MẠCH ───
function setupDemoMode() {
    setInterval(() => {
        // Mô phỏng ESP32 gửi dữ liệu lên mỗi 3 giây
        state.pm25 = +(5 + Math.random() * 200).toFixed(1); // Dải rộng để trải nghiệm đủ 5 mức AQI màu sắc
        state.co2 = Math.floor(480 + Math.random() * 250);
        state.aqi = calculateAQIPM25(state.pm25);

        updateHistory();
        renderSensors();
        updateChart();
    }, 3000);
}

// TIỆN ÍCH HIỂN THỊ TOAST & LOGS
window.showToast = function (msg, type = 'success') {
    const container = document.getElementById('toastContainer');
    if (!container) return;
    const toast = document.createElement('div');
    toast.className = 'toast ' + type;
    toast.innerHTML = `<div class="toast-dot"></div><span>${msg}</span>`;
    container.appendChild(toast);
    setTimeout(() => { toast.style.opacity = '0'; setTimeout(() => toast.remove(), 300); }, 2000);
};

function pushLog(message, level = 'success') {
    const logList = document.getElementById('logList');
    if (!logList) return;
    const timeStr = new Date().toLocaleTimeString('vi-VN');
    const logItem = document.createElement('div');
    logItem.className = `log-item ${level}`;
    logItem.innerHTML = `<span>${message}</span><span class="log-time">${timeStr}</span>`;
    logList.insertBefore(logItem, logList.firstChild);
    if (logList.children.length > 5) logList.lastChild.remove();
}

window.addEventListener('DOMContentLoaded', init);

// Expose cho onclick trong HTML
window.loadHistory = async function(hours) {
    // Cập nhật trạng thái active của các nút range
    document.querySelectorAll('.range-btn').forEach(btn => btn.classList.remove('active'));
    const clicked = event && event.currentTarget;
    if (clicked) clicked.classList.add('active');
    await loadHistory(hours);
};