const pill = document.getElementById('pill');
const toggleBtn = document.getElementById('toggleBtn');
const muteBtn = document.getElementById('muteBtn');
const gainSlider = document.getElementById('gainSlider');
const gainVal = document.getElementById('gainVal');
const nsCheck = document.getElementById('nsCheck');
const ecCheck = document.getElementById('ecCheck');
const meterFill = document.getElementById('meterFill');
const rateInfo = document.getElementById('rateInfo');
const rttInfo = document.getElementById('rttInfo');
const hint = document.getElementById('hint');

let active = false;
let muted = false;
let ws = null;
let audioCtx = null;
let stream = null;
let workletNode = null;
let wakeLock = null;
let pingTimer = null;
let pingSentAt = 0;

function setPill(text, cls) {
  pill.textContent = text;
  pill.className = 'pill ' + (cls || '');
}

async function requestWakeLock() {
  try {
    if ('wakeLock' in navigator) {
      wakeLock = await navigator.wakeLock.request('screen');
    }
  } catch (_) {}
}

function releaseWakeLock() {
  if (wakeLock) {
    wakeLock.release().catch(() => {});
    wakeLock = null;
  }
}

function cleanup() {
  active = false;
  if (pingTimer) {
    clearInterval(pingTimer);
    pingTimer = null;
  }
  if (workletNode) {
    workletNode.disconnect();
    workletNode = null;
  }
  if (audioCtx) {
    audioCtx.close().catch(() => {});
    audioCtx = null;
  }
  if (stream) {
    stream.getTracks().forEach((t) => t.stop());
    stream = null;
  }
  if (ws) {
    try { ws.close(); } catch (_) {}
    ws = null;
  }
  releaseWakeLock();
  toggleBtn.textContent = 'Conectar Microfone';
  toggleBtn.classList.remove('active');
  muteBtn.disabled = true;
  muted = false;
  muteBtn.classList.remove('muted');
  muteBtn.textContent = 'Mutar';
  meterFill.style.width = '0%';
  rttInfo.textContent = '-- ms';
}

async function startStreaming() {
  if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
    setPill('Sem HTTPS', 'err');
    hint.textContent = 'O navegador bloqueou o microfone porque esta página não está em HTTPS ou localhost.';
    return;
  }

  try {
    setPill('Conectando...', '');
    stream = await navigator.mediaDevices.getUserMedia({
      audio: {
        channelCount: 1,
        sampleRate: { ideal: 48000 },
        echoCancellation: ecCheck.checked,
        noiseSuppression: nsCheck.checked,
        autoGainControl: false
      },
      video: false
    });

    const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
    ws = new WebSocket(proto + location.host + '/ws');
    ws.binaryType = 'arraybuffer';

    await new Promise((resolve, reject) => {
      ws.onopen = resolve;
      ws.onerror = () => reject(new Error('Falha no WebSocket'));
      setTimeout(() => reject(new Error('Timeout na conexão')), 5000);
    });

    ws.onmessage = (ev) => {
      if (ev.data === 'pong' && pingSentAt > 0) {
        const rtt = Math.round(performance.now() - pingSentAt);
        rttInfo.textContent = rtt + ' ms';
      }
    };

    ws.onclose = () => {
      if (active) {
        cleanup();
        setPill('Desconectado', '');
      }
    };

    audioCtx = new (window.AudioContext || window.webkitAudioContext)({
      latencyHint: 'interactive',
      sampleRate: 48000
    });
    if (audioCtx.state === 'suspended') {
      await audioCtx.resume();
    }

    await audioCtx.audioWorklet.addModule('/processor.js');
    const source = audioCtx.createMediaStreamSource(stream);
    workletNode = new AudioWorkletNode(audioCtx, 'phonemic-processor', {
      numberOfInputs: 1,
      numberOfOutputs: 0,
      channelCount: 1
    });

    workletNode.port.postMessage({ gain: Number(gainSlider.value) / 100, muted: false });
    workletNode.port.onmessage = (e) => {
      if (!ws || ws.readyState !== WebSocket.OPEN) return;
      if (ws.bufferedAmount < 32768) {
        ws.send(e.data.pcm);
      }
      const pct = Math.min(100, Math.round(Math.pow(e.data.peak, 0.55) * 100));
      meterFill.style.width = pct + '%';
    };

    source.connect(workletNode);
    rateInfo.textContent = audioCtx.sampleRate + ' Hz → 48 kHz PCM';

    pingTimer = setInterval(() => {
      if (ws && ws.readyState === WebSocket.OPEN) {
        pingSentAt = performance.now();
        ws.send('ping');
      }
    }, 2000);

    await requestWakeLock();
    active = true;
    setPill('Transmitindo', 'live');
    toggleBtn.textContent = 'Desconectar';
    toggleBtn.classList.add('active');
    muteBtn.disabled = false;
  } catch (err) {
    cleanup();
    setPill('Erro', 'err');
    hint.textContent = err.message || 'Erro ao acessar microfone ou servidor.';
  }
}

toggleBtn.addEventListener('click', () => {
  if (active) {
    cleanup();
    setPill('Desconectado', '');
  } else {
    startStreaming();
  }
});

muteBtn.addEventListener('click', () => {
  if (!active || !workletNode) return;
  muted = !muted;
  workletNode.port.postMessage({ muted });
  muteBtn.classList.toggle('muted', muted);
  muteBtn.textContent = muted ? 'Mutado (Toque para Ativar)' : 'Mutar';
});

gainSlider.addEventListener('input', () => {
  const val = Number(gainSlider.value);
  gainVal.textContent = val + '%';
  if (workletNode) {
    workletNode.port.postMessage({ gain: val / 100 });
  }
});
