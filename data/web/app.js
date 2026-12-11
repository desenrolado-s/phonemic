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
  toggleBtn.textContent = 'Connect Microphone';
  toggleBtn.classList.remove('active');
  muteBtn.disabled = true;
  muted = false;
  muteBtn.classList.remove('muted');
  muteBtn.textContent = 'Mute';
  meterFill.style.width = '0%';
  rttInfo.textContent = '-- ms';
}

async function startStreaming() {
  if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
    setPill('HTTPS Required', 'err');
    hint.textContent = 'Browser blocked microphone access because this page is not served over HTTPS or localhost.';
    return;
  }

  try {
    setPill('Connecting...', '');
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
      ws.onerror = () => reject(new Error('WebSocket connection failed'));
      setTimeout(() => reject(new Error('Connection timeout')), 5000);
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
        setPill('Disconnected', '');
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
    setPill('Streaming', 'live');
    toggleBtn.textContent = 'Disconnect';
    toggleBtn.classList.add('active');
    muteBtn.disabled = false;
  } catch (err) {
    cleanup();
    setPill('Error', 'err');
    hint.textContent = err.message || 'Failed to access microphone or server.';
  }
}

toggleBtn.addEventListener('click', () => {
  if (active) {
    cleanup();
    setPill('Disconnected', '');
  } else {
    startStreaming();
  }
});

muteBtn.addEventListener('click', () => {
  if (!active || !workletNode) return;
  muted = !muted;
  workletNode.port.postMessage({ muted });
  muteBtn.classList.toggle('muted', muted);
  muteBtn.textContent = muted ? 'Muted (Tap to Unmute)' : 'Mute';
});

gainSlider.addEventListener('input', () => {
  const val = Number(gainSlider.value);
  gainVal.textContent = val + '%';
  if (workletNode) {
    workletNode.port.postMessage({ gain: val / 100 });
  }
});
